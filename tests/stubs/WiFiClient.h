#pragma once
#include "Arduino.h"
class WiFiClient {
public:
  int connect(const char*, uint16_t) { return 0; }
  int connect(const String&, uint16_t) { return 0; }
  size_t write(uint8_t) { return 1; }
  size_t write(const uint8_t*, size_t) { return 1; }
  size_t print(const char*) { return 1; }
  size_t println(const char*) { return 1; }
  int available() { return 0; }
  int read() { return -1; }
  int read(uint8_t*, size_t) { return 0; }
  int peek() { return -1; }
  void flush() {}
  void stop() {}
  uint8_t connected() { return 0; }
  operator bool() { return false; }
};
