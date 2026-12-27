#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

#include "ImageOpsConfig.h"

#if IMAGE_OPS_USE_SIMD && CONFIG_IDF_TARGET_ESP32S31
    .text
    .balign 4
    .global imageOpsRgb24GrayBlocks
    .type imageOpsRgb24GrayBlocks, @function

// a0=RGB24/BGR24 at any address, a1=16-byte-aligned gray, a2=16-pixel blocks (not 0),
// a3=vectors of 16-bit weights in the input's channel order; only their low bytes are used.
// Reads only 16-byte lines that hold input bytes. QR/QACC/SAR_BYTE are caller-saved.
imageOpsRgb24GrayBlocks:
    esp.vldbc.8.ip q4, a3, 16
    esp.vldbc.8.ip q5, a3, 16
    esp.vldbc.8.ip q6, a3, 0
    li a4, 8
0:
    // The last line is the one with byte 47: with aligned input it is the third again.
    addi a5, a0, 47
    esp.vld.128.ip q3, a5, 0
    esp.ld.128.usar.ip q0, a0, 16
    esp.vld.128.ip q1, a0, 16
    esp.vld.128.ip q2, a0, 16
    addi a2, a2, -1
    esp.src.q q0, q0, q1
    esp.src.q q1, q1, q2
    esp.src.q q2, q2, q3
    esp.vunzipt.8 q0, q1, q2
    esp.zero.qacc
    esp.vmulas.u8.qacc q0, q4
    esp.vmulas.u8.qacc q1, q5
    esp.vmulas.u8.qacc q2, q6
    esp.srcmb.u8.qacc q0, a4, 0
    esp.vst.128.ip q0, a1, 16
    bnez a2, 0b
    ret
    .size imageOpsRgb24GrayBlocks, .-imageOpsRgb24GrayBlocks
#endif
