#pragma once
#include "WiFiClient.h"
class WiFiClientSecure : public WiFiClient {
public:
  bool setInsecure() { return true; }
  bool setCACert(const char*) { caCertCalled_ = true; return true; }
  bool caCertCalled_ = false;
  bool connect(const char*, uint16_t) { return false; }
  bool connect(const String&, uint16_t) { return false; }
};
