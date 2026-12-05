// ============================================================================
//  dhoix_buttons.h — управление 3 кнопками DHOIX STUDY.
//  A (GPIO37) = следующий, B (GPIO39) = предыдущий, C (GPIO35 = BtnPWR) =
//  подтверждение (короткое нажатие). Дебаунс, edge-обработка, без повторов.
//  A/B читаются напрямую через GPIO (M5Unified для Plus2 не отображает их).
//  C — через M5.BtnPWR. Длительное нажатие C — системное управление питанием
//  (не UI): hold >2s — включение, >6s — выключение (contract вершен).
// ============================================================================
#pragma once
#include <stdint.h>
#include <cstring>

// GPIO-номера кнопок (M5StickC Plus2).
#define DHOIX_BTN_A_GPIO  37
#define DHOIX_BTN_B_GPIO  39
#define DHOIX_BTN_C_GPIO  35  // BtnPWR

// Дебаунс: минимальное время стабильного состояния для регистрации нажатия.
#define DHOIX_BTN_DEBOUNCE_MS 50

// Период опроса.
#define DHOIX_BTN_POLL_MS 10

// Состояние одной кнопки (A/B).
struct DhoixBtnState {
  bool    lastRaw;         // предыдущее сырое состояние
  bool    stable;          // стабильное (после дебаунса) состояние
  uint32_t lastChangeMs;   // время последнего изменения stable
  bool    edgeFired;       // edge уже сгенерирован для текущего нажатия
};

// Для кнопки C (BtnPWR) — отдельный state (через M5.BtnPWR).
struct DhoixCState {
  bool     lastWasPressed;  // предыдущий wasPressed
  bool     edgeFired;       // edge для текущего нажатия
  uint32_t holdStartMs;     // время начала удержания
  bool     held;            // удерживается
};

// Структура состояния всех кнопок.
struct DhoixButtonState {
  DhoixBtnState a;
  DhoixBtnState b;
  DhoixCState   c;
};

// Инициализация.
static inline void dhoix_btn_init(DhoixButtonState& bs) {
  memset(&bs, 0, sizeof(bs));
  bs.a.lastRaw = false;
  bs.a.stable = false;
  bs.b.lastRaw = false;
  bs.b.stable = false;
  bs.c.lastWasPressed = false;
}

// Чтение сырого состояния кнопки A/B через прямой GPIO.
// active = true, если кнопка нажата (GPIO low = нажата, pull-up).
static inline bool dhoix_btn_read_raw(int gpio) {
  // GPIO с pull-up: нажата = LOW.
  return digitalRead(gpio) == LOW;
}

// Обновить состояние кнопки A/B с дебаунсом.
// Возвращает true, если был зафиксирован rising/falling edge (сгенерирован
// событие). edge = true для нажатия (falling), false для отпускания (rising).
static inline bool dhoix_btn_update_ab(DhoixBtnState& st, bool raw, uint32_t nowMs) {
  bool edge = false;
  if (raw != st.lastRaw) {
    // Смена сырого состояния — начинаем отсчёт дебаунса.
    st.lastRaw = raw;
    st.stable = raw;
    st.lastChangeMs = nowMs;
  } else {
    // Стабильно достаточно долго — подтверждаем.
    if ((nowMs - st.lastChangeMs) >= DHOIX_BTN_DEBOUNCE_MS) {
      if (raw != st.stable) {
        st.stable = raw;
        edge = true;  // edge зафиксирован
        st.edgeFired = true;
      }
    }
  }
  return edge;
}

// Сгенерировать событие нажатия (falling edge).
static inline bool dhoix_btn_a_pressed(DhoixButtonState& bs) {
  return bs.a.edgeFired && bs.a.stable;
}

static inline bool dhoix_btn_b_pressed(DhoixButtonState& bs) {
  return bs.b.edgeFired && bs.b.stable;
}

// Сбросить edge- флаг (после обработки).
static inline void dhoix_btn_clear_a(DhoixButtonState& bs) { bs.a.edgeFired = false; }
static inline void dhoix_btn_clear_b(DhoixButtonState& bs) { bs.b.edgeFired = false; }

// Обновить кнопку C через M5.BtnPWR. Использует wasPressed() для edge.
// isHeld — текущее удерживание (isPressed).
// Returns true если был edge (нажатие).
static inline bool dhoix_btn_update_c(DhoixButtonState& bs, bool wasPressed, bool isPressed, uint32_t nowMs) {
  bool edge = false;
  if (wasPressed && !bs.c.lastWasPressed) {
    edge = true;
    bs.c.edgeFired = true;
    bs.c.holdStartMs = nowMs;
    bs.c.held = isPressed;
  } else if (wasPressed) {
    bs.c.held = isPressed;
  } else {
    bs.c.held = false;
  }
  bs.c.lastWasPressed = wasPressed;
  return edge;
}

static inline bool dhoix_btn_c_pressed(DhoixButtonState& bs) {
  return bs.c.edgeFired;
}

static inline void dhoix_btn_clear_c(DhoixButtonState& bs) { bs.c.edgeFired = false; }

// Длительность удержания C в мс.
static inline uint32_t dhoix_btn_c_hold_ms(DhoixButtonState& bs, uint32_t nowMs) {
  if (!bs.c.held) return 0;
  return nowMs - bs.c.holdStartMs;
}
