#include "media/png_decode.h"

#include "media/inflate.h"

#include <stddef.h>
#include <string.h>

#if defined(_M_ARM64) || defined(__aarch64__)
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#else
#include <emmintrin.h>
#endif

#define PNG_SIGNATURE_BYTES 8u
#define PNG_HEADER_BYTES (PNG_SIGNATURE_BYTES + 12u + 13u)
#define PNG_MAX_IDAT_CHUNKS 65536u
#if defined(_MSC_VER) && !defined(__clang__)
#define PNG_FORCE_INLINE __forceinline
#else
#define PNG_FORCE_INLINE inline __attribute__((always_inline))
#endif

// CRC проверяется у служебных чанков и не проверяется у IDAT: данные
// пикселей и так покрыты Adler-32 в конце zlib-потока, а служебные
// чанки маленькие, и повреждение палитры иначе прошло бы молча,
// испортив цвета без единого сообщения.

typedef struct PngHeader
{
    uint32_t width;
    uint32_t height;
    uint32_t bitDepth;
    uint32_t colorType;
    bool interlaced;

    uint32_t channels;       // каналов в исходном пикселе
    uint32_t bitsPerPixel;
    uint32_t filterUnit;     // байт на пиксель для фильтра, не меньше 1
} PngHeader;

typedef struct Adam7Pass
{
    uint32_t xOrigin;
    uint32_t yOrigin;
    uint32_t xStep;
    uint32_t yStep;
} Adam7Pass;

static const Adam7Pass ADAM7[7] = {
    {0u, 0u, 8u, 8u}, {4u, 0u, 8u, 8u}, {0u, 4u, 4u, 8u}, {2u, 0u, 4u, 4u},
    {0u, 2u, 2u, 4u}, {1u, 0u, 2u, 2u}, {0u, 1u, 1u, 2u},
};

static const uint8_t PNG_SIGNATURE[PNG_SIGNATURE_BYTES] = {137u, 80u, 78u, 71u,
                                                           13u,  10u, 26u, 10u};

static uint32_t ReadU32Be(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) |
           (uint32_t)bytes[3];
}

static bool TagEquals(const uint8_t *bytes, const char *tag)
{
    return bytes[0] == (uint8_t)tag[0] && bytes[1] == (uint8_t)tag[1] &&
           bytes[2] == (uint8_t)tag[2] && bytes[3] == (uint8_t)tag[3];
}

// CRC-32 PNG. Четыре шага с полиномом 0xEDB88320 на элемент таблицы.
static uint32_t Crc32(const uint8_t *bytes, uint32_t size)
{
    static const uint32_t nibble[16] = {
        0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu, 0x76DC4190u, 0x6B6B51F4u,
        0x4DB26158u, 0x5005713Cu, 0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
        0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
    };
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < size; ++i)
    {
        crc ^= bytes[i];
        crc = (crc >> 4) ^ nibble[crc & 15u];
        crc = (crc >> 4) ^ nibble[crc & 15u];
    }
    return ~crc;
}

static uint32_t ScanlineBytes(const PngHeader *header, uint32_t width)
{
    return (width * header->bitsPerPixel + 7u) / 8u;
}

