#pragma once
#include "WiFiClient.h"
#include "Arduino.h"
class HTTPClient {
public:
  // Скрипт ответов для тестов: g_codes[g_callIdx], по умолчанию 200.
  static int    g_codes[8];
  static int    g_callIdx;
  static String g_resp;
  bool begin(WiFiClient&, const String&) { return true; }
  bool begin(WiFiClient&, const String&, int) { return true; }
  void end() {}
  void setTimeout(uint32_t) {}
  void setConnectTimeout(uint32_t) {}
  bool addHeader(const String&, const String&) { return true; }
  int POST(uint8_t*, size_t) {
    int c = g_codes[g_callIdx < 8 ? g_callIdx : 7];
    g_callIdx++;
    return c;
  }
  int POST(const String&) { return POST((uint8_t*)"", 0); }
  int POST(const uint8_t*, size_t) { return POST((uint8_t*)"", 0); }
  int GET() { return 200; }
  String getString() { return g_resp; }
  int getSize() { return 0; }
  int getCode() { return 200; }
  String errorToString(int) { return String("net-err"); }
  WiFiClient& getStream() { static WiFiClient c; return c; }
};
