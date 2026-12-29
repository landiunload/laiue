#pragma once

#include "media/mp3_decode.h"
#include "media/wave_decode.h"

/* Prepared metadata is private to the opener. Keep the source stable and
 * pass the plan unchanged. Start copies all needed state into separate,
 * pointer-aligned scratch and performs no reads. The plan may then expire. */
typedef struct SoundStreamPlan
{
    SoundReader reader;
    SoundInfo info;
    SoundFormat format;
    union
    {
        WaveInfo wave;
        Mp3Info mp3;
    } codec;
} SoundStreamPlan;

SoundStatus SoundStreamPrepare(const SoundReader *reader, SoundStreamPlan *outPlan);
SoundStatus SoundStreamStart(const SoundStreamPlan *plan, void *scratch, uint32_t scratchBytes,
                             SoundStream **outStream);
