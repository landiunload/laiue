#include "scene/math.h"
#include "math/scalar.h"

#include <float.h>
#include <stdint.h>
#include <string.h>

void Matrix4Multiply(const float left[16], const float right[16], float out[16])
{
    /* Keep both inputs intact until every product has been calculated. */
    float result[16];
    for (int32_t row = 0; row < 4; ++row)
    {
        for (int32_t column = 0; column < 4; ++column)
        {
            float sum = 0.0f;
            for (int32_t element = 0; element < 4; ++element)
            {
                sum += left[row * 4 + element] * right[element * 4 + column];
            }
            result[row * 4 + column] = sum;
        }
    }
    memcpy(out, result, sizeof(result));
}

// Комбинация столбца j: dot(вершина, столбец j) = x*m[j] + y*m[4+j] + z*m[8+j] + m[12+j].
static void FrustumPlaneFromColumns(const float m[16], int32_t column, float sign, float outPlane[4])
{
    outPlane[0] = m[3]  + sign * m[column];
    outPlane[1] = m[7]  + sign * m[4 + column];
    outPlane[2] = m[11] + sign * m[8 + column];
    outPlane[3] = m[15] + sign * m[12 + column];
}

void Matrix4ExtractFrustumPlanes(const float viewProjection[16], float outPlanes[6][4])
{
    FrustumPlaneFromColumns(viewProjection, 0,  1.0f, outPlanes[0]);  // левая
    FrustumPlaneFromColumns(viewProjection, 0, -1.0f, outPlanes[1]);  // правая
    FrustumPlaneFromColumns(viewProjection, 1,  1.0f, outPlanes[2]);  // нижняя
    FrustumPlaneFromColumns(viewProjection, 1, -1.0f, outPlanes[3]);  // верхняя
    FrustumPlaneFromColumns(viewProjection, 2, -1.0f, outPlanes[5]);  // дальняя: col3 - col2

    // Ближняя плоскость (глубина D3D 0..1): сам столбец 2.
    outPlanes[4][0] = viewProjection[2];
    outPlanes[4][1] = viewProjection[6];
    outPlanes[4][2] = viewProjection[10];
    outPlanes[4][3] = viewProjection[14];
}

bool FrustumIntersectsBox(const float planes[6][4], const float minimum[3], const float maximum[3])
{
    for (int32_t plane = 0; plane < 6; ++plane)
    {
        // Ближайшая к положительному полупространству вершина AABB.
        float x = planes[plane][0] >= 0.0f ? maximum[0] : minimum[0];
        float y = planes[plane][1] >= 0.0f ? maximum[1] : minimum[1];
        float z = planes[plane][2] >= 0.0f ? maximum[2] : minimum[2];

        if (planes[plane][0] * x + planes[plane][1] * y + planes[plane][2] * z + planes[plane][3] < 0.0f)
        {
            return false;
        }
    }

    return true;
}

static void Matrix4Identity(float out[16])
{
    for (int32_t index = 0; index < 16; ++index)
    {
        out[index] = (index % 5 == 0) ? 1.0f : 0.0f;
    }
}

/* A projection's horizontal scale must be derived from its stored
 * vertical scale, including exact power-of-two aspect ratios. Keep the
 * wide-angle divide out of the Windows fast-FP reciprocal path. */
#if defined(_MSC_VER)
#pragma float_control(precise, on, push)
__declspec(noinline)
#endif
static float WidePerspectiveAspectScale(float verticalScale, float aspectRatio)
{
    return (float)((double)verticalScale / (double)aspectRatio);
}
#if defined(_MSC_VER)
#pragma float_control(pop)
#endif

