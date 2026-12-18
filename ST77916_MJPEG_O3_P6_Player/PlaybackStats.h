#pragma once
#include <Arduino.h>
#include "TransferWindow.h"

struct PlaybackStats {
  uint32_t start = 0, previous = 0, frames = 0, intervals = 0, maxUs = 0, slow = 0;
  uint64_t intervalUs = 0, decodeUs = 0, lcdUs = 0, payload = 0;
  uint32_t full = 0, empty = 0, late20 = 0;
  uint32_t histogram[101] = {}; // 1 ms bins, overflow after 100 ms

  void reset(uint32_t time) {
    *this = {};
    start = previous = time;
  }

  void record(uint32_t completed, uint32_t decode, uint32_t lcd, size_t bytes) {
    ++frames;
    decodeUs += decode;
    lcdUs += lcd;
    payload += bytes;
    full += bytes == TransferWindow::FULL_BYTES;
    empty += !bytes;
    const uint32_t delta = completed - previous;
    previous = completed;
    const uint32_t bucket = delta ? (delta-1)/1000 : 0;
    ++histogram[bucket > 100 ? 100 : bucket];
    ++intervals;
    intervalUs += delta;
    if (delta > maxUs) maxUs = delta;
    if (delta >= 100000) ++slow;
    if (delta >= 20000) ++late20;
  }

  void report(unsigned total) const {
    const uint32_t target = (intervals * 95u + 99u) / 100u;
    uint32_t accumulated = 0;
    int p95 = -1;
    for (int i = 0; i < 100; ++i) {
      accumulated += histogram[i];
      if (accumulated >= target) { p95 = i+1; break; }
    }
    Serial.printf("PLAYBACK_STATS,frames=%u,total=%u,fps=%.2f,avg_ms=%.2f,p95_upper_ms=%d,max_ms=%.2f,ge100ms=%u,decode_avg_ms=%.2f,lcd_avg_us=%u,lcd_avg_bytes=%u,saved_pct=%.1f,full=%u,partial=%u,skip=%u,ge20ms=%u\n",
        unsigned(frames), total, 1000000.0 * frames / intervalUs,
        double(intervalUs) / intervals / 1000, p95, maxUs / 1000.0, unsigned(slow),
        double(decodeUs) / frames / 1000, unsigned((lcdUs + frames/2) / frames),
        unsigned((payload+frames/2)/frames), 100.0*(1.0-double(payload)/frames/TransferWindow::FULL_BYTES),
        unsigned(full), unsigned(frames-full-empty), unsigned(empty), unsigned(late20));
  }
};
