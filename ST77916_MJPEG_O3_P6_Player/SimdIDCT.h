#pragma once

// 0 uses the original scalar row pass. 1 enables rows2 on supported ESP32-S3 builds.
#ifndef JPEG_IDCT_TEST_PROFILE
#define JPEG_IDCT_TEST_PROFILE 1
#endif
#if JPEG_IDCT_TEST_PROFILE != 0 && JPEG_IDCT_TEST_PROFILE != 1
#error "JPEG_IDCT_TEST_PROFILE must be 0 or 1"
#endif
#define JPEG_ENABLE_S3_IDCT_ROWS2 JPEG_IDCT_TEST_PROFILE

// Set to 1 in a correctness build. Timing comparisons use 0.
#ifndef JPEG_VERIFY_EXPERIMENTAL_IDCT
#define JPEG_VERIFY_EXPERIMENTAL_IDCT 0
#endif

#ifndef __ASSEMBLER__
enum { IDCT_BASELINE = 0, IDCT_COLUMN_ZERO = 1, IDCT_FOUR_COLUMNS = 2 };
#endif

#define JPEG_S3_IDCT_AVAILABLE 0
#if defined(ARDUINO_ARCH_ESP32) && !defined(NO_SIMD)
#if __has_include("dsps_fft2r_platform.h")
#include "dsps_fft2r_platform.h"
#if dsps_fft2r_sc16_aes3_enabled == 1
#undef JPEG_S3_IDCT_AVAILABLE
#define JPEG_S3_IDCT_AVAILABLE 1
#endif
#endif
#endif

#if JPEG_ENABLE_S3_IDCT_ROWS2 && JPEG_S3_IDCT_AVAILABLE && !defined(__ASSEMBLER__)
#include <stdint.h>

extern "C" void s3_idct_rows2(const int16_t *columns, uint8_t *output,
                             const int16_t *constants);
extern "C" void s3_idct_rows4(const int16_t *columns, uint8_t *output,
                             const int16_t *constants);

static inline bool JPEGTryS3IDCTRows2(int16_t *block)
{
    alignas(16) int16_t columns[16];
    static const int16_t constants[] = {217, 145, 51, 1, 128, 255};
    for (unsigned row = 0; row < 8; ++row) {
        const int dc = block[row * 8];
        const int ac = block[row * 8 + 1];
        const int magnitude = (dc < 0 ? -dc : dc) + (ac < 0 ? -ac : ac);
        // Keep signed 16-bit intermediates and the scalar lookup index in range.
        if (magnitude > 16000) return false;
        columns[row] = dc;
        columns[8 + row] = ac;
    }
    s3_idct_rows2(columns, reinterpret_cast<uint8_t *>(block), constants);
    return true;
}

static inline bool JPEGTryS3IDCTRows4(int16_t *block)
{
    alignas(16) int16_t columns[32];
    alignas(16) static const int16_t constants[] = {362, 473, 277, 669, 106, 1, 128, 255};
    for (unsigned row = 0; row < 8; ++row) {
        const int a = block[row * 8];
        const int b = block[row * 8 + 1];
        const int c = block[row * 8 + 2];
        const int d = block[row * 8 + 3];
        const int even = (a < 0 ? -a : a) + (c < 0 ? -c : c);
        const int odd = (b < 0 ? -b : b) + (d < 0 ? -d : d);
        // The largest odd product after shifting is at most (669/256)*odd+1.
        // The combined odd output is at most (302/256)*odd+3 after cancellation.
        // This keeps intermediate lanes signed and the final scalar table index in range.
        if (even + 2 * odd > 16000) return false;
        columns[row] = a;
        columns[8 + row] = b;
        columns[16 + row] = c;
        columns[24 + row] = d;
    }
    s3_idct_rows4(columns, reinterpret_cast<uint8_t *>(block), constants);
    return true;
}
#endif
