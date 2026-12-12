#if defined(ARDUINO) || defined(ESP_PLATFORM)
#include "sdkconfig.h"
#endif

#include "ImageOpsConfig.h"

#if USE_SIMD_S3_PIE
    .text
    .align 4
    .global imageOpsOrderedSpanS3Blocks
    .type imageOpsOrderedSpanS3Blocks, @function

// a2=input, a3=output, a4=16-pixel blocks, a5=phase data, a6=constants.
// a7=-1 for 16-byte-aligned offsets, or x phase for 8-byte-aligned thresholds.
// Input, output and constants are 16-byte aligned. QR registers and shifts are caller-saved.
imageOpsOrderedSpanS3Blocks:
    entry a1, 16
    bgez a7, .Lcalibrated
    ee.vld.128.ip q1, a5, 0
    ee.vld.128.ip q2, a6, 16
    ee.vld.128.ip q3, a6, 0
    movi a7, 6
    wsr.sar a7
    loopnez a4, .LimageOpsOrderedEnd
        ee.vld.128.ip q0, a2, 16
        ee.xorq q0, q0, q2
        ee.vadds.s8 q0, q0, q1
        ee.xorq q0, q0, q2
        // Shift each word; the mask removes inter-byte bits and sign extension.
        ee.vsr.32 q0, q0
        ee.andq q0, q0, q3
        ee.vst.128.ip q0, a3, 16
.LimageOpsOrderedEnd:
    retw.n

.Lcalibrated:
    // Repeat each eight-column threshold row, then rotate to the starting x phase.
    wur.sar_byte a7
    ee.vld.h.64.ip q1, a5, 0
    ee.vld.l.64.ip q1, a5, 8
    ee.vld.h.64.ip q2, a5, 0
    ee.vld.l.64.ip q2, a5, 8
    ee.vld.h.64.ip q3, a5, 0
    ee.vld.l.64.ip q3, a5, 8
    ee.src.q q1, q1, q1
    ee.src.q q2, q2, q2
    ee.src.q q3, q3, q3
    ee.vld.128.ip q7, a6, 16
    ee.vld.128.ip q6, a6, 0
    loopnez a4, .LcalibratedEnd
        ee.vld.128.ip q0, a2, 16
        ee.xorq q0, q0, q7
        // Each threshold above the pixel subtracts one from level 3.
        ee.vcmp.lt.s8 q4, q0, q1
        ee.vcmp.lt.s8 q5, q0, q2
        ee.vadds.s8 q4, q4, q5
        ee.vcmp.lt.s8 q5, q0, q3
        ee.vadds.s8 q4, q4, q5
        ee.vadds.s8 q4, q4, q6
        ee.vst.128.ip q4, a3, 16
.LcalibratedEnd:
    retw.n
    .size imageOpsOrderedSpanS3Blocks, .-imageOpsOrderedSpanS3Blocks
#endif
