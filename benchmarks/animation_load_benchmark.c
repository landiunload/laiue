/* Time complete public loadMemory/release calls. Encode, check the decoded
 * channels and sample their final keys before timing each fixture. */
#include "animation/animation_service.h"
#include "benchmark_csv.h"
#include "media/animation.h"
#include "platform/system.h"

#include <stdbool.h>
#include <string.h>

static AnimationChannel channels[ANIMATION_MAX_CHANNELS];
static AnimationKey keys[65536];
static AnimationJoint joints[64];
static uint8_t bytes[ANIMATION_LK_HEADER_BYTES + sizeof(channels) + sizeof(keys) + sizeof(joints)];

static void Require(bool ok)
{
    if (!ok)
        LaiueTestRuntimeExit(1);
}

static AnimationData Fixture(uint32_t count, uint32_t perChannel, uint32_t bones)
{
    Require(count <= ANIMATION_MAX_CHANNELS && perChannel &&
            count <= sizeof(keys) / sizeof(keys[0]) / perChannel &&
            bones <= sizeof(joints) / sizeof(joints[0]) && (!bones || count == bones * 3u));
    for (uint32_t i = 0u; i < bones; ++i)
    {
        joints[i].parent = i ? i - 1u : ANIMATION_NO_PARENT;
        joints[i].bindLocal.rotation[3] = 1.0f;
        for (uint32_t axis = 0u; axis < 3u; ++axis)
        {
            joints[i].bindLocal.scale[axis] = 1.0f;
            joints[i].inverseBind[(size_t)5u * axis] = 1.0f;
        }
    }
    for (uint32_t i = 0u; i < count; ++i)
    {
        const uint32_t kind = bones ? ANIMATION_TRANSLATION + i % 3u : ANIMATION_SCALAR;
        /* Odd multiplication permutes the 32-bit target space, including UINT32_MAX. */
        const uint32_t target = bones ? i / 3u : UINT32_MAX - (uint32_t)(i * UINT64_C(2654435761));
        channels[i] =
            (AnimationChannel){kind, target, ANIMATION_LINEAR, i * perChannel, perChannel};
        for (uint32_t k = 0u; k < perChannel; ++k)
        {
            const uint32_t index = i * perChannel + k;
            AnimationKey key = {.time = (float)k / 32.0f};
            if (kind == ANIMATION_ROTATION)
                key.value[3] = 1.0f;
            else
            {
                key.value[0] = (float)(index + 1u) / 256.0f;
                key.value[1] = key.value[2] = 1.0f;
            }
            keys[index] = key;
        }
    }
    return (AnimationData){
        channels, count, keys, count * perChannel, joints, bones, (float)(perChannel - 1u) / 32.0f};
}

static uint64_t Verify(const LaiueAnimationServiceV1 *api, const AnimationData *data, uint32_t size,
                       uint32_t expected)
{
    uint32_t status = 0u;
    LaiueAnimationV1 *clip = api->loadMemory(bytes, size, &status);
    Require(status == expected && (clip != NULL) == (expected == LAIUE_ANIMATION_LOAD_OK));
    uint64_t hash = status;
    for (uint32_t i = 0u; i < size; ++i)
        hash = hash * 31u + bytes[i];
    if (!clip)
        return hash;
    LaiueAnimationViewV1 view = {.structSize = sizeof(view)};
    Require(api->getView(clip, &view) && !view.flags && view.duration == data->duration &&
            view.channelCount == data->channelCount && view.keyCount == data->keyCount &&
            view.jointCount == data->jointCount);
    for (uint32_t i = 0u; i < view.channelCount; ++i)
    {
        const AnimationChannel *source = &data->channels[i];
        const AnimationKey *last = &data->keys[source->firstKey + source->keyCount - 1u];
        LaiueAnimationChannelV1 channel;
        LaiueAnimationValueV1 value;
        Require(api->getChannel(clip, i, &channel) && channel.kind == source->kind &&
                channel.target == source->target && channel.keyCount == source->keyCount &&
                channel.interpolation == source->interpolation);
        Require(api->sampleChannel(clip, i, view.duration, 0u, &value));
        for (uint32_t j = 0u; j < 4u; ++j)
            Require(value.value[j] == last->value[j]);
        hash = hash * 31u + channel.target;
    }
    api->release(clip);
    return hash;
}

