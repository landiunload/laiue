/* Steady-state looping WAV through the offscreen mixer. The timed interval
 * excludes opening, initial packet fill, warmup and the two-channel PCM check.
 * Files are freshly written, so this measures warm filesystem reads. */
#include "audio/audio_offscreen.h"
#include "audio/audio_stream.h"
#include "benchmark_csv.h"
#include "platform/system.h"

#include <string.h>

#define RATE 48000u
#define LONG_FRAMES 96013u
#define WARMUP 8192u
#define RENDER 262144u

static uint8_t wave[44u + 16u * LONG_FRAMES];
static float output[2u * RENDER];

typedef struct Scenario
{
    uint32_t width, frames, speedPct;
} Scenario;

typedef struct Reads
{
    uint32_t size, calls, largest;
    uint64_t bytes;
} Reads;

static void Require(bool ok, const char *reason)
{
    if (!ok)
    {
        LaiueTestRuntimeWrite(reason);
        LaiueTestRuntimeWrite("\n");
        LaiueTestRuntimeExit(1);
    }
}

static void Store(uint8_t *dst, uint64_t bits, uint32_t width)
{
    for (uint32_t i = 0u; i < width; ++i)
        dst[i] = (uint8_t)(bits >> (8u * i));
}

/* Same signed PCM reference for every representation, with distinct channels. */
static int32_t Sample(uint32_t frame, uint32_t channel)
{
    const uint32_t value = frame * 2654435761u + channel * 2246822519u;
    return (int32_t)(value >> 17u) - 16384;
}

static uint32_t Prepare(Scenario test, uint32_t channels)
{
    const uint32_t frameBytes = channels * test.width;
    const uint32_t payload = test.frames * frameBytes;
    memcpy(wave, "RIFF", 4u);
    Store(wave + 4u, payload + 36u, 4u);
    memcpy(wave + 8u, "WAVEfmt ", 8u);
    wave[16] = 16u;
    wave[20] = test.width <= 3u ? 1u : 3u;
    wave[22] = (uint8_t)channels;
    Store(wave + 24u, RATE, 4u);
    Store(wave + 28u, RATE * frameBytes, 4u);
    wave[32] = (uint8_t)frameBytes;
    wave[34] = (uint8_t)(8u * test.width);
    memcpy(wave + 36u, "data", 4u);
    Store(wave + 40u, payload, 4u);
    for (uint32_t i = 0u; i < test.frames * channels; ++i)
    {
        const int32_t pcm = Sample(i / channels, i % channels);
        uint8_t *dst = wave + 44u + i * test.width;
        if (test.width == 2u)
            Store(dst, (uint16_t)pcm, 2u);
        else if (test.width == 3u)
            Store(dst, (uint32_t)pcm << 8u, 3u);
        else if (test.width == 4u)
        {
            const float sample = (float)pcm / 32767.0f;
            uint32_t bits;
            memcpy(&bits, &sample, sizeof(bits));
            Store(dst, bits, 4u);
        }
        else
        {
            const double sample = (double)pcm / 32767.0;
            uint64_t bits;
            memcpy(&bits, &sample, sizeof(bits));
            Store(dst, bits, 8u);
        }
    }
    return payload + 44u;
}

static uint32_t ReadAt(void *context, uint64_t offset, void *bytes, uint32_t count)
{
    Reads *reads = context;
    if (offset > reads->size || count > reads->size - offset)
        return 0u;
    ++reads->calls;
    reads->bytes += count;
    if (count > reads->largest)
        reads->largest = count;
    memcpy(bytes, wave + (size_t)offset, count);
    return 1u;
}

static uint64_t CheckPcm(Scenario test, uint32_t channels)
{
    /* Half-frame steps exercise interpolation across packet and loop edges.
     * Equal-power centre pan applies sqrt(0.5) to both output channels. */
    const uint32_t step = test.speedPct / 50u;
    uint64_t hash = UINT64_C(1469598103934665603);
    for (uint32_t i = 0u; i < RENDER; ++i)
    {
        const uint32_t half = (WARMUP + i) * step;
        const uint32_t frame = (half / 2u) % test.frames;
        const uint32_t next = (frame + 1u == test.frames) ? 0u : frame + 1u;
        for (uint32_t side = 0u; side < 2u; ++side)
        {
            const uint32_t channel = channels == 1u ? 0u : side;
            int32_t sample = Sample(frame, channel);
            sample += (half & 1u) ? Sample(next, channel) : sample;
            const float expected = (float)sample * (0.7071067811865475f / 65536.0f);
            const float actual = output[2u * i + side];
            const float delta = actual - expected;
            Require(delta >= -0.0000001f && delta <= 0.0000001f, "wave stream PCM mismatch");
            uint32_t bits;
            memcpy(&bits, &actual, sizeof(bits));
            hash = (hash ^ bits) * UINT64_C(1099511628211);
        }
    }
    return hash;
}

