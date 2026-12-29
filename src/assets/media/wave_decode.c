#include "media/wave_decode.h"

#include <stddef.h>
#if defined(__AVX2__)
#include <immintrin.h>
#include <string.h>
#endif

// Поддерживается ровно то, чем пишут звук редакторы: целочисленный PCM
// 8/16/24/32 и IEEE float 32/64, в том числе через WAVE_FORMAT_EXTENSIBLE.
// Сжатые контейнеры внутри WAV (тот же ADPCM от Microsoft) отвергаются с
// внятным кодом, а не разбираются наполовину.

#define WAVE_FORMAT_PCM 1u
#define WAVE_FORMAT_IEEE_FLOAT 3u
#define WAVE_FORMAT_EXTENSIBLE 0xFFFEu

#define WAVE_MIN_SAMPLE_RATE 1000u
#define WAVE_MAX_SAMPLE_RATE 384000u

static uint16_t ReadU16Le(const uint8_t *bytes)
{
    return (uint16_t)((uint16_t)bytes[0] | (uint16_t)((uint16_t)bytes[1] << 8));
}

static uint32_t ReadU32Le(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static bool TagEquals(const uint8_t *bytes, const char *tag)
{
    return bytes[0] == (uint8_t)tag[0] && bytes[1] == (uint8_t)tag[1] &&
           bytes[2] == (uint8_t)tag[2] && bytes[3] == (uint8_t)tag[3];
}

static int16_t ClampToI16(int32_t value)
{
    if (value > 32767) return (int16_t)32767;
    if (value < -32768) return (int16_t)(-32768);
    return (int16_t)value;
}

// Округление к ближайшему без обращения к libm: смещение прибавляется по
// знаку, поэтому усечение деления даёт тот же результат, что округление.
// Сдвиг вправо здесь не годится — для отрицательных он определён не
// стандартом, а конкретным компилятором.
static int16_t ScaleToI16(int64_t value, int64_t divisor)
{
    int64_t half = divisor / 2;
    int64_t rounded = value >= 0 ? (value + half) / divisor : (value - half) / divisor;
    return ClampToI16((int32_t)rounded);
}

static int16_t FloatToI16(double value)
{
    // NaN из повреждённого файла — тишина: приведение NaN к целому не
    // определено стандартом, и разные процессоры дали бы разный звук.
    if (value != value) return 0;
    if (value > 1.0) value = 1.0;
    if (value < -1.0) value = -1.0;
    double scaled = value * 32767.0;
    scaled += scaled >= 0.0 ? 0.5 : -0.5;
    return (int16_t)scaled;
}

#if defined(__AVX2__)
/* WAV payloads need not be aligned. Keep the sign-dependent half step
 * separate from scaling, then truncate exactly as in FloatToI16. */
static __m128i DecodeFourDoubles(const uint8_t *bytes)
{
    __m256d values;
    memcpy(&values, bytes, sizeof(values));
    values = _mm256_and_pd(values, _mm256_cmp_pd(values, values, _CMP_ORD_Q));
    values = _mm256_min_pd(_mm256_max_pd(values, _mm256_set1_pd(-1.0)), _mm256_set1_pd(1.0));
    const __m256d scaled = _mm256_mul_pd(values, _mm256_set1_pd(32767.0));
    const __m256d sign = _mm256_and_pd(scaled, _mm256_set1_pd(-0.0));
    const __m256d half = _mm256_or_pd(sign, _mm256_set1_pd(0.5));
    return _mm256_cvttpd_epi32(_mm256_add_pd(scaled, half));
}
#endif

static bool SupportedDepth(bool isFloat, uint32_t bits)
{
    if (isFloat) return bits == 32u || bits == 64u;
    return bits == 8u || bits == 16u || bits == 24u || bits == 32u;
}

static float BitsToFloat(uint32_t bits)
{
    union
    {
        uint32_t bits;
        float value;
    } cast;
    cast.bits = bits;
    return cast.value;
}

static double BitsToDouble(uint64_t bits)
{
    union
    {
        uint64_t bits;
        double value;
    } cast;
    cast.bits = bits;
    return cast.value;
}

static bool WaveMemoryRead(void *context, uint64_t offset, void *bytes, uint32_t count)
{
    const uint8_t *source = (const uint8_t *)context + (size_t)offset;
    uint8_t *target = (uint8_t *)bytes;
    for (uint32_t index = 0u; index < count; ++index)
        target[index] = source[index];
    return true;
}

WaveStatus WaveInspect(const void *bytes, uint32_t sizeBytes, WaveInfo *outInfo)
{
    if (bytes == NULL)
        return WAVE_INVALID_ARGUMENT;
    SoundReader reader = {(void *)bytes, WaveMemoryRead, sizeBytes};
    return WaveInspectReader(&reader, outInfo);
}

WaveStatus WaveInspectReader(const SoundReader *reader, WaveInfo *outInfo)
{
    if (reader == NULL || reader->readAt == NULL || outInfo == NULL)
        return WAVE_INVALID_ARGUMENT;
    if (reader->sizeBytes > UINT32_MAX)
        return WAVE_TOO_LARGE;
    uint32_t sizeBytes = (uint32_t)reader->sizeBytes;
    uint8_t file[12];
    if (sizeBytes < 12u) return WAVE_NOT_RIFF;
    if (!reader->readAt(reader->context, 0u, file, sizeof(file)))
        return WAVE_TRUNCATED;
    if (!TagEquals(file, "RIFF") || !TagEquals(file + 8, "WAVE")) return WAVE_NOT_RIFF;

    bool haveFormat = false;
    bool haveData = false;
    uint32_t formatTag = 0u;
    uint32_t channelCount = 0u;
    uint32_t sampleRate = 0u;
    uint32_t bitsPerSample = 0u;
    uint32_t dataOffset = 0u;
    uint32_t dataBytes = 0u;

    uint32_t cursor = 12u;
    while (cursor <= sizeBytes && sizeBytes - cursor >= 8u)
    {
        uint8_t chunk[8];
        if (!reader->readAt(reader->context, cursor, chunk, sizeof(chunk)))
            return WAVE_TRUNCATED;
        uint32_t chunkBytes = ReadU32Le(chunk + 4);
        uint32_t payload = cursor + 8u;
        if (chunkBytes > sizeBytes - payload)
        {
            // Завышенный размер data пишут те, кто не дописал заголовок
            // после потоковой записи; берём то, что в файле есть. Любой
            // другой обрезанный чанк — повреждение.
            if (!TagEquals(chunk, "data")) return WAVE_TRUNCATED;
            chunkBytes = sizeBytes - payload;
        }

        if (TagEquals(chunk, "fmt "))
        {
            if (chunkBytes < 16u) return WAVE_TRUNCATED;
            uint8_t format[40];
            uint32_t formatBytes = chunkBytes < sizeof(format) ? chunkBytes : sizeof(format);
            if (!reader->readAt(reader->context, payload, format, formatBytes))
                return WAVE_TRUNCATED;
            formatTag = ReadU16Le(format);
            channelCount = ReadU16Le(format + 2);
            sampleRate = ReadU32Le(format + 4);
            bitsPerSample = ReadU16Le(format + 14);
            if (formatTag == WAVE_FORMAT_EXTENSIBLE)
            {
                // Настоящий формат лежит в первых двух байтах SubFormat GUID.
                if (chunkBytes < 40u) return WAVE_TRUNCATED;
                formatTag = ReadU16Le(format + 24);
            }
            haveFormat = true;
        }
        else if (TagEquals(chunk, "data"))
        {
            dataOffset = payload;
            dataBytes = chunkBytes;
            haveData = true;
        }

        // Чанки выровнены по чётной границе, а объявленный размер — нет.
        uint64_t next = (uint64_t)payload + chunkBytes + (chunkBytes & 1u);
        if (next > sizeBytes)
            break;
        cursor = (uint32_t)next;
    }

    if (!haveFormat) return WAVE_MISSING_FORMAT;
    if (formatTag != WAVE_FORMAT_PCM && formatTag != WAVE_FORMAT_IEEE_FLOAT)
        return WAVE_UNSUPPORTED_FORMAT;
    if (channelCount != 1u && channelCount != 2u) return WAVE_UNSUPPORTED_CHANNELS;
    if (sampleRate < WAVE_MIN_SAMPLE_RATE || sampleRate > WAVE_MAX_SAMPLE_RATE)
        return WAVE_UNSUPPORTED_RATE;

    bool isFloat = formatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (!SupportedDepth(isFloat, bitsPerSample)) return WAVE_UNSUPPORTED_DEPTH;

    if (!haveData) return WAVE_MISSING_DATA;
    uint32_t frameBytes = (bitsPerSample / 8u) * channelCount;
    uint32_t frameCount = dataBytes / frameBytes;
    if (frameCount == 0u) return WAVE_MISSING_DATA;
    if (frameCount > WAVE_MAX_FRAMES) return WAVE_TOO_LARGE;

    outInfo->frameCount = frameCount;
    outInfo->channelCount = channelCount;
    outInfo->sampleRate = sampleRate;
    outInfo->bitsPerSample = bitsPerSample;
    outInfo->dataOffset = dataOffset;
    // Хвост, не заполняющий кадр целиком, отбрасывается здесь, а не
    // тянется дальше как половина сэмпла.
    outInfo->dataBytes = frameCount * frameBytes;
    outInfo->isFloat = isFloat;
    return WAVE_OK;
}

WaveStatus WaveDecodeSamples(const void *bytes, uint32_t sizeBytes, const WaveInfo *info,
                             int16_t *outSamples, uint32_t sampleCapacity)
{
    if (bytes == NULL || info == NULL || outSamples == NULL) return WAVE_INVALID_ARGUMENT;
    if (info->frameCount == 0u || info->frameCount > WAVE_MAX_FRAMES) return WAVE_INVALID_ARGUMENT;
    if (info->channelCount != 1u && info->channelCount != 2u) return WAVE_INVALID_ARGUMENT;

    uint32_t sampleCount = info->frameCount * info->channelCount;
    if (sampleCapacity < sampleCount) return WAVE_INVALID_ARGUMENT;

    uint32_t sampleBytes = info->bitsPerSample / 8u;
    if (!SupportedDepth(info->isFloat, info->bitsPerSample)) return WAVE_INVALID_ARGUMENT;
    // Описание пришло от вызывающей стороны, поэтому границы проверяются
    // ещё раз: доверять полю смещения, не сверив его с файлом, нельзя.
    if (info->dataOffset > sizeBytes) return WAVE_TRUNCATED;
    if ((uint64_t)sampleCount * sampleBytes > (uint64_t)(sizeBytes - info->dataOffset))
        return WAVE_TRUNCATED;

    const uint8_t *data = (const uint8_t *)bytes + info->dataOffset;
    // Ширина сэмпла выбирается один раз на весь буфер, а не на каждый
    // сэмпл: внутри цикла остаётся только чтение и арифметика нужной
    // ширины, без повторной проверки формата и умножения индекса.
    if (info->isFloat)
    {
        if (info->bitsPerSample == 32u)
        {
            const uint8_t *sample = data;
            for (uint32_t index = 0; index < sampleCount; ++index, sample += 4u)
            {
                outSamples[index] = FloatToI16((double)BitsToFloat(ReadU32Le(sample)));
            }
        }
        else
        {
            const uint8_t *sample = data;
            uint32_t index = 0u;
#if defined(__AVX2__)
            for (; sampleCount - index >= 8u; index += 8u, sample += 64u)
            {
                const __m128i packed = _mm_packs_epi32(DecodeFourDoubles(sample),
                                                        DecodeFourDoubles(sample + 32u));
                memcpy(outSamples + index, &packed, sizeof(packed));
            }
#endif
            for (; index < sampleCount; ++index, sample += 8u)
            {
                outSamples[index] =
                    FloatToI16(BitsToDouble((uint64_t)ReadU32Le(sample) |
                                            ((uint64_t)ReadU32Le(sample + 4) << 32)));
            }
        }
        return WAVE_OK;
    }

    switch (info->bitsPerSample)
    {
    case 8u:
    {
        const uint8_t *sample = data;
        for (uint32_t index = 0; index < sampleCount; ++index, sample += 1u)
        {
            // Восьмибитный PCM в WAV беззнаковый, с нулём в 128.
            outSamples[index] = (int16_t)(((int32_t)sample[0] - 128) * 256);
        }
        break;
    }
    case 16u:
    {
        const uint8_t *sample = data;
        for (uint32_t index = 0; index < sampleCount; ++index, sample += 2u)
        {
            outSamples[index] = (int16_t)ReadU16Le(sample);
        }
        break;
    }
    case 24u:
    {
        const uint8_t *sample = data;
        for (uint32_t index = 0; index < sampleCount; ++index, sample += 3u)
        {
            int32_t raw = (int32_t)((uint32_t)sample[0] | ((uint32_t)sample[1] << 8) |
                                    ((uint32_t)sample[2] << 16));
            if ((raw & 0x00800000) != 0) raw -= 0x01000000;
            outSamples[index] = ScaleToI16(raw, 256);
        }
        break;
    }
    default:
    {
        const uint8_t *sample = data;
        for (uint32_t index = 0; index < sampleCount; ++index, sample += 4u)
        {
            outSamples[index] = ScaleToI16((int32_t)ReadU32Le(sample), 65536);
        }
        break;
    }
    }
    return WAVE_OK;
}

const char *WaveStatusText(WaveStatus status)
{
    switch (status)
    {
    case WAVE_OK: return "ok";
    case WAVE_NOT_RIFF: return "not a RIFF/WAVE file";
    case WAVE_TRUNCATED: return "the file ends inside a chunk";
    case WAVE_MISSING_FORMAT: return "the file has no fmt chunk";
    case WAVE_MISSING_DATA: return "the file has no audio frames";
    case WAVE_UNSUPPORTED_FORMAT: return "only PCM and IEEE float WAV are supported";
    case WAVE_UNSUPPORTED_DEPTH:
        return "supported depths are 8, 16, 24, 32 bit PCM and 32, 64 bit float";
    case WAVE_UNSUPPORTED_CHANNELS: return "only mono and stereo are supported";
    case WAVE_UNSUPPORTED_RATE: return "the sample rate must be between 1000 and 384000 Hz";
    case WAVE_TOO_LARGE: return "the file holds more frames than the container allows";
    case WAVE_INVALID_ARGUMENT: return "invalid argument";
    }
    return "unknown error";
}
