#pragma once

// Private Win32 notification shared by independent modules. No payload or
// return value. Hosts without it can still use the renderer's idle timer.
#define LAIUE_BEFORE_FRAME_WAIT L"Laiue.Window.BeforeFrameWait.1"
