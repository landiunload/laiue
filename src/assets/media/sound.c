#include "media/sound.h"

#include "media/sound_stream_internal.h"

#include <stddef.h>

static SoundStatus SoundFromWave(WaveStatus status)
{
    switch (status)
    {
    case WAVE_OK:
        return SOUND_OK;
    case WAVE_NOT_RIFF:
        return SOUND_NOT_RECOGNISED;
    case WAVE_TRUNCATED:
        return SOUND_TRUNCATED;
    case WAVE_MISSING_FORMAT:
    case WAVE_MISSING_DATA:
        return SOUND_CORRUPT;
    case WAVE_UNSUPPORTED_FORMAT:
    case WAVE_UNSUPPORTED_DEPTH:
    case WAVE_UNSUPPORTED_CHANNELS:
    case WAVE_UNSUPPORTED_RATE:
        return SOUND_UNSUPPORTED_FEATURE;
    case WAVE_TOO_LARGE:
        return SOUND_TOO_LARGE;
    case WAVE_INVALID_ARGUMENT:
        return SOUND_INVALID_ARGUMENT;
    }
    return SOUND_CORRUPT;
}

static SoundStatus SoundFromMp3(Mp3Status status)
{
    switch (status)
    {
    case MP3_OK:
        return SOUND_OK;
    case MP3_INVALID_ARGUMENT:
        return SOUND_INVALID_ARGUMENT;
    case MP3_NOT_RECOGNISED:
        return SOUND_NOT_RECOGNISED;
    case MP3_TRUNCATED:
        return SOUND_TRUNCATED;
    case MP3_CORRUPT:
        return SOUND_CORRUPT;
    case MP3_UNSUPPORTED_FEATURE:
        return SOUND_UNSUPPORTED_FEATURE;
    case MP3_TOO_LARGE:
        return SOUND_TOO_LARGE;
    case MP3_BUFFER_TOO_SMALL:
        return SOUND_BUFFER_TOO_SMALL;
    }
    return SOUND_CORRUPT;
}

SoundFormat SoundProbe(const void *bytes, uint32_t sizeBytes)
{
    if (bytes == NULL)
        return SOUND_FORMAT_UNKNOWN;
    const uint8_t *file = (const uint8_t *)bytes;
    if (sizeBytes >= 12u && file[0] == 'R' && file[1] == 'I' && file[2] == 'F' && file[3] == 'F' &&
        file[8] == 'W' && file[9] == 'A' && file[10] == 'V' && file[11] == 'E')
    {
        return SOUND_FORMAT_WAVE;
    }
    // MP3 проверяется последним: у него нет сигнатуры, только тег ID3
    // или синхрослово кадра, и оба встречаются в чужих данных чаще,
    // чем полноценная сигнатура.
    if (Mp3Matches(bytes, sizeBytes))
        return SOUND_FORMAT_MP3;
    return SOUND_FORMAT_UNKNOWN;
}

SoundStatus SoundInspect(const void *bytes, uint32_t sizeBytes, SoundInfo *outInfo)
{
    if (bytes == NULL || outInfo == NULL)
        return SOUND_INVALID_ARGUMENT;

    switch (SoundProbe(bytes, sizeBytes))
    {
    case SOUND_FORMAT_WAVE:
    {
        WaveInfo wave;
        SoundStatus status = SoundFromWave(WaveInspect(bytes, sizeBytes, &wave));
        if (status != SOUND_OK)
            return status;
        outInfo->frameCount = wave.frameCount;
        outInfo->channelCount = wave.channelCount;
        outInfo->sampleRate = wave.sampleRate;
        outInfo->sampleCount = wave.frameCount * wave.channelCount;
        outInfo->scratchBytes = 0u;
        return SOUND_OK;
    }
    case SOUND_FORMAT_MP3:
    {
        Mp3Info mp3;
        SoundStatus status = SoundFromMp3(Mp3Inspect(bytes, sizeBytes, &mp3));
        if (status != SOUND_OK)
            return status;
        outInfo->frameCount = mp3.frameCount;
        outInfo->channelCount = mp3.channelCount;
        outInfo->sampleRate = mp3.sampleRate;
        outInfo->sampleCount = mp3.frameCount * mp3.channelCount;
        outInfo->scratchBytes = mp3.scratchBytes;
        return SOUND_OK;
    }
    case SOUND_FORMAT_UNKNOWN:
        break;
    }
    return SOUND_NOT_RECOGNISED;
}

