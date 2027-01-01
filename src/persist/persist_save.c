#include "persist/persist_crc.h"
#include "persist/persist_internal.h"
#include "write_buffer/write_buffer.h"

#include <string.h>

/* Столько блоков сжимается за один параллельный проход: 8 МиБ исходных
 * данных и примерно столько же под результат. */
#define SAVE_BATCH_BLOCKS 32u

typedef struct SaveBlock
{
    const uint8_t *raw;
    uint32_t rawLength;
    uint32_t storedLength; /* 0 — сжатие не помогло, блок пишется как есть. */
} SaveBlock;

typedef struct SaveState
{
    LaiuePersistDocument *document;
    const LaiuePersistSaveDesc *desc;
    PersistProgressCounters *progress;
    PlatformWriteFile file;
    LaiueWriteBuffer output;
    uint64_t written;
    uint8_t *directory;
    uint32_t *order;
    SaveBlock blocks[SAVE_BATCH_BLOCKS];
    uint32_t capacity;
    uint32_t stride;
    uint32_t ready;
    uint32_t next;
    uint32_t batch;
    uint8_t *compressed;
    uint32_t *scratch;
    uint8_t *copyBuffer;
} SaveState;

static void AddBytesDone(SaveState *state, uint64_t bytes)
{
    if (state->progress != NULL)
        (void)PlatformAtomicAddI64(&state->progress->bytesDone, (int64_t)bytes);
}

static void AddBytesTotal(SaveState *state, uint64_t bytes)
{
    if (state->progress != NULL)
        (void)PlatformAtomicAddI64(&state->progress->bytesTotal, (int64_t)bytes);
}

static bool WriteToFile(void *context, const void *bytes, size_t size)
{
    const uint8_t *source = bytes;
    while (size != 0u)
    {
        const uint32_t part = size > PERSIST_IO_CHUNK ? PERSIST_IO_CHUNK : (uint32_t)size;
        if (!PlatformFileWrite(context, source, part))
            return false;
        source += part;
        size -= part;
    }
    return true;
}

static LaiuePersistStatus WriteBytes(SaveState *state, const void *bytes, size_t size)
{
    if (!LaiueWriteBufferWrite(&state->output, bytes, size))
        return LAIUE_PERSIST_IO_ERROR;
    /* Directory offsets include bytes still waiting for the next flush. */
    state->written += size;
    return LAIUE_PERSIST_OK;
}

/* New sections supply raw bytes. Copied sections supply their stored
 * representation directly, so progress and copy buffers use that size. */
static uint64_t SectionInputSize(const PersistSection *section)
{
    switch (section->kind)
    {
    case PERSIST_SECTION_BORROWED:
        return section->borrowed.size;
    case PERSIST_SECTION_COPIED:
        return PersistReaderEntry(section->source.reader, section->source.index)->storedSize;
    case PERSIST_SECTION_OWNED:
        return section->chunks.size;
    default:
        return 0u; /* Pending producer. */
    }
}

static uint64_t BlockCount(uint64_t size)
{
    return size / LAIUE_PERSIST_LZ_BLOCK_SIZE + (size % LAIUE_PERSIST_LZ_BLOCK_SIZE != 0u);
}

static const uint8_t *SectionBlock(const PersistSection *section, uint64_t blockIndex,
                                   uint32_t *outLength)
{
    const uint64_t size = SectionInputSize(section);
    const uint64_t offset = blockIndex * LAIUE_PERSIST_LZ_BLOCK_SIZE;
    *outLength = size - offset < LAIUE_PERSIST_LZ_BLOCK_SIZE ? (uint32_t)(size - offset)
                                                             : LAIUE_PERSIST_LZ_BLOCK_SIZE;
    if (section->kind == PERSIST_SECTION_BORROWED)
        return section->borrowed.bytes + offset;
    return PersistChunkAt(&section->chunks, blockIndex);
}

static void CompressRange(void *context, uint32_t begin, uint32_t end)
{
    SaveState *state = context;
    for (uint32_t index = begin; index < end; ++index)
    {
        SaveBlock *block = &state->blocks[index];
        const uint32_t capacity = state->stride;
        block->storedLength = LaiuePersistLzCompress(
            block->raw, block->rawLength, state->compressed + (size_t)index * capacity, capacity,
            state->scratch + (size_t)index * (LAIUE_PERSIST_LZ_SCRATCH_BYTES / sizeof(uint32_t)),
            state->batch);
    }
}

