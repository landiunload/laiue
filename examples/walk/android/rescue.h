#pragma once

#include <android/native_activity.h>
#include <stdint.h>

/* Owned by the Activity through the end of android_main. Zero means idle. */
volatile uint32_t *AndroidRescueFrame(ANativeActivity *activity);