static ImageStatus ParseHeader(const uint8_t *bytes, uint32_t sizeBytes, PngHeader *outHeader)
{
    if (sizeBytes < PNG_HEADER_BYTES)
        return IMAGE_TRUNCATED;
    for (uint32_t index = 0; index < PNG_SIGNATURE_BYTES; ++index)
    {
        if (bytes[index] != PNG_SIGNATURE[index]) return IMAGE_NOT_RECOGNISED;
    }

    const uint8_t *chunk = bytes + PNG_SIGNATURE_BYTES;
    if (ReadU32Be(chunk) != 13u || !TagEquals(chunk + 4, "IHDR")) return IMAGE_CORRUPT;
    if (Crc32(chunk + 4, 4u + 13u) != ReadU32Be(chunk + 8 + 13)) return IMAGE_CORRUPT;

    const uint8_t *header = chunk + 8;
    uint32_t width = ReadU32Be(header);
    uint32_t height = ReadU32Be(header + 4);
    uint32_t bitDepth = header[8];
    uint32_t colorType = header[9];
    uint32_t compression = header[10];
    uint32_t filter = header[11];
    uint32_t interlace = header[12];

    if (width == 0u || height == 0u) return IMAGE_CORRUPT;
    if (width > IMAGE_MAX_DIMENSION || height > IMAGE_MAX_DIMENSION) return IMAGE_TOO_LARGE;
    if (compression != 0u || filter != 0u) return IMAGE_UNSUPPORTED_FEATURE;
    if (interlace > 1u) return IMAGE_UNSUPPORTED_FEATURE;

    uint32_t channels = 0u;
    switch (colorType)
    {
    case 0u: channels = 1u; break;   // серый
    case 2u: channels = 3u; break;   // RGB
    case 3u: channels = 1u; break;   // палитра
    case 4u: channels = 2u; break;   // серый с альфой
    case 6u: channels = 4u; break;   // RGBA
    default: return IMAGE_CORRUPT;
    }

    bool depthAllowed = false;
    if (colorType == 0u)
    {
        depthAllowed = bitDepth == 1u || bitDepth == 2u || bitDepth == 4u || bitDepth == 8u ||
                       bitDepth == 16u;
    }
    else if (colorType == 3u)
    {
        depthAllowed = bitDepth == 1u || bitDepth == 2u || bitDepth == 4u || bitDepth == 8u;
    }
    else
    {
        depthAllowed = bitDepth == 8u || bitDepth == 16u;
    }
    if (!depthAllowed) return IMAGE_CORRUPT;

    outHeader->width = width;
    outHeader->height = height;
    outHeader->bitDepth = bitDepth;
    outHeader->colorType = colorType;
    outHeader->interlaced = interlace == 1u;
    outHeader->channels = channels;
    outHeader->bitsPerPixel = channels * bitDepth;
    outHeader->filterUnit = (outHeader->bitsPerPixel + 7u) / 8u;
    return IMAGE_OK;
}

// Полный размер распакованного потока: у чересстрочного PNG он равен
// сумме по семи проходам, и каждый проход имеет свои строки с фильтром.
static uint64_t RawStreamBytes(const PngHeader *header)
{
    if (!header->interlaced)
    {
        return (uint64_t)header->height * (1u + ScanlineBytes(header, header->width));
    }

    uint64_t total = 0u;
    for (uint32_t pass = 0; pass < 7u; ++pass)
    {
        const Adam7Pass *layout = &ADAM7[pass];
        if (header->width <= layout->xOrigin || header->height <= layout->yOrigin) continue;
        uint32_t passWidth =
            (header->width - layout->xOrigin + layout->xStep - 1u) / layout->xStep;
        uint32_t passHeight =
            (header->height - layout->yOrigin + layout->yStep - 1u) / layout->yStep;
        total += (uint64_t)passHeight * (1u + ScanlineBytes(header, passWidth));
    }
    return total;
}

typedef struct ChunkScan
{
    uint32_t idatCount;
    uint32_t paletteOffset;
    uint32_t paletteSize;
    uint32_t transparencyOffset;
    uint32_t transparencySize;
    bool sawEnd;
} ChunkScan;

static ImageStatus ScanChunks(const uint8_t *bytes, uint32_t sizeBytes, ChunkScan *outScan,
                              InflateSegment *segments, uint32_t segmentCapacity)
{
    ChunkScan scan = {0};
    // ParseHeader уже проверил размер, тип и CRC первого чанка.
    uint32_t cursor = PNG_HEADER_BYTES;
    while (sizeBytes - cursor >= 12u)
    {
        uint32_t chunkBytes = ReadU32Be(bytes + cursor);
        if (chunkBytes > sizeBytes - cursor - 12u) return IMAGE_TRUNCATED;

        const uint8_t *tag = bytes + cursor + 4u;
        const uint8_t *payload = tag + 4u;
        if (TagEquals(tag, "IDAT"))
        {
            if (scan.idatCount >= PNG_MAX_IDAT_CHUNKS) return IMAGE_TOO_LARGE;
            if (segments != NULL)
            {
                if (scan.idatCount >= segmentCapacity) return IMAGE_INVALID_ARGUMENT;
                segments[scan.idatCount].bytes = payload;
                segments[scan.idatCount].size = chunkBytes;
            }
            ++scan.idatCount;
        }
        else
        {
            if (Crc32(tag, 4u + chunkBytes) != ReadU32Be(payload + chunkBytes))
                return IMAGE_CORRUPT;
            if (TagEquals(tag, "PLTE"))
            {
                if (chunkBytes % 3u != 0u || chunkBytes > 256u * 3u) return IMAGE_CORRUPT;
                scan.paletteOffset = (uint32_t)(payload - bytes);
                scan.paletteSize = chunkBytes;
            }
            else if (TagEquals(tag, "tRNS"))
            {
                scan.transparencyOffset = (uint32_t)(payload - bytes);
                scan.transparencySize = chunkBytes;
            }
            else if (TagEquals(tag, "IEND"))
            {
                scan.sawEnd = true;
                break;
            }
        }

        cursor += 12u + chunkBytes;
    }

    if (!scan.sawEnd) return IMAGE_TRUNCATED;
    if (scan.idatCount == 0u) return IMAGE_CORRUPT;
    *outScan = scan;
    return IMAGE_OK;
}

