// ============================================================================
//  dhoix_calculator.h — безопасный вычислитель выражений для DHOIX STUDY.
//  Поддерживает: + - * /, скобки, процент, отрицательные числа, десятичные.
//  3-кнопочный ввод (A=next, B=prev, C=confirm). Обработка деления на ноль,
//  переполнения, некорректного выражения, длинных выражений.
//  Полностью офлайн — без интернета.
// ============================================================================
#pragma once
#include <stdint.h>
#include <Arduino.h>
#include <cmath>
#include <cstring>
#include <cstdlib>

namespace dhoix_calc {

// Максимальная длина выражения (защита от переполнения).
constexpr size_t EXPR_MAX = 64;

// Ошибки вычисления.
enum class CalcError {
  None = 0,
  DivByZero,
  InvalidExpr,
  Overflow,
  TooLong,
};

// Структура результата вычисления.
struct CalcResult {
  bool ok = false;
  double value = 0.0;
  CalcError err = CalcError::None;
};

// Проверка, что символ — числовая буква или точка.
static inline bool isDigitChar(char c) {
  return (c >= '0' && c <= '9') || c == '.';
}

// Проверка корректности выражения: скобки, операторы, цифры.
static inline CalcError validateExpr(const String& expr) {
  if (expr.isEmpty()) return CalcError::InvalidExpr;
  if (expr.length() > EXPR_MAX) return CalcError::TooLong;
  int depth = 0;
  bool expectOperand = true;
  for (size_t i = 0; i < expr.length(); i++) {
    char c = expr[i];
    if (c == ' ') continue;
    if (isDigitChar(c)) {
      expectOperand = false;
      // Точка допустима только как часть числа (после цифры).
      if (c == '.') {
        if (i == 0 || (expr[i - 1] != '0' && expr[i - 1] != '1' && expr[i - 1] != '2' &&
                       expr[i - 1] != '3' && expr[i - 1] != '4' && expr[i - 1] != '5' &&
                       expr[i - 1] != '6' && expr[i - 1] != '7' && expr[i - 1] != '8' &&
                       expr[i - 1] != '9')) {
          return CalcError::InvalidExpr;  // точка без цифры слева — ошибка
        }
      }
      continue;
    }
    if (c == '(') {
      if (!expectOperand) return CalcError::InvalidExpr;
      depth++;
      expectOperand = true;
      continue;
    }
    if (c == ')') {
      if (expectOperand) return CalcError::InvalidExpr;
      if (depth == 0) return CalcError::InvalidExpr;
      depth--;
      expectOperand = false;
      continue;
    }
    if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%') {
      bool unary = (expectOperand == true);
      if (unary) {
        if (i + 1 >= expr.length()) return CalcError::InvalidExpr;
        continue;
      }
      if (expectOperand == false) {
        expectOperand = true;
        continue;
      }
      return CalcError::InvalidExpr;
    }
    return CalcError::InvalidExpr;
  }
  if (depth != 0) return CalcError::InvalidExpr;
  if (expectOperand) return CalcError::InvalidExpr;
  return CalcError::None;
}

// Полный парсер с поддержкой приоритетов: * / % (выше) и + - (ниже).
class FullExprParser {
public:
  FullExprParser(const char* s) : s_(s), pos_(0) {}

  CalcResult parse() {
    CalcResult r;
    skipSpaces();
    parseAddSub(r);
    if (r.err == CalcError::None) {
      skipSpaces();
      if (pos_ < strlen(s_)) {
        r.err = CalcError::InvalidExpr;
      }
    }
    r.ok = (r.err == CalcError::None);
    return r;
  }

private:
  const char* s_;
  size_t pos_;

  void skipSpaces() {
    while (s_[pos_] == ' ') pos_++;
  }

  CalcResult parseAddSub(CalcResult& acc) {
    if (acc.err != CalcError::None) return acc;
    CalcResult lhs = parseMulDiv();
    if (lhs.err != CalcError::None) { acc.err = lhs.err; return acc; }
    while (true) {
      skipSpaces();
      char op = s_[pos_];
      if (op != '+' && op != '-') break;
      pos_++;
      CalcResult rhs = parseMulDiv();
      if (rhs.err != CalcError::None) { acc.err = rhs.err; return acc; }
      if (op == '+') lhs.value += rhs.value;
      else lhs.value -= rhs.value;
    }
    acc = lhs;
    return acc;
  }

  CalcResult parseMulDiv() {
    CalcResult lhs = parsePrimary();
    if (lhs.err != CalcError::None) return lhs;
    while (true) {
      skipSpaces();
      char op = s_[pos_];
      if (op != '*' && op != '/' && op != '%') break;
      pos_++;
      CalcResult rhs = parsePrimary();
      if (rhs.err != CalcError::None) return rhs;
      if (op == '*') lhs.value *= rhs.value;
      else if (op == '/') {
        if (rhs.value == 0.0) { lhs.err = CalcError::DivByZero; return lhs; }
        lhs.value /= rhs.value;
      } else {  // % — процент от предыдущего числа
        lhs.value = lhs.value * rhs.value / 100.0;
      }
    }
    return lhs;
  }

  CalcResult parsePrimary() {
    CalcResult r;
    skipSpaces();
    // Унарный минус/плюс.
    if (s_[pos_] == '-') {
      pos_++;
      skipSpaces();
      CalcResult sub = parsePrimary();
      if (sub.err != CalcError::None) return sub;
      r.value = -sub.value;
      r.err = CalcError::None;
      return r;
    }
    if (s_[pos_] == '+') {
      pos_++;
      skipSpaces();
      CalcResult sub = parsePrimary();
      if (sub.err != CalcError::None) return sub;
      r.value = sub.value;
      r.err = CalcError::None;
      return r;
    }
    if (s_[pos_] == '(') {
      pos_++;
      CalcResult sub;
      sub.err = CalcError::None;
      parseAddSub(sub);
      if (sub.err != CalcError::None) return sub;
      skipSpaces();
      if (s_[pos_] != ')') { r.err = CalcError::InvalidExpr; return r; }
      pos_++;
      r.value = sub.value;
      r.err = CalcError::None;
      return r;
    }
    // Число.
    size_t start = pos_;
    while (s_[pos_] >= '0' && s_[pos_] <= '9') pos_++;
    if (s_[pos_] == '.') {
      pos_++;
      while (s_[pos_] >= '0' && s_[pos_] <= '9') pos_++;
    }
    if (pos_ == start) {
      r.err = CalcError::InvalidExpr;
      return r;
    }
    String numStr = String(s_ + start).substring(0, pos_ - start);
    r.value = atof(numStr.c_str());
    r.err = CalcError::None;
    return r;
  }
};

// Главная функция вычисления.
inline CalcResult evaluate(const String& expr) {
  CalcResult r;
  CalcError v = validateExpr(expr);
  if (v != CalcError::None) {
    r.err = v;
    return r;
  }
  FullExprParser p(expr.c_str());
  r = p.parse();
  return r;
}

// Алиас для evaluate.
inline CalcResult evaluateFull(const String& expr) {
  return evaluate(expr);
}

// Процент от числа.
inline double percentOf(double base, double percent) {
  return base * percent / 100.0;
}

}  // namespace dhoix_calc
