#include "scene/math.h"
#include "test_runtime.h"

#include <float.h>
#include <stdbool.h>
#include <string.h>

static void Expect(bool condition, const char *message)
{
    if (condition)
        return;
    LaiueTestRuntimeWrite(message);
    LaiueTestRuntimeWrite("\n");
    LaiueTestRuntimeExit(1);
}

static bool Near(float value, float expected)
{
    const float difference = value - expected;
    return difference < 1e-4f && difference > -1e-4f;
}

/* Row vector times matrix, then the perspective divide. */
static void Transform(const float matrix[16], const float point[3], float out[4])
{
    for (int column = 0; column < 4; ++column)
        out[column] = point[0] * matrix[column] + point[1] * matrix[4 + column] +
                      point[2] * matrix[8 + column] + matrix[12 + column];
}

static bool IsIdentity(const float matrix[16])
{
    for (int index = 0; index < 16; ++index)
        if (matrix[index] != (index % 5 == 0 ? 1.0f : 0.0f))
            return false;
    return true;
}

static void TestPerspective(void)
{
    float projection[16];
    Expect(Matrix4Perspective(1.5707963f, 2.0f, 0.5f, 100.0f, projection), "perspective builds");
    float clip[4];
    const float nearPoint[3] = {0.0f, 0.0f, 0.5f};
    Transform(projection, nearPoint, clip);
    Expect(Near(clip[2] / clip[3], 0.0f), "the near plane maps to depth 0");
    const float farPoint[3] = {0.0f, 0.0f, 100.0f};
    Transform(projection, farPoint, clip);
    Expect(Near(clip[2] / clip[3], 1.0f), "the far plane maps to depth 1");
    /* A 90 degree vertical view at aspect 2: the top edge at distance 10 is
     * y = 10, the right edge x = 20. */
    const float corner[3] = {20.0f, 10.0f, 10.0f};
    Transform(projection, corner, clip);
    Expect(Near(clip[0] / clip[3], 1.0f) && Near(clip[1] / clip[3], 1.0f),
           "the field of view and aspect ratio frame the corner");

    Expect(!Matrix4Perspective(0.0f, 1.0f, 0.1f, 10.0f, projection) && IsIdentity(projection),
           "a zero field of view is rejected");
    Expect(!Matrix4Perspective(1.0f, 1.0f, 10.0f, 10.0f, projection) &&
               !Matrix4Perspective(1.0f, 0.0f, 0.1f, 10.0f, projection),
           "degenerate planes and aspect are rejected");
}

static void WriteFloatBits(const char* label, float value)
{
    static const char digits[] = "0123456789abcdef";
    uint32_t bits;
    char text[11] = "0x00000000";
    memcpy(&bits, &value, sizeof(bits));
    for (unsigned i = 0; i < 8; ++i)
        text[2 + i] = digits[(bits >> (28u - 4u * i)) & 15u];
    LaiueTestRuntimeWrite(label);
    LaiueTestRuntimeWrite(text);
    LaiueTestRuntimeWrite(" ");
}

static bool CheckWidePerspective(float fov, float aspect, float inverseAspect,
                                 float expectedY)
{
    float out[16];
    if (!Matrix4Perspective(fov, aspect, 0.5f, 100.0f, out))
    {
        WriteFloatBits("FOV=", fov);
        WriteFloatBits("aspect=", aspect);
        LaiueTestRuntimeWrite("BUILD_FAIL\n");
        return false;
    }
    const float delta = out[5] - expectedY;
    const float tolerance = 2e-6f * expectedY;
    const bool yAccurate = delta > -tolerance && delta < tolerance;
    const bool aspectAccurate = out[0] == out[5] * inverseAspect;
    if (!yAccurate || !aspectAccurate)
    {
        WriteFloatBits("FOV=", fov);
        WriteFloatBits("aspect=", aspect);
        WriteFloatBits("X=", out[0]);
        WriteFloatBits("Y=", out[5]);
        WriteFloatBits("expectedY=", expectedY);
        WriteFloatBits("expectedXFromY=", out[5] * inverseAspect);
        WriteFloatBits("relativeYError=", delta / expectedY);
        LaiueTestRuntimeWrite(yAccurate ? "Y_OK " : "Y_FAIL ");
        LaiueTestRuntimeWrite(aspectAccurate ? "ASPECT_OK\n" : "ASPECT_FAIL\n");
    }
    return yAccurate && aspectAccurate;
}

