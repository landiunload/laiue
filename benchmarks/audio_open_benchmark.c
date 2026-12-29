/* Warm local files and identical memory sources. Time public stream creation
 * alone, then play and seek through the first offscreen render in each phase.
 * The callback counters cover timed operations only. No output device. */
#include "audio/audio_offscreen.h"
#include "audio/audio_stream.h"
#include "benchmark_csv.h"
#include "mp3_fixtures.h"
#include "platform/system.h"

#include <string.h>

#define WAV_RATE 48000u
#define MPEG_FRAMES 256u
#define PLAY_FRAMES 12288u
#define SEEK_FRAMES 128u

static uint8_t input[44u + 16u * WAV_RATE];
static float output[2u * PLAY_FRAMES];

typedef enum Fixture
{
    WAV_SHORT,
    WAV_LONG,
    WAV_F64,
    MP3_SHORT,
    MP3_LONG
} Fixture;

typedef struct Measurement
{
    uint64_t ns, calls, bytes, checksum;
    uint32_t iterations;
} Measurement;

typedef struct Source
{
    Fixture fixture;
    const uint8_t *data;
    uint32_t size, rate, frames;
    Measurement *phase;
} Source;

static void Require(bool ok, const char *reason)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite("audio_open failed: ");
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Put32(uint8_t *dst, uint32_t value)
{
    for (uint32_t i = 0u; i < 4u; ++i)
        dst[i] = (uint8_t)(value >> (i * 8u));
}

static uint32_t Sample(uint32_t frame)
{
    return 1000u + (frame * 13u) % 20000u;
}

static Source Prepare(Fixture fixture)
{
    Source source = {.fixture = fixture, .data = input};
    if (fixture == MP3_SHORT)
    {
        source.data = MP3_SOUND_FILE;
        source.size = sizeof(MP3_SOUND_FILE);
        source.frames = sizeof(MP3_SOUND_PCM) / sizeof(MP3_SOUND_PCM[0]) / MP3_SOUND_CHANNELS;
        source.rate = MP3_SOUND_RATE;
    }
    else if (fixture == MP3_LONG)
    {
        /* Same silent MPEG-1 Layer III frames as audio_stream_test.c.
         * No trim tag, so only the decoder delay is removed. */
        source.size = MPEG_FRAMES * 417u;
        source.frames = MPEG_FRAMES * 1152u - 529u;
        source.rate = 44100u;
        memset(input, 0, source.size);
        for (uint32_t i = 0u; i < MPEG_FRAMES; ++i)
            Put32(input + i * 417u, UINT32_C(0x0090fbff));
    }
    else
    {
        source.frames = fixture == WAV_SHORT ? 2048u : WAV_RATE;
        const uint32_t width = fixture == WAV_F64 ? 16u : 4u;
        source.size = 44u + source.frames * width;
        source.rate = WAV_RATE;
        memset(input, 0, 44u);
        memcpy(input, "RIFF", 4u);
        Put32(input + 4u, source.size - 8u);
        memcpy(input + 8u, "WAVEfmt ", 8u);
        Put32(input + 16u, 16u);
        input[20] = fixture == WAV_F64 ? 3u : 1u;
        input[22] = 2u;
        Put32(input + 24u, WAV_RATE);
        Put32(input + 28u, WAV_RATE * width);
        input[32] = (uint8_t)width;
        input[34] = (uint8_t)(width * 4u);
        memcpy(input + 36u, "data", 4u);
        Put32(input + 40u, source.size - 44u);
        if (fixture == WAV_F64)
        {
            for (uint32_t i = 0u; i < source.frames * 2u; ++i)
            {
                const double sample = Sample(i / 2u + i % 2u) / 32767.0;
                uint64_t bits;
                memcpy(&bits, &sample, sizeof(bits));
                Put32(input + 44u + 8u * i, (uint32_t)bits);
                Put32(input + 48u + 8u * i, (uint32_t)(bits >> 32u));
            }
        }
        else
            for (uint32_t i = 0u; i < source.frames; ++i)
                Put32(input + 44u + 4u * i, Sample(i) | (Sample(i + 1u) << 16u));
    }
    return source;
}

