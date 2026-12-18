// ESP32-S3 PIE IDCT row pass for blocks with only columns 0/1 occupied.
// Original implementation for this player, Apache-2.0.
// Instruction semantics: Espressif ESP32-S3 TRM, Chapter 1 (PIE).
#include "SimdIDCT.h"

#if JPEG_ENABLE_S3_IDCT_ROWS2 && JPEG_S3_IDCT_AVAILABLE
    .text
    // Scale by 32, add JPEG's 128 bias, clamp, and store an 8-byte column.
    // Each scratch slot has 8 additional bytes for the transpose loads.
    .macro emit_column destination=a5, step=16
    ee.vldbc.16.ip q5,a4,0
    ee.vmul.s16 q7,q7,q5
    ee.vadds.s16 q7,q7,q6
    ee.xorq q5,q5,q5
    ee.vmax.s16 q7,q7,q5
    ee.vldbc.16.ip q5,a10,0
    ee.vmin.s16 q7,q7,q5
    ee.xorq q5,q5,q5
    ee.vunzip.8 q7,q5
    ee.vst.128.ip q7,\destination,\step
    .endm

    .macro store_rows
    addi a5,a1,16
    ee.vld.128.ip q0,a5,16
    ee.vld.128.ip q1,a5,16
    ee.vld.128.ip q2,a5,16
    ee.vld.128.ip q3,a5,16
    ee.vld.128.ip q4,a5,16
    ee.vld.128.ip q5,a5,16
    ee.vld.128.ip q6,a5,16
    ee.vld.128.ip q7,a5,0
    ee.vzip.8 q0,q1
    ee.vzip.8 q2,q3
    ee.vzip.8 q4,q5
    ee.vzip.8 q6,q7
    ee.vzip.16 q0,q2
    ee.vzip.16 q4,q6
    ee.vzip.32 q0,q4
    ee.vzip.32 q2,q6
    ee.vst.128.ip q0,a3,16
    ee.vst.128.ip q4,a3,16
    ee.vst.128.ip q2,a3,16
    ee.vst.128.ip q6,a3,0
    .endm

    .align 4
    .global s3_idct_rows2
    .type s3_idct_rows2,@function

// a2: aligned int16_t[16], column 0 followed by column 1
// a3: aligned output, 8x8 uint8_t (aliases the caller's int16_t block)
// a4: int16_t constants {217,145,51,1,128,255}
// q0=DC, q1=AC, q2=AC*217>>8, q3=AC*145>>8, q4=AC*51>>8
// q5=temporary constant/zero, q6=128, q7=output column
s3_idct_rows2:
    entry a1,160
    memw
    rsr a14,SAR
    ee.vld.128.ip q0,a2,16
    ee.vld.128.ip q1,a2,0
    movi a8,8
    wsr a8,SAR
    ee.vldbc.16.ip q5,a4,2
    ee.vmul.s16 q2,q1,q5
    ee.vldbc.16.ip q5,a4,2
    ee.vmul.s16 q3,q1,q5
    ee.vldbc.16.ip q5,a4,2
    ee.vmul.s16 q4,q1,q5
    addi a9,a4,2
    addi a10,a4,4
    ee.vldbc.16.ip q6,a9,0
    movi a8,5
    wsr a8,SAR
    addi a5,a1,16

    ee.vadds.s16 q7,q0,q1
    emit_column
    ee.vadds.s16 q7,q0,q2
    emit_column
    ee.vadds.s16 q7,q0,q3
    emit_column
    // The scalar code uses -floor(AC*51/256), hence DC+floor here.
    ee.vadds.s16 q7,q0,q4
    emit_column
    ee.vsubs.s16 q7,q0,q4
    emit_column
    ee.vsubs.s16 q7,q0,q3
    emit_column
    ee.vsubs.s16 q7,q0,q2
    emit_column
    ee.vsubs.s16 q7,q0,q1
    emit_column

    // Transpose eight byte columns back into row-major 8x8 pixels.
    store_rows
    memw
    wsr a14,SAR
    retw.n
    .size s3_idct_rows2,.-s3_idct_rows2

    .align 4
    .global s3_idct_rows4
    .type s3_idct_rows4,@function

// a2: four aligned int16 vectors, one for each column.
// a3: aligned 64-byte output. a4: {362,473,277,669,106,1,128,255}.
s3_idct_rows4:
    entry a1,224
    memw
    rsr a14,SAR
    ee.vld.128.ip q0,a2,16
    ee.vld.128.ip q1,a2,16
    ee.vld.128.ip q2,a2,16
    ee.vld.128.ip q3,a2,0
    movi a8,8
    wsr a8,SAR

    // Odd part, preserving each signed shift in the scalar calculation.
    ee.vsubs.s16 q4,q1,q3
    ee.vldbc.16.ip q7,a4,2
    ee.vmul.s16 q5,q4,q7      // tmp11
    ee.vldbc.16.ip q7,a4,2
    ee.vmul.s16 q4,q4,q7      // z5
    ee.vldbc.16.ip q7,a4,2
    ee.vmul.s16 q6,q1,q7
    ee.vsubs.s16 q6,q6,q4     // tmp10
    ee.vadds.s16 q1,q1,q3     // tmp7
    ee.vldbc.16.ip q7,a4,2
    ee.vmul.s16 q3,q3,q7
    ee.vadds.s16 q3,q3,q4     // tmp12
    ee.vsubs.s16 q3,q3,q1     // tmp6
    ee.vsubs.s16 q5,q5,q3     // tmp5
    ee.vadds.s16 q6,q6,q5     // tmp4

    // Store odd terms in output-pair order. The first 128 scratch bytes
    // hold the pixel columns, the following 64 bytes hold these terms.
    movi a6,144
    add a6,a1,a6
    ee.vst.128.ip q1,a6,16
    ee.vst.128.ip q3,a6,16
    ee.vst.128.ip q5,a6,16
    ee.vst.128.ip q6,a6,0
    ee.vldbc.16.ip q7,a4,2
    ee.vmul.s16 q4,q2,q7      // column 2 scaled by 106/256
    addi a9,a4,2
    addi a10,a4,4
    ee.vldbc.16.ip q6,a9,0    // 128 bias
    movi a8,5
    wsr a8,SAR
    addi a5,a1,16
    addi a11,a5,112
    addi a6,a11,16

    ee.vadds.s16 q3,q0,q2
    ee.vld.128.ip q1,a6,16
    ee.vadds.s16 q7,q3,q1
    emit_column a5,16
    ee.vsubs.s16 q7,q3,q1
    emit_column a11,-16

    ee.vadds.s16 q3,q0,q4
    ee.vld.128.ip q1,a6,16
    ee.vadds.s16 q7,q3,q1
    emit_column a5,16
    ee.vsubs.s16 q7,q3,q1
    emit_column a11,-16

    ee.vsubs.s16 q3,q0,q4
    ee.vld.128.ip q1,a6,16
    ee.vadds.s16 q7,q3,q1
    emit_column a5,16
    ee.vsubs.s16 q7,q3,q1
    emit_column a11,-16

    ee.vsubs.s16 q3,q0,q2
    ee.vld.128.ip q1,a6,0
    ee.vsubs.s16 q7,q3,q1
    emit_column a5,16
    ee.vadds.s16 q7,q3,q1
    emit_column a11,0

    store_rows
    memw
    wsr a14,SAR
    retw.n
    .size s3_idct_rows4,.-s3_idct_rows4
#endif