static void TestWidePerspective(void)
{
    /* Adjacent binary32 FOV values just below the accepted upper limit.
     * Independent cotangent reference values, rounded to binary32. */
    const uint32_t bits[] = {
        0x40490fcfu, 0x40490fceu, 0x40490fcdu, 0x40490fccu, 0x40490fcbu};
    const float expected[] = {
        1.3868000846084014e-6f, 1.5060093741594323e-6f,
        1.625218663710506e-6f, 1.7444279532616259e-6f,
        1.8636372428127953e-6f};
    const float aspectCases[] = {0.5f, 1.0f, 2.0f, 4.0f};
    const float inverseCases[] = {2.0f, 1.0f, 0.5f, 0.25f};
    bool passed = true;
    for (unsigned i = 0; i < sizeof(bits) / sizeof(bits[0]); ++i)
    {
        float fov;
        memcpy(&fov, &bits[i], sizeof(fov));
        if (!CheckWidePerspective(fov, 2.0f, 0.5f, expected[i]))
            passed = false;
        for (unsigned j = 0; j < sizeof(aspectCases) / sizeof(aspectCases[0]); ++j)
        {
            const volatile float runtimeAspect = aspectCases[j];
            if (!CheckWidePerspective(fov, runtimeAspect, inverseCases[j], expected[i]))
                passed = false;
        }
    }
    Expect(passed, "wide perspective preserves cotangent relative accuracy and aspect scale");
}

static void TestLookAt(void)
{
    const float up[3] = {0.0f, 0.0f, 1.0f};
    const float eye[3] = {3.0f, -10.0f, 5.0f};
    const float target[3] = {3.0f, 0.0f, 0.0f};
    float view[16];
    Expect(Matrix4LookAt(eye, target, up, view), "look-at builds");
    float local[4];
    Transform(view, target, local);
    const float distance = 11.180340f;
    Expect(Near(local[0], 0.0f) && Near(local[1], 0.0f) && Near(local[2], distance),
           "the target lies straight ahead");
    const float right[3] = {4.0f, 0.0f, 0.0f};
    Transform(view, right, local);
    Expect(Near(local[0], 1.0f) && Near(local[1], 0.0f), "world +X is to the right");
    const float above[3] = {3.0f, 0.0f, 1.0f};
    Transform(view, above, local);
    Expect(local[1] > 0.0f, "world up is up on screen");

    const float straightDown[3] = {3.0f, 0.0f, -5.0f};
    Expect(!Matrix4LookAt(target, straightDown, up, view) && IsIdentity(view),
           "looking along the up vector is rejected");
    Expect(!Matrix4LookAt(eye, eye, up, view), "a zero-length view is rejected");
}

static void TestLookAtScaledUp(void)
{
    const float eye[3] = {0, 0, 0};
    const float target[3] = {0, 1, 0};
    const float largeUp[3] = {0, 0, 0x1p80f};
    const float largeTarget[3] = {0, 0x1p80f, 0};
    const float unitUp[3] = {0, 0, 1};
    float ordinary[16], out[16];
    Expect(Matrix4LookAt(eye, target, unitUp, ordinary), "reference view builds");
    Expect(Matrix4LookAt(eye, target, largeUp, out), "scaled up view builds");
    for (int i = 0; i < 16; ++i)
        Expect(Near(out[i], ordinary[i]), "scaled up preserves view");
    Expect(Matrix4LookAt(eye, largeTarget, unitUp, out), "scaled direction builds");
    for (int i = 0; i < 16; ++i)
        Expect(Near(out[i], ordinary[i]), "scaled direction preserves view");

    const float diagonal[3] = {1, 1, 1};
    const float almostParallel[3] = {1, 1, 0x1.000002p0f};
    Expect(Matrix4LookAt(eye, diagonal, almostParallel, out), "near-parallel view builds");
    Expect(Near(out[0], 0.70710678f) && Near(out[4], -0.70710678f) &&
           Near(out[8], 0.0f), "near-parallel right axis matches exact cross direction");
    Expect(!Matrix4LookAt(eye, diagonal, diagonal, out) && IsIdentity(out),
           "parallel view is rejected");
    /* Unit Z up with a nearly vertical view takes the widened fallback. */
    const float nearVertical[3] = {0x1p-20f, 0, 1};
    Expect(Matrix4LookAt(eye, nearVertical, unitUp, out) &&
           Near(out[0], 0.0f) && Near(out[4], -1.0f) && Near(out[8], 0.0f),
           "near-vertical unit-up view preserves right axis");
    Expect(!Matrix4LookAt(eye, eye, unitUp, out) && IsIdentity(out),
           "coincident unit-up view leaves identity");
}

