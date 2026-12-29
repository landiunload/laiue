#include "audio/audio_stream_internal.h"
#include "media/sound_stream_internal.h"
#include "platform/file_source.h"

#include <string.h>

static bool ReadSource(void *context, uint64_t offset, void *bytes, uint32_t count)
{
    AudioStream *stream = (AudioStream *)context;
    return offset <= stream->source.sizeBytes && count <= stream->source.sizeBytes - offset &&
           stream->source.readAt(stream->source.context, offset, bytes, count) != 0u;
}

#define AUDIO_FILE_WINDOW_BYTES 8192u

static bool DecodePacket(AudioStream *stream, AudioStreamPacket *packet)
{
    uint32_t channels = stream->info.channelCount;
    uint32_t count = 0u;
    if (stream->carryReady)
    {
        memcpy(packet->samples, stream->carry, channels * sizeof(int16_t));
        count = 1u;
        stream->carryReady = false;
    }
    /* Decode the interpolation frame together with its neighbours. Carry
     * it into the next packet without advancing the decoder twice. */
    const uint32_t target = AUDIO_STREAM_PACKET_FRAMES + 1u;
    while (count < target)
    {
        if (stream->producerPosition == stream->info.frameCount)
        {
            if (!stream->looping)
            {
                stream->eof = true;
                break;
            }
            if (SoundStreamSeek(stream->decoder, 0u) != SOUND_OK)
                return false;
            stream->producerPosition = 0u;
        }
        uint32_t needed = target - count;
        if (needed > stream->info.frameCount - stream->producerPosition)
            needed = stream->info.frameCount - stream->producerPosition;
        uint32_t read = 0u;
        if (SoundStreamRead(stream->decoder, packet->samples + (size_t)(count * channels), needed,
                            &read) != SOUND_OK ||
            read != needed)
            return false;
        count += read;
        stream->producerPosition += read;
    }
    if (count == 0u)
        return false;
    if (count == target)
    {
        --count;
        memcpy(stream->carry, packet->samples + (size_t)(count * channels),
               channels * sizeof(int16_t));
        stream->carryReady = true;
    }
    else
        memcpy(packet->samples + (size_t)(count * channels),
               packet->samples + (size_t)((count - 1u) * channels), channels * sizeof(int16_t));
    packet->epoch = stream->epoch;
    packet->frameCount = count;
    return true;
}

static void PumpLocked(AudioStream *stream)
{
    while (!stream->eof && PlatformAtomicLoadU32Acquire(&stream->result) == AUDIO_RESULT_OK)
    {
        uint32_t write = stream->write;
        uint32_t read = PlatformAtomicLoadU32Acquire(&stream->read);
        if (write - read >= AUDIO_STREAM_PACKET_COUNT)
            break;
        AudioStreamPacket *packet = &stream->packets[write % AUDIO_STREAM_PACKET_COUNT];
        if (!DecodePacket(stream, packet))
        {
            PlatformAtomicStoreU32Release(&stream->result, AUDIO_RESULT_SOURCE_REJECTED);
            break;
        }
        PlatformAtomicStoreU32Release(&stream->write, write + 1u);
    }
}

void AudioStreamPump(AudioStream *stream)
{
    if (stream == NULL || stream->retired)
        return;
    PlatformMutexLock(&stream->decoderLock);
    PumpLocked(stream);
    PlatformMutexUnlock(&stream->decoderLock);
}

static uint32_t Worker(void *context)
{
    AudioStream *stream = (AudioStream *)context;
    while (PlatformAtomicLoadU32Acquire(&stream->terminate) == 0u)
    {
        /* retired belongs to the API caller; the worker observes terminate. */
        PlatformMutexLock(&stream->decoderLock);
        PumpLocked(stream);
        PlatformMutexUnlock(&stream->decoderLock);
        PlatformSleepMilliseconds(1u);
    }
    return 0u;
}

typedef struct FileStream
{
    AudioStream stream;
    PlatformFileSource source;
} FileStream;

static void CloseStreamFile(void *context)
{
    PlatformFileClose(&((PlatformFileSource *)context)->file);
}

