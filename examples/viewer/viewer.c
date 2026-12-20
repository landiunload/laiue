// Просмотрщик картинок на laiue: PNG, JPEG и GIF с анимацией, листание,
// масштаб колесом, клавишами и щипком, перетаскивание и поворот. Окно,
// ввод, графика и интерфейс — модули, которые программа грузит по имени,
// поэтому этот файл без изменений работает под Windows, Linux и Android.
//
//   laiue_viewer [каталог или файл] [--smoke]
//
// Клавиши: ←/→ — соседняя картинка, Home/End — первая и последняя,
// +/− и колесо — масштаб, 0 — вписать, 1 — один к одному, R — поворот,
// F — во весь экран, Esc — выход. На экране: касание у края листает,
// касание посередине прячет подпись, двойное касание переключает
// «вписать» и «один к одному», двумя пальцами картинку двигают и
// масштабируют.

#include "graphics/graphics_device_service.h"
#include "input/input_service.h"
#include "media/gif_decode.h"
#include "media/image.h"
#include "mod/module_host.h"
#include "platform/system.h"
#include "platform/window_service.h"
#include "ui/ui_service.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Сторона текстуры: всё крупнее уменьшается при загрузке. На телефоне
// предел ниже — там это ещё и экономия памяти. Картинка больше READ_AHEAD_BYTES
// не читается заранее: памяти она займёт много, а открыть её могут и не захотеть.
#if defined(__ANDROID__)
#define MAX_SIDE 4096u
#define READ_AHEAD_BYTES (UINT32_C(256) << 20)
#else
#define MAX_SIDE 8192u
#define READ_AHEAD_BYTES (UINT32_C(1) << 30)
#endif
#define MAX_FILE_BYTES (UINT64_C(512) << 20)
#define MAX_FILES 65536u
#define DOUBLE_CLICK_SECONDS 0.35
#define CLICK_SLOP 12.0f
#define NAME_BYTES (LAIUE_PLATFORM_PATH_CAPACITY * 3u)
#define CAPTION_BYTES 768u
// Сколько кадров графике нужно, чтобы отдать удалённую текстуру и память,
// через которую новая шла на видеокарту.
#define RELEASE_FRAMES 4u
// Устройство после сброса драйвера возвращается не сразу: просмотрщик пробует
// создать его столько раз, с такой паузой.
#define RESTART_TRIES 40u
#define RESTART_PAUSE_SECONDS 0.25

typedef struct Files
{
    char *text;        // имена в UTF-8 подряд, каждое с нулём в конце
    uint32_t *offsets; // начало каждого имени в text
    uint32_t count, capacity, textBytes, textCapacity;
} Files;

typedef struct Picture
{
    LaiueGraphicsHandle texture;
    uint32_t width, height;             // размер текстуры
    uint32_t sourceWidth, sourceHeight; // размер в файле
    // Анимация: файл, её поток и холст с текущим кадром. Кадры распаковываются по мере
    // показа, поэтому память не зависит от длины GIF. У неподвижной картинки их нет.
    uint8_t *file;
    void *stream;
    uint8_t *canvas;
    uint32_t frame, frameDelay;
    double frameStart;
} Picture;

// Картинка в памяти: всё, что делается без видеокарты.
typedef struct LoadedPicture
{
    uint32_t index;
    ImageStatus status;
    ImageInfo info;
    uint8_t *pixels;           // картинка в размере файла, у анимации первый кадр
    uint8_t *file;             // файл анимации
    void *stream;              // её поток
    uint32_t frameDelay;       // сколько показывать первый кадр, мс
    uint8_t *reduced;          // первый кадр, уменьшенный до MAX_SIDE
    uint8_t *chain;            // mip-уровни от второго, один за другим
    bool outOfMemory;
    uint32_t width, height;    // размер текстуры
    wchar_t path[LAIUE_PLATFORM_PATH_CAPACITY];
} LoadedPicture;

typedef struct Viewer Viewer;

// Поток чтения: первую картинку он читает, пока драйвер создаёт устройство, а
// дальше соседнюю, заранее. Чтение — три четверти времени перелистывания, и
// видеокарта ему не нужна.
typedef struct Reader
{
    Viewer *viewer;
    PlatformThread thread;
    LoadedPicture loaded;
    bool running;  // поток запущен, и его ещё не дождались
    bool holding;  // loaded занято: читается или ждёт, когда его заберут
    bool ahead;    // читается заранее, а не по запросу
    volatile uint32_t done;
} Reader;

// Всё, от чего зависит изображение: кадр рисуется, только когда это изменилось.
typedef struct View
{
    float scale, centerX, centerY;
    int32_t width, height;
    uint32_t turns, hideBar, current, frame;
} View;

struct Viewer
{
    LaiueModuleHost *host;
    const LaiueWindowServiceV1 *windows;
    uint32_t windowBytes;
    const LaiueInputServiceV1 *inputs;
    uint32_t inputBytes;
    const LaiueGraphicsDeviceServiceV2 *graphics;
    uint32_t graphicsBytes;
    const LaiueUiServiceV1 *ui;
    uint32_t uiBytes;
    Window *window;
    Input *input;
    LaiueGraphicsDeviceV2 *device;
    void *uiContext;
    LaiueGraphicsHandle vertices, indices, sampler;
    Picture picture;
    Reader reader;
    Files files;
    uint32_t current;
    bool forward; // куда листают: туда же читается следующая картинка
    bool deferrable; // модуль окна умеет ждать событий
    uint32_t restartTries; // столько раз новое устройство не создалось
    wchar_t directory[LAIUE_PLATFORM_PATH_CAPACITY];
    char caption[CAPTION_BYTES];
    // Вид: масштаб в пикселях экрана на пиксель картинки, точка повёрнутой
    // картинки в центре окна и поворот в четвертях оборота по часовой.
    float scale, centerX, centerY;
    uint32_t turns;
    bool fitted, shapeChanged, hideBar, pressed, smoke, failed;
    float pressX, pressY, travel, clickX, clickY;
    double lastTime, clickTime;
    int32_t width, height;
    const uint8_t *atlas; // атлас шрифта, который уже у графики
    uint32_t frames;
    View drawn;          // что на экране
    uint32_t framesLeft; // столько кадров ещё нарисовать
    LaiueUiQuadV1 quads[LAIUE_GRAPHICS_UI_MAX_QUADS];
};

static bool Has(uint32_t actual, uint32_t declared, size_t offset, size_t bytes)
{
    return offset + bytes <= actual && offset + bytes <= declared;
}

static float Absolute(float value)
{
    return value < 0.0f ? -value : value;
}

static uint32_t Length(const char *text)
{
    uint32_t length = 0u;
    while (text[length] != '\0')
        ++length;
    return length;
}

static void Append(char *out, uint32_t capacity, const char *text)
{
    uint32_t length = Length(out);
    while (*text != '\0' && length + 1u < capacity)
        out[length++] = *text++;
    out[length] = '\0';
}

static void AppendNumber(char *out, uint32_t capacity, uint32_t value)
{
    char digits[11];
    uint32_t count = 0u;
    do
    {
        digits[count++] = (char)('0' + value % 10u);
        value /= 10u;
    } while (value != 0u);
    char text[12];
    for (uint32_t index = 0u; index < count; ++index)
        text[index] = digits[count - 1u - index];
    text[count] = '\0';
    Append(out, capacity, text);
}

