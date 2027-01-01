// Ручной benchmark загрузчика звукопака: путь AudioClipLoadFrom.
//
// Модуль, который здесь измеряется, — разбор `.la` и выбор ресурса внутри
// пака. Разложение работы по операциям: чтение файла, разбор/декодирование
// сэмплов, копирование в клип. Внешние форматы (WAV) и кэш рядом с
// исходником проверяются отдельной нагрузкой, потому что их путь проходит
// через media_support и кэш.
//
// Как и прочие benchmarks движка, в ALL и в CTest не входит: его запускают
// осознанно. Медиана нечётного числа выборок вместо среднего, контрольная
// сумма в volatile, чтобы компилятор не выбросил работу.
//
// Нагрузки:
//   pcm_la        авторский `.la` PCM16 большого размера, без исходника;
//   wav_cache     WAV рядом с готовым кэшем `.wav.la` (свежий кэш);
//   lookup_miss   отсутствующий звук: считается только поиск без разбора;
//   enumerate     3, 128, 1024 звука и вложенный пак с пятью файлами на имя.

#include "audio/audio.h"
#include "audio/audio_offscreen.h"
#include "audio/audio_pack.h"
#include "audio/audio_pack_service.h"
#include "audio/audio_service.h"
#include "content/content_catalog.h"
#include "content/content_service.h"
#include "mod/module_host.h"
#include "platform/system.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stdint.h>

#define BENCH_SAMPLE_COUNT 9u
#define BENCH_SAMPLE_RATE 48000u

#define BENCH_PCM_FRAMES 4000000u
#define BENCH_WAV_FRAMES 1000000u
#define BENCH_LIST_MAX 1024u
#define BENCH_LIST_META_FRAMES 64u

#define BENCH_PCM_ITERATIONS 6u
#define BENCH_WAV_ITERATIONS 8u
#define BENCH_MISS_ITERATIONS 400u
#define BENCH_LIST_ITERATIONS 4u

#define LA_HEADER_SIZE 40u
#define LA_VERSION_2 2u
#define LA_ENCODING_PCM16 0u

static volatile uint64_t benchmarkSink;

// Выбор одной нагрузки через переменную окружения. Пустое значение
// означает «все»: так A/B можно мерить и одним процессом, и по одной
// нагрузке, когда предыдущие аллокации мешали бы чистому замеру.
static char g_selectedWorkload[64];
static bool g_workloadAll;

static bool WantWorkload(const char *name)
{
    if (g_workloadAll) return true;
    const char *left = g_selectedWorkload;
    while (*left != 0 && *name != 0 && *left == *name)
    {
        ++left;
        ++name;
    }
    return *left == 0 && *name == 0;
}

// === Вывод без CRT ===

static void WriteText(const char *text)
{
    LaiueTestRuntimeWrite(text);
}

