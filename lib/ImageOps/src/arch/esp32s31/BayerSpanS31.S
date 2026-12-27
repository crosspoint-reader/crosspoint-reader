#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include <sdkconfig.h>
#endif

#include "ImageOpsConfig.h"

#if IMAGE_OPS_USE_SIMD && CONFIG_IDF_TARGET_ESP32S31
    .text
    .balign 4
    .global imageOpsBayerSpanBlocks
    .type imageOpsBayerSpanBlocks, @function

// a0=input, a1=output, a2=16-pixel blocks (not 0), a3=Bayer offsets, a4=constants.
// All addresses must be 16-byte aligned. QR registers and SAR are caller-saved.
imageOpsBayerSpanBlocks:
    esp.vld.128.ip q1, a3, 0
    esp.vld.128.ip q2, a4, 16
    esp.vld.128.ip q3, a4, 0
    li a5, 6
    esp.movx.w.sar a5
0:
    esp.vld.128.ip q0, a0, 16
    addi a2, a2, -1
    esp.xorq q0, q0, q2
    esp.vadd.s8 q0, q0, q1  // saturates
    esp.xorq q0, q0, q2
    // Shift each word; the mask removes inter-byte bits and the fill.
    esp.vsr.u32 q0, q0
    esp.andq q0, q0, q3
    esp.vst.128.ip q0, a1, 16
    bnez a2, 0b
    ret
    .size imageOpsBayerSpanBlocks, .-imageOpsBayerSpanBlocks
#endif
