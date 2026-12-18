#pragma once
#include <Arduino.h>
#include <Arduino_DataBus.h>
#include <driver/spi_master.h>
#include <esp_heap_caps.h>
#include <string.h>
#include "TransferWindow.h"

// LCD DMA uses 16 KiB chunks, two SRAM slots in one allocation.
// Preserve the tested SPI queue depth of four; at most two requests are pending.
class ST77916Panel {
public:
  bool begin(int isrCore) {
    dma_ = static_cast<uint8_t *>(heap_caps_aligned_alloc(
        64, CHUNK_BYTES * DMA_SLOTS, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    if (!dma_) return false;

    pinMode(CS, OUTPUT);
    digitalWrite(CS, HIGH);
    spi_bus_config_t bus = {};
    bus.mosi_io_num = 4;
    bus.miso_io_num = 5;
    bus.sclk_io_num = 17;
    bus.quadwp_io_num = 6;
    bus.quadhd_io_num = 7;
    bus.data4_io_num = bus.data5_io_num = bus.data6_io_num = bus.data7_io_num = -1;
    bus.max_transfer_sz = CHUNK_BYTES;
    bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_GPIO_PINS;
    bus.isr_cpu_id = isrCore == 0 ? ESP_INTR_CPU_AFFINITY_0 : ESP_INTR_CPU_AFFINITY_1;
    if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) {
      freeBuffers(); return false;
    }

    spi_device_interface_config_t dev = {};
    dev.command_bits = 8;
    dev.address_bits = 24;
    dev.mode = 0;
    dev.clock_speed_hz = 40000000;
    dev.spics_io_num = -1;
    dev.flags = SPI_DEVICE_HALFDUPLEX;
    dev.queue_size = SPI_QUEUE_DEPTH;
    if (spi_bus_add_device(SPI2_HOST, &dev, &device_) != ESP_OK) {
      spi_bus_free(SPI2_HOST); freeBuffers(); return false;
    }
    return true;
  }

  void initialize(const uint8_t *ops, size_t length) {
    size_t p = 0;
    while (p < length) {
      const uint8_t op = ops[p++];
      if (op == BEGIN_WRITE || op == END_WRITE) continue;
      if (op == DELAY) { require(p < length); delay(ops[p++]); continue; }
      require(p < length);
      const uint8_t cmd = ops[p++];
      size_t n = 0;
      switch (op) {
        case WRITE_COMMAND_8: break;
        case WRITE_C8_D8: n = 1; break;
        case WRITE_C8_D16: n = 2; break;
        case WRITE_C8_BYTES: require(p < length); n = ops[p++]; break;
        default: require(false);
      }
      require(n <= length - p);
      command(cmd, ops + p, n);
      p += n;
    }
  }

  void writeFrame(const uint16_t *pixels, TransferWindow rect) {
    require(rect.valid());
    size_t remain = rect.bytes();
    if (!remain) return;
    ESP_ERROR_CHECK(spi_device_acquire_bus(device_, portMAX_DELAY));
    setRange(0x2a, rect.x(), rect.x() + rect.width() - 1);
    setRange(0x2b, rect.y(), rect.y() + rect.height() - 1);
    command(0x2c, nullptr, 0);

    size_t offset = 0;
    digitalWrite(CS, LOW);
    bool first = true;
    unsigned pending = 0, submitted = 0;
    const unsigned slotMask = DMA_SLOTS - 1;
    while (remain) {
      const size_t bytes = min(remain, CHUNK_BYTES);
      const unsigned slot = submitted & slotMask;
      if (pending == DMA_SLOTS) {
        reap(&transactions_[slot].base);
        --pending;
      }

      auto *buffer = dma_ + slot * CHUNK_BYTES;
      rect.pack(buffer, pixels, offset, bytes);
      auto &transaction = transactions_[slot];
      transaction = {};
      transaction.base.flags = SPI_TRANS_MODE_QIO;
      if (first) {
        transaction.base.cmd = 0x32;
        transaction.base.addr = 0x003c00;
      } else {
        transaction.base.flags |= SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR |
                                  SPI_TRANS_VARIABLE_DUMMY;
      }
      transaction.base.tx_buffer = buffer;
      transaction.base.length = bytes * 8;
      ESP_ERROR_CHECK(spi_device_queue_trans(device_, &transaction.base, portMAX_DELAY));
      ++pending;
      first = false;
      ++submitted;
      offset += bytes;
      remain -= bytes;
    }

    while (pending) {
      const unsigned slot = (submitted - pending) & slotMask;
      reap(&transactions_[slot].base);
      --pending;
    }
    digitalWrite(CS, HIGH);
    spi_device_release_bus(device_);
  }

private:
  static constexpr int CS = 10;
  static constexpr unsigned DMA_SLOTS = 2, SPI_QUEUE_DEPTH = 4;
  static constexpr size_t CHUNK_BYTES = 16384;
  spi_device_handle_t device_ = nullptr;
  uint8_t *dma_ = nullptr;
  spi_transaction_ext_t transactions_[DMA_SLOTS] = {};

  void freeBuffers() {
    heap_caps_free(dma_);
    dma_ = nullptr;
  }
  static void require(bool condition) { if (!condition) abort(); }

  void setRange(uint8_t cmd, unsigned start, unsigned last) {
    alignas(4) const uint8_t range[] = {
      uint8_t(start >> 8), uint8_t(start), uint8_t(last >> 8), uint8_t(last)};
    command(cmd, range, sizeof(range));
  }

  void command(uint8_t cmd, const uint8_t *data, size_t bytes) {
    spi_transaction_t transaction = {};
    transaction.cmd = 0x02;
    transaction.addr = static_cast<uint32_t>(cmd) << 8;
    transaction.tx_buffer = bytes ? data : nullptr;
    transaction.length = bytes * 8;
    digitalWrite(CS, LOW);
    ESP_ERROR_CHECK(spi_device_polling_transmit(device_, &transaction));
    digitalWrite(CS, HIGH);
  }

  void reap(spi_transaction_t *expected) {
    spi_transaction_t *completed = nullptr;
    ESP_ERROR_CHECK(spi_device_get_trans_result(device_, &completed, portMAX_DELAY));
    require(completed == expected);
  }
};