static void WriteUnsigned(uint64_t value)
{
    char digits[21];
    uint32_t length = 0u;
    if (value == 0u) digits[length++] = '0';
    while (value != 0u)
    {
        digits[length++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    char text[22];
    for (uint32_t index = 0u; index < length; ++index) text[index] = digits[length - index - 1u];
    text[length] = '\0';
    WriteText(text);
}

static void WriteMilliseconds(double value)
{
    if (!(value > 0.0))
    {
        WriteText("0.0000");
        return;
    }
    uint64_t scaled = (uint64_t)(value * 10000.0 + 0.5);
    WriteUnsigned(scaled / 10000u);
    WriteText(".");
    uint64_t fraction = scaled % 10000u;
    if (fraction < 1000u) WriteText("0");
    if (fraction < 100u) WriteText("0");
    if (fraction < 10u) WriteText("0");
    WriteUnsigned(fraction);
}

static double Median(double *samples, uint32_t count)
{
    for (uint32_t index = 1; index < count; ++index)
    {
        double value = samples[index];
        uint32_t insertion = index;
        while (insertion > 0u && samples[insertion - 1u] > value)
        {
            samples[insertion] = samples[insertion - 1u];
            --insertion;
        }
        samples[insertion] = value;
    }
    return samples[count / 2u];
}

static void Report(const char *name, const double *times, uint32_t operations)
{
    double copy[BENCH_SAMPLE_COUNT];
    for (uint32_t index = 0u; index < BENCH_SAMPLE_COUNT; ++index) copy[index] = times[index];
    WriteText("workload ");
    WriteText(name);
    WriteText(" ops=");
    WriteUnsigned(operations);
    WriteText(" median_ms=");
    WriteMilliseconds(Median(copy, BENCH_SAMPLE_COUNT));
    WriteText(" samples_ms");
    for (uint32_t index = 0u; index < BENCH_SAMPLE_COUNT; ++index)
    {
        WriteText(" ");
        WriteMilliseconds(times[index]);
    }
    WriteText("\n");
}

// === Файлы ===

static bool Join(wchar_t *destination, uint32_t capacity, const wchar_t *base, const wchar_t *part)
{
    uint32_t length = 0u;
    while (base[length] != L'\0')
    {
        if (length + 1u >= capacity) return false;
        destination[length] = base[length];
        ++length;
    }
    if (length > 0u && destination[length - 1u] != L'/' && destination[length - 1u] != L'\\')
    {
        if (length + 1u >= capacity) return false;
        destination[length++] = L'/';
    }
    for (uint32_t index = 0u; part[index] != L'\0'; ++index)
    {
        if (length + 1u >= capacity) return false;
        destination[length++] = part[index];
    }
    destination[length] = L'\0';
    return true;
}

static void WriteU16Le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value & 0xffu);
    bytes[1] = (uint8_t)((value >> 8) & 0xffu);
}

static void WriteU32Le(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value & 0xffu);
    bytes[1] = (uint8_t)((value >> 8) & 0xffu);
    bytes[2] = (uint8_t)((value >> 16) & 0xffu);
    bytes[3] = (uint8_t)((value >> 24) & 0xffu);
}

static int16_t SampleAt(uint32_t index)
{
    uint32_t phase = index % 128u;
    int32_t value = phase < 64u ? (int32_t)phase : (int32_t)(128u - phase);
    return (int16_t)((value - 32) * 128);
}

// Заголовок `.la` версии 2. Отпечаток исходника нулевой: файл ни из чего
// не выведен и устареть не может.
static void WriteLaHeader(uint8_t *bytes, uint32_t channels, uint32_t frameCount,
                          uint32_t payloadBytes)
{
    bytes[0] = 'L';
    bytes[1] = 'A';
    bytes[2] = 'S';
    bytes[3] = '1';
    WriteU16Le(bytes + 4, LA_VERSION_2);
    WriteU16Le(bytes + 6, LA_HEADER_SIZE);
    WriteU16Le(bytes + 8, channels);
    WriteU16Le(bytes + 10, LA_ENCODING_PCM16);
    WriteU32Le(bytes + 12, BENCH_SAMPLE_RATE);
    WriteU32Le(bytes + 16, frameCount);
    WriteU32Le(bytes + 20, payloadBytes);
    for (uint32_t index = 24u; index < LA_HEADER_SIZE; ++index) bytes[index] = 0u;
}

static bool WriteLaFile(const wchar_t *path, uint32_t frameCount, uint32_t channels)
{
    uint32_t payloadBytes = frameCount * channels * 2u;
    uint32_t total = LA_HEADER_SIZE + payloadBytes;
    uint8_t *bytes = PlatformAllocate(total, false);
    if (bytes == NULL) return false;
    WriteLaHeader(bytes, channels, frameCount, payloadBytes);
    for (uint32_t frame = 0u; frame < frameCount; ++frame)
    {
        int16_t value = SampleAt(frame);
        for (uint32_t channel = 0u; channel < channels; ++channel)
        {
            WriteU16Le(bytes + LA_HEADER_SIZE + ((size_t)frame * channels + channel) * 2u,
                       (uint32_t)(uint16_t)value);
        }
    }
    bool written = PlatformWriteEntireFile(path, bytes, total);
    PlatformFree(bytes);
    return written;
}

