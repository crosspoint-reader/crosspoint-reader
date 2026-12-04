#pragma once

// XTC reader view modes are available on the original X3/X4 firmware profiles.
// Keep the capability in a shared header so low-level input and activity
// routing do not depend on a reader activity header to select it.
#if (defined(FREEINK_DEVICE_X3) && FREEINK_DEVICE_X3) || (defined(FREEINK_DEVICE_X4) && FREEINK_DEVICE_X4)
#define XTC_ZOOM_SUPPORTED 1
#else
#define XTC_ZOOM_SUPPORTED 0
#endif