static AudioResult StartStream(AudioStream *stream, AudioDevice *device,
                               const AudioStreamDescription *description, PlatformFileSource *file,
                               bool worker, AudioStream **outStream)
{
    if (stream == NULL)
        return AUDIO_RESULT_OUT_OF_MEMORY;
    /* Each packet, including its interpolation sample, is fully written
     * before PumpLocked publishes it. The empty ring needs no clearing. */
    memset(stream, 0, offsetof(AudioStream, packets));
    stream->device = device;
    stream->source = *description;
    stream->sourceOwned = file != NULL;
    SoundReader reader = {stream, ReadSource, description->sizeBytes};
    AudioResult result = AUDIO_RESULT_SOURCE_REJECTED;
    SoundStreamPlan plan;
    if (SoundStreamPrepare(&reader, &plan) != SOUND_OK)
        goto failed;
    uint32_t capacity = 0u;
    if (file)
    {
        capacity = AUDIO_FILE_WINDOW_BYTES;
        if (plan.format == SOUND_FORMAT_WAVE)
            capacity = SoundStreamUseWaveView(&plan, LaiueReadWindowViewAt, &file->window,
                                              AUDIO_FILE_WINDOW_BYTES);
        if (capacity > description->sizeBytes)
            capacity = (uint32_t)description->sizeBytes;
    }
    stream->info = plan.info;
    stream->info.scratchBytes += capacity;
    stream->scratch = PlatformAllocate(stream->info.scratchBytes, false);
    if (stream->scratch == NULL)
    {
        result = AUDIO_RESULT_OUT_OF_MEMORY;
        goto failed;
    }
    if (file)
    {
        LaiueReadWindowV1 *window = &file->window;
        uint8_t *storage = (uint8_t *)stream->scratch + plan.info.scratchBytes;
        /* Keep short tracks hot. Long tracks start away from the probe
         * or require more than the probe holds. */
        if (window->valid == description->sizeBytes && window->valid <= capacity)
            memcpy(storage, window->bytes, window->valid);
        else
            window->valid = 0u;
        window->bytes = storage;
        window->capacity = capacity;
        stream->builtInFile = true;
    }
    if (SoundStreamStart(&plan, stream->scratch, plan.info.scratchBytes, &stream->decoder) !=
        SOUND_OK)
        goto failed;
    if (!PlatformMutexInitialize(&stream->decoderLock))
    {
        result = AUDIO_RESULT_PLATFORM_INITIALIZATION_FAILED;
        goto failed;
    }
    stream->mutexReady = true;
    stream->epoch = 1u;
    stream->eof = true;
    if (worker && !PlatformThreadStart(&stream->worker, Worker, stream))
    {
        result = AUDIO_RESULT_PLATFORM_INITIALIZATION_FAILED;
        goto failed;
    }
    stream->workerReady = worker;
    stream->sourceOwned = true;
    *outStream = stream;
    return AUDIO_RESULT_OK;
failed:
    AudioStreamFree(stream);
    return result;
}

AudioResult AudioStreamAllocate(AudioDevice *device, const AudioStreamDescription *description,
                                bool worker, AudioStream **outStream)
{
    if (outStream != NULL)
        *outStream = NULL;
    if (device == NULL || description == NULL || outStream == NULL ||
        description->structSize < sizeof(*description) || description->readAt == NULL)
        return AUDIO_RESULT_INVALID_ARGUMENT;
    return StartStream(PlatformAllocate(sizeof(AudioStream), false), device, description, NULL,
                       worker, outStream);
}

AudioResult AudioStreamAllocateFile(AudioDevice *device, const char *path, bool worker,
                                    AudioStream **outStream)
{
    if (outStream != NULL)
        *outStream = NULL;
    if (path == NULL || device == NULL || outStream == NULL)
        return AUDIO_RESULT_INVALID_ARGUMENT;
    FileStream *file = PlatformAllocate(sizeof(*file), false);
    if (!file)
        return AUDIO_RESULT_OUT_OF_MEMORY;
    /* The ring is still empty and no worker exists during inspection. */
    _Static_assert(sizeof(file->stream.packets) >= AUDIO_FILE_WINDOW_BYTES, "probe fits in ring");
    if (!PlatformFileSourceInit(&file->source, path, file->stream.packets, AUDIO_FILE_WINDOW_BYTES))
    {
        PlatformFree(file);
        return AUDIO_RESULT_SOURCE_REJECTED;
    }
    AudioStreamDescription description = {sizeof(description), &file->source,
                                          PlatformFileSourceReadAt, CloseStreamFile,
                                          file->source.window.sizeBytes};
    return StartStream(&file->stream, device, &description, &file->source, worker, outStream);
}

void AudioStreamShutdown(AudioStream *stream)
{
    PlatformAtomicStoreU32Release(&stream->terminate, 1u);
    if (stream->workerReady)
    {
        PlatformThreadJoin(&stream->worker);
        stream->workerReady = false;
    }
    if (stream->sourceOwned)
    {
        if (stream->source.close != NULL)
            stream->source.close(stream->source.context);
        stream->sourceOwned = false;
    }
}

void AudioStreamFree(AudioStream *stream)
{
    if (stream == NULL)
        return;
    AudioStreamShutdown(stream);
    if (stream->mutexReady)
        PlatformMutexDestroy(&stream->decoderLock);
    PlatformFree(stream->scratch);
    PlatformFree(stream);
}

