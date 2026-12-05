#pragma once
#include "M5GFX.h"
#include "Arduino.h"
#include <vector>
#include <mutex>
namespace m5 {
struct Config { bool display_brightness_absolute = false; };
struct M5UnifiedCfg {};
}
class Button_Class {
public:
  bool isPressed() { return press_; }
  bool wasPressed() { if (edge_) { edge_ = false; return true; } return false; }
  bool isPressed(int) { return press_; }
  void press() { press_ = true; edge_ = true; }
  void release() { press_ = false; }
  bool press_ = false, edge_ = false;
};
// Фейдовая модель Mic_Class по контракту M5Unified 0.3.1:
// record() ставит заявку в слот (макс. 2); capture-задача заполняет буфер
// и вызывает callback освобождения. end() сбрасывает слоты БЕЗ callback.
class Mic_Class {
public:
  struct mic_config_t { uint32_t sample_rate = 16000; };
  bool begin() { running_ = true; return true; }
  bool begin(int) { return begin(); }
  void end() {
    std::lock_guard<std::mutex> lk(mtx_);
    running_ = false; slots_ = 0; pending_.clear();  // mimic _end_locked: без callback
  }
  size_t isRecording() { std::lock_guard<std::mutex> lk(mtx_); return (size_t)slots_; }
  bool isEnabled() { return true; }
  bool isRunning() { return running_; }
  void setGain(float) {}
  mic_config_t config() { mic_config_t c; return c; }
  void config(const mic_config_t&) {}
  void setBufferReleaseCallback(void* args, void (*func)(void*, void*, size_t)) {
    std::lock_guard<std::mutex> lk(mtx_); cb_ = func; cbArgs_ = args;
  }
  void setSampleRate(uint32_t) {}
  bool record(uint8_t* d, size_t n, uint32_t, bool) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (!running_ || slots_ >= 2 || !d || n == 0) return false;
    slots_++;
    pending_.push_back({d, n});
    // Режим гонки: model capture-задача срабатывает В ТЕЧЕНИЕ record(),
    // до его возвращения (как в реальном M5Unified 0.3.1: xTaskNotifyGive
    // под _rec_lock, capture-задача может consume-ить слот и вызвать callback
    // до того, как record() вернёт true). Это worst-case планирование.
    if (syncCallback_) {
      for (size_t j = 0; j < n; j++) d[j] = (uint8_t)((fillSeq_ + (int)j) & 0xFF);
      if (cb_) cb_(cbArgs_, d, n);
      doneLens_.push_back(n);
      fillSeq_++;
      pending_.pop_back();
      slots_ = 0;
    }
    return true;
  }
  // Тест-хелпер:模拟 capture-задача — заполнить pending и вызвать callback.
  // Филл-паттерн: блок k (по порядку завершения): byte j = (k + j) & 0xFF.
  void completePending() {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& p : pending_) {
      for (size_t j = 0; j < p.len; j++) p.data[j] = (uint8_t)((fillSeq_ + (int)j) & 0xFF);
      if (cb_) cb_(cbArgs_, p.data, p.len);
      doneLens_.push_back(p.len);
      fillSeq_++;
    }
    pending_.clear();
    slots_ = 0;
  }
  int fillSeq_ = 0;
  std::vector<size_t> doneLens_;  // длины завершённых блоков (для проверки паттерна)
  bool syncCallback_ = false;  // моделирвать гонку: callback в течение record()
private:
  struct P { uint8_t* data; size_t len; };
  std::vector<P> pending_;
  int slots_ = 0;
  bool running_ = false;
  void (*cb_)(void*, void*, size_t) = nullptr;
  void* cbArgs_ = nullptr;
  std::mutex mtx_;
};
class Speaker_Class {
public:
  void begin() {}
  void end() {}
  void setVolume(uint8_t) {}
  bool tone(float, uint32_t = 4294967295UL, int = -1, bool = true) { return true; }
};
class Power_Class {
public:
  int32_t getBatteryLevel() { return 100; }
  uint32_t getBatteryVoltage() { return 400; }
};
class M5Unified {
public:
  LGFX_Device Display;
  LGFX_Device& Lcd = Display;
  Mic_Class Mic;
  Speaker_Class Speaker;
  Button_Class BtnA;
  Button_Class BtnB;
  Button_Class BtnPWR;
  Power_Class Power;
  m5::Config config() { m5::Config c; return c; }
  bool begin(const m5::Config&) { return true; }
  void update() {}
};
extern M5Unified M5;