// Канонический WAV PCM16: только `fmt ` и `data`.
static bool WriteWaveFile(const wchar_t *path, uint32_t frameCount, uint32_t channels)
{
    uint32_t dataBytes = frameCount * channels * 2u;
    uint32_t total = 44u + dataBytes;
    uint8_t *bytes = PlatformAllocate(total, false);
    if (bytes == NULL) return false;
    const char *tags = "RIFFWAVEfmt data";
    for (uint32_t index = 0u; index < 4u; ++index)
    {
        bytes[index] = (uint8_t)tags[index];
        bytes[8u + index] = (uint8_t)tags[4u + index];
        bytes[12u + index] = (uint8_t)tags[8u + index];
        bytes[36u + index] = (uint8_t)tags[12u + index];
    }
    WriteU32Le(bytes + 4, 36u + dataBytes);
    WriteU32Le(bytes + 16, 16u);
    WriteU16Le(bytes + 20, 1u);
    WriteU16Le(bytes + 22, (uint32_t)channels);
    WriteU32Le(bytes + 24, BENCH_SAMPLE_RATE);
    WriteU32Le(bytes + 28, BENCH_SAMPLE_RATE * channels * 2u);
    WriteU16Le(bytes + 32, (uint32_t)(channels * 2u));
    WriteU16Le(bytes + 34, 16u);
    WriteU32Le(bytes + 40, dataBytes);
    for (uint32_t frame = 0u; frame < frameCount; ++frame)
    {
        int16_t value = SampleAt(frame);
        for (uint32_t channel = 0u; channel < channels; ++channel)
        {
            WriteU16Le(bytes + 44u + ((size_t)frame * channels + channel) * 2u,
                       (uint32_t)(uint16_t)value);
        }
    }
    bool written = PlatformWriteEntireFile(path, bytes, total);
    PlatformFree(bytes);
    return written;
}

static bool WriteActiveFile(const wchar_t *soundsDirectory, wchar_t *path)
{
    static const char text[] = "Bench.lap\n";
    return Join(path, LAIUE_CONTENT_PATH_CAPACITY, soundsDirectory, L"active.txt") &&
           PlatformWriteEntireFile(path, text, sizeof(text) - 1u);
}

// === Измерения ===

typedef struct BenchContext
{
    AudioDevice *device;
    LaiueContentCatalog *catalog;
    float frames[2];
} BenchContext;

static bool LoadOnce(const BenchContext *context, const wchar_t *soundName,
                     AudioPackLoadStatus expected)
{
    AudioPackLoadStatus status = AUDIO_PACK_LOAD_NOT_ATTEMPTED;
    AudioClip *clip = AudioClipLoadFrom(context->device, context->catalog, soundName, &status);
    if (clip == NULL || status != expected)
    {
        WriteText("audio pack benchmark load failed\n");
        if (clip)
            AudioClipDestroy(clip);
        return false;
    }
    benchmarkSink += (uint64_t)(AudioClipDurationSeconds(clip) * 1000.0);
    AudioClipDestroy(clip);
    AudioDeviceRenderFrames(context->device, (float *)context->frames, 1u);
    return true;
}

static bool MeasureSound(const BenchContext *context, const wchar_t *soundName,
                         AudioPackLoadStatus expected, uint32_t iterations, const char *reportName)
{
    double times[BENCH_SAMPLE_COUNT];
    for (uint32_t sample = 0u; sample < BENCH_SAMPLE_COUNT; ++sample)
    {
        double start = PlatformMonotonicSeconds();
        for (uint32_t iteration = 0u; iteration < iterations; ++iteration)
        {
            if (!LoadOnce(context, soundName, expected))
                return false;
        }
        times[sample] = (PlatformMonotonicSeconds() - start) * 1000.0;
    }
    Report(reportName, times, iterations);
    return true;
}

// === Сценарий ===

// Буферы путей живут в куче. В сборке без CRT нет __chkstk.
typedef struct BenchPaths
{
    wchar_t executable[LAIUE_PLATFORM_PATH_CAPACITY];
    wchar_t root[LAIUE_CONTENT_PATH_CAPACITY];
    wchar_t sounds[LAIUE_CONTENT_PATH_CAPACITY];
    wchar_t pack[LAIUE_CONTENT_PATH_CAPACITY];
    wchar_t path[LAIUE_CONTENT_PATH_CAPACITY];
} BenchPaths;

// === Перечисление ===