static uint32_t ReadAt(void *context, uint64_t offset, void *bytes, uint32_t count)
{
    Source *source = context;
    if (offset > source->size || count > source->size - offset)
        return 0u;
    ++source->phase->calls;
    source->phase->bytes += count;
    memcpy(bytes, source->data + (size_t)offset, count);
    return 1u;
}

static uint64_t CheckPcm(Fixture fixture, uint32_t start, uint32_t count)
{
    uint64_t hash = UINT64_C(1469598103934665603);
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t frame = start + i;
        const float left = output[2u * i];
        const float pcm = left * 32768.0f;
        /* Tolerance matches mp3_test.c's independent decoder reference. */
        if (fixture == MP3_SHORT)
        {
            const float delta = pcm - MP3_SOUND_PCM[2u * frame];
            Require(delta >= -2.0f && delta <= 2.0f, "MP3 reference");
        }
        else
            Require(pcm == (fixture == MP3_LONG ? 0.0f : (float)Sample(frame)), "PCM mismatch");
        Require(output[2u * i + 1u] == 0.0f, "muted channel");
        uint32_t bits;
        memcpy(&bits, &left, sizeof(bits));
        hash = (hash ^ bits) * UINT64_C(1099511628211);
    }
    return hash;
}

static void Record(Measurement *phase, uint64_t elapsed, uint64_t checksum)
{
    Require(!phase->iterations || phase->checksum == checksum, "unstable output");
    phase->checksum = checksum;
    phase->ns += elapsed;
    ++phase->iterations;
}