static uint64_t Measure(Scenario test, uint32_t channels, uint32_t size, const char *path)
{
    const AudioDeviceConfiguration config = {AUDIO_BACKEND_OFFSCREEN, RATE, 256u, 1.0f};
    AudioDevice *device = NULL;
    Require(AudioDeviceCreate(&config, &device) == AUDIO_RESULT_OK, "wave stream device");
    Reads reads = {.size = size};
    const AudioStreamDescription desc = {sizeof(desc), &reads, ReadAt, NULL, size};
    AudioStream *stream = NULL;
    const AudioResult status = path ? AudioStreamOpenFile(device, path, &stream)
                                    : AudioStreamCreate(device, &desc, &stream);
    Require(status == AUDIO_RESULT_OK, "wave stream open");
    const AudioVoiceParameters params = {1.0f, 0.0f, (float)test.speedPct / 100.0f, true};
    memset(output, 0, sizeof(output));
    const AudioVoice voice = AudioVoicePlayStream(device, stream, &params);
    Require(voice != AUDIO_VOICE_NONE && AudioDeviceRenderFrames(device, output, WARMUP),
            "wave stream warmup");
    reads = (Reads){.size = size};
    const uint64_t start = PlatformMonotonicNanoseconds();
    const bool rendered = AudioDeviceRenderFrames(device, output, RENDER);
    const uint64_t elapsed = PlatformMonotonicNanoseconds() - start;
    AudioStreamStats stats = {.structSize = sizeof(stats)};
    Require(rendered && AudioVoiceIsActive(device, voice) && AudioStreamGetStats(stream, &stats) &&
                stats.result == AUDIO_RESULT_OK && stats.underruns == 0u &&
                stats.frameCount == test.frames && stats.channelCount == channels &&
                stats.sampleRate == RATE,
            "wave stream health");
    AudioDeviceDestroy(device);
    const uint64_t checksum = CheckPcm(test, channels);
    LaiueTestRuntimeWrite(test.width == 2u   ? "pcm16"
                          : test.width == 3u ? "pcm24"
                          : test.width == 4u ? "f32"
                                             : "f64");
    BenchmarkColumn(channels);
    BenchmarkColumn(test.frames);
    BenchmarkColumn(test.speedPct);
    LaiueTestRuntimeWrite(path ? ",file" : ",memory");
    BenchmarkColumn(size);
    BenchmarkColumn(RENDER);
    BenchmarkColumn(elapsed);
    if (path)
        LaiueTestRuntimeWrite(",,,");
    else
    {
        BenchmarkColumn(reads.calls);
        BenchmarkColumn(reads.bytes);
        BenchmarkColumn(reads.largest);
    }
    BenchmarkColumn(stats.memoryBytes);
    BenchmarkColumn(checksum);
    LaiueTestRuntimeWrite("\n");
    return checksum;
}

LAIUE_TEST_ENTRY(WaveStreamBenchmarkEntryPoint)
{
    const Scenario cases[] = {
        {8u, 257u, 100u},        {8u, 1023u, 100u},       {8u, 1024u, 100u},
        {8u, 1025u, 100u},       {8u, 1025u, 50u},        {8u, LONG_FRAMES, 100u},
        {4u, LONG_FRAMES, 100u}, {2u, LONG_FRAMES, 100u}, {3u, 1152u, 100u},
        {3u, 2304u, 100u},       {3u, LONG_FRAMES, 100u},
    };
    char path[] = "wave-0000000000000000.tmp";
    uint8_t salt[16];
    Require(PlatformRandomBytes(salt, sizeof(salt)), "wave stream file name");
    for (size_t i = 0u; i < sizeof(salt); ++i)
        path[i + 5u] = (char)('a' + salt[i] % 26u);
    LaiueTestRuntimeWrite("format,channels,source_frames,speed_pct,source,input_bytes,"
                          "render_frames,total_ns,read_calls,read_bytes,max_read,heap_bytes,"
                          "checksum\n");
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        for (uint32_t channels = 1u; channels <= 2u; ++channels)
        {
            const uint32_t size = Prepare(cases[i], channels);
            const uint64_t memory = Measure(cases[i], channels, size, NULL);
            PlatformPathInformation info;
            PlatformWriteFile file = {0};
            Require(PlatformGetPathInformationUtf8(path, &info) && !info.exists &&
                        PlatformFileCreateWrite(path, &file),
                    "wave stream temporary file");
            const bool ok = PlatformFileWrite(&file, wave, size);
            PlatformFileCloseWrite(&file);
            Require(ok, "wave stream write");
            const uint64_t disk = Measure(cases[i], channels, size, path);
            Require(PlatformFileDeleteUtf8(path) && memory == disk, "wave stream file check");
        }
    }
    LAIUE_TEST_SUCCESS();
}
