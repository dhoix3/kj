#pragma once
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <new>
#include <string>
typedef bool boolean;
typedef uint8_t byte;
#define PROGMEM
#define F(x) (x)
#define constrain(a,b,c) ((a)<(b)?(b):((a)>(c)?(c):(a)))
#define HIGH 0x1
#define LOW  0x0
#define INPUT 0x01
#define OUTPUT 0x02
#define INPUT_PULLUP 0x05
// --- Fake GPIO для тестов кнопок (DHOIX STUDY) ---
// digitalRead читает из g_fakeGpio[pin]; тесты задают значения.
extern uint8_t g_fakeGpio[64];
void pinMode(uint8_t, uint8_t);

// PROGMEM-читающие макросы (на хосте — прямой доступ).
#define pgm_read_byte(addr) (*(const uint8_t*)(addr))
#define pgm_read_word(addr) (*(const uint16_t*)(addr))
void digitalWrite(uint8_t, uint8_t);
int digitalRead(uint8_t pin);
struct __FlashStringHelper {};
typedef __FlashStringHelper FlashString;
struct String : std::string {
  String() {}
  String(const char* s): std::string(s?s:"") {}
  String(const String& o): std::string(o) {}
  String& operator=(const String& o) { std::string::operator=(o); return *this; }
  String(const std::string& s): std::string(s) {}
  String(int v): std::string(std::to_string(v)) {}
  String(unsigned int v): std::string(std::to_string(v)) {}
  String(long v): std::string(std::to_string(v)) {}
  String(unsigned long v): std::string(std::to_string(v)) {}
  String(float v): std::string(std::to_string(v)) {}
  String(double v): std::string(std::to_string(v)) {}
  bool operator==(const String& o) const { return std::string(*this) == std::string(o); }
  bool operator!=(const String& o) const { return !(std::string(*this) == std::string(o)); }
  bool isEmpty() const { return std::string::empty(); }
  size_t length() const { return std::string::size(); }
  char& operator[](size_t i) { return std::string::operator[](i); }
  char operator[](size_t i) const { return std::string::operator[](i); }
  String substring(size_t a, size_t b) const { return String(std::string::substr(a, b-a)); }
  String substring(size_t a) const { return String(std::string::substr(a)); }
  int indexOf(const String& s) const { return (int)std::string::find(s); }
  int indexOf(char c) const { return (int)std::string::find(c); }
  int lastIndexOf(char c) const { return (int)std::string::rfind(c); }
  int lastIndexOf(const String& s) const { return (int)std::string::rfind(s); }
  void toLowerCase() { for (auto& c : *this) if (c >= 'A' && c <= 'Z') c = (char)(c + 32); }
  void toUpperCase() { for (auto& c : *this) if (c >= 'a' && c <= 'z') c = (char)(c - 32); }
};
unsigned long millis();
unsigned long micros();
void delay(unsigned long ms);
void yield();
class HardwareSerial {
public:
  void begin(unsigned long) {}
  void print(const char* s) { printf("%s", s); }
  void println(const char* s) { printf("%s\n", s); }
  void println() { printf("\n"); }
  void printf(const char* fmt, ...) { va_list a; va_start(a, fmt); vfprintf(stdout, fmt, a); va_end(a); }
  template<typename T> void print(const T&) {}
};
extern HardwareSerial Serial;