ImageStatus PngInspect(const void *bytes, uint32_t sizeBytes, ImageInfo *outInfo)
{
    if (bytes == NULL || outInfo == NULL) return IMAGE_INVALID_ARGUMENT;

    PngHeader header;
    ImageStatus status = ParseHeader((const uint8_t *)bytes, sizeBytes, &header);
    if (status != IMAGE_OK) return status;

    ChunkScan scan;
    status = ScanChunks((const uint8_t *)bytes, sizeBytes, &scan, NULL, 0u);
    if (status != IMAGE_OK) return status;
    if (header.colorType == 3u && scan.paletteSize == 0u) return IMAGE_CORRUPT;

    uint64_t rawBytes = RawStreamBytes(&header);
    uint64_t scratch = rawBytes + (uint64_t)scan.idatCount * sizeof(InflateSegment) +
                       (uint64_t)sizeof(InflateWork);
    if (scratch > 0xFFFFFFFFull) return IMAGE_TOO_LARGE;

    outInfo->width = header.width;
    outInfo->height = header.height;
    outInfo->frameCount = 1u;
    outInfo->frameMilliseconds[0] = 0u;
    outInfo->frameBytes = header.width * header.height * 4u;
    outInfo->pixelBytes = outInfo->frameBytes;
    outInfo->scratchBytes = (uint32_t)scratch;
    outInfo->hasAlpha =
        header.colorType == 4u || header.colorType == 6u || scan.transparencySize != 0u;
    return IMAGE_OK;
}

// Ветвящаяся форма оставлена намеренно: переписывание без ветвлений
// на замере оказалось медленнее (0,63-0,69 от прежней
// скорости на гладких градиентах), где предсказатель ветвей работает
// почти идеально, а удлинившаяся цепочка зависимостей — нет.
// Фильтры разбирают строку по пикселю: левый сосед лежит в векторном
// регистре, а не читается из только что записанной памяти, а каждый байт
// пикселя занимает свою 16-битную дорожку, где суммы не переполняются.
// Самый широкий пиксель, четыре канала по два байта, занимает все восемь.
#if defined(_M_ARM64) || defined(__aarch64__)

typedef int16x8_t PixelLanes;

static PNG_FORCE_INLINE PixelLanes ZeroLanes(void)
{
    return vdupq_n_s16(0);
}

static PNG_FORCE_INLINE PixelLanes LoadLanes(const uint8_t *bytes, uint32_t unit)
{
    uint64_t word = 0u;
    memcpy(&word, bytes, unit);
    return vreinterpretq_s16_u16(vmovl_u8(vcreate_u8(word)));
}

static PNG_FORCE_INLINE void StoreLanes(uint8_t *bytes, uint32_t unit, PixelLanes lanes)
{
    const uint8x8_t packed = vmovn_u16(vreinterpretq_u16_s16(lanes));
    const uint64_t word = vget_lane_u64(vreinterpret_u64_u8(packed), 0);
    memcpy(bytes, &word, unit);
}

static PNG_FORCE_INLINE PixelLanes AddLaneBytes(PixelLanes first, PixelLanes second)
{
    return vreinterpretq_s16_u8(
        vaddq_u8(vreinterpretq_u8_s16(first), vreinterpretq_u8_s16(second)));
}

static PNG_FORCE_INLINE PixelLanes AverageLanes(PixelLanes first, PixelLanes second)
{
    return vshrq_n_s16(vaddq_s16(first, second), 1);
}

static PNG_FORCE_INLINE PixelLanes PaethLanes(PixelLanes left, PixelLanes above,
                                              PixelLanes upperLeft)
{
    const PixelLanes fromAbove = vsubq_s16(above, upperLeft);
    const PixelLanes fromLeft = vsubq_s16(left, upperLeft);
    const PixelLanes distanceLeft = vabsq_s16(fromAbove);
    const PixelLanes distanceAbove = vabsq_s16(fromLeft);
    const PixelLanes distanceUpperLeft = vabsq_s16(vaddq_s16(fromAbove, fromLeft));
    const PixelLanes smallest =
        vminq_s16(vminq_s16(distanceLeft, distanceAbove), distanceUpperLeft);
    const PixelLanes rest = vbslq_s16(vceqq_s16(smallest, distanceAbove), above, upperLeft);
    return vbslq_s16(vceqq_s16(smallest, distanceLeft), left, rest);
}

