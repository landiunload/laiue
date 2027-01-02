// Проверка геометрии панорамы: инварианты прямоугольников и детерминизм
// кеша. Кеш обязан полностью пересчитываться при смене проекции, поля
// зрения или размера окна и переиспользоваться без изменений в остальных
// случаях, поэтому один и тот же набор параметров всегда даёт побайтово
// одинаковое RendererFrameSetup. Это регрессия на «лишний/пропущенный
// пересчёт» — цена ошибки здесь тихо испорченная картинка широкого угла.

#include "scene/panorama.h"
#include "scene/math.h"
#include "scene/camera.h"
#include "test_runtime.h"

#include <stdbool.h>
#include <stdint.h>

static uint32_t panoramaChecks;

static void TestMatrix4Multiply(const float left[16], const float right[16],
                                float out[16])
{
    Matrix4Multiply(left, right, out);
}

static const LaiueSceneMathServiceV1 sceneMath = {
    .structSize = sizeof(LaiueSceneMathServiceV1),
    .abiVersion = LAIUE_SCENE_MATH_SERVICE_ABI_VERSION_1,
    .matrix4Multiply = TestMatrix4Multiply,
};

static void PanoramaExpect(bool condition, const char *name)
{
    ++panoramaChecks;
    if (condition)
    {
        return;
    }
    LaiueTestRuntimeWrite("panorama check failed: ");
    LaiueTestRuntimeWrite(name);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static bool BytesEqual(const void *left, const void *right, uint32_t count)
{
    const unsigned char *a = (const unsigned char *)left;
    const unsigned char *b = (const unsigned char *)right;
    for (uint32_t index = 0u; index < count; ++index)
    {
        if (a[index] != b[index])
        {
            return false;
        }
    }
    return true;
}

static void ClearCache(PanoramaCache *cache)
{
    unsigned char *bytes = (unsigned char *)cache;
    for (uint32_t index = 0u; index < sizeof(*cache); ++index)
    {
        bytes[index] = 0u;
    }
}

static const float VIEW[16] = {
    0.7986355f, 0.0f,      -0.6018150f, 0.0f,
    0.0f,       1.0f,       0.0f,       0.0f,
    0.6018150f, 0.0f,       0.7986355f, 0.0f,
    123.0f,     64.0f,     -250.0f,     1.0f,
};

static void CheckInvariants(const RendererFrameSetup *setup,
    RenderProjection projection, float fov, int32_t width, int32_t height,
    const char *name)
{
    if (!PanoramaIsActive(projection, fov))
    {
        PanoramaExpect(!setup->panorama, name);
        PanoramaExpect(setup->passCount == 1u, name);
        PanoramaExpect(setup->passes[0].rectMinX == 0u, name);
        PanoramaExpect(setup->passes[0].rectMinY == 0u, name);
        PanoramaExpect(setup->passes[0].rectMaxX == (uint32_t)width, name);
        PanoramaExpect(setup->passes[0].rectMaxY == (uint32_t)height, name);
        PanoramaExpect(setup->passes[0].faceIndex == 0u, name);
        return;
    }

    PanoramaExpect(setup->panorama, name);
    PanoramaExpect(setup->passCount >= 1u, name);
    PanoramaExpect(setup->passCount <= RENDERER_MAX_SCENE_PASSES, name);
    PanoramaExpect(setup->faceResolution >= 256u, name);
    PanoramaExpect(setup->faceResolution <= 2048u, name);
    PanoramaExpect((setup->faceResolution & 255u) == 0u, name);
    RendererResolveMapping expected = projection == RENDER_PROJECTION_CYLINDER
        ? RENDERER_RESOLVE_CYLINDER : RENDERER_RESOLVE_FISHEYE;
    PanoramaExpect(setup->resolveMapping == expected, name);
    for (uint32_t slot = 0u; slot < setup->passCount; ++slot)
    {
        const RendererScenePass *pass = &setup->passes[slot];
        PanoramaExpect(pass->faceIndex < 6u, name);
        PanoramaExpect(pass->rectMinX < pass->rectMaxX, name);
        PanoramaExpect(pass->rectMinY < pass->rectMaxY, name);
        PanoramaExpect(pass->rectMaxX <= setup->faceResolution, name);
        PanoramaExpect(pass->rectMaxY <= setup->faceResolution, name);
    }
}

// Один и тот же вызов при уже прогретом кеше не должен ничего менять
// в описании кадра.
static void CheckCacheReuse(RenderProjection projection, float fov,
    int32_t width, int32_t height)
{
    PanoramaCache cache;
    ClearCache(&cache);
    RendererFrameSetup first;
    RendererFrameSetup second;
    PanoramaBuildFrameSetup(&cache, projection, fov, width, height,
        0.05f, 4096.0f, VIEW, &first);
    PanoramaBuildFrameSetup(&cache, projection, fov, width, height,
        0.05f, 4096.0f, VIEW, &second);
    PanoramaExpect(BytesEqual(&first, &second, (uint32_t)sizeof(first)),
        "cache reuse changed the frame setup");
    CheckInvariants(&first, projection, fov, width, height, "reuse");
}

// Полный пересчёт обязан воспроизводиться побайтово после сброса кеша и
// после прохода через другой набор параметров (нет неочищенного состояния).
static void CheckRebuildDeterminism(RenderProjection projection, float fov,
    int32_t width, int32_t height)
{
    PanoramaCache cache;
    ClearCache(&cache);
    RendererFrameSetup reference;
    RendererFrameSetup rebuilt;
    RendererFrameSetup afterOther;

    PanoramaBuildFrameSetup(&cache, projection, fov, width, height,
        0.05f, 4096.0f, VIEW, &reference);
    PanoramaBuildFrameSetup(&cache, RENDER_PROJECTION_FISHEYE, 200.0f,
        640, 480, 0.05f, 4096.0f, VIEW, &afterOther);
    PanoramaBuildFrameSetup(&cache, projection, fov, width, height,
        0.05f, 4096.0f, VIEW, &rebuilt);
    PanoramaExpect(BytesEqual(&reference, &rebuilt, (uint32_t)sizeof(reference)),
        "cache rebuild is not deterministic after other parameters");

    ClearCache(&cache);
    PanoramaBuildFrameSetup(&cache, projection, fov, width, height,
        0.05f, 4096.0f, VIEW, &rebuilt);
    PanoramaExpect(BytesEqual(&reference, &rebuilt, (uint32_t)sizeof(reference)),
        "cleared cache rebuilt different geometry");
}

static void CheckClipPlaneChanges(void)
{
    static const RenderProjection projections[] = {RENDER_PROJECTION_FISHEYE, RENDER_PROJECTION_CYLINDER};
    static const float clips[][2] = {{0.05f, 4096.0f}, {0.5f, 4096.0f}, {0.5f, 512.0f}, {0.05f, 4096.0f}, {1.0f, 10.0f}};
    for (uint32_t p = 0u; p < sizeof(projections) / sizeof(projections[0]); ++p)
    {
        PanoramaCache reused;
        ClearCache(&reused);
        for (uint32_t i = 0u; i < sizeof(clips) / sizeof(clips[0]); ++i)
        {
            PanoramaCache fresh;
            ClearCache(&fresh);
            RendererFrameSetup actual, expected;
            PanoramaBuildFrameSetup(&reused, projections[p], 170.0f, 1920, 1080,
                clips[i][0], clips[i][1], VIEW, &actual);
            PanoramaBuildFrameSetup(&fresh, projections[p], 170.0f, 1920, 1080,
                clips[i][0], clips[i][1], VIEW, &expected);
            PanoramaExpect(BytesEqual(&actual, &expected, (uint32_t)sizeof(actual)),
                "reused panorama cache must respect current clipping planes");
        }
    }
}
static bool NearUnit(float value, float expected)
{
    const float error = value - expected;
    return error > -2e-6f && error < 2e-6f;
}

static void CheckCameraOrientation(void)
{
    // At a half-turn, the direction and view basis must remain unit length.
    const float yaw[] = {0.0f, 1.570796327f, 2.617993878f, 3.141592654f,
                         -2.617993878f, -3.141592654f};
    const float forwardX[] = {0.0f, 1.0f, 0.5f, 0.0f, -0.5f, 0.0f};
    const float forwardY[] = {1.0f, 0.0f, -0.866025404f, -1.0f, -0.866025404f, -1.0f};
    for (uint32_t i = 0u; i < sizeof(yaw) / sizeof(yaw[0]); ++i)
    {
        Camera camera;
        CameraInit(&camera, 0.0, 0.0, 0.0, yaw[i], 0.523598776f);
        float forward[3];
        CameraGetForwardVector(&camera, forward);
        PanoramaExpect(NearUnit(forward[0], forwardX[i] * 0.866025404f) &&
                           NearUnit(forward[1], forwardY[i] * 0.866025404f) &&
                           NearUnit(forward[2], 0.5f),
                       "camera direction remains accurate across yaw quadrants");
        const float eye[3] = {0.0f, 0.0f, 0.0f};
        float view[16];
        CameraGetViewMatrix(&camera, eye, view);
        for (uint32_t first = 0u; first < 3u; ++first)
        {
            for (uint32_t second = first; second < 3u; ++second)
            {
                const float dot = view[first] * view[second] +
                    view[4u + first] * view[4u + second] +
                    view[8u + first] * view[8u + second];
                PanoramaExpect(NearUnit(dot, first == second ? 1.0f : 0.0f),
                               "camera view basis remains orthonormal across yaw quadrants");
            }
        }
    }
}

/* The face masks follow the geometry of the view: narrow views only
 * see +Z, 90-degree horizontal views reach the side seams, square
 * fisheye views also reach the top/bottom seams, and a full turn with
 * adequate vertical coverage reaches all six faces. */
static void CheckFaceSelection(void)
{
    static const struct {
        RenderProjection projection;
        float fov;
        int32_t width, height;
        uint32_t mask;
        bool full;
    } cases[] = {
        {RENDER_PROJECTION_FISHEYE, 1.0f, 1920, 1080, 0x10u, false},
        {RENDER_PROJECTION_FISHEYE, 60.0f, 1920, 1080, 0x10u, false},
        {RENDER_PROJECTION_FISHEYE, 90.0f, 1024, 1024, 0x1fu, false},
        {RENDER_PROJECTION_FISHEYE, 150.0f, 1024, 1024, 0x1fu, false},
        {RENDER_PROJECTION_FISHEYE, 360.0f, 1024, 1024, 0x3fu, true},
        {RENDER_PROJECTION_CYLINDER, 1.0f, 1920, 1080, 0x10u, false},
        {RENDER_PROJECTION_CYLINDER, 90.0f, 1920, 1080, 0x13u, false},
        {RENDER_PROJECTION_CYLINDER, 220.0f, 1920, 1080, 0x1fu, false},
        {RENDER_PROJECTION_CYLINDER, 360.0f, 1024, 1024, 0x3fu, true},
    };
    for (uint32_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        PanoramaCache cache;
        RendererFrameSetup setup;
        ClearCache(&cache);
        PanoramaBuildFrameSetup(&cache, cases[i].projection, cases[i].fov,
            cases[i].width, cases[i].height, 0.05f, 4096.0f, VIEW, &setup);
        uint32_t mask = 0u;
        for (uint32_t slot = 0u; slot < setup.passCount; ++slot)
        {
            const RendererScenePass *pass = &setup.passes[slot];
            PanoramaExpect(pass->faceIndex < 6u, "face index range");
            const uint32_t bit = 1u << pass->faceIndex;
            PanoramaExpect((mask & bit) == 0u, "each face appears once");
            mask |= bit;
            if (cases[i].full)
            {
                PanoramaExpect(pass->rectMinX == 0u && pass->rectMinY == 0u &&
                    pass->rectMaxX == setup.faceResolution &&
                    pass->rectMaxY == setup.faceResolution,
                    "full-turn face coverage");
            }
        }
        PanoramaExpect(mask == cases[i].mask, "expected visible face mask");
    }
}

static void CheckCameraMovement(void)
{
    /* Cardinal yaw, zero pitch and an exact one-unit step provide an
     * independent movement reference for all 32 input combinations. */
    for (uint32_t mask = 0u; mask < 32u; ++mask)
    {
        Camera camera;
        CameraInit(&camera, 0.0, 0.0, 0.0, 0.0f, 0.0f);
        CameraUpdate(&camera, 0.125f, (mask & 1u) != 0u,
            (mask & 2u) != 0u, (mask & 4u) != 0u, (mask & 8u) != 0u,
            (mask & 16u) != 0u, 0, 0, 8.0f, 0.0f);
        const double x = (mask & 8u ? 1.0 : 0.0) - (mask & 2u ? 1.0 : 0.0);
        const double y = (mask & 1u ? 1.0 : 0.0) - (mask & 4u ? 1.0 : 0.0);
        const double z = mask & 16u ? 1.0 : 0.0;
        PanoramaExpect(camera.position[0] == x && camera.position[1] == y &&
            camera.position[2] == z && camera.yaw == 0.0f && camera.pitch == 0.0f,
            "camera cardinal movement and combined input");
    }
}

LAIUE_TEST_ENTRY(PanoramaTestEntryPoint)
{
    PanoramaSetSceneMathService(&sceneMath);
    static const RenderProjection projections[3] = {
        RENDER_PROJECTION_AUTO, RENDER_PROJECTION_FISHEYE,
        RENDER_PROJECTION_CYLINDER,
    };
    static const float fovs[6] = {
        1.0f, 90.0f, 120.0f, 170.0f, 180.0f, 360.0f,
    };
    static const int32_t sizes[4][2] = {
        { 1, 1 }, { 64, 64 }, { 1920, 1080 }, { 3840, 2160 },
    };

    for (uint32_t p = 0u; p < 3u; ++p)
    {
        for (uint32_t f = 0u; f < 6u; ++f)
        {
            for (uint32_t s = 0u; s < 4u; ++s)
            {
                CheckCacheReuse(projections[p], fovs[f],
                    sizes[s][0], sizes[s][1]);
                CheckRebuildDeterminism(projections[p], fovs[f],
                    sizes[s][0], sizes[s][1]);
            }
        }
    }

    // Границы полей зрения поднимаются до 1 и не превосходят 360.
    {
        PanoramaCache low;
        PanoramaCache high;
        ClearCache(&low);
        ClearCache(&high);
        RendererFrameSetup lowSetup;
        RendererFrameSetup highSetup;
        PanoramaBuildFrameSetup(&low, RENDER_PROJECTION_FISHEYE, 0.0f,
            1280, 720, 0.05f, 4096.0f, VIEW, &lowSetup);
        PanoramaBuildFrameSetup(&high, RENDER_PROJECTION_FISHEYE, 1000.0f,
            1280, 720, 0.05f, 4096.0f, VIEW, &highSetup);
        RendererFrameSetup oneSetup;
        RendererFrameSetup maxSetup;
        ClearCache(&low);
        ClearCache(&high);
        PanoramaBuildFrameSetup(&low, RENDER_PROJECTION_FISHEYE, 1.0f,
            1280, 720, 0.05f, 4096.0f, VIEW, &oneSetup);
        PanoramaBuildFrameSetup(&high, RENDER_PROJECTION_FISHEYE, 360.0f,
            1280, 720, 0.05f, 4096.0f, VIEW, &maxSetup);
        PanoramaExpect(BytesEqual(&lowSetup, &oneSetup, (uint32_t)sizeof(oneSetup)),
            "fov below one must clamp to one");
        PanoramaExpect(BytesEqual(&highSetup, &maxSetup, (uint32_t)sizeof(maxSetup)),
            "fov above 360 must clamp to 360");
    }

    CheckFaceSelection();
    CheckClipPlaneChanges();
    CheckCameraOrientation();
    CheckCameraMovement();
    LaiueTestRuntimeWrite("panorama checks passed: ");
    {
        char digits[12];
        uint32_t length = 0u;
        uint32_t value = panoramaChecks;
        if (value == 0u)
        {
            digits[length++] = '0';
        }
        while (value != 0u)
        {
            digits[length++] = (char)('0' + (value % 10u));
            value /= 10u;
        }
        char text[13];
        for (uint32_t index = 0u; index < length; ++index)
        {
            text[index] = digits[length - index - 1u];
        }
        text[length] = '\0';
        LaiueTestRuntimeWrite(text);
    }
    LaiueTestRuntimeWrite("\n");
    PanoramaSetSceneMathService(NULL);
    LAIUE_TEST_SUCCESS();
}
