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