#else

typedef __m128i PixelLanes;

static PNG_FORCE_INLINE PixelLanes ZeroLanes(void)
{
    return _mm_setzero_si128();
}

static PNG_FORCE_INLINE PixelLanes LoadLanes(const uint8_t *bytes, uint32_t unit)
{
    uint64_t word = 0u;
    memcpy(&word, bytes, unit);
    return _mm_unpacklo_epi8(_mm_cvtsi64_si128((int64_t)word), _mm_setzero_si128());
}

static PNG_FORCE_INLINE void StoreLanes(uint8_t *bytes, uint32_t unit, PixelLanes lanes)
{
    const uint64_t word = (uint64_t)_mm_cvtsi128_si64(_mm_packus_epi16(lanes, lanes));
    memcpy(bytes, &word, unit);
}

static PNG_FORCE_INLINE PixelLanes AddLaneBytes(PixelLanes first, PixelLanes second)
{
    return _mm_add_epi8(first, second);
}

static PNG_FORCE_INLINE PixelLanes AverageLanes(PixelLanes first, PixelLanes second)
{
    return _mm_srli_epi16(_mm_add_epi16(first, second), 1);
}

static PNG_FORCE_INLINE PixelLanes AbsoluteLanes(PixelLanes lanes)
{
    return _mm_max_epi16(lanes, _mm_sub_epi16(_mm_setzero_si128(), lanes));
}

static PNG_FORCE_INLINE PixelLanes SelectLanes(PixelLanes mask, PixelLanes chosen, PixelLanes other)
{
    return _mm_or_si128(_mm_and_si128(mask, chosen), _mm_andnot_si128(mask, other));
}

static PNG_FORCE_INLINE PixelLanes PaethLanes(PixelLanes left, PixelLanes above,
                                              PixelLanes upperLeft)
{
    const PixelLanes fromAbove = _mm_sub_epi16(above, upperLeft);
    const PixelLanes fromLeft = _mm_sub_epi16(left, upperLeft);
    const PixelLanes distanceLeft = AbsoluteLanes(fromAbove);
    const PixelLanes distanceAbove = AbsoluteLanes(fromLeft);
    const PixelLanes distanceUpperLeft = AbsoluteLanes(_mm_add_epi16(fromAbove, fromLeft));
    const PixelLanes smallest =
        _mm_min_epi16(_mm_min_epi16(distanceLeft, distanceAbove), distanceUpperLeft);
    const PixelLanes rest =
        SelectLanes(_mm_cmpeq_epi16(smallest, distanceAbove), above, upperLeft);
    return SelectLanes(_mm_cmpeq_epi16(smallest, distanceLeft), left, rest);
}

#endif

static PNG_FORCE_INLINE void UnfilterSub(uint8_t *row, uint32_t rowBytes, uint32_t unit)
{
    PixelLanes left = ZeroLanes();
    for (uint32_t index = 0; index < rowBytes; index += unit)
    {
        left = AddLaneBytes(LoadLanes(row + index, unit), left);
        StoreLanes(row + index, unit, left);
    }
}

static PNG_FORCE_INLINE void UnfilterAverage(uint8_t *row, const uint8_t *previous,
                                             uint32_t rowBytes, uint32_t unit)
{
    PixelLanes left = ZeroLanes();
    for (uint32_t index = 0; index < rowBytes; index += unit)
    {
        const PixelLanes above = previous != NULL ? LoadLanes(previous + index, unit) : ZeroLanes();
        left = AddLaneBytes(LoadLanes(row + index, unit), AverageLanes(left, above));
        StoreLanes(row + index, unit, left);
    }
}

// Ветвлений нет намеренно: на фотографии победитель меняется от байта к
// байту, и условные переходы промахивались бы чаще, чем считается сам
// предиктор. Порядок выбора при равенстве задан стандартом: левый,
// верхний, верхний левый.
static PNG_FORCE_INLINE void UnfilterPaeth(uint8_t *row, const uint8_t *previous, uint32_t rowBytes,
                                           uint32_t unit)
{
    PixelLanes left = ZeroLanes();
    PixelLanes upperLeft = ZeroLanes();
    for (uint32_t index = 0; index < rowBytes; index += unit)
    {
        const PixelLanes above = LoadLanes(previous + index, unit);
        left = AddLaneBytes(LoadLanes(row + index, unit), PaethLanes(left, above, upperLeft));
        StoreLanes(row + index, unit, left);
        upperLeft = above;
    }
}