/* Gather blocks in directory order. Copied and empty sections consume no
 * compression slots. The writer drains the batch in the same order, even
 * when the executor finishes the ranges in a different order. */
static void CompressBatch(SaveState *state, uint32_t position, uint64_t first)
{
    const LaiuePersistDocument *document = state->document;
    uint32_t count = 0u;
    for (; position < document->count && count < state->capacity; ++position, first = 0u)
    {
        const PersistSection *section = &document->sections[state->order[position]];
        if (section->kind == PERSIST_SECTION_COPIED)
            continue;
        const uint64_t size = SectionInputSize(section);
        while (first < BlockCount(size) && count < state->capacity)
        {
            SaveBlock *block = &state->blocks[count++];
            block->raw = SectionBlock(section, first++, &block->rawLength);
        }
    }
    const LaiueTaskExecutor *executor = state->desc->executor;
    if (count > 1u)
        executor->run(executor->context, count, 1u, CompressRange, state);
    else
        CompressRange(state, 0u, count);
    /* All but the last batch fill every slot. Advance only after all
     * workers have finished with their own dictionary. */
    ++state->batch;
    state->ready = count;
    state->next = 0u;
}

static LaiuePersistStatus WriteGenerated(SaveState *state, uint32_t position, PersistEntry *entry)
{
    const PersistSection *section = &state->document->sections[state->order[position]];
    entry->rawSize = SectionInputSize(section);
    entry->codec = entry->rawSize == 0u ? LAIUE_PERSIST_CODEC_NONE : state->desc->codec;
    const uint64_t blocks = BlockCount(entry->rawSize);
    for (uint64_t index = 0u; index < blocks; ++index)
    {
        if (PersistCancelled(state->progress))
            return LAIUE_PERSIST_CANCELLED;
        const uint8_t *raw;
        uint32_t rawLength;
        LaiuePersistStatus status;
        if (entry->codec == LAIUE_PERSIST_CODEC_LZ)
        {
            if (state->next == state->ready)
                CompressBatch(state, position, index);
            const uint32_t slot = state->next++;
            const SaveBlock *block = &state->blocks[slot];
            raw = block->raw;
            rawLength = block->rawLength;
            entry->rawCrc = LaiuePersistCrc32c(entry->rawCrc, raw, rawLength);
            const bool compressed = block->storedLength != 0u;
            const uint8_t *payload =
                compressed ? state->compressed + (size_t)slot * state->stride : raw;
            const uint32_t length = compressed ? block->storedLength : rawLength;
            uint8_t header[PERSIST_BLOCK_HEADER_SIZE];
            PersistStoreU32(header, rawLength);
            PersistStoreU32(header + 4u, compressed ? length : length | PERSIST_BLOCK_UNCOMPRESSED);
            entry->storedCrc = LaiuePersistCrc32c(entry->storedCrc, header, sizeof(header));
            entry->storedCrc = LaiuePersistCrc32c(entry->storedCrc, payload, length);
            status = WriteBytes(state, header, sizeof(header));
            if (status == LAIUE_PERSIST_OK)
                status = WriteBytes(state, payload, length);
        }
        else
        {
            raw = SectionBlock(section, index, &rawLength);
            entry->rawCrc = LaiuePersistCrc32c(entry->rawCrc, raw, rawLength);
            status = WriteBytes(state, raw, rawLength);
        }
        if (status != LAIUE_PERSIST_OK)
            return status;
        AddBytesDone(state, rawLength);
    }
    if (entry->codec == LAIUE_PERSIST_CODEC_NONE)
        entry->storedCrc = entry->rawCrc;
    return LAIUE_PERSIST_OK;
}

static LaiuePersistStatus CopyLargeSection(SaveState *state, LaiuePersistReader *reader,
                                           const PersistEntry *source)
{
    uint32_t crc = 0u;
    for (uint64_t offset = 0u; offset < source->storedSize;)
    {
        if (PersistCancelled(state->progress))
            return LAIUE_PERSIST_CANCELLED;
        uint64_t part = source->storedSize - offset;
        if (part > PERSIST_IO_CHUNK)
            part = PERSIST_IO_CHUNK;
        LaiuePersistStatus status = PersistReaderReadExact(reader, source->offset + offset,
                                                           state->copyBuffer, (uint32_t)part);
        if (status != LAIUE_PERSIST_OK)
            return status;
        if (PersistCancelled(state->progress))
            return LAIUE_PERSIST_CANCELLED;
        crc = LaiuePersistCrc32c(crc, state->copyBuffer, part);
        status = WriteBytes(state, state->copyBuffer, (size_t)part);
        if (status != LAIUE_PERSIST_OK)
            return status;
        offset += part;
        AddBytesDone(state, part);
    }
    /* Повреждённая секция прежнего файла не переносится в новый. */
    return crc == source->storedCrc ? LAIUE_PERSIST_OK : LAIUE_PERSIST_CORRUPT;
}