bool Matrix4Perspective(float verticalFovRadians, float aspectRatio, float nearPlane,
                        float farPlane, float out[16])
{
    Matrix4Identity(out);
    if (!(verticalFovRadians > 0.0f && verticalFovRadians < 3.14159f) || !(aspectRatio > 0.0f) ||
        !(nearPlane > 0.0f) || !(farPlane > nearPlane))
    {
        return false;
    }
    /* Near a half-turn, cot(FOV/2) is small. Evaluate the complementary
     * angle before narrowing, rather than subtracting nearly equal terms
     * in ScalarCos close to pi/2. Keep the existing ordinary-FOV path. */
    if (verticalFovRadians > 2.0f)
    {
        /* Both axes use the same binary32 vertical scale. Materialize that
         * rounding boundary before the aspect divide, including optimized
         * floating-point builds. Widen only the final aspect calculation. */
        const volatile float roundedY = ScalarTan(
            (float)((3.14159265358979323846 - (double)verticalFovRadians) * 0.5));
        const float yScale = roundedY;
        out[0] = WidePerspectiveAspectScale(yScale, aspectRatio);
        out[5] = yScale;
    }
    else
    {
        const float yScale = 1.0f / ScalarTan(verticalFovRadians * 0.5f);
        out[0] = yScale / aspectRatio;
        out[5] = yScale;
    }
    const float depth = farPlane / (farPlane - nearPlane);
    out[10] = depth;
    out[11] = 1.0f;
    out[14] = -nearPlane * depth;
    out[15] = 0.0f;
    return true;
}

static float Dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static bool Normalize3(float vector[3])
{
    const float lengthSquared = Dot3(vector, vector);
    /* A finite binary32 direction can have an overflowing squared
     * length. Keep ordinary directions on the existing path and widen
     * large magnitudes before taking their norm. */
    if (lengthSquared > 0x1p120f)
    {
        const double x = vector[0], y = vector[1], z = vector[2];
        const double length = ScalarSqrtDouble(x * x + y * y + z * z);
        if (!(length > 1e-20 && length <= 0x1p130))
            return false;
        vector[0] = (float)(x / length);
        vector[1] = (float)(y / length);
        vector[2] = (float)(z / length);
        return true;
    }
    const float length = ScalarSqrt(lengthSquared);
    if (!(length > 1e-20f))
    {
        return false;
    }
    vector[0] /= length;
    vector[1] /= length;
    vector[2] /= length;
    return true;
}