// Смежные строки разделены байтом фильтра и никогда не перекрываются.
static void UnfilterUp(uint8_t *restrict row, const uint8_t *restrict previous, uint32_t bytes)
{
    for (uint32_t i = 0u; i < bytes; ++i)
        row[i] = (uint8_t)(row[i] + previous[i]);
}

static PNG_FORCE_INLINE bool UnfilterWithUnit(uint8_t *row, const uint8_t *previous,
                                              uint32_t rowBytes, uint32_t unit,
                                              uint32_t filterType)
{
    switch (filterType)
    {
    case 0u: return true;
    case 1u: UnfilterSub(row, rowBytes, unit); return true;
    case 2u:
        if (previous)
            UnfilterUp(row, previous, rowBytes);
        return true;
    case 3u: UnfilterAverage(row, previous, rowBytes, unit); return true;
    case 4u:
        // Paeth(left, 0, 0) == left, то есть без верхней строки фильтр 4
        // вырождается в Sub.
        if (previous == NULL) UnfilterSub(row, rowBytes, unit);
        else UnfilterPaeth(row, previous, rowBytes, unit);
        return true;
    default: return false;
    }
}

// Отдельные функции, а не ветви одного switch: вызовы с постоянным и с
// переменным unit компилятор склеил бы обратно в общий.
static bool UnfilterBytes(uint8_t *row, const uint8_t *previous, uint32_t rowBytes,
                          uint32_t filterType)
{
    return UnfilterWithUnit(row, previous, rowBytes, 1u, filterType);
}

static bool UnfilterRgb(uint8_t *row, const uint8_t *previous, uint32_t rowBytes,
                        uint32_t filterType)
{
    return UnfilterWithUnit(row, previous, rowBytes, 3u, filterType);
}

static bool UnfilterRgba(uint8_t *row, const uint8_t *previous, uint32_t rowBytes,
                         uint32_t filterType)
{
    return UnfilterWithUnit(row, previous, rowBytes, 4u, filterType);
}

// Снимает фильтр со строки на месте. Предыдущая строка уже развёрнута,
// поэтому обратные ссылки читают готовые байты. Пиксели в 1, 3 и 4 байта
// встречаются почти всегда и получают свои копии циклов.
static bool Unfilter(uint8_t *row, const uint8_t *previous, uint32_t rowBytes, uint32_t filterUnit,
                     uint32_t filterType)
{
    switch (filterUnit)
    {
    case 1u: return UnfilterBytes(row, previous, rowBytes, filterType);
    case 3u: return UnfilterRgb(row, previous, rowBytes, filterType);
    case 4u: return UnfilterRgba(row, previous, rowBytes, filterType);
    default: return UnfilterWithUnit(row, previous, rowBytes, filterUnit, filterType);
    }
}

typedef struct DecodeContext
{
    const PngHeader *header;
    const uint8_t *colors;
    const uint8_t *transparency;   // tRNS
    uint32_t transparencySize;
} DecodeContext;