static bool Equal(const char *a, const char *b)
{
    while (*a != '\0' && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static char Lower(char character)
{
    return character >= 'A' && character <= 'Z' ? (char)(character - 'A' + 'a') : character;
}

static bool Digit(char character)
{
    return character >= '0' && character <= '9';
}

// Порядок, в котором файлы ждёт человек: «2» раньше «10», регистр
// латиницы не важен.
static int CompareNames(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0')
    {
        if (Digit(*a) && Digit(*b))
        {
            while (*a == '0')
                ++a;
            while (*b == '0')
                ++b;
            const char *numberA = a;
            const char *numberB = b;
            while (Digit(*a))
                ++a;
            while (Digit(*b))
                ++b;
            if (a - numberA != b - numberB)
                return a - numberA < b - numberB ? -1 : 1;
            for (; numberA != a; ++numberA, ++numberB)
                if (*numberA != *numberB)
                    return *numberA < *numberB ? -1 : 1;
            continue;
        }
        const unsigned char x = (unsigned char)Lower(*a++);
        const unsigned char y = (unsigned char)Lower(*b++);
        if (x != y)
            return x < y ? -1 : 1;
    }
    return *a == *b ? 0 : *a == '\0' ? -1 : 1;
}

static void SiftDown(uint32_t *offsets, const char *text, uint32_t root, uint32_t count)
{
    for (;;)
    {
        uint32_t child = 2u * root + 1u;
        if (child >= count)
            return;
        if (child + 1u < count &&
            CompareNames(text + offsets[child], text + offsets[child + 1u]) < 0)
            ++child;
        if (CompareNames(text + offsets[root], text + offsets[child]) >= 0)
            return;
        const uint32_t swap = offsets[root];
        offsets[root] = offsets[child];
        offsets[child] = swap;
        root = child;
    }
}

static void SortNames(Files *files)
{
    for (uint32_t root = files->count / 2u; root-- > 0u;)
        SiftDown(files->offsets, files->text, root, files->count);
    for (uint32_t end = files->count; end-- > 1u;)
    {
        const uint32_t swap = files->offsets[0];
        files->offsets[0] = files->offsets[end];
        files->offsets[end] = swap;
        SiftDown(files->offsets, files->text, 0u, end);
    }
}

static bool IsPicture(const char *name)
{
    const char *dot = NULL;
    for (const char *at = name; *at != '\0'; ++at)
        if (*at == '.')
            dot = at;
    if (dot == NULL)
        return false;
    char extension[6] = {0};
    for (uint32_t index = 0u; index < 5u && dot[index + 1u] != '\0'; ++index)
        extension[index] = Lower(dot[index + 1u]);
    return Equal(extension, "png") || Equal(extension, "jpg") || Equal(extension, "jpeg") ||
           Equal(extension, "gif");
}

static bool AddName(Files *files, const char *name)
{
    const uint32_t bytes = Length(name) + 1u;
    if (files->count == MAX_FILES)
        return false;
    if (files->count == files->capacity)
    {
        const uint32_t capacity = files->capacity == 0u ? 64u : files->capacity * 2u;
        uint32_t *offsets = (uint32_t *)PlatformReallocate(
            files->offsets, (size_t)capacity * sizeof(*offsets), false);
        if (offsets == NULL)
            return false;
        files->offsets = offsets;
        files->capacity = capacity;
    }
    if (files->textBytes + bytes > files->textCapacity)
    {
        uint32_t capacity = files->textCapacity == 0u ? 4096u : files->textCapacity;
        while (files->textBytes + bytes > capacity)
            capacity *= 2u;
        char *text = (char *)PlatformReallocate(files->text, capacity, false);
        if (text == NULL)
            return false;
        files->text = text;
        files->textCapacity = capacity;
    }
    files->offsets[files->count++] = files->textBytes;
    memcpy(files->text + files->textBytes, name, bytes);
    files->textBytes += bytes;
    return true;
}

static void ListPictures(Viewer *viewer)
{
    PlatformDirectoryIterator iterator;
    if (!PlatformDirectoryOpen(&iterator, viewer->directory))
        return;
    static PlatformDirectoryEntry entry;
    static char name[NAME_BYTES];
    while (PlatformDirectoryNext(&iterator, &entry))
        if (!entry.isDirectory && PlatformWideToUtf8(entry.name, name, NAME_BYTES, NULL) &&
            IsPicture(name) && !AddName(&viewer->files, name))
            break;
    PlatformDirectoryClose(&iterator);
    SortNames(&viewer->files);
}

static const char *FileName(const Viewer *viewer, uint32_t index)
{
    return viewer->files.text + viewer->files.offsets[index];
}

static bool FilePath(const Viewer *viewer, uint32_t index, wchar_t *path)
{
    uint32_t length = 0u;
    while (viewer->directory[length] != L'\0')
        ++length;
    if (length + 2u >= LAIUE_PLATFORM_PATH_CAPACITY)
        return false;
    memcpy(path, viewer->directory, length * sizeof(wchar_t));
    path[length++] = L'/';
    const char *name = FileName(viewer, index);
    return PlatformUtf8ToWide(name, Length(name), path + length,
                              LAIUE_PLATFORM_PATH_CAPACITY - length, NULL);
}

// Стороны картинки на экране, с учётом поворота.
static void Turned(const Viewer *viewer, float *width, float *height)
{
    const bool sideways = (viewer->turns & 1u) != 0u;
    *width = (float)(sideways ? viewer->picture.sourceHeight : viewer->picture.sourceWidth);
    *height = (float)(sideways ? viewer->picture.sourceWidth : viewer->picture.sourceHeight);
}

static float ClampCenter(float center, float side, float half)
{
    if (side <= 2.0f * half)
        return side * 0.5f;
    return center < half ? half : center > side - half ? side - half : center;
}

// Картинка не уезжает с экрана: меньшая окна стоит по центру, большая
// закрывает его до края.
static void Clamp(Viewer *viewer)
{
    float width = 0.0f;
    float height = 0.0f;
    Turned(viewer, &width, &height);
    viewer->centerX =
        ClampCenter(viewer->centerX, width, (float)viewer->width * 0.5f / viewer->scale);
    viewer->centerY =
        ClampCenter(viewer->centerY, height, (float)viewer->height * 0.5f / viewer->scale);
}

// Вписывает картинку в окно, но не растягивает маленькую: мелкий рисунок
// честнее показать один к одному.
static void Fit(Viewer *viewer)
{
    float width = 0.0f;
    float height = 0.0f;
    Turned(viewer, &width, &height);
    viewer->scale = 1.0f;
    if (width > 0.0f && height > 0.0f && viewer->width > 0 && viewer->height > 0)
    {
        const float horizontal = (float)viewer->width / width;
        const float vertical = (float)viewer->height / height;
        const float fit = horizontal < vertical ? horizontal : vertical;
        viewer->scale = fit < 1.0f ? fit : 1.0f;
    }
    viewer->centerX = width * 0.5f;
    viewer->centerY = height * 0.5f;
    viewer->fitted = true;
}

// Меняет масштаб так, что точка картинки под (x, y) остаётся на месте.
static void Zoom(Viewer *viewer, float factor, float x, float y)
{
    float scale = viewer->scale * factor;
    scale = scale < 0.01f ? 0.01f : scale > 64.0f ? 64.0f : scale;
    const float offsetX = x - (float)viewer->width * 0.5f;
    const float offsetY = y - (float)viewer->height * 0.5f;
    viewer->centerX += offsetX / viewer->scale - offsetX / scale;
    viewer->centerY += offsetY / viewer->scale - offsetY / scale;
    viewer->scale = scale;
    viewer->fitted = false;
    Clamp(viewer);
}

static void Pan(Viewer *viewer, float x, float y)
{
    viewer->centerX -= x / viewer->scale;
    viewer->centerY -= y / viewer->scale;
    viewer->fitted = false;
    Clamp(viewer);
}

static void Turn(Viewer *viewer)
{
    float width = 0.0f;
    float height = 0.0f;
    Turned(viewer, &width, &height);
    const float x = viewer->centerX;
    viewer->centerX = height - viewer->centerY;
    viewer->centerY = x;
    viewer->turns = (viewer->turns + 1u) & 3u;
    viewer->shapeChanged = true;
    if (viewer->fitted)
        Fit(viewer);
    else
        Clamp(viewer);
}

static void ReleasePicture(Viewer *viewer)
{
    if (viewer->picture.texture != 0u && viewer->device != NULL)
    {
        viewer->device->destroyHandle(viewer->device, viewer->picture.texture);
        viewer->framesLeft = RELEASE_FRAMES;
    }
    PlatformFree(viewer->picture.file);
    PlatformFree(viewer->picture.stream);
    PlatformFree(viewer->picture.canvas);
    memset(&viewer->picture, 0, sizeof(viewer->picture));
}

static uint32_t MipLevels(uint32_t width, uint32_t height)
{
    uint32_t levels = 1u;
    while (((width | height) >> levels) != 0u)
        ++levels;
    return levels;
}

static size_t MipBytes(uint32_t width, uint32_t height, uint32_t mip)
{
    const uint32_t mipWidth = width >> mip;
    const uint32_t mipHeight = height >> mip;
    return (size_t)(mipWidth != 0u ? mipWidth : 1u) * (mipHeight != 0u ? mipHeight : 1u) * 4u;
}

// Уровни от второго один за другим в одном блоке: уменьшенная картинка без
// них рябит. Каждый следующий считается из предыдущего.
static uint8_t *BuildChain(const uint8_t *pixels, uint32_t width, uint32_t height)
{
    const uint32_t levels = MipLevels(width, height);
    size_t bytes = 0u;
    for (uint32_t mip = 1u; mip < levels; ++mip)
        bytes += MipBytes(width, height, mip);
    uint8_t *chain = bytes != 0u ? (uint8_t *)PlatformAllocate(bytes, false) : NULL;
    if (chain == NULL)
        return NULL;
    const uint8_t *source = pixels;
    uint8_t *target = chain;
    uint32_t sourceWidth = width;
    uint32_t sourceHeight = height;
    for (uint32_t mip = 1u; mip < levels; ++mip)
    {
        const uint32_t targetWidth = sourceWidth > 1u ? sourceWidth / 2u : 1u;
        const uint32_t targetHeight = sourceHeight > 1u ? sourceHeight / 2u : 1u;
        ImageResample(source, sourceWidth, sourceHeight, target, targetWidth, targetHeight);
        source = target;
        target += MipBytes(width, height, mip);
        sourceWidth = targetWidth;
        sourceHeight = targetHeight;
    }
    return chain;
}

static bool Upload(Viewer *viewer, const uint8_t *pixels, const uint8_t *chain, uint32_t width,
                   uint32_t height, uint32_t levels)
{
    const LaiueGraphicsTextureDescV1 description = {
        .structSize = sizeof(description),
        .format = LAIUE_GRAPHICS_FORMAT_RGBA8_SRGB,
        .extent = {width, height, 1u},
        .mipLevels = levels,
    };
    LaiueGraphicsHandle texture = 0u;
    if (!viewer->device->createTexture(viewer->device, &description, &texture))
        return false;
    bool uploaded = true;
    const uint8_t *level = pixels;
    for (uint32_t mip = 0u; uploaded && mip < levels; ++mip)
    {
        const size_t bytes = MipBytes(width, height, mip);
        const LaiueGraphicsTextureUploadV1 upload = {
            .structSize = sizeof(upload),
            .texture = texture,
            .data = level,
            .sizeBytes = bytes,
            .mipLevel = mip,
        };
        uploaded = viewer->device->uploadTexture(viewer->device, &upload) != 0u;
        level = mip == 0u ? chain : level + bytes;
    }
    if (!uploaded)
    {
        viewer->device->destroyHandle(viewer->device, texture);
        return false;
    }
    viewer->picture.texture = texture;
    viewer->picture.width = width;
    viewer->picture.height = height;
    viewer->framesLeft = RELEASE_FRAMES;
    return true;
}

static void SetCaption(Viewer *viewer, const char *text, const char *detail)
{
    viewer->caption[0] = '\0';
    Append(viewer->caption, sizeof(viewer->caption), text);
    Append(viewer->caption, sizeof(viewer->caption), detail);
}

// Анимация идёт кадрами из памяти: уменьшенный GIF показывает первый.
static bool Animated(const LoadedPicture *loaded)
{
    return loaded->stream != NULL && loaded->reduced == NULL;
}

// Анимации сейчас нужен только первый кадр, а файл остаётся показу.
static void ReadAnimation(LoadedPicture *loaded, uint8_t *bytes, uint32_t size)
{
    const ImageInfo *info = &loaded->info;
    const uint32_t scratchBytes = GifStreamScratchBytes(info);
    loaded->file = bytes;
    loaded->stream = PlatformAllocate(scratchBytes, false);
    loaded->status = loaded->stream == NULL
                         ? IMAGE_TOO_LARGE
                         : GifStreamOpen(bytes, size, info, loaded->stream, scratchBytes);
    if (loaded->status == IMAGE_OK)
        loaded->status = GifStreamNext(loaded->stream, loaded->pixels, &loaded->frameDelay);
}

// Читает и распаковывает картинку, уменьшает её до MAX_SIDE и строит
// mip-цепочку. Видеокарта здесь не нужна, поэтому всё это идёт и в своём потоке.
static void ReadPicture(const Viewer *viewer, uint32_t index, LoadedPicture *loaded,
                        uint32_t mostPixelBytes)
{
    uint8_t *bytes = NULL;
    uint64_t size = 0u;
    ImageInfo *info = &loaded->info;
    loaded->index = index;
    loaded->status = IMAGE_TRUNCATED;
    if (FilePath(viewer, index, loaded->path) &&
        PlatformReadEntireFile(loaded->path, MAX_FILE_BYTES, &bytes, &size))
        loaded->status = ImageInspect(bytes, (uint32_t)size, info);
    const bool animation = loaded->status == IMAGE_OK && info->frameCount > 1u;
    const uint32_t pixelBytes = animation ? info->frameBytes : info->pixelBytes;
    if (loaded->status == IMAGE_OK && pixelBytes > mostPixelBytes)
        loaded->status = IMAGE_TOO_LARGE;
    if (loaded->status == IMAGE_OK)
    {
        loaded->pixels = (uint8_t *)PlatformAllocate(pixelBytes, false);
        if (loaded->pixels == NULL)
            loaded->status = IMAGE_TOO_LARGE;
    }
    if (loaded->status == IMAGE_OK && animation)
    {
        ReadAnimation(loaded, bytes, (uint32_t)size);
        bytes = NULL;
    }
    else if (loaded->status == IMAGE_OK)
    {
        void *scratch =
            info->scratchBytes != 0u ? PlatformAllocate(info->scratchBytes, false) : NULL;
        loaded->status = info->scratchBytes != 0u && scratch == NULL
                             ? IMAGE_TOO_LARGE
                             : ImageDecode(bytes, (uint32_t)size, info, loaded->pixels,
                                           info->pixelBytes, scratch, info->scratchBytes);
        PlatformFree(scratch);
    }
    PlatformFree(bytes);
    if (loaded->status != IMAGE_OK)
        return;

    loaded->width = info->width;
    loaded->height = info->height;
    if (info->width > MAX_SIDE || info->height > MAX_SIDE)
    {
        const uint64_t longer = info->width > info->height ? info->width : info->height;
        const uint32_t width = (uint32_t)((uint64_t)info->width * MAX_SIDE / longer);
        const uint32_t height = (uint32_t)((uint64_t)info->height * MAX_SIDE / longer);
        loaded->width = width == 0u ? 1u : width;
        loaded->height = height == 0u ? 1u : height;
        loaded->reduced =
            (uint8_t *)PlatformAllocate((size_t)loaded->width * loaded->height * 4u, false);
        loaded->outOfMemory = loaded->reduced == NULL;
        if (loaded->outOfMemory)
            return;
        ImageResample(loaded->pixels, info->width, info->height, loaded->reduced, loaded->width,
                      loaded->height);
        PlatformFree(loaded->pixels);
        loaded->pixels = NULL;
    }
    if (!Animated(loaded) && MipLevels(loaded->width, loaded->height) > 1u)
    {
        const uint8_t *first = loaded->reduced != NULL ? loaded->reduced : loaded->pixels;
        loaded->chain = BuildChain(first, loaded->width, loaded->height);
        loaded->outOfMemory = loaded->chain == NULL;
    }
}

static uint32_t ReadInThread(void *context)
{
    Reader *reader = (Reader *)context;
    ReadPicture(reader->viewer, reader->loaded.index, &reader->loaded,
                reader->ahead ? READ_AHEAD_BYTES : UINT32_MAX);
    PlatformAtomicStoreU32Release(&reader->done, 1u);
    // Прочитанное зря ждёт кадра, который его отдаст и прочитает нужное.
    if (reader->ahead && reader->viewer->deferrable)
        reader->viewer->windows->wakeFrame(reader->viewer->window);
    return 0u;
}

static bool StartReading(Viewer *viewer, uint32_t index, bool ahead)
{
    Reader *reader = &viewer->reader;
    memset(&reader->loaded, 0, sizeof(reader->loaded));
    reader->viewer = viewer;
    reader->loaded.index = index;
    reader->ahead = ahead;
    PlatformAtomicStoreU32Release(&reader->done, 0u);
    reader->running = PlatformThreadStart(&reader->thread, ReadInThread, reader);
    reader->holding = reader->running;
    return reader->running;
}

static void FinishReading(Reader *reader)
{
    if (reader->running)
        PlatformThreadJoin(&reader->thread);
    reader->running = false;
}

static void FreeAnimation(LoadedPicture *loaded)
{
    PlatformFree(loaded->pixels);
    PlatformFree(loaded->file);
    PlatformFree(loaded->stream);
}

static void DropRead(Reader *reader)
{
    FinishReading(reader);
    if (!reader->holding)
        return;
    FreeAnimation(&reader->loaded);
    PlatformFree(reader->loaded.reduced);
    PlatformFree(reader->loaded.chain);
    reader->holding = false;
}

// Отдаёт прочитанную картинку видеокарте и забирает её память. Кадры GIF
// остаются в памяти для анимации.
static bool ShowLoaded(Viewer *viewer, LoadedPicture *loaded)
{
    const uint32_t index = loaded->index;
    const ImageInfo *info = &loaded->info;
    viewer->current = index;
    viewer->turns = 0u;
    viewer->shapeChanged = true;
    if (loaded->status != IMAGE_OK)
    {
        FreeAnimation(loaded);
        SetCaption(viewer, FileName(viewer, index), " - ");
        Append(viewer->caption, sizeof(viewer->caption), ImageStatusText(loaded->status));
        return false;
    }

    const bool animated = Animated(loaded);
    const uint8_t *first = loaded->reduced != NULL ? loaded->reduced : loaded->pixels;
    const bool uploaded =
        !loaded->outOfMemory &&
        Upload(viewer, first, loaded->chain, loaded->width, loaded->height,
               animated ? 1u : MipLevels(loaded->width, loaded->height));
    PlatformFree(loaded->reduced);
    PlatformFree(loaded->chain);
    if (uploaded && animated)
    {
        viewer->picture.file = loaded->file;
        viewer->picture.stream = loaded->stream;
        viewer->picture.canvas = loaded->pixels;
        viewer->picture.frameDelay = loaded->frameDelay;
        viewer->picture.frameStart = PlatformMonotonicSeconds();
    }
    else
    {
        FreeAnimation(loaded);
    }
    if (!uploaded)
    {
        SetCaption(viewer, FileName(viewer, index), " - не хватает памяти");
        return false;
    }
    viewer->picture.sourceWidth = info->width;
    viewer->picture.sourceHeight = info->height;
    SetCaption(viewer, FileName(viewer, index), "");
    Fit(viewer);
    return true;
}

static bool LoadPicture(Viewer *viewer, uint32_t index)
{
    // Прежняя картинка уходит первой: иначе в памяти окажутся сразу обе.
    ReleasePicture(viewer);
    static LoadedPicture loaded;
    memset(&loaded, 0, sizeof(loaded));
    ReadPicture(viewer, index, &loaded, UINT32_MAX);
    return ShowLoaded(viewer, &loaded);
}

// Пустой каталог показывает узор: видно, что окно и графика живы, а
// подпись объясняет, куда положить картинки.
static bool ShowPattern(Viewer *viewer)
{
    enum
    {
        SIDE = 256
    };
    uint8_t *pixels = (uint8_t *)PlatformAllocate((size_t)SIDE * SIDE * 4u, false);
    if (pixels == NULL)
        return false;
    for (size_t y = 0u; y < SIDE; ++y)
        for (size_t x = 0u; x < SIDE; ++x)
        {
            uint8_t *pixel = pixels + 4u * (y * SIDE + x);
            pixel[0] = (uint8_t)x;
            pixel[1] = (uint8_t)y;
            pixel[2] = ((x / 32u) + (y / 32u)) % 2u == 0u ? 224u : 96u;
            pixel[3] = 255u;
        }
    ReleasePicture(viewer);
    uint8_t *chain = BuildChain(pixels, SIDE, SIDE);
    const bool uploaded =
        chain != NULL && Upload(viewer, pixels, chain, SIDE, SIDE, MipLevels(SIDE, SIDE));
    PlatformFree(chain);
    PlatformFree(pixels);
    viewer->picture.sourceWidth = SIDE;
    viewer->picture.sourceHeight = SIDE;
    viewer->shapeChanged = true;
    static char directory[NAME_BYTES];
    if (!PlatformWideToUtf8(viewer->directory, directory, NAME_BYTES, NULL))
        directory[0] = '\0';
    SetCaption(viewer, "Нет картинок PNG, JPEG или GIF в ", directory);
    Fit(viewer);
    return uploaded;
}

// Картинка, которая уже читается, берётся из потока: дождаться его быстрее, чем
// читать её заново. Если заранее прочитать не вышло, обычное чтение объяснит почему.
static void Show(Viewer *viewer, uint32_t index)
{
    if (index >= viewer->files.count || index == viewer->current)
        return;
    viewer->forward = index > viewer->current;
    Reader *reader = &viewer->reader;
    if (reader->holding && reader->loaded.index == index)
    {
        FinishReading(reader);
        if (reader->loaded.status == IMAGE_OK)
        {
            ReleasePicture(viewer);
            (void)ShowLoaded(viewer, &reader->loaded);
            reader->holding = false;
            return;
        }
        DropRead(reader);
    }
    (void)LoadPicture(viewer, index);
}

// Читает заранее картинку, к которой перейдут дальше: следующую в сторону
// листания, а у края списка — соседнюю с другой стороны.
static void ReadAhead(Viewer *viewer)
{
    Reader *reader = &viewer->reader;
    const uint32_t current = viewer->current;
    if (viewer->smoke || viewer->files.count < 2u || current >= viewer->files.count ||
        (reader->running && PlatformAtomicLoadU32Acquire(&reader->done) == 0u))
        return;
    uint32_t next = viewer->forward ? current + 1u : current - 1u;
    if (next >= viewer->files.count)
        next = viewer->forward ? current - 1u : current + 1u;
    if (reader->holding && reader->loaded.index == next)
        return;
    DropRead(reader);
    (void)StartReading(viewer, next, true);
}

// Сколько показывать текущий кадр GIF: кадр без задержки идёт, как в
// браузерах, через 100 мс.
static double FrameSeconds(const Picture *picture)
{
    return (double)(picture->frameDelay < 20u ? 100u : picture->frameDelay) * 0.001;
}

// Кадры GIF сменяются по своим задержкам. Срок считается от прошлого срока, а
// не от момента смены: иначе опоздания копились бы и анимация отставала.
// После долгой паузы она идёт дальше с места, а не догоняет.
static void Animate(Viewer *viewer, double now)
{
    Picture *picture = &viewer->picture;
    if (picture->stream == NULL)
        return;
    const double seconds = FrameSeconds(picture);
    if (now - picture->frameStart < seconds)
        return;
    picture->frameStart =
        now - picture->frameStart < 2.0 * seconds ? picture->frameStart + seconds : now;
    if (GifStreamNext(picture->stream, picture->canvas, &picture->frameDelay) != IMAGE_OK)
        return;
    ++picture->frame;
    const LaiueGraphicsTextureUploadV1 upload = {
        .structSize = sizeof(upload),
        .texture = picture->texture,
        .data = picture->canvas,
        .sizeBytes = (size_t)picture->width * picture->height * 4u,
    };
    (void)viewer->device->uploadTexture(viewer->device, &upload);
}

// Через сколько секунд сменится кадр анимации; у неподвижной картинки срока нет.
static double SecondsToNextFrame(const Picture *picture, double now)
{
    if (picture->stream == NULL)
        return -1.0;
    const double seconds = picture->frameStart + FrameSeconds(picture) - now;
    return seconds > 0.0 ? seconds : 0.0;
}

static bool OpenDevice(Viewer *viewer);
static void CloseDevice(Viewer *viewer);

// Новое устройство вместо потерянного. Текстуры пропали вместе с ним, и картинка
// читается заново.
static void RestartDevice(Viewer *viewer)
{
    if (!OpenDevice(viewer))
    {
        CloseDevice(viewer);
        if (++viewer->restartTries == RESTART_TRIES)
        {
            viewer->failed = true;
            viewer->windows->requestClose(viewer->window);
        }
        else if (viewer->deferrable)
            viewer->windows->deferNextFrame(viewer->window, RESTART_PAUSE_SECONDS);
        return;
    }
    viewer->restartTries = 0u;
    PlatformWriteConsoleUtf8("viewer: graphics restarted\n");
    if (viewer->files.count == 0u)
        (void)ShowPattern(viewer);
    else if (viewer->current < viewer->files.count)
        (void)LoadPicture(viewer, viewer->current);
}

static bool DeviceLost(const Viewer *viewer)
{
    LaiueGraphicsDeviceV2 *device = viewer->device;
    LaiueGraphicsDiagnosticsV2 diagnostics = {.structSize = sizeof(diagnostics)};
    return device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_DIAGNOSTICS_SIZE &&
           device->getDiagnostics != NULL && device->getDiagnostics(device, &diagnostics) != 0u &&
           (diagnostics.flags & LAIUE_GRAPHICS_DIAGNOSTICS_DEVICE_LOST) != 0u;
}

// Кадры подряд здесь только грели бы процессор: окно ещё не готово, или устройство
// потеряно, и следующий кадр начнётся с нового.
static void PauseAfterFailedFrame(Viewer *viewer)
{
    if (DeviceLost(viewer))
    {
        PlatformWriteConsoleUtf8("viewer: the graphics device is lost\n");
        CloseDevice(viewer);
    }
    if (viewer->deferrable)
        viewer->windows->deferNextFrame(viewer->window, RESTART_PAUSE_SECONDS);
}

static void HandleKeys(Viewer *viewer)
{
    const LaiueInputServiceV1 *keys = viewer->inputs;
    Input *input = viewer->input;
    const uint32_t last = viewer->files.count != 0u ? viewer->files.count - 1u : 0u;
    if (keys->consumeKeyPress(input, INPUT_KEY_ESCAPE))
        viewer->windows->requestClose(viewer->window);
    if (keys->consumeKeyPress(input, INPUT_KEY_RIGHT) ||
        keys->consumeKeyPress(input, INPUT_KEY_PAGE_DOWN) ||
        keys->consumeKeyPress(input, INPUT_KEY_SPACE))
        Show(viewer, viewer->current < last ? viewer->current + 1u : last);
    if (keys->consumeKeyPress(input, INPUT_KEY_LEFT) ||
        keys->consumeKeyPress(input, INPUT_KEY_PAGE_UP) ||
        keys->consumeKeyPress(input, INPUT_KEY_BACKSPACE))
        Show(viewer, viewer->current > 0u ? viewer->current - 1u : 0u);
    if (keys->consumeKeyPress(input, INPUT_KEY_HOME))
        Show(viewer, 0u);
    if (keys->consumeKeyPress(input, INPUT_KEY_END))
        Show(viewer, last);
    const float middleX = (float)viewer->width * 0.5f;
    const float middleY = (float)viewer->height * 0.5f;
    if (keys->consumeKeyPress(input, INPUT_KEY_EQUALS))
        Zoom(viewer, 1.25f, middleX, middleY);
    if (keys->consumeKeyPress(input, INPUT_KEY_MINUS))
        Zoom(viewer, 0.8f, middleX, middleY);
    if (keys->consumeKeyPress(input, INPUT_KEY_0))
        Fit(viewer);
    if (keys->consumeKeyPress(input, INPUT_KEY_1))
        Zoom(viewer, 1.0f / viewer->scale, middleX, middleY);
    if (keys->consumeKeyPress(input, INPUT_KEY_R))
        Turn(viewer);
    if (keys->consumeKeyPress(input, INPUT_KEY_F) || keys->consumeKeyPress(input, INPUT_KEY_F11))
        viewer->windows->setFullscreen(viewer->window,
                                       !viewer->windows->isFullscreen(viewer->window));
}

// Щелчок или касание без сдвига: двойное переключает масштаб, одиночное у
// края листает, посередине прячет подпись.
static void Click(Viewer *viewer, double now)
{
    const uint32_t last = viewer->files.count != 0u ? viewer->files.count - 1u : 0u;
    const float distance =
        Absolute(viewer->pressX - viewer->clickX) + Absolute(viewer->pressY - viewer->clickY);
    if (now - viewer->clickTime < DOUBLE_CLICK_SECONDS && distance < 4.0f * CLICK_SLOP)
    {
        if (viewer->fitted)
            Zoom(viewer, 1.0f / viewer->scale, viewer->pressX, viewer->pressY);
        else
            Fit(viewer);
        viewer->clickTime = 0.0;
        return;
    }
    viewer->clickTime = now;
    viewer->clickX = viewer->pressX;
    viewer->clickY = viewer->pressY;
    const float edge = (float)viewer->width * 0.2f;
    if (viewer->pressX < edge)
        Show(viewer, viewer->current > 0u ? viewer->current - 1u : 0u);
    else if (viewer->pressX > (float)viewer->width - edge)
        Show(viewer, viewer->current < last ? viewer->current + 1u : last);
    else
        viewer->hideBar = !viewer->hideBar;
}

static void HandlePointer(Viewer *viewer, double now)
{
    const LaiueInputServiceV1 *keys = viewer->inputs;
    Input *input = viewer->input;
    int32_t cursorX = 0;
    int32_t cursorY = 0;
    viewer->windows->getCursorClientPosition(viewer->window, &cursorX, &cursorY);
    // Каждый щелчок колеса — шаг в 1.25 раза; дробные шаги сенсорной
    // панели плавно делят его.
    const float steps = viewer->windows->consumeMouseWheelSteps(viewer->window);
    const int32_t wholeSteps = (int32_t)steps;
    const float partOfStep = steps - (float)wholeSteps;
    float factor = 1.0f;
    for (int32_t step = 0; step < wholeSteps; ++step)
        factor *= 1.25f;
    for (int32_t step = 0; step > wholeSteps; --step)
        factor *= 0.8f;
    factor *= 1.0f + (partOfStep > 0.0f ? 0.25f : 0.2f) * partOfStep;
    if (factor != 1.0f)
        Zoom(viewer, factor, (float)cursorX, (float)cursorY);

    // Два пальца двигают и масштабируют, один тащит или касается.
    InputGesture gesture;
    if (Has(viewer->inputBytes, keys->structSize, offsetof(LaiueInputServiceV1, getGesture),
            sizeof(keys->getGesture)) &&
        keys->getGesture(input, &gesture))
    {
        Pan(viewer, gesture.panX, gesture.panY);
        Zoom(viewer, gesture.scale, gesture.centerX, gesture.centerY);
        viewer->pressed = false;
        return;
    }
    // Нажатие считается, только если оно в окне: щелчок по заголовку
    // двигает окно, а не листает. Нажатие и отпускание могут прийти за
    // один кадр — это тоже щелчок.
    const bool down = keys->isMouseButtonDown(input, INPUT_MOUSE_BUTTON_LEFT);
    if (!viewer->pressed && keys->wasMouseButtonPressed(input, INPUT_MOUSE_BUTTON_LEFT) &&
        cursorX >= 0 && cursorY >= 0 && cursorX < viewer->width && cursorY < viewer->height)
    {
        viewer->pressed = true;
        viewer->pressX = (float)cursorX;
        viewer->pressY = (float)cursorY;
        viewer->travel = 0.0f;
    }
    int32_t deltaX = 0;
    int32_t deltaY = 0;
    keys->getMouseDelta(input, &deltaX, &deltaY);
    if (viewer->pressed && down)
    {
        Pan(viewer, (float)deltaX, (float)deltaY);
        viewer->travel += Absolute((float)deltaX) + Absolute((float)deltaY);
    }
    if (viewer->pressed && !down)
    {
        viewer->pressed = false;
        if (viewer->travel <= CLICK_SLOP)
            Click(viewer, now);
    }
}

// Геометрия картинки — прямоугольник в её пикселях с углами текстуры,
// сдвинутыми на поворот. Она меняется только с картинкой или поворотом;
// масштаб и сдвиг каждый кадр задаёт сама отрисовка. Загрузка возможна
// только вне кадра.
static bool UpdateShape(Viewer *viewer)
{
    if (!viewer->shapeChanged || viewer->picture.texture == 0u)
        return true;
    float width = 0.0f;
    float height = 0.0f;
    Turned(viewer, &width, &height);
    const float corners[4][2] = {{0.0f, 0.0f}, {width, 0.0f}, {width, height}, {0.0f, height}};
    const float uv[4][2] = {{0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f}};
    LaiueGraphicsVertexV2 vertices[4];
    for (uint32_t corner = 0u; corner < 4u; ++corner)
    {
        const uint32_t source = (corner + 4u - viewer->turns) & 3u;
        vertices[corner] = (LaiueGraphicsVertexV2){
            .position = {corners[corner][0], corners[corner][1], 0.0f},
            .uv = {uv[source][0], uv[source][1]},
            .colorRGBA = 0xffffffffu,
        };
    }
    const LaiueGraphicsBufferUploadV1 upload = {.structSize = sizeof(upload),
                                                .buffer = viewer->vertices,
                                                .data = vertices,
                                                .sizeBytes = sizeof(vertices)};
    viewer->shapeChanged = viewer->device->uploadBuffer(viewer->device, &upload) == 0u;
    return !viewer->shapeChanged;
}

static bool DrawPicture(Viewer *viewer)
{
    if (viewer->picture.texture == 0u)
        return true;
    // Левый верхний угол — в целый пиксель: один к одному картинка резкая.
    const float left =
        (float)(int32_t)((float)viewer->width * 0.5f - viewer->centerX * viewer->scale + 0.5f);
    const float top =
        (float)(int32_t)((float)viewer->height * 0.5f - viewer->centerY * viewer->scale + 0.5f);
    const LaiueGraphicsDrawItemV2 draw = {.structSize = sizeof(draw),
                                          .vertexBuffer = viewer->vertices,
                                          .indexBuffer = viewer->indices,
                                          .indexCount = 6u,
                                          .originRelative = {left, top, 0.5f},
                                          .scale = viewer->scale,
                                          .texture = viewer->picture.texture,
                                          .sampler = viewer->sampler};
    return viewer->device->submit(viewer->device, &draw, 1u) != 0u;
}

// Подпись строится до кадра. Шрифт перепекается на шагах размера окна, и новый
// атлас уходит в графику. Замена атласа ждёт видеокарту, поэтому при изменении
// размера окна она случается только на этих шагах.
static bool PrepareBar(Viewer *viewer, float seconds)
{
    const LaiueUiServiceV1 *ui = viewer->ui;
    if (viewer->uiContext == NULL || viewer->hideBar)
        return true;
    if (!ui->begin(viewer->uiContext, viewer->width, viewer->height, 0.0f, 0.0f, 0u, 0u, 0.0f,
                   seconds))
        return false;
    const uint8_t *atlas = NULL;
    uint32_t atlasWidth = 0u;
    uint32_t atlasHeight = 0u;
    if (!ui->getFontAtlas(viewer->uiContext, &atlas, &atlasWidth, &atlasHeight))
        return false;
    if (atlas != viewer->atlas)
    {
        if (!viewer->device->setUiFontAtlas(viewer->device, atlas, atlasWidth, atlasHeight))
            return false;
        viewer->atlas = atlas;
    }
    static char line[CAPTION_BYTES + 64u];
    line[0] = '\0';
    if (viewer->files.count != 0u)
    {
        AppendNumber(line, sizeof(line), viewer->current + 1u);
        Append(line, sizeof(line), "/");
        AppendNumber(line, sizeof(line), viewer->files.count);
        Append(line, sizeof(line), "   ");
    }
    Append(line, sizeof(line), viewer->caption);
    if (viewer->picture.texture != 0u)
    {
        Append(line, sizeof(line), "   ");
        AppendNumber(line, sizeof(line), viewer->picture.sourceWidth);
        Append(line, sizeof(line), " x ");
        AppendNumber(line, sizeof(line), viewer->picture.sourceHeight);
        Append(line, sizeof(line), "   ");
        AppendNumber(line, sizeof(line), (uint32_t)(viewer->scale * 100.0f + 0.5f));
        Append(line, sizeof(line), "%");
    }
    const float em = ui->textWidthUtf8(viewer->uiContext, "M");
    const float bar = em * 2.4f;
    const float top = (float)viewer->height - bar;
    ui->rect(viewer->uiContext, 0.0f, top, (float)viewer->width, bar, 0.0f, 0xb4141414u);
    ui->textUtf8(viewer->uiContext, em, top + em * 0.5f, 0xffe6e6e6u, line);
    return true;
}

static bool DrawBar(Viewer *viewer)
{
    if (viewer->uiContext == NULL || viewer->hideBar)
        return true;
    uint32_t count = 0u;
    (void)viewer->ui->copyDrawList(viewer->uiContext, viewer->quads, LAIUE_GRAPHICS_UI_MAX_QUADS,
                                   &count);
    return count == 0u || viewer->device->submitUi(viewer->device, viewer->quads, count) != 0u;
}

// Проверка для CI: в центре кадра картинка, а не цвет фона из угла.
static bool FrameShowsPicture(Viewer *viewer)
{
    if (viewer->device->structSize < LAIUE_GRAPHICS_DEVICE_V2_READBACK_SIZE ||
        viewer->device->readbackFrame == NULL)
        return true;
    const size_t bytes = (size_t)viewer->width * (size_t)viewer->height * 4u;
    uint8_t *pixels = (uint8_t *)PlatformAllocate(bytes, false);
    LaiueGraphicsFrameReadbackV2 readback = {
        .structSize = sizeof(readback), .pixels = pixels, .capacityBytes = bytes};
    bool shown = false;
    if (pixels != NULL && viewer->device->readbackFrame(viewer->device, &readback) &&
        readback.width != 0u && readback.height != 0u)
    {
        const uint32_t pitch =
            readback.rowPitchBytes != 0u ? readback.rowPitchBytes : readback.width * 4u;
        const uint8_t *center =
            pixels + (size_t)(readback.height / 2u) * pitch + (size_t)(readback.width / 2u) * 4u;
        shown = memcmp(pixels, center, 3u) != 0;
    }
    PlatformFree(pixels);
    return shown;
}

static void Frame(void *context)
{
    Viewer *viewer = (Viewer *)context;
    const double now = PlatformMonotonicSeconds();
    const float seconds = (float)(now - viewer->lastTime);
    viewer->lastTime = now;
    const LaiueWindowServiceV1 *windows = viewer->windows;
    if (viewer->device == NULL)
    {
        RestartDevice(viewer);
        return;
    }
    if (windows->consumeFocusLoss(viewer->window))
        viewer->inputs->resetState(viewer->input);
    const bool onDemand = viewer->deferrable && !viewer->smoke;
    int32_t width = 0;
    int32_t height = 0;
    windows->getClientSize(viewer->window, &width, &height);
    if (windows->consumeResize(viewer->window) && width > 0 && height > 0)
        viewer->graphics->resize(viewer->device, width, height);
    if (width <= 0 || height <= 0)
    {
        // Свёрнутому окну нечего показывать до следующего размера.
        if (onDemand)
            windows->deferNextFrame(viewer->window, -1.0);
        return;
    }
    if (width != viewer->width || height != viewer->height)
    {
        viewer->width = width;
        viewer->height = height;
        if (viewer->fitted)
            Fit(viewer);
        else
            Clamp(viewer);
    }
    HandleKeys(viewer);
    HandlePointer(viewer, now);
    viewer->inputs->endFrame(viewer->input);
    Animate(viewer, now);
    ReadAhead(viewer);

    // Без изменений на экране остаётся прежнее изображение: окно спит до
    // события или до следующего кадра анимации.
    const View view = {.scale = viewer->scale,
                       .centerX = viewer->centerX,
                       .centerY = viewer->centerY,
                       .width = width,
                       .height = height,
                       .turns = viewer->turns,
                       .hideBar = viewer->hideBar ? 1u : 0u,
                       .current = viewer->current,
                       .frame = viewer->picture.frame};
    const bool redraw = onDemand && windows->consumeRedraw(viewer->window);
    if ((redraw || memcmp(&view, &viewer->drawn, sizeof(view)) != 0) && viewer->framesLeft == 0u)
        viewer->framesLeft = 1u;
    viewer->drawn = view;
    if (onDemand && viewer->framesLeft == 0u)
    {
        windows->deferNextFrame(viewer->window, SecondsToNextFrame(&viewer->picture, now));
        return;
    }

    LaiueGraphicsDeviceV2 *device = viewer->device;
    const bool check = viewer->smoke && viewer->frames == 2u;
    if (check && device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_READBACK_REQUEST_SIZE &&
        device->requestFrameReadback != NULL)
        (void)device->requestFrameReadback(device);
    // Камера переводит пиксели окна в координаты отсечения, y — вниз, как
    // на экране.
    const LaiueGraphicsCameraV2 camera = {
        .structSize = sizeof(camera),
        .viewProjection = {2.0f / (float)width, 0.0f, 0.0f, 0.0f, 0.0f, -2.0f / (float)height, 0.0f,
                           0.0f, 0.0f, 0.0f, 1.0f, 0.0f, -1.0f, 1.0f, 0.0f, 1.0f},
    };
    if (!UpdateShape(viewer) || !PrepareBar(viewer, seconds) ||
        !device->setCamera(device, &camera) ||
        !device->beginFrame(device, (uint32_t)width, (uint32_t)height))
    {
        PauseAfterFailedFrame(viewer);
        return;
    }
    const bool drawn = DrawPicture(viewer) && DrawBar(viewer);
    if (!device->endFrame(device) || !drawn)
    {
        if (DeviceLost(viewer))
        {
            PauseAfterFailedFrame(viewer);
            return;
        }
        viewer->failed = true;
        windows->requestClose(viewer->window);
        return;
    }
    ++viewer->frames;
    if (viewer->framesLeft != 0u)
        --viewer->framesLeft;
    if (check)
    {
        viewer->failed = !FrameShowsPicture(viewer);
        PlatformWriteConsoleUtf8(viewer->failed ? "viewer: the frame is empty\n"
                                                : "viewer: the picture is on screen\n");
        // Перед выходом окно проходит ожидание: так оно работает и в CI.
        if (viewer->deferrable)
            windows->deferNextFrame(viewer->window, 0.01);
        else
            windows->requestClose(viewer->window);
    }
    else if (viewer->smoke && viewer->frames > 3u)
    {
        windows->requestClose(viewer->window);
    }
}

// Поверхность окна на Android исчезает в фоне и возвращается новой:
// графика отдаёт старую и строит цепочку кадров на новой.
static void SurfaceChanged(void *context, bool available)
{
    Viewer *viewer = (Viewer *)context;
    LaiueGraphicsDeviceV2 *device = viewer->device;
    if (device == NULL || device->structSize < LAIUE_GRAPHICS_DEVICE_V2_NATIVE_WINDOW_SIZE ||
        device->setNativeWindow == NULL)
        return;
    int32_t width = 0;
    int32_t height = 0;
    viewer->windows->getClientSize(viewer->window, &width, &height);
    void *native = available ? viewer->windows->getNativeHandle(viewer->window) : NULL;
    (void)device->setNativeWindow(device, native, width, height);
    PlatformWriteConsoleUtf8(available ? "viewer: the surface is back\n"
                                       : "viewer: the surface is gone\n");
}

static bool CreateResources(Viewer *viewer)
{
    LaiueGraphicsDeviceV2 *device = viewer->device;
    if (device->structSize <
        offsetof(LaiueGraphicsDeviceV2, uploadTexture) + sizeof(device->uploadTexture))
        return false;
    const LaiueGraphicsBufferDescV1 vertices = {.structSize = sizeof(vertices),
                                                .usageFlags = LAIUE_GRAPHICS_BUFFER_USAGE_VERTEX,
                                                .sizeBytes = 4u * sizeof(LaiueGraphicsVertexV2)};
    const LaiueGraphicsBufferDescV1 indices = {.structSize = sizeof(indices),
                                               .usageFlags = LAIUE_GRAPHICS_BUFFER_USAGE_INDEX,
                                               .sizeBytes = 6u * sizeof(uint32_t)};
    const LaiueGraphicsSamplerDescV1 sampler = {.structSize = sizeof(sampler),
                                                .minFilter = LAIUE_GRAPHICS_FILTER_LINEAR,
                                                .magFilter = LAIUE_GRAPHICS_FILTER_LINEAR,
                                                .addressModeU = LAIUE_GRAPHICS_ADDRESS_CLAMP,
                                                .addressModeV = LAIUE_GRAPHICS_ADDRESS_CLAMP,
                                                .addressModeW = LAIUE_GRAPHICS_ADDRESS_CLAMP};
    if (!device->createBuffer(device, &vertices, &viewer->vertices) ||
        !device->createBuffer(device, &indices, &viewer->indices) ||
        !device->createSampler(device, &sampler, &viewer->sampler))
        return false;
    static const uint32_t quad[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    const LaiueGraphicsBufferUploadV1 upload = {.structSize = sizeof(upload),
                                                .buffer = viewer->indices,
                                                .data = quad,
                                                .sizeBytes = sizeof(quad)};
    if (!device->uploadBuffer(device, &upload))
        return false;
    if (device->structSize >= LAIUE_GRAPHICS_DEVICE_V2_CLEAR_COLOR_SIZE &&
        device->setClearColor != NULL)
    {
        // Цвет в линейном пространстве; на экране это #141417.
        const float background[3] = {0.0070f, 0.0070f, 0.0080f};
        (void)device->setClearColor(device, background);
    }
    return true;
}

// Каталог из аргумента, а без него — общий каталог файлов приложения на
// Android и текущий на остальных системах. Файл в аргументе открывается
// сам, а листаются соседи по его каталогу.
static bool ChooseDirectory(Viewer *viewer, const char *argument, char *selected)
{
    static char text[NAME_BYTES];
    selected[0] = '\0';
    text[0] = '\0';
    if (argument != NULL)
        Append(text, NAME_BYTES, argument);
    else if (PlatformGetEnvironmentUtf8("LAIUE_ANDROID_EXTERNAL_DATA", text, NAME_BYTES) == 0u)
        Append(text, NAME_BYTES, ".");
    if (!PlatformUtf8ToWide(text, Length(text), viewer->directory, LAIUE_PLATFORM_PATH_CAPACITY,
                            NULL))
        return false;
    PlatformPathInformation information;
    if (!PlatformGetPathInformation(viewer->directory, &information) || !information.exists ||
        information.isDirectory)
        return true;
    uint32_t cut = Length(text);
    while (cut > 0u && text[cut - 1u] != '/' && text[cut - 1u] != '\\')
        --cut;
    Append(selected, NAME_BYTES, text + cut);
    if (cut == 0u)
    {
        text[0] = '\0';
        Append(text, NAME_BYTES, ".");
    }
    else
    {
        // Корень «/» остаётся собой, у остальных отрезается разделитель.
        text[cut > 1u ? cut - 1u : cut] = '\0';
    }
    return PlatformUtf8ToWide(text, Length(text), viewer->directory, LAIUE_PLATFORM_PATH_CAPACITY,
                              NULL);
}

// Модули грузятся по имени, а модуль, которого нет рядом с программой,
// просто пропускается. Обязательны только окно, ввод и графика.
static bool LoadModules(Viewer *viewer, const char *provider, const char *providerId)
{
    LaiueModuleHostConfigV1 config;
    LaiueModuleHostConfigInitialize(&config);
    LaiueModuleDiagnostic diagnostic = {0};
    viewer->host = LaiueModuleHostCreate(&config, &diagnostic);
    if (viewer->host == NULL)
        return false;
    const char *names[] = {"window", "input", "ui", provider};
    const LaiueModuleProviderSelectionV1 selection = {.structSize = sizeof(selection),
                                                      .serviceName =
                                                          LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2,
                                                      .moduleId = providerId};
    const LaiueModuleNamedProfileV1 profile = {.structSize = sizeof(profile),
                                               .flags = LAIUE_MODULE_PROFILE_ALLOW_PARTIAL,
                                               .names = names,
                                               .nameCount = 4u,
                                               .providerSelections = &selection,
                                               .providerSelectionCount = 1u};
    const LaiueModuleStatus status =
        LaiueModuleHostLoadNamedProfileV1(viewer->host, &profile, NULL, &diagnostic);
    if (status != LAIUE_MODULE_OK && status != LAIUE_MODULE_PARTIAL)
        return false;
    viewer->windows = (const LaiueWindowServiceV1 *)LaiueModuleHostQueryService(
        viewer->host, LAIUE_WINDOW_SERVICE_NAME, 1u, LAIUE_WINDOW_SERVICE_V1_LEGACY_SIZE, NULL,
        &viewer->windowBytes);
    viewer->inputs = (const LaiueInputServiceV1 *)LaiueModuleHostQueryService(
        viewer->host, LAIUE_INPUT_SERVICE_NAME, 1u, LAIUE_INPUT_SERVICE_V1_LEGACY_SIZE, NULL,
        &viewer->inputBytes);
    viewer->graphics = (const LaiueGraphicsDeviceServiceV2 *)LaiueModuleHostQueryService(
        viewer->host, LAIUE_GRAPHICS_DEVICE_SERVICE_NAME_V2, 2u,
        LAIUE_GRAPHICS_DEVICE_SERVICE_V2_LEGACY_SIZE, NULL, &viewer->graphicsBytes);
    viewer->ui = (const LaiueUiServiceV1 *)LaiueModuleHostQueryService(
        viewer->host, LAIUE_UI_SERVICE_NAME, 1u, LAIUE_UI_SERVICE_V1_LEGACY_SIZE, NULL,
        &viewer->uiBytes);
    return viewer->windows != NULL && viewer->inputs != NULL && viewer->graphics != NULL;
}

static void CloseDevice(Viewer *viewer)
{
    ReleasePicture(viewer);
    if (viewer->device != NULL)
    {
        viewer->device->destroyHandle(viewer->device, viewer->sampler);
        viewer->device->destroyHandle(viewer->device, viewer->indices);
        viewer->device->destroyHandle(viewer->device, viewer->vertices);
        viewer->graphics->destroyDevice(viewer->device);
    }
    viewer->device = NULL;
    viewer->vertices = 0u;
    viewer->indices = 0u;
    viewer->sampler = 0u;
    viewer->atlas = NULL;
}

static void Unload(Viewer *viewer)
{
    CloseDevice(viewer);
    if (viewer->uiContext != NULL)
        viewer->ui->contextDestroy(viewer->uiContext);
    if (viewer->input != NULL)
        viewer->inputs->destroy(viewer->input);
    if (viewer->window != NULL)
        viewer->windows->destroy(viewer->window);
    if (viewer->host != NULL)
        LaiueModuleHostDestroy(viewer->host);
    viewer->host = NULL;
    viewer->window = NULL;
    viewer->input = NULL;
    viewer->uiContext = NULL;
}

static void InputFromWindow(void *context, void *raw)
{
    Viewer *viewer = (Viewer *)context;
    viewer->inputs->handleRawInput(viewer->input, raw);
}

static bool OpenDevice(Viewer *viewer)
{
    void *native = viewer->windows->getNativeHandle(viewer->window);
    viewer->windows->getClientSize(viewer->window, &viewer->width, &viewer->height);
    const LaiueGraphicsDeviceServiceV2 *graphics = viewer->graphics;
    const uint32_t created =
        Has(viewer->graphicsBytes, graphics->structSize,
            offsetof(LaiueGraphicsDeviceServiceV2, context), sizeof(graphics->context)) &&
                graphics->createDeviceWithContext != NULL
            ? graphics->createDeviceWithContext(graphics->context, native, viewer->width,
                                                viewer->height, LAIUE_GRAPHICS_BACKEND_AUTO,
                                                &viewer->device)
            : graphics->createDevice(native, viewer->width, viewer->height,
                                     LAIUE_GRAPHICS_BACKEND_AUTO, &viewer->device);
    return created && viewer->device != NULL && CreateResources(viewer);
}

// Окно, ввод, графика и интерфейс поверх загруженных модулей. Без модуля
// интерфейса картинка показывается без подписи.
static bool Open(Viewer *viewer)
{
    const WindowConfiguration configuration = {
        .title = L"laiue viewer", .width = 1280, .height = 800};
    viewer->window = viewer->windows->create(&configuration);
    if (viewer->window == NULL)
        return false;
    void *native = viewer->windows->getNativeHandle(viewer->window);
    viewer->input = viewer->inputs->create(native);
    if (viewer->input == NULL)
        return false;
    viewer->windows->setRawInputCallback(viewer->window, InputFromWindow, viewer);
    if (Has(viewer->windowBytes, viewer->windows->structSize,
            offsetof(LaiueWindowServiceV1, setSurfaceCallback),
            sizeof(viewer->windows->setSurfaceCallback)))
        viewer->windows->setSurfaceCallback(viewer->window, SurfaceChanged, viewer);
    viewer->deferrable =
        Has(viewer->windowBytes, viewer->windows->structSize,
            offsetof(LaiueWindowServiceV1, consumeRedraw), sizeof(viewer->windows->consumeRedraw));
    if (!OpenDevice(viewer))
        return false;
    const LaiueUiServiceV1 *ui = viewer->ui;
    if (ui != NULL)
    {
        const uint32_t made = Has(viewer->uiBytes, ui->structSize,
                                  offsetof(LaiueUiServiceV1, context), sizeof(ui->context)) &&
                                      ui->contextCreateWithContext != NULL
                                  ? ui->contextCreateWithContext(ui->context, &viewer->uiContext)
                                  : ui->contextCreate(&viewer->uiContext);
        if (!made)
            viewer->uiContext = NULL;
    }
    return true;
}

int main(int argumentCount, char **arguments)
{
    static Viewer viewer;
    const char *path = NULL;
    for (int index = 1; index < argumentCount; ++index)
    {
        if (Equal(arguments[index], "--smoke"))
            viewer.smoke = true;
        else
            path = arguments[index];
    }
    static char selected[NAME_BYTES];
    if (!ChooseDirectory(&viewer, path, selected))
    {
        PlatformWriteConsoleUtf8("viewer: the path is not valid UTF-8\n");
        return 2;
    }
    ListPictures(&viewer);
    uint32_t firstIndex = 0u;
    for (uint32_t index = 0u; index < viewer.files.count; ++index)
        if (Equal(FileName(&viewer, index), selected))
            firstIndex = index;

    // Первая картинка читается, пока драйвер создаёт устройство: на это уходит
    // больше времени, чем на распаковку снимка.
    viewer.forward = true;
    const bool reading = viewer.files.count != 0u && StartReading(&viewer, firstIndex, false);

    static const char *const providers[][2] = {
#if defined(LAIUE_USE_RENDER_MODULE)
        {"render", "laiue.graphics"},
#else
        // Под Windows сначала D3D12, затем Vulkan; остальные системы — Vulkan.
#if defined(_WIN32)
        {"graphics_d3d12", "laiue.graphics.d3d12"},
#endif
        {"graphics_vulkan", "laiue.graphics.vulkan"},
#endif
    };
    bool opened = false;
    for (size_t index = 0u; !opened && index < sizeof(providers) / sizeof(providers[0]); ++index)
    {
        opened = LoadModules(&viewer, providers[index][0], providers[index][1]) && Open(&viewer);
        if (!opened)
            Unload(&viewer);
    }
    FinishReading(&viewer.reader);
    bool failed = !opened;
    if (opened)
    {
        viewer.current = UINT32_MAX;
        bool shown = false;
        if (reading)
        {
            shown = ShowLoaded(&viewer, &viewer.reader.loaded);
            viewer.reader.holding = false;
        }
        for (uint32_t index = firstIndex + (reading ? 1u : 0u);
             !shown && index < viewer.files.count; ++index)
            shown = LoadPicture(&viewer, index);
        if (viewer.files.count == 0u)
            shown = ShowPattern(&viewer);
        viewer.lastTime = PlatformMonotonicSeconds();
        LaiueWindowRunGuardedV1(viewer.windows, viewer.windowBytes, viewer.window, Frame, &viewer,
                                4000u);
        failed = viewer.failed || (viewer.smoke && (!shown || viewer.frames < 3u));
    }
    else
    {
        PlatformWriteConsoleUtf8("viewer: no window and graphics modules could start\n");
    }
    DropRead(&viewer.reader);
    Unload(&viewer);
    PlatformFree(viewer.files.offsets);
    PlatformFree(viewer.files.text);
    return failed ? 1 : 0;
}
