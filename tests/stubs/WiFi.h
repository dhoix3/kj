#pragma once
#include "Arduino.h"
struct IPAddress {
  unsigned long _a = 0;
  String toString() const { return String("0.0.0.0"); }
};
class WiFiClass {
public:
  bool begin(const String&, const String&) { return true; }
  void mode(int) {}
  void disconnect(bool) {}
  bool g_connected = false;
  bool isConnected() { return g_connected; }
  bool connected() { return g_connected; }
  IPAddress localIP() { return IPAddress(); }
  int localIP(IPAddress&) { return 0; }
};
extern WiFiClass WiFi;
#define WIFI_STA 1