static void EncodeEntry(uint8_t *record, const PersistEntry *entry, uint64_t offset)
{
    memcpy(record, entry->name, LAIUE_PERSIST_SECTION_NAME_CAPACITY);
    PersistStoreU64(record + 80u, offset);
    PersistStoreU64(record + 88u, entry->storedSize);
    PersistStoreU64(record + 96u, entry->rawSize);
    PersistStoreU32(record + 104u, entry->schemaVersion);
    PersistStoreU32(record + 108u,
                    (entry->flags & PERSIST_SECTION_FLAG_MASK) | (entry->codec << 8u));
    PersistStoreU32(record + 112u, entry->storedCrc);
    PersistStoreU32(record + 116u, entry->rawCrc);
    PersistStoreU64(record + 120u, entry->tag);
}

/* Until we encode their records, the unused directory slots are scratch.
 * Only combine consecutive source entries whose payloads also touch on disk. */
static LaiuePersistStatus WriteCopied(SaveState *state, uint32_t *position)
{
    if (PersistCancelled(state->progress))
        return LAIUE_PERSIST_CANCELLED;
    const LaiuePersistDocument *document = state->document;
    const PersistSection *section = &document->sections[state->order[*position]];
    LaiuePersistReader *reader = section->source.reader;
    const PersistEntry *first = &reader->entries[section->source.index];
    uint64_t offset = state->written;
    uint8_t *record = state->directory + (size_t)*position * PERSIST_ENTRY_SIZE;
    const uint32_t remaining = document->count - *position;
    const uint32_t limit = remaining < PERSIST_IO_CHUNK / PERSIST_ENTRY_SIZE
                               ? remaining
                               : PERSIST_IO_CHUNK / PERSIST_ENTRY_SIZE;
    const uint32_t capacity = limit * PERSIST_ENTRY_SIZE;
    uint32_t count = 1u;
    if (first->storedSize > capacity)
    {
        const LaiuePersistStatus status = CopyLargeSection(state, reader, first);
        if (status != LAIUE_PERSIST_OK)
            return status;
    }
    else
    {
        uint32_t bytes = (uint32_t)first->storedSize;
        while (count < limit)
        {
            const PersistSection *next = &document->sections[state->order[*position + count]];
            if (next->kind != PERSIST_SECTION_COPIED || next->source.reader != reader ||
                next->source.index != section->source.index + count ||
                first[count].offset != first->offset + bytes ||
                first[count].storedSize > capacity - bytes)
                break;
            bytes += (uint32_t)first[count].storedSize;
            ++count;
        }
        if (bytes)
        {
            const LaiuePersistStatus status =
                PersistReaderReadExact(reader, first->offset, record, bytes);
            if (status != LAIUE_PERSIST_OK)
                return status;
        }
        const uint8_t *payload = record;
        for (uint32_t i = 0u; i < count; ++i)
        {
            if (PersistCancelled(state->progress))
                return LAIUE_PERSIST_CANCELLED;
            if (LaiuePersistCrc32c(0u, payload, first[i].storedSize) != first[i].storedCrc)
                return LAIUE_PERSIST_CORRUPT;
            payload += first[i].storedSize;
        }
        const LaiuePersistStatus status = WriteBytes(state, record, bytes);
        if (status != LAIUE_PERSIST_OK)
            return status;
        AddBytesDone(state, bytes);
    }
    /* WriteBytes has consumed or buffered the entire span. */
    for (uint32_t i = 0u; i < count; ++i)
    {
        EncodeEntry(record + (size_t)i * PERSIST_ENTRY_SIZE, &first[i], offset);
        offset += first[i].storedSize;
        if (state->progress)
            (void)PlatformAtomicIncrementU32(&state->progress->sectionsDone);
    }
    *position += count;
    return LAIUE_PERSIST_OK;
}