// У восьмибитных изображений тип цвета и прозрачность известны до
// обработки строки. В Adam7 следующий шаг может выйти за конец буфера.
// Вычисляем адрес только для существующих пикселей.
static uint32_t OpaqueAlpha(void)
{
    static const uint8_t bytes[] = {0u, 0u, 0u, 255u};
    uint32_t value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

// Размножение яркости по всем байтам не зависит от порядка байтов процессора.
static void ExpandRow8Gray(const uint8_t *row, uint32_t rowWidth, uint8_t *destination,
                           uint32_t destinationStride)
{
    const uint32_t opaque = OpaqueAlpha();
    while (rowWidth >= 4u && destinationStride == 4u)
    {
        uint32_t words[4];
        for (uint32_t i = 0u; i < 4u; ++i)
            words[i] = opaque | (row[i] * UINT32_C(0x01010101));
        memcpy(destination, words, sizeof(words));
        row += 4u;
        destination += 16u;
        rowWidth -= 4u;
    }
    size_t offset = 0u;
    for (uint32_t x = 0u; x < rowWidth; ++x, offset += destinationStride)
    {
        const uint32_t pixel = opaque | (row[x] * UINT32_C(0x01010101));
        memcpy(destination + offset, &pixel, 4u);
    }
}

static void ExpandRow8Rgb(const DecodeContext *context, const uint8_t *row, uint32_t rowWidth,
                          uint8_t *destination, uint32_t destinationStride)
{
    if (context->transparencySize >= 6u)
    {
        const uint8_t rgba[] = {context->transparency[1], context->transparency[3],
                                context->transparency[5], 255u};
        uint32_t key;
        memcpy(&key, rgba, sizeof(key));
        // Подменяем байт следующего пикселя альфой до сравнения с ключом.
        const uint32_t mask = OpaqueAlpha();
        size_t offset = 0u;
        for (uint32_t x = 1u; x < rowWidth; ++x, offset += destinationStride)
        {
            uint32_t word;
            memcpy(&word, row, 4u);
            word |= mask;
            word ^= word == key ? mask : 0u;
            memcpy(destination + offset, &word, 4u);
            row += 3u;
        }
        // В конце строки доступны только три байта.
        uint32_t last = mask;
        memcpy(&last, row, 3u);
        if (last == key)
            last ^= mask;
        memcpy(destination + offset, &last, 4u);
        return;
    }
    // Слово за раз: четвёртый байт принадлежит следующему пикселю, и его
    // заменяет альфа. Поэтому последний пиксель строки идёт отдельно.
    const uint32_t opaque = OpaqueAlpha();
    const uint8_t *source = row;
    // Четыре перекрывающихся чтения требуют ещё одного байта после группы.
    while (rowWidth > 4u && destinationStride == 4u)
    {
        uint32_t words[4];
        for (uint32_t i = 0u; i < 4u; ++i)
        {
            memcpy(&words[i], source + (size_t)i * 3u, 4u);
            words[i] |= opaque;
        }
        memcpy(destination, words, sizeof(words));
        source += 12u;
        destination += 16u;
        rowWidth -= 4u;
    }
    for (uint32_t pixel = 1u; pixel < rowWidth; ++pixel)
    {
        uint32_t word;
        memcpy(&word, source, sizeof(word));
        word |= opaque;
        memcpy(destination, &word, sizeof(word));
        source += 3u;
        destination += destinationStride;
    }
    destination[0] = source[0];
    destination[1] = source[1];
    destination[2] = source[2];
    destination[3] = 255u;
}

static void ExpandRow8Indexed(const DecodeContext *context, const uint8_t *row, uint32_t rowWidth,
                              uint8_t *destination, uint32_t destinationStride)
{
    const uint8_t *colors = context->colors;
    while (rowWidth >= 4u && destinationStride == 4u)
    {
        uint32_t words[4];
        for (uint32_t i = 0u; i < 4u; ++i)
            memcpy(&words[i], colors + (size_t)row[i] * 4u, 4u);
        memcpy(destination, words, sizeof(words));
        row += 4u;
        destination += 16u;
        rowWidth -= 4u;
    }
    for (uint32_t x = 0u; x < rowWidth; ++x)
    {
        memcpy(destination + (size_t)x * destinationStride, colors + (size_t)row[x] * 4u, 4u);
    }
}

static void ExpandRow8GrayAlpha(const DecodeContext *context, const uint8_t *row,
                                uint32_t rowWidth, uint8_t *destination,
                                uint32_t destinationStride)
{
    (void)context;
    const uint8_t *source = row;
    size_t offset = 0u;
    for (uint32_t pixel = 0u; pixel < rowWidth; ++pixel, offset += destinationStride)
    {
        uint8_t *out = destination + offset;
        uint8_t level = source[0];
        const uint32_t gray = level * UINT32_C(0x01010101);
        memcpy(out, &gray, 4u);
        out[3] = source[1];
        source += 2u;
    }
}

static void ExpandRow8Rgba(const DecodeContext *context, const uint8_t *row, uint32_t rowWidth,
                           uint8_t *destination, uint32_t destinationStride)
{
    (void)context;
    const size_t stride = destinationStride;
    uint32_t x = 0u;
    for (; x + 3u < rowWidth; x += 4u)
    {
        const uint8_t *src = row + (size_t)x * 4u;
        uint8_t *out = destination + x * stride;
        for (size_t i = 0u; i < 4u; ++i)
            memcpy(out + i * stride, src + i * 4u, 4u);
    }
    for (; x < rowWidth; ++x)
        memcpy(destination + x * stride, row + (size_t)x * 4u, 4u);
}

// После распаковки рабочая память декодера DEFLATE свободна.
// Сразу учтём прозрачность и замену отсутствующих индексов нулевым.
static void PrepareColors(const DecodeContext *context, uint8_t *colors, const uint8_t *palette,
                          uint32_t entries)
{
    const uint32_t depth = context->header->bitDepth;
    const uint32_t count = 1u << depth;
    if (context->header->colorType == 0u)
    {
        const uint32_t scale = 255u / (count - 1u);
        const uint32_t key =
            context->transparencySize >= 2u ? context->transparency[1] & (count - 1u) : count;
        const uint32_t opaque = OpaqueAlpha();
        for (uint32_t i = 0u; i < count; ++i)
        {
            const uint32_t c = opaque | (i * scale * UINT32_C(0x01010101));
            memcpy(colors + (size_t)i * 4u, &c, 4u);
        }
        if (key < count)
            colors[4u * key + 3u] = 0u;
        return;
    }
    if (entries > count)
        entries = count;
    for (uint32_t i = 0u; i < entries; ++i)
    {
        memcpy(colors + (size_t)i * 4u, palette + (size_t)i * 3u, 3u);
        colors[4u * i + 3u] = i < context->transparencySize ? context->transparency[i] : 255u;
    }
    uint32_t first;
    memcpy(&first, colors, 4u);
    for (uint32_t i = entries; i < count; ++i)
        memcpy(colors + (size_t)i * 4u, &first, 4u);
}

static void ExpandPacked(const uint8_t *colors, const uint8_t *row, uint32_t rowWidth,
                         uint8_t *destination, uint32_t stride, uint32_t depth)
{
    const uint32_t mask = (1u << depth) - 1u;
    size_t offset = 0u;
    for (uint32_t bit = 0u; bit < rowWidth * depth; bit += depth, offset += stride)
    {
        const uint32_t index = (row[bit >> 3u] >> (8u - depth - (bit & 7u))) & mask;
        memcpy(destination + offset, colors + (size_t)index * 4u, 4u);
    }
}

static void ExpandRow(const DecodeContext *context, const uint8_t *row, uint32_t rowWidth,
                      uint8_t *destination, uint32_t destinationStride)
{
    const PngHeader *header = context->header;
    const uint32_t depth = header->bitDepth;

    if (depth < 8u)
    {
        ExpandPacked(context->colors, row, rowWidth, destination, destinationStride, depth);
        return;
    }

    if (depth == 8u)
    {
        switch (header->colorType)
        {
        case 2u: ExpandRow8Rgb(context, row, rowWidth, destination, destinationStride); return;
        case 0u:
            if (context->transparencySize >= 2u)
                ExpandRow8Indexed(context, row, rowWidth, destination, destinationStride);
            else
                ExpandRow8Gray(row, rowWidth, destination, destinationStride);
            return;
        case 3u:
            ExpandRow8Indexed(context, row, rowWidth, destination, destinationStride);
            return;
        case 4u:
            ExpandRow8GrayAlpha(context, row, rowWidth, destination, destinationStride);
            return;
        default:
            ExpandRow8Rgba(context, row, rowWidth, destination, destinationStride);
            return;
        }
    }

    // Для 16-битного цвета сохраняем старшие байты, но ключ прозрачности
    // сравниваем по всем битам исходных отсчётов в сетевом порядке.
    const uint32_t step = 2u * header->channels;
    size_t offset = 0u;
    for (uint32_t pixel = 0u; pixel < rowWidth; ++pixel, offset += destinationStride)
    {
        uint8_t *out = destination + offset;
        switch (header->colorType)
        {
        case 0u:
            out[0] = out[1] = out[2] = row[0];
            out[3] = context->transparencySize >= 2u && memcmp(row, context->transparency, 2u) == 0
                         ? 0u
                         : 255u;
            break;
        case 2u:
            out[0] = row[0];
            out[1] = row[2];
            out[2] = row[4];
            out[3] = context->transparencySize >= 6u && memcmp(row, context->transparency, 6u) == 0
                         ? 0u
                         : 255u;
            break;
        case 4u:
            out[0] = out[1] = out[2] = row[0];
            out[3] = row[2];
            break;
        default:
            out[0] = row[0];
            out[1] = row[2];
            out[2] = row[4];
            out[3] = row[6];
            break;
        }
        row += step;
    }
}

static ImageStatus DecodePass(const DecodeContext *context, uint8_t *raw, uint32_t passWidth,
                              uint32_t passHeight, uint32_t xOrigin, uint32_t yOrigin,
                              uint32_t xStep, uint32_t yStep, uint8_t *pixels)
{
    const PngHeader *header = context->header;
    const uint32_t rowBytes = ScanlineBytes(header, passWidth);
    const bool direct = header->colorType == 6u && header->bitDepth == 8u && xStep == 1u;
    uint8_t *previous = NULL;

    for (uint32_t row = 0; row < passHeight; ++row)
    {
        uint8_t *line = raw + (size_t)row * (rowBytes + 1u);
        uint32_t filterType = line[0];
        uint8_t *data = line + 1u;
        if (filterType && !Unfilter(data, previous, rowBytes, header->filterUnit, filterType))
            return IMAGE_CORRUPT;

        uint32_t targetRow = yOrigin + row * yStep;
        uint8_t *destination = pixels + ((size_t)targetRow * header->width + xOrigin) * 4u;
        if (direct)
        {
            // Упакованный RGBA8 уже готов. Копии постоянного размера
            // компилятор встраивает и в сборках без системной CRT.
            size_t i = 0u;
            for (; i + 64u <= rowBytes; i += 64u)
                memcpy(destination + i, data + i, 64u);
            if (i < rowBytes)
                memcpy(destination + i, data + i, rowBytes - i);
        }
        else
            ExpandRow(context, data, passWidth, destination, xStep * 4u);
        previous = data;
    }
    return IMAGE_OK;
}

ImageStatus PngDecode(const void *bytes, uint32_t sizeBytes, const ImageInfo *info, void *pixels,
                      uint32_t pixelBytes, void *scratch, uint32_t scratchBytes)
{
    if (bytes == NULL || info == NULL || pixels == NULL || scratch == NULL)
        return IMAGE_INVALID_ARGUMENT;
    if (pixelBytes < info->pixelBytes || scratchBytes < info->scratchBytes)
        return IMAGE_BUFFER_TOO_SMALL;

    const uint8_t *file = (const uint8_t *)bytes;
    PngHeader header;
    ImageStatus status = ParseHeader(file, sizeBytes, &header);
    if (status != IMAGE_OK) return status;
    if (header.width != info->width || header.height != info->height)
        return IMAGE_INVALID_ARGUMENT;

    // Список отрезков живёт в начале рабочего буфера: он короткий, а
    // выравнивание у него строже, чем у байтов потока.
    InflateSegment *segments = (InflateSegment *)scratch;
    ChunkScan scan;
    status = ScanChunks(file, sizeBytes, &scan, segments,
                        scratchBytes / (uint32_t)sizeof(InflateSegment));
    if (status != IMAGE_OK) return status;

    // Раскладка рабочего буфера: отрезки IDAT, затем таблицы быстрого
    // разбора, затем распакованный поток. Размер последнего обязан
    // совпасть с посчитанным по заголовку, поэтому таблицы идут до него.
    uint32_t segmentBytes = scan.idatCount * (uint32_t)sizeof(InflateSegment);
    uint32_t workBytes = (uint32_t)sizeof(InflateWork);
    if (info->scratchBytes < segmentBytes + workBytes) return IMAGE_BUFFER_TOO_SMALL;
    uint8_t *work = (uint8_t *)scratch + segmentBytes;
    uint8_t *raw = work + workBytes;
    uint32_t rawBytes = info->scratchBytes - segmentBytes - workBytes;

    uint32_t written = 0u;
    status = InflateZlib(segments, scan.idatCount, raw, rawBytes, work, workBytes, &written);
    if (status != IMAGE_OK) return status;
    if (written != rawBytes) return IMAGE_CORRUPT;

    DecodeContext context = {
        .header = &header,
        .colors = work,
        .transparency = scan.transparencySize != 0u ? file + scan.transparencyOffset : NULL,
        .transparencySize = scan.transparencySize,
    };
    if (header.colorType == 3u && scan.paletteSize == 0u)
        return IMAGE_CORRUPT;
    if (header.bitDepth < 8u || header.colorType == 3u ||
        (header.colorType == 0u && header.bitDepth == 8u && context.transparencySize >= 2u))
    {
        _Static_assert(sizeof(InflateWork) >= 256u * sizeof(uint32_t),
                       "PNG colors fit in inflate workspace");
        PrepareColors(&context, work, file + scan.paletteOffset, scan.paletteSize / 3u);
    }

    uint8_t *output = (uint8_t *)pixels;
    if (!header.interlaced)
    {
        return DecodePass(&context, raw, header.width, header.height, 0u, 0u, 1u, 1u, output);
    }

    uint8_t *cursor = raw;
    for (uint32_t pass = 0; pass < 7u; ++pass)
    {
        const Adam7Pass *layout = &ADAM7[pass];
        if (header.width <= layout->xOrigin || header.height <= layout->yOrigin) continue;
        uint32_t passWidth = (header.width - layout->xOrigin + layout->xStep - 1u) / layout->xStep;
        uint32_t passHeight =
            (header.height - layout->yOrigin + layout->yStep - 1u) / layout->yStep;

        status = DecodePass(&context, cursor, passWidth, passHeight, layout->xOrigin,
                            layout->yOrigin, layout->xStep, layout->yStep, output);
        if (status != IMAGE_OK) return status;
        cursor += (size_t)passHeight * (ScanlineBytes(&header, passWidth) + 1u);
    }
    return IMAGE_OK;
}