typedef struct ListCase
{
    const char *name;
    wchar_t prefix[64];
    uint32_t names;
    uint32_t variants;
} ListCase;

static const wchar_t *const extensions[] = {L".la", L".wav", L".wav.la", L".mp3", L".mp3.la"};
static const ListCase listings[] = {
    {"enumerate_small", L"cue", 3u, 1u},
    {"enumerate", L"list", 128u, 1u},
    {"enumerate_large", L"ambience_courtyard_fountain_loop_layer_", BENCH_LIST_MAX, 1u},
    {"enumerate_duplicates", L"steps/stone_", 128u, 5u},
};

// Обход читает только имена. Файлы создаются перед замером и удаляются после.
static bool ListFile(BenchPaths *paths, const ListCase *test, uint32_t file)
{
    wchar_t name[AUDIO_PACK_NAME_MAX];
    uint32_t length = 0u;
    while (test->prefix[length])
    {
        name[length] = test->prefix[length];
        ++length;
    }
    uint32_t id = file / test->variants;
    for (uint32_t i = 4u; i > 0u; --i)
    {
        name[length + i - 1u] = (wchar_t)(L'0' + id % 10u);
        id /= 10u;
    }
    length += 4u;
    const wchar_t *suffix = extensions[file % test->variants];
    while (*suffix)
        name[length++] = *suffix++;
    name[length] = 0;
    return Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, name);
}

// При точном числе записей уникальность всех допустимых номеров доказывает
// полноту списка независимо от порядка, в котором ОС отдаёт файлы.
static bool CheckList(const AudioPackList *list, const ListCase *test)
{
    if (!list->entries || list->count != test->names || list->count > BENCH_LIST_MAX)
        return false;
    uint32_t seen[(BENCH_LIST_MAX + 31u) / 32u] = {0};
    for (uint32_t i = 0u; i < list->count; ++i)
    {
        const wchar_t *name = list->entries[i].name;
        const wchar_t *prefix = test->prefix;
        while (*prefix)
        {
            if (*name != *prefix)
                return false;
            ++name;
            ++prefix;
        }
        uint32_t id = 0u;
        for (uint32_t j = 0u; j < 4u; ++j)
        {
            if (*name < L'0' || *name > L'9')
                return false;
            id = id * 10u + (uint32_t)(*name++ - L'0');
        }
        const uint32_t bit = 1u << (id % 32u);
        if (*name || id >= test->names || (seen[id / 32u] & bit) || list->entries[i].active)
            return false;
        seen[id / 32u] |= bit;
    }
    return true;
}

static bool MeasureEnumerate(const BenchContext *context, const ListCase *test)
{
    double times[BENCH_SAMPLE_COUNT];
    uint64_t ns[BENCH_SAMPLE_COUNT] = {0};
    for (uint32_t sample = 0u; sample < BENCH_SAMPLE_COUNT; ++sample)
    {
        for (uint32_t iteration = 0u; iteration < BENCH_LIST_ITERATIONS; ++iteration)
        {
            AudioPackList list = {0};
            uint64_t start = PlatformMonotonicNanoseconds();
            bool ok = AudioPackEnumerateSoundsFrom(context->catalog, &list);
            ns[sample] += PlatformMonotonicNanoseconds() - start;
            ok = ok && CheckList(&list, test);
            benchmarkSink += list.count;
            start = PlatformMonotonicNanoseconds();
            AudioPackListRelease(&list);
            ns[sample] += PlatformMonotonicNanoseconds() - start;
            if (!ok)
                return false;
        }
        times[sample] = (double)ns[sample] / 1000000.0;
    }
    if (test->names == 128u && test->variants == 1u)
    {
        WriteText("enumerate_count ");
        WriteUnsigned(test->names);
        WriteText("\n");
    }
    WriteText("listing ");
    WriteText(test->name);
    WriteText(" names=");
    WriteUnsigned(test->names);
    WriteText(" files=");
    WriteUnsigned((uint64_t)test->names * test->variants);
    WriteText(" ops=");
    WriteUnsigned(BENCH_LIST_ITERATIONS);
    WriteText(" samples_ns");
    for (uint32_t i = 0u; i < BENCH_SAMPLE_COUNT; ++i)
    {
        WriteText(" ");
        WriteUnsigned(ns[i]);
    }
    WriteText("\n");
    Report(test->name, times, BENCH_LIST_ITERATIONS);
    return true;
}