static LaiuePersistStatus WriteDirectoryAndEpilogue(SaveState *state)
{
    const uint32_t count = state->document->count;
    const uint64_t directoryOffset = state->written;
    const size_t directorySize = (size_t)count * PERSIST_ENTRY_SIZE;
    const uint32_t crc = LaiuePersistCrc32c(0u, state->directory, directorySize);
    const LaiuePersistStatus status = WriteBytes(state, state->directory, directorySize);
    if (status != LAIUE_PERSIST_OK)
        return status;
    uint8_t epilogue[PERSIST_EPILOGUE_SIZE];
    PersistStoreU64(epilogue, directoryOffset);
    PersistStoreU64(epilogue + 8u, directorySize);
    PersistStoreU64(epilogue + 16u, state->written + PERSIST_EPILOGUE_SIZE);
    PersistStoreU32(epilogue + 24u, count);
    PersistStoreU32(epilogue + 28u, crc);
    PersistStoreU32(epilogue + 32u, PERSIST_EPILOGUE_MAGIC);
    PersistStoreU32(epilogue + 36u, LaiuePersistCrc32c(0u, epilogue, 36u));
    return WriteBytes(state, epilogue, sizeof(epilogue));
}

static LaiuePersistStatus WriteFileBody(SaveState *state)
{
    LaiuePersistDocument *document = state->document;
    uint8_t prologue[PERSIST_PROLOGUE_SIZE];
    PersistStoreU32(prologue, PERSIST_PROLOGUE_MAGIC_0);
    PersistStoreU32(prologue + 4u, PERSIST_PROLOGUE_MAGIC_1);
    PersistStoreU32(prologue + 8u, PERSIST_FORMAT_VERSION);
    PersistStoreU32(prologue + 12u, PERSIST_PROLOGUE_SIZE);
    PersistStoreU64(prologue + 16u, document->applicationId);
    PersistStoreU32(prologue + 24u, document->applicationVersion);
    PersistStoreU32(prologue + 28u, LaiuePersistCrc32c(0u, prologue, 28u));
    LaiuePersistStatus status = WriteBytes(state, prologue, sizeof(prologue));
    if (status != LAIUE_PERSIST_OK)
        return status;
    for (uint32_t position = 0u; position < document->count;)
    {
        const PersistSection *section = &document->sections[state->order[position]];
        if (section->kind == PERSIST_SECTION_COPIED)
        {
            status = WriteCopied(state, &position);
            if (status != LAIUE_PERSIST_OK)
                return status;
            continue;
        }
        PersistEntry entry = {0};
        memcpy(entry.name, section->name, sizeof(entry.name));
        entry.schemaVersion = section->schemaVersion;
        entry.flags = section->flags;
        entry.tag = section->tag;
        entry.offset = state->written;
        status = WriteGenerated(state, position, &entry);
        if (status != LAIUE_PERSIST_OK)
            return status;
        entry.storedSize = state->written - entry.offset;
        EncodeEntry(state->directory + (size_t)position * PERSIST_ENTRY_SIZE, &entry, entry.offset);
        ++position;
        if (state->progress != NULL)
            (void)PlatformAtomicIncrementU32(&state->progress->sectionsDone);
    }
    return WriteDirectoryAndEpilogue(state);
}

/* Пути сохранения живут в куче: без CRT нет __chkstk, а кадр больше
 * страницы стека получается, как только компилятор встроит соседние
 * функции друг в друга. */
typedef struct SavePaths
{
    char temporary[PERSIST_PATH_CAPACITY];
    char backup[2][PERSIST_PATH_CAPACITY];
} SavePaths;

/* Сдвигает path → path.1 → … → path.N; самая старая копия удаляется. */
static LaiuePersistStatus RotateBackups(const char *path, uint32_t backupCount, SavePaths *paths)
{
    char *from = paths->backup[0];
    char *to = paths->backup[1];
    char suffix[PERSIST_PATH_SUFFIX_CAPACITY];
    PersistBackupSuffix(backupCount, suffix);
    if (!PersistBuildPath(path, suffix, to) || !PlatformFileDeleteUtf8(to))
        return LAIUE_PERSIST_IO_ERROR;
    for (uint32_t index = backupCount; index >= 1u; --index)
    {
        suffix[0] = '\0';
        if (index > 1u)
            PersistBackupSuffix(index - 1u, suffix);
        char target[PERSIST_PATH_SUFFIX_CAPACITY];
        PersistBackupSuffix(index, target);
        if (!PersistBuildPath(path, suffix, from) || !PersistBuildPath(path, target, to))
            return LAIUE_PERSIST_IO_ERROR;
        PlatformPathInformation information;
        if (!PlatformGetPathInformationUtf8(from, &information))
            return LAIUE_PERSIST_IO_ERROR;
        if (information.exists && !PlatformFileReplaceDurable(from, to))
            return LAIUE_PERSIST_IO_ERROR;
    }
    return LAIUE_PERSIST_OK;
}