bool AudioStreamPrepare(AudioStream *stream, uint32_t frame, bool looping, uint32_t *outEpoch)
{
    PlatformMutexLock(&stream->decoderLock);
    if (looping && frame == stream->info.frameCount)
        frame = 0u;
    bool ok = SoundStreamSeek(stream->decoder, frame) == SOUND_OK;
    if (ok)
    {
        ++stream->epoch;
        if (stream->epoch == 0u)
            ++stream->epoch;
        stream->producerPosition = frame;
        stream->looping = looping;
        stream->eof = frame == stream->info.frameCount;
        stream->carryReady = false;
        PlatformAtomicStoreU32Release(&stream->result, AUDIO_RESULT_OK);
        *outEpoch = stream->epoch;
        PumpLocked(stream);
    }
    else
    {
        /* A failed MP3 replay may have reset or partially advanced the decoder.
         * Drain published packets, but never append to the old timeline. */
        PlatformAtomicStoreU32Release(&stream->result, AUDIO_RESULT_SOURCE_REJECTED);
    }
    PlatformMutexUnlock(&stream->decoderLock);
    return ok;
}

void AudioStreamSetLooping(AudioStream *stream, bool looping)
{
    PlatformMutexLock(&stream->decoderLock);
    if (looping && stream->eof && SoundStreamSeek(stream->decoder, 0u) == SOUND_OK)
    {
        stream->producerPosition = 0u;
        stream->carryReady = false;
        stream->eof = false;
    }
    stream->looping = looping;
    PlatformMutexUnlock(&stream->decoderLock);
}

bool AudioStreamSample(AudioStream *stream, uint32_t epoch, double *offset, double step,
                       float *left, float *right)
{
    uint32_t read = stream->read;
    for (;;)
    {
        uint32_t write = PlatformAtomicLoadU32Acquire(&stream->write);
        if (read == write)
            return false;
        AudioStreamPacket *packet = &stream->packets[read % AUDIO_STREAM_PACKET_COUNT];
        if (packet->epoch != epoch)
        {
            if ((int32_t)(packet->epoch - epoch) > 0)
                return false;
            PlatformAtomicStoreU32Release(&stream->read, ++read);
            continue;
        }
        if (*offset >= packet->frameCount)
        {
            *offset -= packet->frameCount;
            PlatformAtomicStoreU32Release(&stream->read, ++read);
            continue;
        }
        uint32_t index = (uint32_t)*offset;
        float fraction = (float)(*offset - index);
        uint32_t channels = stream->info.channelCount;
        float a = (float)packet->samples[(size_t)(index * channels)] * (1.0f / 32768.0f);
        float b = (float)packet->samples[(size_t)((index + 1u) * channels)] * (1.0f / 32768.0f);
        *left = a + (b - a) * fraction;
        *right = *left;
        if (channels == 2u)
        {
            a = (float)packet->samples[(size_t)(index * channels) + 1u] * (1.0f / 32768.0f);
            b = (float)packet->samples[(size_t)((index + 1u) * channels) + 1u] * (1.0f / 32768.0f);
            *right = a + (b - a) * fraction;
        }
        *offset += step;
        return true;
    }
}

double AudioStreamDurationSeconds(const AudioStream *stream)
{
    return stream == NULL ? 0.0 : (double)stream->info.frameCount / stream->info.sampleRate;
}

bool AudioStreamGetStats(const AudioStream *stream, AudioStreamStats *stats)
{
    if (stream == NULL || stats == NULL || stats->structSize < sizeof(*stats) || stream->retired)
        return false;
    stats->frameCount = stream->info.frameCount;
    stats->sampleRate = stream->info.sampleRate;
    stats->channelCount = stream->info.channelCount;
    uint32_t read = PlatformAtomicLoadU32Acquire(&stream->read);
    uint32_t write = PlatformAtomicLoadU32Acquire(&stream->write);
    /* Conservative upper bound avoids racing consumer/producer packet fields. */
    uint32_t packets = write - read;
    if (packets > AUDIO_STREAM_PACKET_COUNT)
        packets = AUDIO_STREAM_PACKET_COUNT;
    stats->bufferedFrames = packets * AUDIO_STREAM_PACKET_FRAMES;
    stats->memoryBytes =
        (stream->builtInFile ? sizeof(FileStream) : sizeof(*stream)) + stream->info.scratchBytes;
    stats->underruns = (uint64_t)PlatformAtomicLoadI64(&stream->underruns);
    stats->result = (AudioResult)PlatformAtomicLoadU32Acquire(&stream->result);
    return true;
}
