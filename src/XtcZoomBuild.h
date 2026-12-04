#pragma once

// XTC zoom is a feature of the original X3/X4 firmware profiles only. Keep the
// capability in a shared header: low-level input code and ActivityManager must
// not depend on a reader activity header to select it.
#if (defined(FREEINK_DEVICE_X3) && FREEINK_DEVICE_X3) || (defined(FREEINK_DEVICE_X4) && FREEINK_DEVICE_X4)
#define XTC_ZOOM_SUPPORTED 1
#else
#define XTC_ZOOM_SUPPORTED 0
#endif