static void Measure(Source source, const char *path, Measurement results[3])
{
    const AudioDeviceConfiguration config = {AUDIO_BACKEND_OFFSCREEN, source.rate, 256u, 1.0f};
    AudioDevice *device = NULL;
    Require(AudioDeviceCreate(&config, &device) == AUDIO_RESULT_OK, "offscreen device");
    const AudioStreamDescription desc = {sizeof(desc), &source, ReadAt, NULL, source.size};
    const AudioVoiceParameters params = {1.0f, -1.0f, 1.0f, false};
    const uint32_t opens = source.fixture == MP3_LONG ? 16u : 128u;
    const uint32_t plays = source.fixture == MP3_LONG ? 4u : 16u;
    const uint32_t frames = source.frames < PLAY_FRAMES ? 512u : PLAY_FRAMES;
    const uint32_t target = source.frames / 2u;
    /* Fractional margin keeps conversion back to an integer frame exact. */
    const double seconds = ((double)target + 0.25) / source.rate;
    AudioStreamStats stats = {.structSize = sizeof(stats)};
    Measurement warmup[3] = {0};
    for (uint32_t i = 0u; i <= opens; ++i)
    {
        Measurement *trial = i == 0u ? warmup : results;
        AudioStream *stream = NULL;
        source.phase = &trial[0];
        uint64_t start = PlatformMonotonicNanoseconds();
        const AudioResult status = path ? AudioStreamOpenFile(device, path, &stream)
                                        : AudioStreamCreate(device, &desc, &stream);
        uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
        Require(status == AUDIO_RESULT_OK && AudioStreamGetStats(stream, &stats) &&
                    stats.frameCount == source.frames && stats.sampleRate == source.rate &&
                    stats.channelCount == 2u,
                "stream metadata");
        Record(source.phase, elapsed, ((uint64_t)stats.sampleRate << 32u) | stats.frameCount);
        if (i <= plays)
        {
            source.phase = &trial[1];
            start = PlatformMonotonicNanoseconds();
            const AudioVoice voice = AudioVoicePlayStream(device, stream, &params);
            const bool played = AudioDeviceRenderFrames(device, output, frames);
            elapsed = PlatformMonotonicNanoseconds() - start;
            Require(voice != AUDIO_VOICE_NONE && played, "play");
            Record(source.phase, elapsed, CheckPcm(source.fixture, 0u, frames));

            source.phase = &trial[2];
            start = PlatformMonotonicNanoseconds();
            const bool sought = AudioVoiceSeek(device, voice, seconds) &&
                                AudioDeviceRenderFrames(device, output, SEEK_FRAMES);
            elapsed = PlatformMonotonicNanoseconds() - start;
            double position = 0.0;
            Require(sought && AudioVoiceGetPosition(device, voice, &position) &&
                        position == (double)(target + SEEK_FRAMES) / source.rate,
                    "seek position");
            Require(AudioStreamGetStats(stream, &stats) && stats.result == AUDIO_RESULT_OK &&
                        stats.underruns == 0u,
                    "stream health");
            Record(source.phase, elapsed, CheckPcm(source.fixture, target, SEEK_FRAMES));
        }
        AudioStreamDestroy(stream);
        /* Retired streams are reclaimed after the next output frame. */
        Require(AudioDeviceRenderFrames(device, output, 1u), "retire stream");
    }
    AudioDeviceDestroy(device);

    static const char *const names[] = {"wav_short", "wav_long", "wav_f64", "mp3_short",
                                        "mp3_long"};
    static const char *const phases[] = {"open", "play", "seek"};
    const uint32_t rendered[] = {0u, frames, SEEK_FRAMES};
    for (uint32_t i = 0u; i < 3u; ++i)
    {
        const Measurement *m = &results[i];
        LaiueTestRuntimeWrite(names[source.fixture]);
        LaiueTestRuntimeWrite(path ? ",file," : ",memory,");
        LaiueTestRuntimeWrite(phases[i]);
        BenchmarkColumn(source.size);
        BenchmarkColumn(source.rate);
        BenchmarkColumn(source.frames);
        BenchmarkColumn(rendered[i]);
        BenchmarkColumn(m->iterations);
        BenchmarkColumn(m->ns);
        if (path)
            LaiueTestRuntimeWrite(",,");
        else
        {
            BenchmarkColumn(m->calls);
            BenchmarkColumn(m->bytes);
        }
        BenchmarkColumn(stats.memoryBytes);
        BenchmarkColumn(m->checksum);
        LaiueTestRuntimeWrite("\n");
    }
}

LAIUE_TEST_ENTRY(AudioOpenBenchmarkEntryPoint)
{
    uint8_t random[16];
    Require(PlatformRandomBytes(random, sizeof(random)), "temporary file name");
    char path[] = "audio-open-00000000000000000000000000000000";
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0u; i < sizeof(random); ++i)
    {
        path[sizeof(path) - 2u - 2u * i] = digits[random[i] & 15u];
        path[sizeof(path) - 3u - 2u * i] = digits[random[i] >> 4u];
    }
    LaiueTestRuntimeWrite("fixture,source,phase,input_bytes,sample_rate,source_frames,"
                          "render_frames,iterations,total_ns,read_calls,read_bytes,heap_bytes,"
                          "checksum\n");
    for (uint32_t i = WAV_SHORT; i <= MP3_LONG; ++i)
    {
        Source source = Prepare((Fixture)i);
        PlatformWriteFile file = {0};
        PlatformPathInformation info;
        Require(PlatformGetPathInformationUtf8(path, &info) && !info.exists &&
                    PlatformFileCreateWrite(path, &file),
                "create temporary file");
        const bool ok = PlatformFileWrite(&file, source.data, source.size);
        PlatformFileCloseWrite(&file);
        Require(ok, "write fixture");
        Measurement memory[3] = {0}, disk[3] = {0};
        Measure(source, NULL, memory);
        Measure(source, path, disk);
        Require(PlatformFileDeleteUtf8(path), "release file");
        for (uint32_t phase = 0u; phase < 3u; ++phase)
            Require(memory[phase].checksum == disk[phase].checksum, "file vs memory");
    }
    LAIUE_TEST_SUCCESS();
}
