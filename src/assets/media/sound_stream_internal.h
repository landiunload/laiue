#pragma once

#include "media/mp3_decode.h"
#include "media/wave_decode.h"

/* A borrowed span valid until the next read. File streams can decode
 * directly from the read window instead of staging a second copy. */
typedef const uint8_t *(*SoundViewAtFn)(void *context, uint64_t offset, uint32_t count);

/* Prepared metadata is private to the opener. Keep the source stable and
 * pass the plan unchanged. Start copies all needed state into separate,
 * aligned scratch and performs no reads. The plan may then expire. */
typedef struct SoundStreamPlan
{
    SoundReader reader;
    SoundInfo info;
    SoundFormat format;
    SoundViewAtFn viewAt;
    void *viewContext;
    union
    {
        WaveInfo wave;
        Mp3Info mp3;
    } codec;
} SoundStreamPlan;

SoundStatus SoundStreamPrepare(const SoundReader *reader, SoundStreamPlan *outPlan);
/* After Prepare, before allocating scratch. Returns the required window size. */
uint32_t SoundStreamUseWaveView(SoundStreamPlan *plan, SoundViewAtFn viewAt, void *context,
                                uint32_t targetBytes);
SoundStatus SoundStreamStart(const SoundStreamPlan *plan, void *scratch, uint32_t scratchBytes,
                             SoundStream **outStream);
