#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

#include "ImageOpsConfig.h"

#if IMAGE_OPS_USE_SIMD && CONFIG_IDF_TARGET_ESP32S31
    .text
    .balign 4
    .global imageOpsLevelTilePlanes
    .type imageOpsLevelTilePlanes, @function

// a0=64 aligned row-major levels, a1=16 aligned plane bytes, a2=six aligned masks.
// Keep transposed columns in registers; store only eight low and eight high bytes.
// QR registers and SAR are caller-saved.
imageOpsLevelTilePlanes:
    // Read forward, but reverse the row order in registers so row 0 packs
    // into bit 7 without reversing the finished planes.
    esp.vld.h.64.ip q3, a0, 8
    esp.vld.l.64.ip q3, a0, 8
    esp.vld.h.64.ip q2, a0, 8
    esp.vld.l.64.ip q2, a0, 8
    esp.vld.h.64.ip q1, a0, 8
    esp.vld.l.64.ip q1, a0, 8
    esp.vld.h.64.ip q0, a0, 8
    esp.vld.l.64.ip q0, a0, 8
    esp.vzip.8 q0, q1
    esp.vzip.8 q2, q3
    esp.vzip.16 q0, q2
    esp.vzip.16 q1, q3
    esp.vzip.8 q0, q1
    esp.vzip.8 q2, q3
    // The masks for the next two steps are not needed: vunzip drops the bits they would clear.
    addi a2, a2, 32
    li a3, 6
    esp.movx.w.sar a3
    esp.vsr.u32 q6, q0
    esp.orq q0, q0, q6
    esp.vsr.u32 q6, q1
    esp.orq q1, q1, q6
    esp.vsr.u32 q6, q2
    esp.orq q2, q2, q6
    esp.vsr.u32 q6, q3
    esp.orq q3, q3, q6
    li a3, 12
    esp.movx.w.sar a3
    esp.vsr.u32 q6, q0
    esp.orq q0, q0, q6
    esp.vsr.u32 q6, q1
    esp.orq q1, q1, q6
    esp.vsr.u32 q6, q2
    esp.orq q2, q2, q6
    esp.vsr.u32 q6, q3
    esp.orq q3, q3, q6
    esp.vunzip.8 q0, q1
    esp.vunzip.8 q2, q3
    esp.vunzip.8 q0, q2
    esp.vld.128.ip q3, a2, 16
    esp.vld.128.ip q4, a2, 16
    esp.vld.128.ip q5, a2, 16
    li a3, 1
    esp.movx.w.sar a3
    esp.vsr.u32 q1, q0
    esp.andq q1, q1, q3
    esp.andq q0, q0, q3
    esp.vsr.u32 q6, q0
    esp.orq q0, q0, q6
    esp.andq q0, q0, q4
    esp.vsr.u32 q6, q1
    esp.orq q1, q1, q6
    esp.andq q1, q1, q4
    li a3, 2
    esp.movx.w.sar a3
    esp.vsr.u32 q6, q0
    esp.orq q0, q0, q6
    esp.andq q0, q0, q5
    esp.vsr.u32 q6, q1
    esp.orq q1, q1, q6
    esp.andq q1, q1, q5
    li a3, 4
    esp.movx.w.sar a3
    esp.vsr.u32 q6, q0
    esp.orq q0, q0, q6
    esp.vsr.u32 q6, q1
    esp.orq q1, q1, q6
    esp.vunzip.8 q0, q1
    esp.vst.128.ip q0, a1, 0
    ret
    .size imageOpsLevelTilePlanes, .-imageOpsLevelTilePlanes
#endif
