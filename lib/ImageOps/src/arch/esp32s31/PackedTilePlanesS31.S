#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

#include "ImageOpsConfig.h"

#if IMAGE_OPS_USE_SIMD && CONFIG_IDF_TARGET_ESP32S31
    .text
    .balign 4
    .global imageOpsPackedTilePlanes
    .type imageOpsPackedTilePlanes, @function

// a0=16 aligned packed bytes, a1=16 aligned plane bytes, a2=five aligned masks.
// QR registers and SAR are caller-saved. Left shifts saturate: the masks leave no
// bits that would be shifted out.
imageOpsPackedTilePlanes:
    esp.vld.128.ip q0, a0, 0
    esp.vld.128.ip q3, a2, 16
    esp.vld.128.ip q4, a2, 16
    esp.vld.128.ip q5, a2, 16
    esp.vld.128.ip q6, a2, 16
    esp.vld.128.ip q7, a2, 0
    // Reflect each 4x4 block across its opposite diagonal. This orders
    // columns left to right and puts the first row in the high bit.
    li a3, 10
    esp.movx.w.sar a3
    esp.vsr.u32 q1, q0
    esp.xorq q1, q1, q0
    esp.andq q1, q1, q3
    esp.vsl.u32 q2, q1
    esp.xorq q0, q0, q1
    esp.xorq q0, q0, q2
    li a3, 20
    esp.movx.w.sar a3
    esp.vsr.u32 q1, q0
    esp.xorq q1, q1, q0
    esp.andq q1, q1, q4
    esp.vsl.u32 q2, q1
    esp.xorq q0, q0, q1
    esp.xorq q0, q0, q2
    li a3, 1
    esp.movx.w.sar a3
    esp.vsr.u32 q2, q0
    esp.andq q2, q2, q5
    esp.andq q0, q0, q5
    esp.vsr.u32 q1, q0
    esp.orq q0, q0, q1
    esp.andq q0, q0, q6
    esp.vsr.u32 q1, q2
    esp.orq q2, q2, q1
    esp.andq q2, q2, q6
    li a3, 2
    esp.movx.w.sar a3
    esp.vsr.u32 q1, q0
    esp.orq q0, q0, q1
    esp.andq q0, q0, q7
    esp.vsr.u32 q1, q2
    esp.orq q2, q2, q1
    esp.andq q2, q2, q7
    // Even words hold rows 0..3, odd words 4..7. Join the nibbles
    // and store the eight low plane bytes followed by the eight high bytes.
    esp.vunzip.32 q0, q2
    li a3, 4
    esp.movx.w.sar a3
    esp.vsl.u32 q0, q0
    esp.orq q0, q0, q2
    esp.vst.128.ip q0, a1, 0
    ret
    .size imageOpsPackedTilePlanes, .-imageOpsPackedTilePlanes
#endif