SoundStatus SoundDecodeSamples(const void *bytes, uint32_t sizeBytes, const SoundInfo *info,
                               int16_t *outSamples, uint32_t sampleCapacity, void *scratch,
                               uint32_t scratchBytes)
{
    if (bytes == NULL || info == NULL || outSamples == NULL)
        return SOUND_INVALID_ARGUMENT;
    if (sampleCapacity < info->sampleCount)
        return SOUND_BUFFER_TOO_SMALL;

    switch (SoundProbe(bytes, sizeBytes))
    {
    case SOUND_FORMAT_WAVE:
    {
        WaveInfo wave;
        SoundStatus status = SoundFromWave(WaveInspect(bytes, sizeBytes, &wave));
        if (status != SOUND_OK)
            return status;
        if (wave.frameCount != info->frameCount || wave.channelCount != info->channelCount)
        {
            return SOUND_CORRUPT;
        }
        return SoundFromWave(
            WaveDecodeSamples(bytes, sizeBytes, &wave, outSamples, sampleCapacity));
    }
    case SOUND_FORMAT_MP3:
    {
        // Разбор заголовков повторяется, а не передаётся через SoundInfo:
        // проход по кадрам дешёвый, а формат не протекает наружу.
        Mp3Info mp3;
        SoundStatus status = SoundFromMp3(Mp3Inspect(bytes, sizeBytes, &mp3));
        if (status != SOUND_OK)
            return status;
        if (mp3.frameCount != info->frameCount || mp3.channelCount != info->channelCount)
        {
            return SOUND_CORRUPT;
        }
        return SoundFromMp3(Mp3DecodeSamples(bytes, sizeBytes, &mp3, outSamples, sampleCapacity,
                                             scratch, scratchBytes));
    }
    case SOUND_FORMAT_UNKNOWN:
        break;
    }
    return SOUND_NOT_RECOGNISED;
}

const char *SoundStatusText(SoundStatus status)
{
    switch (status)
    {
    case SOUND_OK:
        return "ok";
    case SOUND_INVALID_ARGUMENT:
        return "invalid argument";
    case SOUND_NOT_RECOGNISED:
        return "the file is not a sound this tool reads";
    case SOUND_TRUNCATED:
        return "the file ends before the sound does";
    case SOUND_CORRUPT:
        return "the sound data is damaged";
    case SOUND_UNSUPPORTED_FEATURE:
        return "the sound uses a feature this decoder does not read";
    case SOUND_TOO_LARGE:
        return "the sound is longer than one clip may be";
    case SOUND_BUFFER_TOO_SMALL:
        return "the output buffer is too small";
    }
    return "unknown error";
}

const char *SoundFormatName(SoundFormat format)
{
    switch (format)
    {
    case SOUND_FORMAT_WAVE:
        return "WAV";
    case SOUND_FORMAT_MP3:
        return "MP3";
    case SOUND_FORMAT_UNKNOWN:
        break;
    }
    return "unknown";
}

/* Only the prefix is shared. MP3 state follows it directly, while WAV
 * needs a read buffer sized for a packet of its own sample format. */
struct SoundStream
{
    SoundFormat format;
    uint32_t frameCount;
};

_Static_assert(sizeof(SoundStream) % _Alignof(SoundReader) == 0u &&
                   sizeof(SoundStream) % _Alignof(double) == 0u,
               "MP3 reader and synthesis state must remain aligned");

#define WAVE_BLOCK_FRAMES 1024u

typedef struct WaveStream
{
    SoundStream common;
    void *context;
    SoundReadAtFn readAt;
    SoundViewAtFn viewAt;
    WaveInfo wave;
    uint32_t position;
    uint8_t block[];
} WaveStream;

static uint32_t WaveFrameBytes(const WaveInfo *wave)
{
    return wave->channelCount * (wave->bitsPerSample / 8u);
}