static LaiuePersistStatus ProduceSections(SaveState *state)
{
    LaiuePersistDocument *document = state->document;
    for (uint32_t index = 0u; index < document->count; ++index)
    {
        PersistSection *section = &document->sections[index];
        if (section->kind != PERSIST_SECTION_PRODUCED)
            continue;
        if (PersistCancelled(state->progress))
            return LAIUE_PERSIST_CANCELLED;
        LaiuePersistSectionWriter writer;
        PersistChunks pending = {0};
        PersistWriterInit(&writer, &pending);
        const bool produced = section->producer.run(section->producer.context, &writer);
        if (!produced || writer.status != LAIUE_PERSIST_OK)
        {
            PersistChunksRelease(&pending);
            return produced ? writer.status : LAIUE_PERSIST_PRODUCER_FAILED;
        }
        /* Готовую секцию сохраняем в документе, даже если она пустая. */
        section->chunks = pending;
        section->kind = PERSIST_SECTION_OWNED;
        AddBytesTotal(state, section->chunks.size);
    }
    return LAIUE_PERSIST_OK;
}

LaiuePersistStatus PersistSaveRun(LaiuePersistDocument *document, const LaiuePersistSaveDesc *desc,
                                  PersistProgressCounters *progress)
{
    if (!PersistCanEdit(document) || desc == NULL || desc->structSize < sizeof(*desc) ||
        desc->path == NULL || desc->backupCount > LAIUE_PERSIST_MAXIMUM_BACKUPS ||
        desc->codec > LAIUE_PERSIST_CODEC_LZ)
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    if (desc->executor != NULL && desc->executor->structSize < sizeof(LaiueTaskExecutor))
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    SavePaths *paths = PlatformAllocate(sizeof(*paths), false);
    if (paths == NULL)
        return LAIUE_PERSIST_OUT_OF_MEMORY;
    char *temporary = paths->temporary;
    char longestSuffix[PERSIST_PATH_SUFFIX_CAPACITY];
    PersistBackupSuffix(LAIUE_PERSIST_MAXIMUM_BACKUPS, longestSuffix);
    /* Самая длинная резервная копия должна поместиться уже сейчас, а не
     * отказать после записи всего файла. */
    if (!PersistBuildPath(desc->path, ".tmp", temporary) ||
        !PersistBuildPath(desc->path, longestSuffix, paths->backup[0]))
    {
        PlatformFree(paths);
        return LAIUE_PERSIST_INVALID_ARGUMENT;
    }

    SaveState state;
    memset(&state, 0, sizeof(state));
    state.document = document;
    state.desc = desc;
    state.progress = progress;
    const uint32_t count = document->count;
    if (progress != NULL)
    {
        PlatformAtomicStoreU32Release(&progress->sectionsTotal, count);
        uint64_t known = 0u;
        for (uint32_t index = 0u; index < count; ++index)
            known += SectionInputSize(&document->sections[index]);
        AddBytesTotal(&state, known);
    }

    document->saving = true;
    LaiuePersistStatus status = ProduceSections(&state);
    if (status != LAIUE_PERSIST_OK)
        goto cleanup;

    const size_t orderBytes = (size_t)(count == 0u ? 1u : count) * sizeof(uint32_t);
    state.order = PlatformAllocate(orderBytes * 2u, false);
    state.directory =
        PlatformAllocate((size_t)(count == 0u ? 1u : count) * PERSIST_ENTRY_SIZE, false);
    if (state.order == NULL || state.directory == NULL)
    {
        status = LAIUE_PERSIST_OUT_OF_MEMORY;
        goto cleanup;
    }
    /* Each encoder needs its own 256 KiB hash table. Bound their number
     * by total input bytes so tiny sections can share a warm table. */
    const uint32_t window =
        desc->executor != NULL && desc->executor->run != NULL && desc->executor->context != NULL
            ? SAVE_BATCH_BLOCKS * LAIUE_PERSIST_LZ_BLOCK_SIZE
            : LAIUE_PERSIST_LZ_BLOCK_SIZE;
    uint32_t work = 0u;
    uint64_t copySize = 0u;
    for (uint32_t index = 0u; index < count; ++index)
    {
        state.order[index] = index;
        const PersistSection *section = &document->sections[index];
        if (section->kind == PERSIST_SECTION_COPIED)
        {
            const uint64_t bytes = SectionInputSize(section);
            if (bytes > PERSIST_ENTRY_SIZE && bytes > copySize)
                copySize = bytes;
        }
        else if (desc->codec == LAIUE_PERSIST_CODEC_LZ)
        {
            const uint64_t size = SectionInputSize(section);
            work += size < window - work ? (uint32_t)size : window - work;
            const uint32_t length =
                size < LAIUE_PERSIST_LZ_BLOCK_SIZE ? (uint32_t)size : LAIUE_PERSIST_LZ_BLOCK_SIZE;
            if (LAIUE_PERSIST_LZ_BOUND(length) > state.stride)
                state.stride = LAIUE_PERSIST_LZ_BOUND(length);
        }
    }
    if (copySize != 0u)
        state.copyBuffer = PlatformAllocate(
            copySize < PERSIST_IO_CHUNK ? (size_t)copySize : PERSIST_IO_CHUNK, false);
    state.capacity = (uint32_t)BlockCount(work);
    if (state.capacity != 0u)
    {
        state.compressed = PlatformAllocate((size_t)state.capacity * state.stride, false);
        state.scratch =
            PlatformAllocate((size_t)state.capacity * LAIUE_PERSIST_LZ_SCRATCH_BYTES, false);
    }
    if ((copySize != 0u && state.copyBuffer == NULL) ||
        (state.capacity != 0u && (state.compressed == NULL || state.scratch == NULL)))
    {
        status = LAIUE_PERSIST_OUT_OF_MEMORY;
        goto cleanup;
    }
    if (!PersistSectionsOrdered(document))
        PersistSortSections(document, state.order);
    for (uint32_t index = 1u; index < count; ++index)
        if (PersistNameCompare(document->sections[state.order[index - 1u]].name,
                               document->sections[state.order[index]].name) == 0)
        {
            status = LAIUE_PERSIST_DUPLICATE_SECTION;
            goto cleanup;
        }

    /* Sort scratch is idle after sorting. Small documents can borrow the
     * backup paths until rotation. Keep full codec blocks direct. */
    void *storage = &paths->backup;
    size_t capacity = sizeof(paths->backup);
    if (orderBytes > capacity)
    {
        storage = state.order + count;
        capacity =
            orderBytes < LAIUE_PERSIST_LZ_BLOCK_SIZE ? orderBytes : LAIUE_PERSIST_LZ_BLOCK_SIZE;
    }
    if (!LaiueWriteBufferInit(&state.output, storage, capacity, WriteToFile, &state.file) ||
        !PlatformFileCreateWrite(temporary, &state.file))
    {
        status = LAIUE_PERSIST_IO_ERROR;
        goto cleanup;
    }
    status = WriteFileBody(&state);
    if (status == LAIUE_PERSIST_OK &&
        (!LaiueWriteBufferFlush(&state.output) || !PlatformFileFlush(&state.file)))
        status = LAIUE_PERSIST_IO_ERROR;
    PlatformFileCloseWrite(&state.file);
    if (status == LAIUE_PERSIST_OK && PersistCancelled(progress))
        status = LAIUE_PERSIST_CANCELLED;
    /* С этого места отмена уже не действует: замена идёт до конца. */
    if (status == LAIUE_PERSIST_OK && desc->backupCount != 0u)
        status = RotateBackups(desc->path, desc->backupCount, paths);
    if (status == LAIUE_PERSIST_OK && !PlatformFileReplaceDurable(temporary, desc->path))
        status = LAIUE_PERSIST_IO_ERROR;
    if (status != LAIUE_PERSIST_OK)
        (void)PlatformFileDeleteUtf8(temporary);

cleanup:
    document->saving = false;
    PlatformFree(paths);
    PlatformFree(state.order);
    PlatformFree(state.directory);
    PlatformFree(state.copyBuffer);
    PlatformFree(state.compressed);
    PlatformFree(state.scratch);
    return status;
}

LaiuePersistStatus LaiuePersistSave(LaiuePersistDocument *document,
                                    const LaiuePersistSaveDesc *desc)
{
    return PersistSaveRun(document, desc, NULL);
}