bool Matrix4LookAt(const float eye[3], const float target[3], const float up[3], float out[16])
{
    Matrix4Identity(out);
    if (eye[0] == target[0] && eye[1] == target[1] && eye[2] == target[2])
        return false;
    /* Common local Z-up camera: an axis-aligned cross product needs no
     * subtractive cancellation. Keep the general widened path for extreme
     * coordinates, near-parallel directions and non-unit up vectors. */
    if (up[0] == 0.0f && up[1] == 0.0f && up[2] == 1.0f)
    {
        const double ex = eye[0], ey = eye[1], ez = eye[2];
        const double dx = (double)target[0] - ex;
        const double dy = (double)target[1] - ey;
        const double dz = (double)target[2] - ez;
        const double horizontalSquared = dx * dx + dy * dy;
        const double lengthSquared = horizontalSquared + dz * dz;
        const double eyeSquared = ex * ex + ey * ey + ez * ez;
        if (eyeSquared <= 0x1p40 && lengthSquared <= 0x1p40 &&
            lengthSquared >= 1e-12 && horizontalSquared > lengthSquared * 1e-8)
        {
            const double invLength = 1.0 / ScalarSqrtDouble(lengthSquared);
            const double invHorizontal = 1.0 / ScalarSqrtDouble(horizontalSquared);
            const double rx = dy * invHorizontal, ry = -dx * invHorizontal;
            const double fx = dx * invLength, fy = dy * invLength, fz = dz * invLength;
            const double ux = ry * fz, uy = -rx * fz, uz = rx * fy - ry * fx;
            out[0] = (float)rx; out[1] = (float)ux; out[2] = (float)fx;
            out[4] = (float)ry; out[5] = (float)uy; out[6] = (float)fy;
            out[8] = 0.0f; out[9] = (float)uz; out[10] = (float)fz;
            out[12] = (float)-(rx * ex + ry * ey);
            out[13] = (float)-(ux * ex + uy * ey + uz * ez);
            out[14] = (float)-(fx * ex + fy * ey + fz * ez);
            return true;
        }
    }
    /* Form the cross product before normalization. Widening avoids squared
     * length overflow and cancellation from independently rounded axes. */
    double forward[3];
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        if (!(eye[axis] >= -FLT_MAX && eye[axis] <= FLT_MAX &&
              target[axis] >= -FLT_MAX && target[axis] <= FLT_MAX &&
              up[axis] >= -FLT_MAX && up[axis] <= FLT_MAX))
            return false;
        forward[axis] = (double)target[axis] - (double)eye[axis];
    }
    const double forwardLength = ScalarSqrtDouble(forward[0] * forward[0] +
        forward[1] * forward[1] + forward[2] * forward[2]);
    if (!(forwardLength > (double)1e-20f))
        return false;
    double right[3] = {
        forward[1] * up[2] - forward[2] * up[1],
        forward[2] * up[0] - forward[0] * up[2],
        forward[0] * up[1] - forward[1] * up[0]
    };
    const double rightLength = ScalarSqrtDouble(right[0] * right[0] +
        right[1] * right[1] + right[2] * right[2]);
    if (!(rightLength > (double)1e-20f * forwardLength))
        return false;
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        forward[axis] /= forwardLength;
        right[axis] /= rightLength;
    }
    const double trueUp[3] = {
        right[1] * forward[2] - right[2] * forward[1],
        right[2] * forward[0] - right[0] * forward[2],
        right[0] * forward[1] - right[1] * forward[0]
    };
    const double offset[3] = {
        -(right[0] * eye[0] + right[1] * eye[1] + right[2] * eye[2]),
        -(trueUp[0] * eye[0] + trueUp[1] * eye[1] + trueUp[2] * eye[2]),
        -(forward[0] * eye[0] + forward[1] * eye[1] + forward[2] * eye[2])
    };
    for (int32_t axis = 0; axis < 3; ++axis)
        if (!(offset[axis] >= -FLT_MAX && offset[axis] <= FLT_MAX))
            return false;
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        out[axis * 4 + 0] = (float)right[axis];
        out[axis * 4 + 1] = (float)trueUp[axis];
        out[axis * 4 + 2] = (float)forward[axis];
        out[12 + axis] = (float)offset[axis];
    }
    return true;
}

static double AbsDouble(double value)
{
    return value < 0.0 ? -value : value;
}

