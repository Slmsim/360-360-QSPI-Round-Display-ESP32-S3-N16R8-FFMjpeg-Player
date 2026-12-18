#include <Arduino.h>
#include <atomic>
#include <new>
#include <string.h>
#include "JPEGDEC_Circle.h"
#include "SimdIDCT.h"
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include "JpegPixelOutput.h"
#include "ST77916Panel.h"
#include "HybridFrameInput.h"
#include "AdaptivePrefixCache.h"
#include "PanelInit.h"
#include "PlaybackStats.h"

// Upper playback rate. Match this to the encoded video frame rate if desired.
constexpr uint32_t VIDEO_FPS = 60;
constexpr uint32_t FRAME_PERIOD_US = 1000000UL / VIDEO_FPS;
constexpr int LCD_BACKLIGHT_PIN = 11;
constexpr int LCD_RESET_PIN = 9;
constexpr size_t MAX_JPEG_BYTES = 128 * 1024;
constexpr size_t CACHE_LIMIT = (72 * 1024 * 1024) / 10; // 7.2 MiB, leaves PSRAM margin after RGB slots.
constexpr size_t CACHE_HEADROOM = 64 * 1024;
constexpr unsigned RGB_SLOTS = 3;
constexpr uint8_t ACTIVE_IDCT_PROFILE = IDCT_FOUR_COLUMNS;
static_assert(JPEG_ENABLE_S3_IDCT_ROWS2 && JPEG_S3_IDCT_AVAILABLE, "ESP32-S3 SIMD is required");
constexpr bool REPORT_FRAME_STATS = true;
constexpr uint32_t FRAME_STATS_PERIOD_US = 2000000;


constexpr uint16_t YIELD_EVERY_JOBS = 1;
constexpr uint32_t WATCHDOG_TIMEOUT_MS = 5000;

struct Frame {
  uint32_t sequence, decodeUs;
  size_t number;
  uint8_t slot;
  bool native;
  bool ok;
};
struct Job { Frame frame; uint8_t *data; size_t bytes; };
TransferWindow *windows = nullptr; // Owned by displayTask after setup.
File video;
MjpegReader reader(video);
HybridFrameInput frameInput;
ST77916Panel panel;
JPEGDEC firstDecoder;
JPEGDEC *decoders[2] = {};
uint16_t *rgb[RGB_SLOTS] = {};
QueueHandle_t freeFrames, jobs[2], results[2];
std::atomic<bool> playing{false};
uint32_t appliedWatchdogTimeoutMs = 0;
uint32_t sequence = 0;
size_t frameNumber = 0;

void fail(const char *message) {
  Serial.printf("ERROR,%s\n", message);
  playing = false;
}

bool configureTaskWatchdog(uint32_t timeoutMs, esp_err_t &result) {
  esp_task_wdt_config_t config = {};
  config.timeout_ms = timeoutMs;
  config.idle_core_mask = (1U << portNUM_PROCESSORS) - 1U;
  // Keep the task watchdog fail-fast on timeout.
  config.trigger_panic = true;
  result = esp_task_wdt_reconfigure(&config);
  if (result == ESP_ERR_INVALID_STATE) {
    // The application may be built with automatic TWDT startup disabled.
    result = esp_task_wdt_init(&config);
  }
  return result == ESP_OK;
}

bool decodeOne(JPEGDEC &decoder, Job &job, JpegPixelOutput &pixels) {
  if (!decoder.openRAM(job.data, job.bytes, JpegPixelOutput::draw)) return false;
  bool ok = false;
  if (decoder.getWidth() == 360 && decoder.getHeight() == 360 &&
      decoder.getJPEGType() == JPEG_MODE_BASELINE) {
    decoder.setUserPointer(&pixels);
    decoder.setPixelType(RGB565_BIG_ENDIAN);
    decoder.setIDCTProfile(ACTIVE_IDCT_PROFILE);
    decoder.setBlockProfile(BLOCK_SOLID | BLOCK_LAZY_CLEAR);
    decoder.setHuffmanFastPath(true);
    job.frame.native = decoder.getSubSample() == 0x22;
    ok = decoder.decode(0, 0, 0) && decoder.getLastError() == JPEG_SUCCESS;
  }
  decoder.close();
  return ok;
}

void decodeWorker(void *argument) {
  const unsigned worker = reinterpret_cast<uintptr_t>(argument);
  JPEGDEC &decoder = *decoders[worker];
  JpegPixelOutput pixels;
  for (;;) {
    Job job;
    xQueueReceive(jobs[worker], &job, portMAX_DELAY);
    Frame &frame = job.frame;
    pixels.reset(rgb[frame.slot]);
    const uint32_t decodeStarted = micros();
    frame.ok = decodeOne(decoder, job, pixels);
    frame.decodeUs = micros() - decodeStarted;
    xQueueSend(results[worker], &frame, portMAX_DELAY);
    delay(1);
  }
}