static bool RunListing(const BenchContext *context, BenchPaths *paths, const ListCase *test)
{
    bool nested = test->variants > 1u;
    if (nested && (!Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, L"steps") ||
                   !PlatformCreateDirectory(paths->path)))
        return false;

    const uint32_t files = test->names * test->variants;
    uint32_t written = 0u;
    for (; written < files; ++written)
    {
        if (!ListFile(paths, test, written))
            break;
        // The fresh fixture needs a directory entry only. Avoid a disk flush per name.
        if (!PlatformAppendFile(paths->path, "x", 1u))
        {
            PlatformDeleteFile(paths->path);
            break;
        }
    }
    bool ok = written == files && MeasureEnumerate(context, test);
    while (written)
    {
        --written;
        if (!ListFile(paths, test, written) || !PlatformDeleteFile(paths->path))
            ok = false;
    }
    if (nested && (!Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, L"steps") ||
                   !PlatformRemoveDirectory(paths->path)))
        ok = false;
    return ok;
}

LAIUE_TEST_ENTRY(AudioPackBenchmarkEntryPoint)
{
    WriteText("laiue audio pack benchmark\n");

    uint32_t selectedLength = PlatformGetEnvironmentUtf8(
        "LAIUE_AUDIO_PACK_BENCH_WORKLOAD", g_selectedWorkload,
        (uint32_t)sizeof(g_selectedWorkload));
    if (selectedLength >= (uint32_t)sizeof(g_selectedWorkload))
    {
        WriteText("audio pack benchmark workload name is too long\n");
        LaiueTestRuntimeExit(1);
    }
    g_workloadAll = selectedLength == 0u;
    const bool wantPcm = WantWorkload("pcm_la");
    const bool wantWav = WantWorkload("wav_cache");
    const bool wantMiss = WantWorkload("lookup_miss");
    const bool wantList = WantWorkload("enumerate");
    const size_t listCount = sizeof(listings) / sizeof(listings[0]);
    bool anyList = wantList;
    for (size_t i = 0u; i < listCount; ++i)
        anyList = anyList || WantWorkload(listings[i].name);
    if (!wantPcm && !wantWav && !wantMiss && !anyList)
    {
        WriteText("audio pack benchmark unknown workload\n");
        LaiueTestRuntimeExit(1);
    }

    // The pack loader reaches its dependencies through the runtime table the
    // pack module installs on start; a standalone benchmark drives the same
    // static module graph the engine uses and keeps the host alive for the run.
    LaiueModuleHostConfigV1 hostConfig;
    LaiueModuleHostConfigInitialize(&hostConfig);
    LaiueModuleDiagnostic diagnostic;
    LaiueModuleHost *host = LaiueModuleHostCreate(&hostConfig, &diagnostic);
    const LaiueModuleApiV1 *modules[3] = {
        LaiueAudioPackGetStaticModuleApiV1(),
        LaiueAudioGetStaticModuleApiV1(),
        LaiueContentGetStaticModuleApiV1(),
    };
    if (host == NULL ||
        LaiueModuleHostLoadStatic(host, modules, 3u, &diagnostic) != LAIUE_MODULE_OK)
    {
        WriteText("audio pack benchmark module graph failed\n");
        LaiueTestRuntimeExit(1);
    }

    BenchPaths *paths = PlatformAllocate(sizeof(*paths), false);
    if (paths == NULL)
    {
        WriteText("audio pack benchmark path scratch could not be allocated\n");
        LaiueTestRuntimeExit(1);
    }
    if (!PlatformExecutableDirectory(paths->executable, LAIUE_PLATFORM_PATH_CAPACITY) ||
        !Join(paths->root, LAIUE_CONTENT_PATH_CAPACITY, paths->executable,
              L"audio_pack_listing_bench") ||
        !Join(paths->sounds, LAIUE_CONTENT_PATH_CAPACITY, paths->root, L"sounds") ||
        !Join(paths->pack, LAIUE_CONTENT_PATH_CAPACITY, paths->sounds, L"Bench.lap"))
    {
        WriteText("audio pack benchmark path construction failed\n");
        LaiueTestRuntimeExit(1);
    }

    // Не трогаем чужое дерево или следы прерванного запуска.
    if (PlatformPathExists(paths->root) || !PlatformCreateDirectory(paths->root))
    {
        WriteText("audio pack benchmark needs a fresh writable directory\n");
        LaiueTestRuntimeExit(1);
    }

    AudioDeviceConfiguration configuration = {
        .backend = AUDIO_BACKEND_OFFSCREEN,
        .sampleRate = BENCH_SAMPLE_RATE,
        .frameCountHint = BENCH_LIST_META_FRAMES,
        .masterVolume = 1.0f,
    };
    BenchContext context = {0};
    bool ok = PlatformCreateDirectory(paths->sounds) && PlatformCreateDirectory(paths->pack) &&
              WriteActiveFile(paths->sounds, paths->path) &&
              AudioDeviceCreate(&configuration, &context.device) == AUDIO_RESULT_OK;
    if (ok)
    {
        context.catalog = LaiueContentCatalogCreate(paths->root);
        ok = context.catalog && AudioPackActivateIn(context.catalog, L"Bench.lap");
    }

    for (size_t i = 0u; ok && i < listCount; ++i)
    {
        if (!wantList && !WantWorkload(listings[i].name))
            continue;
        ok = RunListing(&context, paths, &listings[i]);
        if (!ok)
        {
            WriteText("audio pack benchmark failed listing ");
            WriteText(listings[i].name);
            WriteText("\n");
        }
    }

    if (ok && wantPcm)
        ok = Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, L"big.la") &&
             WriteLaFile(paths->path, BENCH_PCM_FRAMES, 1u);
    if (ok && wantWav)
        ok = Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, L"cached.wav") &&
             WriteWaveFile(paths->path, BENCH_WAV_FRAMES, 1u);

    // Прогрев заодно строит кэш cached.wav.la.
    if (ok && wantWav)
        ok = LoadOnce(&context, L"cached", AUDIO_PACK_LOAD_OK);
    if (ok && wantPcm)
        ok = LoadOnce(&context, L"big", AUDIO_PACK_LOAD_OK);
    if (ok && wantMiss)
        ok = LoadOnce(&context, L"absent", AUDIO_PACK_LOAD_SOUND_NOT_FOUND);
    if (ok && wantPcm)
        ok = MeasureSound(&context, L"big", AUDIO_PACK_LOAD_OK, BENCH_PCM_ITERATIONS, "pcm_la");
    if (ok && wantWav)
        ok = MeasureSound(&context, L"cached", AUDIO_PACK_LOAD_OK, BENCH_WAV_ITERATIONS,
                          "wav_cache");
    if (ok && wantMiss)
        ok = MeasureSound(&context, L"absent", AUDIO_PACK_LOAD_SOUND_NOT_FOUND,
                          BENCH_MISS_ITERATIONS, "lookup_miss");

    if (context.device)
        AudioDeviceDestroy(context.device);
    LaiueContentCatalogDestroy(context.catalog);
    if (Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, L"big.la"))
        PlatformDeleteFile(paths->path);
    if (Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, L"cached.wav"))
        PlatformDeleteFile(paths->path);
    if (Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->pack, L"cached.wav.la"))
        PlatformDeleteFile(paths->path);
    if (Join(paths->path, LAIUE_CONTENT_PATH_CAPACITY, paths->sounds, L"active.txt"))
        PlatformDeleteFile(paths->path);
    if (!PlatformRemoveDirectory(paths->pack))
        ok = false;
    if (!PlatformRemoveDirectory(paths->sounds))
        ok = false;
    if (!PlatformRemoveDirectory(paths->root))
        ok = false;
    PlatformFree(paths);
    LaiueModuleHostUnloadAll(host);
    LaiueModuleHostDestroy(host);

    if (!ok)
    {
        WriteText("audio pack benchmark setup, measurement or cleanup failed\n");
        LaiueTestRuntimeExit(1);
    }
    if (benchmarkSink == UINT64_MAX) WriteText("");
    WriteText("audio pack benchmark done\n");
    LAIUE_TEST_SUCCESS();
}
