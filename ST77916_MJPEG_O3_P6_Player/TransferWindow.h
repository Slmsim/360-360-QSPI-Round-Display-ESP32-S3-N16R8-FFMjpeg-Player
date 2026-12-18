#pragma once
#include <stdint.h>
#include <string.h>

// Half-open coordinates on an 8-pixel grid. One entry per transition,
// including last -> first. Four bytes per frame regardless of clip content.
struct TransferWindow {
  uint8_t left, top, right, bottom;
  static constexpr unsigned SIDE = 360, STEP = 8, N = SIDE / STEP;
  static constexpr size_t STRIDE = SIDE * sizeof(uint16_t);
  static constexpr size_t FULL_BYTES = SIDE * STRIDE;

  static constexpr TransferWindow full() { return {0, 0, N, N}; }
  unsigned x() const { return left * STEP; }
  unsigned y() const { return top * STEP; }
  unsigned width() const { return (right - left) * STEP; }
  unsigned height() const { return (bottom - top) * STEP; }
  size_t bytes() const { return width() * height() * sizeof(uint16_t); }
  bool valid() const {
    return (left < right && right <= N && top < bottom && bottom <= N) ||
           (left == 0 && top == 0 && right == 0 && bottom == 0);
  }

  // Learn once. Only compare pixels outside the already known dirty bounds.
  // Any change, including a return to the background, expands the rectangle.
  static TransferWindow learn(const uint16_t *before, const uint16_t *after) {
    unsigned t = 0, b = N;
    while (t < b && !memcmp(before + t * STEP * SIDE, after + t * STEP * SIDE, STEP * STRIDE)) ++t;
    if (t == b) return {};
    while (b > t + 1 && !memcmp(before + (b-1) * STEP * SIDE, after + (b-1) * STEP * SIDE, STEP * STRIDE)) --b;
    unsigned l = N, r = 0;
    for (unsigned row = t * STEP; row < b * STEP && (l || r < N); ++row) {
      const uint16_t *a = before + row * SIDE, *z = after + row * SIDE;
      for (unsigned col = 0; col < l; ++col) {
        if (memcmp(a + col * STEP, z + col * STEP, STEP * sizeof(uint16_t))) {
          l = col;
          break;
        }
      }
      for (unsigned col = N; col > r; --col) {
        if (memcmp(a + (col-1) * STEP, z + (col-1) * STEP, STEP * sizeof(uint16_t))) {
          r = col;
          break;
        }
      }
    }
    if (l >= r || (r-l)*(b-t)*10 >= N*N*9) return full();
    return {uint8_t(l), uint8_t(t), uint8_t(r), uint8_t(b)};
  }

  // The DMA stream is contiguous even when the PSRAM rectangle has a stride.
  void pack(uint8_t *dst, const uint16_t *pixels, size_t offset, size_t length) const {
    const auto *src = reinterpret_cast<const uint8_t *>(pixels + y()*SIDE + x());
    const size_t line = width() * sizeof(uint16_t);
    if (line == STRIDE) {
      memcpy(dst, src + offset, length);
      return;
    }
    src += (offset / line) * STRIDE;
    size_t col = offset % line;
    while (length) {
      const size_t part = length < line-col ? length : line-col;
      memcpy(dst, src + col, part);
      dst += part;
      length -= part;
      if (length) src += STRIDE;
      col = 0;
    }
  }
};
static_assert(sizeof(TransferWindow) == 4, "Unexpected window size");

// The display task supplies frames in source order, starting at frame zero.
// Send a full first pass, including the first frame of the next loop, so
// the table also contains the transition from the last frame back to zero.
class WindowPlan {
public:
  WindowPlan(TransferWindow *table, size_t count)
      : table_(table), remaining_(table ? count : 0) {}

  bool learning() const { return remaining_ != 0; }
  bool enabled() const { return table_ != nullptr; }

  TransferWindow next(size_t number, const uint16_t *previous,
                      const uint16_t *current, bool native420) {
    if (!enabled()) return TransferWindow::full();
    if (!native420) return disable();
    if (learning()) {
      if (previous) {
        table_[number] = TransferWindow::learn(previous, current);
        --remaining_;
      }
      return TransferWindow::full();
    }
    const auto rect = table_[number];
    return rect.valid() ? rect : disable();
  }

private:
  TransferWindow *table_;
  size_t remaining_;

  TransferWindow disable() {
    table_ = nullptr;
    remaining_ = 0;
    return TransferWindow::full();
  }
};