void displayTask(void *) {
  const size_t count = reader.frameCount();
  WindowPlan plan(windows, count);
  PlaybackStats stats;
  uint32_t displayed = 0, nextAt = 0;
  size_t expected = 0;
  bool first = true;
  int held = -1;

  for (;;) {
    Frame frame;
    xQueueReceive(results[displayed % 2], &frame, portMAX_DELAY);
    if (!frame.ok || frame.sequence != displayed || frame.number != expected) {
      fail("JPEG decode or frame order failed");
      xQueueSend(freeFrames, &frame.slot, portMAX_DELAY);
      vTaskDelete(nullptr);
      return;
    }
    if (++expected == count) expected = 0;

    const bool learning = plan.learning();
    const bool enabled = plan.enabled();
    const auto *current = rgb[frame.slot];
    const auto rect = plan.next(frame.number, held < 0 ? nullptr : rgb[held], current, frame.native);
    if (enabled && !plan.enabled()) {
      Serial.printf("LCD_FALLBACK,reason=%s,mode=full-frame\n",
                    frame.native ? "invalid_window" : "requires_420");
    }

    if (!first) while (static_cast<int32_t>(nextAt - micros()) > 0) delay(1);
    const uint32_t started = micros();
    panel.writeFrame(current, rect);
    const uint32_t completedAt = micros();

    // DMA has drained. Keep just the last frame while learning transitions.
    if (held >= 0) {
      const uint8_t old = uint8_t(held);
      xQueueSend(freeFrames, &old, portMAX_DELAY);
      held = -1;
    }
    if (plan.learning()) held = frame.slot;
    else xQueueSend(freeFrames, &frame.slot, portMAX_DELAY);
    if (first) digitalWrite(LCD_BACKLIGHT_PIN, HIGH);

    if (learning && !plan.learning()) {
      Serial.printf("LEARN_DONE,frames=%u,ready=%u,includes_wrap=%u\n",
                    unsigned(count), unsigned(plan.enabled()), unsigned(plan.enabled()));
    } else if (learning && frame.number && frame.number % 100 == 0) {
      Serial.printf("LEARN_PROGRESS,frames=%u\n", unsigned(frame.number));
    }
    if (REPORT_FRAME_STATS) {
      if (first || (learning && !plan.learning())) {
        stats.reset(completedAt);
      } else if (!learning) {
        stats.record(completedAt, frame.decodeUs, completedAt - started, rect.bytes());
        if (completedAt - stats.start >= FRAME_STATS_PERIOD_US) {
          if (Serial.availableForWrite() >= 200) stats.report(displayed + 1);
          stats.reset(completedAt);
        }
      }
    }
    if (first || static_cast<int32_t>(started - nextAt) >= static_cast<int32_t>(FRAME_PERIOD_US))
      nextAt = started;
    nextAt += FRAME_PERIOD_US;
    ++displayed;
    first = false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(300);
  esp_err_t watchdogResult = ESP_OK;
  const bool watchdogConfigured = configureTaskWatchdog(WATCHDOG_TIMEOUT_MS, watchdogResult);
  appliedWatchdogTimeoutMs = watchdogConfigured ? WATCHDOG_TIMEOUT_MS : 0;
  Serial.printf("PLAYBACK_CONFIG,yield_every_jobs=%u,wdt_requested_ms=%u,wdt_applied_ms=%u\n",
                static_cast<unsigned>(YIELD_EVERY_JOBS), static_cast<unsigned>(WATCHDOG_TIMEOUT_MS),
                static_cast<unsigned>(appliedWatchdogTimeoutMs));
  if (!watchdogConfigured) Serial.printf("WDT_CONFIG_ERROR,err=%s\n", esp_err_to_name(watchdogResult));
  pinMode(LCD_BACKLIGHT_PIN, OUTPUT); digitalWrite(LCD_BACKLIGHT_PIN, LOW);
  if (!LittleFS.begin(false)) { fail("LittleFS mount failed"); return; }
  video = LittleFS.open("/video.mjpeg", "r");
  if (!video || video.isDirectory() || !video.size()) { fail("missing /video.mjpeg"); return; }
  for (unsigned i = 0; i < RGB_SLOTS; ++i) {
    rgb[i] = static_cast<uint16_t *>(heap_caps_aligned_alloc(64, 360 * 360 * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!rgb[i]) { fail("RGB PSRAM allocation failed"); return; }
    memset(rgb[i], 0, 360 * 360 * sizeof(uint16_t)); // Seed untouched corners once.
  }
  Serial.println("Indexing JPEG frames...");
  if (!reader.buildIndex(MAX_JPEG_BYTES)) { fail("invalid video or JPEG larger than 128 KiB"); return; }

  // Mode 1 caches the whole video. Mode 2 reserves tail input buffers first,
  // then caches a prefix ending at a complete JPEG boundary.
  const bool full = reader.cacheVideo(CACHE_LIMIT);
  if (!frameInput.begin(reader, RGB_SLOTS)) { fail("JPEG input allocation failed"); return; }
  if (!full) {
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    const size_t freeBytes = heap_caps_get_free_size(caps);
    const size_t largest = heap_caps_get_largest_free_block(caps);
    AdaptiveCacheInfo info;
    if (!cacheAdaptivePrefix(reader, CACHE_LIMIT, freeBytes, largest, CACHE_HEADROOM, info)) {
      fail("prefix cache allocation or flash read failed"); return;
    }
  }
  // Allocate only after reserving the original player cache and tail buffers.
  const size_t planBytes = reader.frameCount() * sizeof(TransferWindow);
  const size_t freeRam = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (planBytes + CACHE_HEADROOM <= freeRam)
    windows = static_cast<TransferWindow *>(heap_caps_malloc(planBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (windows) Serial.printf("LEARN_START,frames=%u,table_bytes=%u\n", unsigned(reader.frameCount()), unsigned(planBytes));
  else Serial.println("LCD_FALLBACK,reason=window_memory,mode=full-frame");
  const bool whole = reader.cachedFrameCount() == reader.frameCount();
  Serial.printf("PLAYBACK,mode=%s,video_bytes=%u,frames=%u,cached_bytes=%u,cached_frames=%u,input_bytes=%u\n",
      whole ? "1-full-cache" : "2-prefix-flash", static_cast<unsigned>(video.size()),
      static_cast<unsigned>(reader.frameCount()), static_cast<unsigned>(reader.cachedBytes()),
      static_cast<unsigned>(reader.cachedFrameCount()), static_cast<unsigned>(frameInput.allocatedBytes()));
  const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  Serial.printf("PSRAM,free=%u,largest=%u\n", static_cast<unsigned>(heap_caps_get_free_size(caps)),
      static_cast<unsigned>(heap_caps_get_largest_free_block(caps)));
  Serial.println("OUTPUT,mode=callback-psram");
  Serial.println("CIRCLE_MCU_SKIP,enabled=baseline-360x360-16x16-only,partial-edge-mcus=decoded");

  const int displayCore = xPortGetCoreID() == 0 ? 1 : 0;
  if (!panel.begin(displayCore)) { fail("LCD initialization failed"); return; }
  Serial.println("LCD_CONFIG,mode=adaptive-sram,clock_hz=40000000,chunk_bytes=16384,slots=2,sram_bytes=32768,queue_depth=4");
  freeFrames = xQueueCreate(RGB_SLOTS, sizeof(uint8_t));
  if (!freeFrames) { fail("frame queue allocation failed"); return; }
  for (uint8_t i = 0; i < RGB_SLOTS; ++i) xQueueSend(freeFrames, &i, 0);
  decoders[0] = &firstDecoder;
  void *workspace = heap_caps_aligned_alloc(16, sizeof(JPEGDEC), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!workspace) { fail("second decoder allocation failed"); return; }
  decoders[1] = new (workspace) JPEGDEC;
  for (unsigned i = 0; i < 2; ++i) {
    jobs[i] = xQueueCreate(1, sizeof(Job)); results[i] = xQueueCreate(1, sizeof(Frame));
    if (!jobs[i] || !results[i]) { fail("decoder queue allocation failed"); return; }
  }
  pinMode(LCD_RESET_PIN, OUTPUT); digitalWrite(LCD_RESET_PIN, HIGH); delay(20);
  digitalWrite(LCD_RESET_PIN, LOW); delay(120); digitalWrite(LCD_RESET_PIN, HIGH); delay(120);
  panel.initialize(panelInit, sizeof(panelInit));
  for (unsigned i = 0; i < 2; ++i) {
    if (xTaskCreatePinnedToCore(decodeWorker, i ? "jpeg-core1" : "jpeg-core0", 8192,
        reinterpret_cast<void *>(static_cast<uintptr_t>(i)), 1, nullptr, i) != pdPASS) {
      fail("decoder task creation failed"); return;
    }
  }
  if (xTaskCreatePinnedToCore(displayTask, "lcd-player", 6144, nullptr, 2, nullptr, displayCore) != pdPASS) {
    fail("display task creation failed"); return;
  }
  playing = true;
}

void loop() {
  if (!playing) { delay(20); return; }
  Frame frame{};
  if (xQueueReceive(freeFrames, &frame.slot, pdMS_TO_TICKS(10)) != pdTRUE) return;
  frame.sequence = sequence;
  frame.number = frameNumber;
  uint8_t *data = nullptr; size_t bytes = 0;
  if (!frameInput.read(frameNumber, frame.slot, data, bytes)) {
    xQueueSend(freeFrames, &frame.slot, portMAX_DELAY);
    fail("frame read failed"); return;
  }
  if (++frameNumber == reader.frameCount()) frameNumber = 0;
  Job job{frame, data, bytes};
  xQueueSend(jobs[sequence % 2], &job, portMAX_DELAY);
  ++sequence;
}