static uint32_t WaveStreamBytes(const SoundStreamPlan *plan)
{
    const uint32_t count = plan->codec.wave.frameCount;
    const uint32_t frames = count < WAVE_BLOCK_FRAMES ? count : WAVE_BLOCK_FRAMES;
    return (uint32_t)sizeof(WaveStream) +
           (plan->viewAt ? 0u : frames * WaveFrameBytes(&plan->codec.wave));
}

uint32_t SoundStreamUseWaveView(SoundStreamPlan *plan, SoundViewAtFn viewAt, void *context,
                                uint32_t targetBytes)
{
    plan->viewAt = viewAt;
    plan->viewContext = context;
    plan->info.scratchBytes = WaveStreamBytes(plan);
    /* Preserve read-ahead on narrow samples. Wide samples need a full
     * packet. Reserve the interpolation frame after a seek in both cases. */
    const uint32_t frameBytes = WaveFrameBytes(&plan->codec.wave);
    const uint32_t packet = WAVE_BLOCK_FRAMES * frameBytes;
    return (targetBytes > packet ? targetBytes : packet) + frameBytes;
}

static bool StreamAligned(const void *scratch)
{
    return scratch && (uintptr_t)scratch % _Alignof(WaveStream) == 0u &&
           (uintptr_t)scratch % _Alignof(double) == 0u;
}

SoundStatus SoundStreamPrepare(const SoundReader *reader, SoundStreamPlan *outPlan)
{
    if (!reader || !reader->readAt || !outPlan)
        return SOUND_INVALID_ARGUMENT;
    uint8_t prefix[12];
    const uint32_t count =
        reader->sizeBytes < sizeof(prefix) ? (uint32_t)reader->sizeBytes : sizeof(prefix);
    if (!reader->readAt(reader->context, 0u, prefix, count))
        return SOUND_TRUNCATED;
    SoundStreamPlan plan = {.reader = *reader, .format = SoundProbe(prefix, count)};
    switch (plan.format)
    {
    case SOUND_FORMAT_WAVE:
    {
        WaveInfo *wave = &plan.codec.wave;
        SoundStatus status = SoundFromWave(WaveInspectReader(reader, wave));
        if (status != SOUND_OK)
            return status;
        plan.info.frameCount = wave->frameCount;
        plan.info.channelCount = wave->channelCount;
        plan.info.sampleRate = wave->sampleRate;
        plan.info.scratchBytes = WaveStreamBytes(&plan);
        break;
    }
    case SOUND_FORMAT_MP3:
    {
        Mp3Info *mp3 = &plan.codec.mp3;
        SoundStatus status = SoundFromMp3(Mp3InspectReader(reader, mp3));
        if (status != SOUND_OK)
            return status;
        plan.info.frameCount = mp3->frameCount;
        plan.info.channelCount = mp3->channelCount;
        plan.info.sampleRate = mp3->sampleRate;
        plan.info.scratchBytes = (uint32_t)sizeof(SoundStream) + Mp3StreamScratchBytes();
        break;
    }
    default:
        return SOUND_NOT_RECOGNISED;
    }
    plan.info.sampleCount = plan.info.frameCount * plan.info.channelCount;
    *outPlan = plan;
    return SOUND_OK;
}

SoundStatus SoundStreamInspect(const SoundReader *reader, SoundInfo *outInfo)
{
    if (!outInfo)
        return SOUND_INVALID_ARGUMENT;
    SoundStreamPlan plan;
    SoundStatus status = SoundStreamPrepare(reader, &plan);
    if (status == SOUND_OK)
        *outInfo = plan.info;
    return status;
}

