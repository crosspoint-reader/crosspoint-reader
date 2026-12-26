// ESP32-S31 (Metalio Plus): keep FreeRTOS's end-of-stack watchpoint off.
//
// The prebuilt core sets CONFIG_FREERTOS_WATCHPOINT_END_OF_STACK, so every context switch arms
// a CPU store trigger on the task's stack end (vPortSetStackWatchpoint). While it is armed, plain
// CPU code on the S31 takes about 1.7x the cycles. The prebuilt core is kept (USB MSC needs its
// TinyUSB build), so instead of rebuilding it the Plus environments link with
// -Wl,--wrap=vPortSetStackWatchpoint and this no-op replaces every call: FreeRTOS tasks.c and
// esp_system's shared-stack helper call it from other objects, which the wrap redirects. It is
// in IRAM like vTaskSwitchContext, its caller.
//
// Stack overflows are still caught by the hardware stack guard, FreeRTOS's canary check and
// -fstack-protector; only the watchpoint's fault on the exact store is lost.
//
// Remove this (and the wrap flags) once the core is built without the option, or once arming
// the trigger no longer slows the S31: re-measure after a core update.
#include <esp_attr.h>
#include <sdkconfig.h>

#if CONFIG_IDF_TARGET_ESP32S31 && FREEINK_S31_NO_STACK_WATCHPOINT

extern "C" void IRAM_ATTR __wrap_vPortSetStackWatchpoint(void* /*stackStart*/) {}

#endif
