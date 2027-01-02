#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

#include "ImageOpsConfig.h"

#if IMAGE_OPS_USE_SIMD && CONFIG_IDF_TARGET_ESP32S31
    .text

// a0=input, a1=output, a2=16-byte packed blocks (not 0), a3=mask; all aligned to 16 bytes.
// QR registers and SAR are caller-saved. Masks remove cross-byte shift bits and the fill.
// ZIP splits by position, interleaving the high/low fields of each input
// byte. Only the low bits of each lane are live after the final split.
    .macro split high, low
    esp.vsr.u32 \high, \low
    esp.vzip.8 \high, \low
    .endm

    .macro storeIndices source
    esp.andq \source, \source, q7
    esp.vst.128.ip \source, a1, 16
    .endm

    .balign 4
    .global imageOpsUnpackIndex4
    .type imageOpsUnpackIndex4, @function
imageOpsUnpackIndex4:
    esp.vld.128.ip q7, a3, 0
    li a4, 4
    esp.movx.w.sar a4
0:
    esp.vld.128.ip q3, a0, 16
    addi a2, a2, -1
    split q0, q3
    storeIndices q0
    storeIndices q3
    bnez a2, 0b
    ret
    .size imageOpsUnpackIndex4, .-imageOpsUnpackIndex4

    .balign 4
    .global imageOpsUnpackIndex2
    .type imageOpsUnpackIndex2, @function
imageOpsUnpackIndex2:
    esp.vld.128.ip q7, a3, 0
    li a4, 4
    li a5, 2
0:
    esp.vld.128.ip q3, a0, 16
    addi a2, a2, -1
    esp.movx.w.sar a4
    split q1, q3
    esp.movx.w.sar a5
    split q0, q1
    storeIndices q0
    storeIndices q1
    split q2, q3
    storeIndices q2
    storeIndices q3
    bnez a2, 0b
    ret
    .size imageOpsUnpackIndex2, .-imageOpsUnpackIndex2

    .balign 4
    .global imageOpsUnpackIndex1
    .type imageOpsUnpackIndex1, @function
imageOpsUnpackIndex1:
    esp.vld.128.ip q7, a3, 0
    li a4, 4
    li a5, 2
    li t3, 1
0:
    esp.vld.128.ip q3, a0, 16
    addi a2, a2, -1
    esp.movx.w.sar a4
    split q1, q3
    esp.movx.w.sar a5
    split q0, q1
    split q2, q3
    esp.movx.w.sar t3
    split q4, q0
    storeIndices q4
    storeIndices q0
    split q4, q1
    storeIndices q4
    storeIndices q1
    split q4, q2
    storeIndices q4
    storeIndices q2
    split q4, q3
    storeIndices q4
    storeIndices q3
    bnez a2, 0b
    ret
    .size imageOpsUnpackIndex1, .-imageOpsUnpackIndex1
#endif
