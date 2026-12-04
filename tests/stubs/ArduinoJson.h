#pragma once
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <new>
#include <string>
extern const char* g_fakeJsonText;   // содержимое doc["text"] / choices...content
extern bool        g_deserOk;        // true = deserializeJson прошла без ошибки
extern size_t      g_fakeSerializeLen; // длина, которую возвращает serializeJson
namespace ArduinoJson {
namespace detail {
template <typename T> struct JsonArrayEmpty {};
class JsonStringRef {};
}
class JsonVariant {
public:
  template <typename T> JsonVariant& operator=(const T&) { return *this; }
  JsonVariant operator[](const char*) { return JsonVariant(); }
  JsonVariant operator[](int) { return JsonVariant(); }
  JsonVariant operator[](size_t) { return JsonVariant(); }
  template <typename T> T to() { return T(); }
  template <typename T> T to() const { return T(); }
  operator const char*() const { return g_fakeJsonText; }
  operator int() const { return 0; }
  operator bool() const { return false; }
  template <typename T> operator T() const { return T(); }
};
class JsonArray {
public:
  template <typename T> T add() { return T(); }
  template <typename T> T add() const { return T(); }
  JsonVariant operator[](int) { return JsonVariant(); }
  JsonVariant operator[](size_t) { return JsonVariant(); }
  size_t size() const { return 0; }
};
class JsonObject {
public:
  JsonVariant operator[](const char*) { return JsonVariant(); }
  JsonVariant operator[](const char*) const { return JsonVariant(); }
};
// 7.x: JsonDocument — динамический документ; DynamicJsonDocument — deprecated alias.
class JsonDocument {
public:
  JsonDocument() = default;
  JsonDocument(size_t) {}
  JsonDocument(size_t, bool) {}
  ~JsonDocument() {}
  ArduinoJson::JsonVariant operator[](const char*) { return ArduinoJson::JsonVariant(); }
  ArduinoJson::JsonVariant operator[](const char*) const { return ArduinoJson::JsonVariant(); }
  ArduinoJson::JsonArray to() { return ArduinoJson::JsonArray(); }
  bool overflowed() const { return false; }
  size_t memoryUsage() const { return 0; }
  void clear() {}
};
// Deprecated alias — поддержка для совместимости (не используется в скетче).
class DynamicJsonDocument : public JsonDocument {
public:
  DynamicJsonDocument(size_t capacity) : JsonDocument(capacity) {}
};
}
struct DeserializationError {
  bool operator!() const { return !g_deserOk; }
  explicit operator bool() const { return !g_deserOk; }
};
size_t serializeJson(const ArduinoJson::JsonDocument&, char*, size_t);
size_t serializeJson(const ArduinoJson::JsonDocument&, String&);
DeserializationError deserializeJson(ArduinoJson::JsonDocument&, const String&);
DeserializationError deserializeJson(ArduinoJson::JsonDocument&, const char*);
DeserializationError deserializeJson(ArduinoJson::JsonDocument&, const char*, size_t);
using namespace ArduinoJson;