static float FloatFromBits(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static void TestLookAtGuardBoundaries(void)
{
    const float origin[3] = {0, 0, 0}, up[3] = {0, 0, 1};
    const uint32_t angleBits[] = {0x38d1b717u, 0x38d1b718u};
    const uint32_t distanceBits[] = {
        0x358637bdu, 0x358637beu, 0x497fffffu, 0x49800000u, 0x49800001u};
    const float xAxisView[16] = {0,0,1,0, -1,0,0,0, 0,1,0,0, 0,0,0,1};
    const float yAxisView[16] = {1,0,0,0, 0,0,1,0, 0,1,0,0, 0,0,0,1};
    float out[16];
    for (unsigned i = 0; i < sizeof(angleBits) / sizeof(angleBits[0]); ++i)
    {
        const float x = FloatFromBits(angleBits[i]);
        const float target[3] = {x, 0, 1};
        Expect(Matrix4LookAt(origin, target, up, out),
               "unit Z angle guard neighbors build");
        /* At x near 1e-4, x/sqrt(1+x*x) rounds to x and
         * 1/sqrt(1+x*x) rounds to one in binary32. */
        const float expected[16] = {0,-1,x,0, -1,0,0,0, 0,x,1,0, 0,0,0,1};
        for (int j = 0; j < 16; ++j)
            Expect(out[j] == expected[j], "angle guard preserves analytic view");
    }
    for (unsigned i = 0; i < sizeof(distanceBits) / sizeof(distanceBits[0]); ++i)
    {
        const float x = FloatFromBits(distanceBits[i]);
        const float target[3] = {x, 0, 0};
        Expect(Matrix4LookAt(origin, target, up, out),
               "unit Z distance guard neighbors build");
        for (int j = 0; j < 16; ++j)
            Expect(out[j] == xAxisView[j], "distance guard preserves analytic view");
    }
    for (unsigned i = 2; i < sizeof(distanceBits) / sizeof(distanceBits[0]); ++i)
    {
        const float x = FloatFromBits(distanceBits[i]);
        const float eye[3] = {x, 0, 0}, target[3] = {x, 1, 0};
        Expect(Matrix4LookAt(eye, target, up, out),
               "unit Z eye guard neighbors build");
        for (int j = 0; j < 16; ++j)
            Expect(out[j] == (j == 12 ? -x : yAxisView[j]),
                   "eye guard preserves analytic view");
    }
    const float parallel[3] = {0, 0, 1};
    Expect(!Matrix4LookAt(origin, parallel, up, out) && IsIdentity(out),
           "parallel unit Z guard leaves identity");
    Expect(!Matrix4LookAt(origin, origin, up, out) && IsIdentity(out),
           "coincident unit Z guard leaves identity");
}

static void TestMultiplyOverlap(void)
{
    const float left[16] = {2, 1, 0, 0, 0, 3, 1, 0, 1, 0, 4, 0, 7, 8, 9, 1};
    const float right[16] = {1, 2, 0, 0, 3, 1, 0, 0, 0, 2, 2, 0, 4, 5, 6, 1};
    const float expected[16] = {5, 5, 0, 0, 9, 5, 2, 0, 1, 10, 8, 0, 35, 45, 24, 1};
    float leftCopy[16];
    float rightCopy[16];
    float product[16];
    Matrix4Multiply(left, right, product);
    Expect(memcmp(product, expected, sizeof(product)) == 0, "matrix product reference");
    memcpy(leftCopy, left, sizeof(leftCopy));
    Matrix4Multiply(leftCopy, right, leftCopy);
    Expect(memcmp(leftCopy, expected, sizeof(leftCopy)) == 0, "matrix product may replace left");
    memcpy(rightCopy, right, sizeof(rightCopy));
    Matrix4Multiply(left, rightCopy, rightCopy);
    Expect(memcmp(rightCopy, expected, sizeof(rightCopy)) == 0, "matrix product may replace right");
    float overlap[17];
    memcpy(overlap, left, sizeof(left));
    Matrix4Multiply(overlap, right, overlap + 1);
    Expect(memcmp(overlap + 1, expected, sizeof(expected)) == 0 && overlap[0] == left[0],
           "matrix product may partially overlap left");
    memcpy(overlap + 1, right, sizeof(right));
    Matrix4Multiply(left, overlap + 1, overlap);
    Expect(memcmp(overlap, expected, sizeof(expected)) == 0 && overlap[16] == right[15],
           "matrix product may partially overlap right");
    Matrix4Multiply(left, left, product);
    memcpy(leftCopy, left, sizeof(left));
    Matrix4Multiply(leftCopy, leftCopy, leftCopy);
    Expect(memcmp(leftCopy, product, sizeof(product)) == 0, "matrix product may square in place");
}

static void TestInvert(void)
{
    const float up[3] = {0.0f, 0.0f, 1.0f};
    const float eye[3] = {3.0f, -10.0f, 5.0f};
    const float target[3] = {3.0f, 0.0f, 0.0f};
    float view[16];
    float projection[16];
    float viewProjection[16];
    float inverse[16];
    float product[16];
    Expect(Matrix4LookAt(eye, target, up, view) &&
               Matrix4Perspective(1.0f, 1.5f, 0.1f, 1000.0f, projection),
           "a camera builds");
    Matrix4Multiply(view, projection, viewProjection);
    Expect(Matrix4Invert(viewProjection, inverse), "a camera inverts");
    Matrix4Multiply(viewProjection, inverse, product);
    for (int index = 0; index < 16; ++index)
        Expect(Near(product[index], index % 5 == 0 ? 1.0f : 0.0f),
               "a matrix times its inverse is the identity");

    const float singular[16] = {1.0f, 2.0f, 3.0f, 4.0f, 2.0f, 4.0f, 6.0f, 8.0f,
                                0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
    Expect(!Matrix4Invert(singular, inverse) && IsIdentity(inverse),
           "a singular matrix is rejected");
}

static void TestInvertRepresentableResult(void)
{
    /* Unit triangular matrices have exact determinant one. The inverse's
     * upper-right coefficient is -s^3, which is not always binary32. */
    const float tooLarge[16] = {
        1,0x1p50f,0,0, 0,1,0x1p50f,0, 0,0,1,0x1p50f, 0,0,0,1};
    const float finite[16] = {
        1,0x1p40f,0,0, 0,1,0x1p40f,0, 0,0,1,0x1p40f, 0,0,0,1};
    const float expected[16] = {
        1,-0x1p40f,0x1p80f,-0x1p120f,
        0,1,-0x1p40f,0x1p80f,
        0,0,1,-0x1p40f, 0,0,0,1};
    float out[16];
    Expect(!Matrix4Invert(tooLarge, out) && IsIdentity(out),
           "unrepresentable inverse is rejected with identity");
    memcpy(out, tooLarge, sizeof(out));
    Expect(!Matrix4Invert(out, out) && IsIdentity(out),
           "in-place unrepresentable inverse is rejected with identity");
    Expect(Matrix4Invert(finite, out), "large representable inverse builds");
    for (int i = 0; i < 16; ++i)
        Expect(out[i] == expected[i], "large representable inverse is exact");

    const float limit[16] = {1,FLT_MAX,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const float limitProduct[16] = {1,FLT_MAX,0,0, 0,1,2,0, 0,0,1,0, 0,0,0,1};
    Expect(Matrix4Invert(limit, out) && out[1] == -FLT_MAX,
           "inverse coefficient at finite float limit is accepted");
    Expect(!Matrix4Invert(limitProduct, out) && IsIdentity(out),
           "inverse coefficient beyond finite float limit is rejected");
}

static void TestInvertRowPermutations(void)
{
    // Every row permutation and sign mask of a monomial matrix has a
    // directly known inverse. Exercise required swaps and no-swap pivots.
    for (uint32_t a = 0u; a < 4u; ++a)
        for (uint32_t b = 0u; b < 4u; ++b)
            for (uint32_t c = 0u; c < 4u; ++c)
                for (uint32_t d = 0u; d < 4u; ++d)
                {
                    if (a == b || a == c || a == d || b == c || b == d || c == d)
                        continue;
                    const uint32_t rows[4] = {a, b, c, d};
                    for (uint32_t mask = 0u; mask < 16u; ++mask)
                    {
                        float matrix[16] = {0}, expected[16] = {0}, out[16];
                        for (uint32_t column = 0u; column < 4u; ++column)
                        {
                            float value = (float)(1u << column);
                            if ((mask >> column) & 1u)
                                value = -value;
                            matrix[rows[column] * 4u + column] = value;
                            expected[column * 4u + rows[column]] = 1.0f / value;
                        }
                        Expect(Matrix4Invert(matrix, out), "permuted scaled basis inverts");
                        for (uint32_t i = 0u; i < 16u; ++i)
                            Expect(out[i] == expected[i], "inverse matches exact monomial reference");
                        Expect(Matrix4Invert(matrix, matrix), "inverse supports exact in-place input");
                        for (uint32_t i = 0u; i < 16u; ++i)
                            Expect(matrix[i] == expected[i], "in-place inverse matches reference");
                    }
                }
}

static void TestViewRay(void)
{
    const float up[3] = {0.0f, 0.0f, 1.0f};
    const float eye[3] = {0.0f, -10.0f, 0.0f};
    const float target[3] = {0.0f, 0.0f, 0.0f};
    float view[16];
    float projection[16];
    float viewProjection[16];
    Expect(Matrix4LookAt(eye, target, up, view) &&
               Matrix4Perspective(1.5707963f, 2.0f, 0.5f, 80000.0f, projection),
           "a camera builds");
    Matrix4Multiply(view, projection, viewProjection);

    float origin[3];
    float direction[3];
    Expect(ViewRayThroughScreenPoint(viewProjection, 0.0f, 0.0f, origin, direction),
           "a ray through the centre");
    Expect(Near(origin[0], 0.0f) && Near(origin[1], -9.5f) && Near(origin[2], 0.0f),
           "the ray starts on the near plane");
    Expect(Near(direction[0], 0.0f) && Near(direction[1], 1.0f) && Near(direction[2], 0.0f),
           "the centre ray looks at the target");

    /* A 90 degree vertical view at aspect 2: the top right corner lies at 45
     * degrees up and atan(2) to the right. */
    Expect(ViewRayThroughScreenPoint(viewProjection, 1.0f, 1.0f, origin, direction),
           "a ray through a corner");
    Expect(Near(direction[0], 2.0f / 2.4494897f) && Near(direction[1], 1.0f / 2.4494897f) &&
               Near(direction[2], 1.0f / 2.4494897f),
           "the corner ray follows the field of view and aspect ratio");

    const float zero[16] = {0.0f};
    Expect(!ViewRayThroughScreenPoint(zero, 0.0f, 0.0f, origin, direction),
           "a degenerate camera gives no ray");
    Expect(!ViewRayFromInverse(zero, 0.0f, 0.0f, origin, direction),
           "unprojecting with zero homogeneous weight fails");
    float inverse[16];
    Expect(Matrix4Invert(viewProjection, inverse), "the camera has an inverse");
    for (int32_t y = -4; y <= 4; ++y)
        for (int32_t x = -4; x <= 4; ++x)
        {
            float start[3];
            float ray[3];
            const float u = (float)x * 0.25f;
            const float v = (float)y * 0.25f;
            Expect(ViewRayThroughScreenPoint(viewProjection, u, v, origin, direction) &&
                       ViewRayFromInverse(inverse, u, v, start, ray),
                   "both paths unproject the point");
            for (int32_t axis = 0; axis < 3; ++axis)
                Expect(Near(start[axis], origin[axis]) && Near(ray[axis], direction[axis]),
                       "cached inverse preserves the ray");
        }
}

static void TestViewRayLargeDirection(void)
{
    const float inverse[16] = {1,0,0,0, 0,1,0,0, 0,0,0x1p80f,0, 0,0,0,1};
    float origin[3], direction[3];
    Expect(ViewRayFromInverse(inverse, 0, 0, origin, direction),
           "large finite inverse ray builds");
    Expect(Near(origin[0], 0) && Near(origin[1], 0) && Near(origin[2], 0) &&
           Near(direction[0], 0) && Near(direction[1], 0) && Near(direction[2], 1),
           "large finite inverse ray has unit direction");

    const float diagonal[16] = {
        1,0,0,0, 0,1,0,0, 0x1p125f,-0x1p125f,0x1p125f,0, 0,0,0,1};
    Expect(ViewRayFromInverse(diagonal, 0, 0, origin, direction),
           "large diagonal finite inverse ray builds");
    Expect(Near(direction[0], 0.577350269f) &&
           Near(direction[1], -0.577350269f) &&
           Near(direction[2], 0.577350269f),
           "large diagonal inverse ray has normalized direction");
}

/* Independent homogeneous clip outcodes: a conservative AABB rejection is
 * valid only if all eight corners lie outside the same clip plane. */
static bool FrustumCornerOracle(const float matrix[16], const float minimum[3],
                                const float maximum[3])
{
    unsigned common = 63u;
    for (unsigned corner = 0; corner < 8u; ++corner)
    {
        const float point[3] = {corner & 1u ? maximum[0] : minimum[0],
                                corner & 2u ? maximum[1] : minimum[1],
                                corner & 4u ? maximum[2] : minimum[2]};
        float c[4];
        Transform(matrix, point, c);
        unsigned outside = 0u;
        if (c[0] < -c[3]) outside |= 1u;
        if (c[0] > c[3]) outside |= 2u;
        if (c[1] < -c[3]) outside |= 4u;
        if (c[1] > c[3]) outside |= 8u;
        if (c[2] < 0.0f) outside |= 16u;
        if (c[2] > c[3]) outside |= 32u;
        common &= outside;
    }
    return common == 0u;
}

static void TestFrustumCornerOracle(void)
{
    /* Exactly representable integer matrices: identity, affine, perspective
     * with w=z, and mixed axes. No floating tolerance masks plane errors. */
    const float matrices[][16] = {
        {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1},
        {2,0,0,0, 0,1,0,0, 0,0,1,0, -1,2,-1,1},
        {1,0,0,0, 0,1,0,0, 0,0,2,1, 0,0,-2,0},
        {0,1,0,0, -1,0,1,1, 1,0,1,0, 1,-1,0,2},
    };
    unsigned visible = 0u, rejected = 0u;
    for (unsigned m = 0; m < sizeof(matrices) / sizeof(matrices[0]); ++m)
    {
        float planes[6][4];
        Matrix4ExtractFrustumPlanes(matrices[m], planes);
        for (int x = -4; x <= 4; ++x)
            for (int y = -4; y <= 4; ++y)
                for (int z = -4; z <= 4; ++z)
                    for (int dx = 0; dx <= 2; ++dx)
                        for (int dy = 0; dy <= 2; ++dy)
                            for (int dz = 0; dz <= 2; ++dz)
                            {
                                const float minimum[3] = {(float)x, (float)y, (float)z};
                                const float maximum[3] = {(float)(x + dx), (float)(y + dy),
                                                          (float)(z + dz)};
                                const bool expected = FrustumCornerOracle(matrices[m], minimum, maximum);
                                Expect(FrustumIntersectsBox((const float (*)[4])planes, minimum, maximum) == expected,
                                       "frustum AABB agrees with homogeneous corner oracle");
                                if (expected) ++visible;
                                else ++rejected;
                            }
    }
    Expect(visible + rejected == 78732u && visible > 0u && rejected > 0u,
           "frustum oracle covers 78732 visible and rejected boxes");
}

/* An orthographic ray has a screen-dependent near-plane origin, but its
 * direction is constant. Build each reciprocal affine transform directly. */
static void TestOrthographicRayOracle(void)
{
    const int axes[6][3] = {{0,1,2},{0,2,1},{1,0,2},{1,2,0},{2,0,1},{2,1,0}};
    const float scales[3][3] = {{1,1,1},{2,4,8},{0.5f,0.25f,2}};
    const float offset[3] = {8,-4,2};
    unsigned cases = 0u;
    for (unsigned permutation = 0; permutation < 6u; ++permutation)
        for (unsigned signs = 0; signs < 8u; ++signs)
            for (unsigned scale = 0; scale < 3u; ++scale)
            {
                float inverse[16] = {0};
                float projection[16] = {0};
                float signedScale[3];
                inverse[15] = projection[15] = 1.0f;
                for (unsigned clipAxis = 0; clipAxis < 3u; ++clipAxis)
                {
                    const int worldAxis = axes[permutation][clipAxis];
                    signedScale[clipAxis] = signs & (1u << clipAxis) ? -scales[scale][clipAxis] : scales[scale][clipAxis];
                    inverse[clipAxis * 4u + (unsigned)worldAxis] = signedScale[clipAxis];
                    projection[(unsigned)worldAxis * 4u + clipAxis] = 1.0f / signedScale[clipAxis];
                    inverse[12 + worldAxis] = offset[worldAxis];
                    projection[12u + clipAxis] = -offset[worldAxis] / signedScale[clipAxis];
                }
                for (int y = -4; y <= 4; ++y)
                    for (int x = -4; x <= 4; ++x)
                    {
                        const float u = (float)x * 0.25f, v = (float)y * 0.25f;
                        float expectedOrigin[3] = {offset[0],offset[1],offset[2]};
                        float expectedDirection[3] = {0};
                        expectedOrigin[axes[permutation][0]] += u * signedScale[0];
                        expectedOrigin[axes[permutation][1]] += v * signedScale[1];
                        expectedDirection[axes[permutation][2]] = signedScale[2] < 0.0f ? -1.0f : 1.0f;
                        float directOrigin[3], directDirection[3], cachedOrigin[3], cachedDirection[3];
                        Expect(ViewRayThroughScreenPoint(projection, u, v, directOrigin, directDirection) &&
                                   ViewRayFromInverse(inverse, u, v, cachedOrigin, cachedDirection),
                               "orthographic transforms produce a ray");
                        for (unsigned axis = 0; axis < 3u; ++axis)
                            Expect(Near(directOrigin[axis], expectedOrigin[axis]) &&
                                       Near(cachedOrigin[axis], expectedOrigin[axis]) &&
                                       Near(directDirection[axis], expectedDirection[axis]) &&
                                       Near(cachedDirection[axis], expectedDirection[axis]),
                                   "orthographic ray matches analytic origin and direction");
                        ++cases;
                    }
            }
    Expect(cases == 11664u, "orthographic oracle covers all affine cases");
}

static void TestViewRayTranslationCancellation(void)
{
    const float translations[] = {0.0f, 0x1p20f, -0x1p20f, 0x1p60f, -0x1p60f};
    bool allBuild = true, allDirection = true, allOrigin = true;
    for (unsigned i = 0; i < sizeof(translations) / sizeof(translations[0]); ++i)
    {
        const float tx = translations[i];
        const float inverse[16] = {1,0,0,0, 0,1,0,0, -32*tx,0,0,-32, 32*tx,0,1,32};
        float origin[3] = {0}, direction[3] = {0};
        const bool built = ViewRayFromInverse(inverse, 0.5f, 0.0f, origin, direction);
        const bool accurate = Near(direction[0], 0.4472135955f) &&
            Near(direction[1], 0.0f) && Near(direction[2], 0.894427191f);
        const bool depth = Near(origin[2], 0.03125f);
        if (!built || !accurate || !depth)
        {
            WriteFloatBits("TX=", tx);
            WriteFloatBits("DX=", direction[0]);
            WriteFloatBits("DY=", direction[1]);
            WriteFloatBits("DZ=", direction[2]);
            WriteFloatBits("OZ=", origin[2]);
            LaiueTestRuntimeWrite(built ? "BUILD_OK " : "BUILD_FAIL ");
            LaiueTestRuntimeWrite(accurate ? "DIRECTION_OK " : "DIRECTION_FAIL ");
            LaiueTestRuntimeWrite(depth ? "ORIGIN_OK\n" : "ORIGIN_FAIL\n");
        }
        allBuild = allBuild && built;
        allDirection = allDirection && accurate;
        allOrigin = allOrigin && depth;
    }
    Expect(allBuild, "translated perspective ray builds");
    Expect(allDirection, "ray direction is independent of large translation");
    Expect(allOrigin, "translated ray origin depth");
}

static void TestViewRayHomogeneousWeights(void)
{
    float origin[3] = {123.0f, 456.0f, 789.0f};
    float direction[3] = {321.0f, 654.0f, 987.0f};
    const float crossing[16] = {1,0,0,0, 0,1,0,0, 0,0,2,-4, 0,0,0,1};
    Expect(ViewRayFromInverse(crossing, 0.0f, 0.0f, origin, direction),
           "signed homogeneous weights produce a ray");
    Expect(Near(origin[2], 0.0f) && Near(direction[2], -1.0f),
           "opposite weights preserve Cartesian orientation");
    const float limit[16] = {1,0,0,0, 0,1,0,0, 0,0,2,0, FLT_MAX,0,0,1};
    Expect(ViewRayFromInverse(limit, 0.0f, 0.0f, origin, direction) &&
           origin[0] == FLT_MAX && Near(direction[2], 1.0f),
           "finite origin at float limit is accepted");
    float invalid[16] = {1,0,0,0, 0,1,0,0, 0,0,2,0, FLT_MAX,0,0,0.5f};
    origin[0] = 123.0f; direction[0] = 321.0f;
    Expect(!ViewRayFromInverse(invalid, 0.0f, 0.0f, origin, direction) &&
           origin[0] == 123.0f && direction[0] == 321.0f,
           "unrepresentable origin fails before writing outputs");
    invalid[12] = 0.0f; invalid[15] = 1.0f; invalid[10] = 1e-20f;
    Expect(!ViewRayFromInverse(invalid, 0.0f, 0.0f, origin, direction),
           "tiny Cartesian displacement is rejected");
    /* The degeneracy threshold is evaluated in binary64, not with exact
     * rational arithmetic. A rounded equality remains a rejected ray. */
    const float nearWeights[] = {0x1.79ca12p-67f, 0x1.79ca14p-67f};
    for (unsigned i = 0; i < sizeof(nearWeights) / sizeof(nearWeights[0]); ++i)
        for (int sign = -1; sign <= 1; sign += 2)
        {
            const float edge[16] = {1,0,0,0, 0,1,0,0, 0,0,0x1.79ca10p-66f,-2.0f*sign,
                0,0,0,nearWeights[i]*sign};
            origin[0] = 123.0f; direction[0] = 321.0f;
            Expect(!ViewRayFromInverse(edge, 0.0f, 0.0f, origin, direction) &&
                   origin[0] == 123.0f && direction[0] == 321.0f,
                   "rounded homogeneous displacement equality is rejected");
        }
    invalid[10] = 0x1p-60f;
    Expect(ViewRayFromInverse(invalid, 0.0f, 0.0f, origin, direction) &&
           Near(direction[2], 1.0f), "larger finite displacement is normalized");
}

LAIUE_TEST_ENTRY(SceneMathTestEntryPoint)
{
    TestPerspective();
    TestWidePerspective();
    TestLookAt();
    TestLookAtScaledUp();
    TestLookAtGuardBoundaries();
    TestMultiplyOverlap();
    TestInvert();
    TestInvertRepresentableResult();
    TestInvertRowPermutations();
    TestViewRay();
    TestViewRayLargeDirection();
    TestViewRayTranslationCancellation();
    TestViewRayHomogeneousWeights();
    TestFrustumCornerOracle();
    TestOrthographicRayOracle();
    LAIUE_TEST_SUCCESS();
}