bool Matrix4Invert(const float matrix[16], float out[16])
{
    // Гаусс-Жордан с выбором ведущего элемента: [M | I] -> [I | M^-1].
    double work[4][8];
    for (int32_t row = 0; row < 4; ++row)
    {
        for (int32_t column = 0; column < 4; ++column)
        {
            work[row][column] = matrix[row * 4 + column];
            work[row][4 + column] = row == column ? 1.0 : 0.0;
        }
    }
    for (int32_t column = 0; column < 4; ++column)
    {
        int32_t pivot = column;
        for (int32_t row = column + 1; row < 4; ++row)
        {
            if (AbsDouble(work[row][column]) > AbsDouble(work[pivot][column]))
            {
                pivot = row;
            }
        }
        if (!(AbsDouble(work[pivot][column]) > 1e-30))
        {
            Matrix4Identity(out);
            return false;
        }
        if (pivot != column)
        {
            for (int32_t element = 0; element < 8; ++element)
            {
                const double swap = work[column][element];
                work[column][element] = work[pivot][element];
                work[pivot][element] = swap;
            }
        }
        const double scale = 1.0 / work[column][column];
        for (int32_t element = 0; element < 8; ++element)
        {
            work[column][element] *= scale;
        }
        for (int32_t row = 0; row < 4; ++row)
        {
            const double factor = work[row][column];
            if (row == column || factor == 0.0)
            {
                continue;
            }
            for (int32_t element = 0; element < 8; ++element)
            {
                work[row][element] -= factor * work[column][element];
            }
        }
    }
#if FLT_RADIX == 2 && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024 && \
    (defined(_M_X64) || defined(__x86_64__) || defined(_M_ARM64) || \
     (defined(__aarch64__) && !defined(__AARCH64EB__)))
    _Static_assert(sizeof(double) == sizeof(uint64_t), "binary64 range check");
    /* A sign bit in the unsigned difference identifies a magnitude above
     * the finite float limit. Both operands have their top bit clear, so
     * the reduction cannot wrap into a false result. Validate before
     * narrowing and keep the conversion loop independent. */
    const double limit = (double)FLT_MAX;
    uint64_t limitBits;
    memcpy(&limitBits, &limit, sizeof(limitBits));
    uint64_t invalid = 0;
    for (int32_t row = 0; row < 4; ++row)
        for (int32_t column = 0; column < 4; ++column)
        {
            uint64_t bits;
            memcpy(&bits, &work[row][4 + column], sizeof(bits));
            invalid |= limitBits - (bits & (UINT64_MAX >> 1));
        }
    if ((invalid >> 63) != 0u)
    {
        Matrix4Identity(out);
        return false;
    }
#else
    for (int32_t row = 0; row < 4; ++row)
        for (int32_t column = 0; column < 4; ++column)
        {
            const double value = work[row][4 + column];
            if (!(value >= -FLT_MAX && value <= FLT_MAX))
            {
                Matrix4Identity(out);
                return false;
            }
        }
#endif
    for (int32_t row = 0; row < 4; ++row)
    {
        for (int32_t column = 0; column < 4; ++column)
        {
            out[row * 4 + column] = (float)work[row][4 + column];
        }
    }
    return true;
}

// Точка экрана на глубине depth обратно в пространство мира.
static bool Unproject(const float inverse[16], float ndcX, float ndcY, float depth, float out[3])
{
    float point[4];
    for (int32_t column = 0; column < 4; ++column)
    {
        point[column] = ndcX * inverse[column] + ndcY * inverse[4 + column] +
                        depth * inverse[8 + column] + inverse[12 + column];
    }
    if (!(point[3] > 1e-20f || point[3] < -1e-20f))
    {
        return false;
    }
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        out[axis] = point[axis] / point[3];
    }
    return true;
}

bool ViewRayThroughScreenPoint(const float viewProjection[16], float ndcX, float ndcY,
                               float outOrigin[3], float outDirection[3])
{
    float inverse[16];
    return Matrix4Invert(viewProjection, inverse) &&
           ViewRayFromInverse(inverse, ndcX, ndcY, outOrigin, outDirection);
}

bool ViewRayFromInverse(const float inverse[16], float ndcX, float ndcY, float outOrigin[3],
                        float outDirection[3])
{
    float nearPoint[3];
    float deeperPoint[3];
    // Вторая точка берётся на глубине 0.5, а не на дальней плоскости: при
    // дальней плоскости в десятки километров глубина около 1 теряет точность
    // во float, а направлению хватает любой второй точки луча.
    if (!Unproject(inverse, ndcX, ndcY, 0.0f, nearPoint) ||
        !Unproject(inverse, ndcX, ndcY, 0.5f, deeperPoint))
    {
        return false;
    }
    float direction[3] = {deeperPoint[0] - nearPoint[0], deeperPoint[1] - nearPoint[1],
                          deeperPoint[2] - nearPoint[2]};
    if (!Normalize3(direction))
    {
        return false;
    }
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        outOrigin[axis] = nearPoint[axis];
        outDirection[axis] = direction[axis];
    }
    return true;
}