SoundStatus SoundStreamStart(const SoundStreamPlan *plan, void *scratch, uint32_t scratchBytes,
                             SoundStream **outStream)
{
    if (!outStream)
        return SOUND_INVALID_ARGUMENT;
    *outStream = NULL;
    if (!plan || !plan->reader.readAt || !StreamAligned(scratch))
        return SOUND_INVALID_ARGUMENT;
    if (scratchBytes < plan->info.scratchBytes || scratchBytes < sizeof(SoundStream))
        return SOUND_BUFFER_TOO_SMALL;

    SoundStream *stream = (SoundStream *)scratch;
    if (plan->format == SOUND_FORMAT_WAVE)
    {
        const uint32_t frameBytes = WaveFrameBytes(&plan->codec.wave);
        if (!frameBytes || frameBytes > 16u || plan->info.scratchBytes != WaveStreamBytes(plan))
            return SOUND_INVALID_ARGUMENT;
        WaveStream *wave = (WaveStream *)scratch;
        wave->context = plan->viewAt ? plan->viewContext : plan->reader.context;
        wave->readAt = plan->reader.readAt;
        wave->viewAt = plan->viewAt;
        wave->wave = plan->codec.wave;
        wave->position = 0u;
    }
    else if (plan->format == SOUND_FORMAT_MP3)
    {
        SoundStatus status = SoundFromMp3(Mp3StreamInitialize(
            &plan->reader, &plan->codec.mp3, stream + 1, scratchBytes - (uint32_t)sizeof(*stream)));
        if (status != SOUND_OK)
            return status;
    }
    else
        return SOUND_INVALID_ARGUMENT;
    stream->format = plan->format;
    stream->frameCount = plan->info.frameCount;
    *outStream = stream;
    return SOUND_OK;
}

SoundStatus SoundStreamInitialize(const SoundReader *reader, void *scratch, uint32_t scratchBytes,
                                  SoundStream **outStream)
{
    if (outStream != NULL)
        *outStream = NULL;
    if (!StreamAligned(scratch) || !outStream)
        return SOUND_INVALID_ARGUMENT;
    SoundStreamPlan plan;
    SoundStatus status = SoundStreamPrepare(reader, &plan);
    if (status != SOUND_OK)
        return status;
    return SoundStreamStart(&plan, scratch, scratchBytes, outStream);
}

SoundStatus SoundStreamRead(SoundStream *stream, int16_t *samples, uint32_t frameCapacity,
                            uint32_t *outFrames)
{
    if (outFrames != NULL)
        *outFrames = 0u;
    if (stream == NULL || samples == NULL || outFrames == NULL)
        return SOUND_INVALID_ARGUMENT;
    if (stream->format == SOUND_FORMAT_MP3)
        return SoundFromMp3(Mp3StreamRead(stream + 1, samples, frameCapacity, outFrames));
    WaveStream *state = (WaveStream *)stream;
    uint32_t count = stream->frameCount - state->position;
    if (count > frameCapacity)
        count = frameCapacity;
    const uint32_t frameBytes = WaveFrameBytes(&state->wave);
    while (*outFrames < count)
    {
        uint32_t frames = count - *outFrames;
        const uint32_t limit = WAVE_BLOCK_FRAMES + (state->viewAt != NULL);
        if (frames > limit)
            frames = limit;
        uint32_t bytes = frames * frameBytes;
        uint64_t offset = state->wave.dataOffset + (uint64_t)state->position * frameBytes;
        const uint8_t *input = state->block;
        if (state->viewAt)
        {
            input = state->viewAt(state->context, offset, bytes);
            if (!input)
                return SOUND_TRUNCATED;
        }
        else if (!state->readAt(state->context, offset, state->block, bytes))
            return SOUND_TRUNCATED;
        WaveInfo wave = state->wave;
        wave.dataOffset = 0u;
        wave.dataBytes = bytes;
        wave.frameCount = frames;
        SoundStatus status = SoundFromWave(WaveDecodeSamples(
            input, bytes, &wave, samples + (size_t)(*outFrames * wave.channelCount),
            frames * wave.channelCount));
        if (status != SOUND_OK)
            return status;
        state->position += frames;
        *outFrames += frames;
    }
    return SOUND_OK;
}

SoundStatus SoundStreamSeek(SoundStream *stream, uint32_t frame)
{
    if (stream == NULL || frame > stream->frameCount)
        return SOUND_INVALID_ARGUMENT;
    if (stream->format == SOUND_FORMAT_MP3)
        return SoundFromMp3(Mp3StreamSeek(stream + 1, frame));
    ((WaveStream *)stream)->position = frame;
    return SOUND_OK;
}