static void Measure(const LaiueAnimationServiceV1 *api, const char *name, AnimationData data,
                    bool duplicate)
{
    uint32_t size = 0u;
    Require(AnimationEncode(&data, bytes, sizeof(bytes), &size) == ANIMATION_OK);
    if (duplicate)
    {
        /* V1 stores the target at offset 4 in each 20-byte channel record.
         * Duplicate only the final pair, leaving all key ranges intact. */
        Require(data.channelCount >= 2u);
        uint8_t *target =
            bytes + ANIMATION_LK_HEADER_BYTES + (size_t)(data.channelCount - 1u) * 20u + 4u;
        memcpy(target, target - 20u, 4u);
    }
    const uint32_t expected =
        duplicate ? LAIUE_ANIMATION_LOAD_INVALID_CLIP : LAIUE_ANIMATION_LOAD_OK;
    const uint64_t checksum = Verify(api, &data, size, expected);
    uint32_t repetitions = 1u;
    uint64_t elapsed;
    for (;;)
    {
        uint32_t loaded = 0u, mismatches = 0u;
        const uint64_t start = PlatformMonotonicNanoseconds();
        for (uint32_t i = 0u; i < repetitions; ++i)
        {
            uint32_t status = 0u;
            LaiueAnimationV1 *clip = api->loadMemory(bytes, size, &status);
            mismatches |= status ^ expected;
            if (clip)
            {
                ++loaded;
                api->release(clip);
            }
        }
        elapsed = PlatformMonotonicNanoseconds() - start;
        Require(loaded == (duplicate ? 0u : repetitions) && !mismatches);
        if (elapsed >= UINT64_C(15000000) || repetitions >= (1u << 20))
            break;
        repetitions *= 2u;
    }
    LaiueTestRuntimeWrite(name);
    BenchmarkColumn(data.channelCount);
    BenchmarkColumn(data.keyCount);
    BenchmarkColumn(data.jointCount);
    BenchmarkColumn(size);
    BenchmarkColumn(expected);
    BenchmarkColumn(repetitions);
    BenchmarkColumn(elapsed);
    BenchmarkColumn(checksum);
    LaiueTestRuntimeWrite("\n");
}

LAIUE_TEST_ENTRY(AnimationLoadBenchmarkEntryPoint)
{
    const LaiueAnimationServiceV1 *api = LaiueAnimationGetStaticServiceV1();
    Require(api && api->loadMemory && api->release && api->getView && api->getChannel &&
            api->sampleChannel);
    LaiueTestRuntimeWrite(
        "scenario,channels,keys,joints,clip_bytes,status,repetitions,total_ns,checksum\n");
    Measure(api, "empty", Fixture(0u, 1u, 0u), false);
    Measure(api, "few", Fixture(4u, 2u, 0u), false);
    Measure(api, "skeleton", Fixture(192u, 16u, 64u), false);
    Measure(api, "dense_keys", Fixture(4u, 16384u, 0u), false);
    Measure(api, "sparse_targets", Fixture(256u, 8u, 0u), false);
    Measure(api, "scalar_limit", Fixture(4096u, 1u, 0u), false);
    Measure(api, "late_duplicate", Fixture(4096u, 1u, 0u), true);
    AnimationData varied = Fixture(4096u, 1u, 0u);
    for (uint32_t i = 0u; i < varied.channelCount; ++i)
    {
        /* Different high bits and irregular strides, with unique low bits. */
        const uint32_t high = (uint32_t)((uint64_t)i * i * 65537u);
        channels[i].target = (high << 12u) | i;
    }
    Measure(api, "irregular_ids", varied, false);
    for (uint32_t i = 0u; i < varied.channelCount; ++i)
        channels[i].target = i << 20u;
    Measure(api, "shared_low_bits", varied, false);
    for (uint32_t i = 0u; i < varied.channelCount; ++i)
        channels[i].target = i;
    Measure(api, "sequential_ids", varied, false);
    LAIUE_TEST_SUCCESS();
}
