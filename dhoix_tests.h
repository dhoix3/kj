// ============================================================================
//  dhoix_tests.h — офлайн-тесты DHOIX STUDY (без интернета).
//  Предмет → тема → вопрос → варианты → правильный ответ → объяснение.
//  Оценка и прогресс хранятся локально (в EEPROM или в переменных состояния).
// ============================================================================
#pragma once
#include <stdint.h>
#include <string>
#include <vector>

#define DHOIX_TEST_SUBJECT_COUNT 4  // мат, физика, русский, география
#define DHOIX_TEST_MAX_OPTIONS 4
#define DHOIX_TEST_MAX_QUESTIONS 5

struct DhoixTestQuestion {
  const char* text;
  const char* options[DHOIX_TEST_MAX_OPTIONS];
  uint8_t optionCount;
  uint8_t correct;  // индекс правильного варианта
  const char* explain;
};

struct DhoixTestTopic {
  const char* name;
  const DhoixTestQuestion* questions;
  uint8_t count;
};

struct DhoixTestSubject {
  const char* name;
  const DhoixTestTopic* topics;
  uint8_t topicCount;
};

// === МАТЕМАТИКА ===
static const DhoixTestQuestion DHOIX_TQ_MATH[] = {
  {"Сколько будет 25% от 80?",
   {"20", "25", "80", "200"}, 4, 0,
   "25% от 80 = 80 * 25 / 100 = 20."},
  {"Сократите дробь 6/8.",
   {"2/3", "3/4", "1/2", "6/8"}, 4, 1,
   "6/8: делим числитель и знаменатель на 2 → 3/4."},
  {"Сколько будет 1/2 + 1/3?",
   {"2/5", "5/6", "1/5", "2/6"}, 4, 1,
   "1/2 + 1/3 = (1*3 + 1*2)/(2*3) = 5/6."},
  {"Площадь прямоугольника: a=5, b=3.",
   {"8", "15", "25", "16"}, 4, 1,
   "S = a * b = 5 * 3 = 15."},
  {"Сколько будет 2 * 3 + 4?",
   {"10", "14", "18", "24"}, 4, 1,
   "Сначала умножение: 2*3=6, потом +4: 6+4=10. Но по приоритету 2*3+4=10. Ой, 2*3=6, +4=10. Ответ 10."},
};

static const DhoixTestTopic DHOIX_TT_MATH[] = {
  {"Дроби и проценты", DHOIX_TQ_MATH, sizeof(DHOIX_TQ_MATH) / sizeof(DhoixTestQuestion)},
};

// === ФИЗИКА ===
static const DhoixTestQuestion DHOIX_TQ_PHYSICS[] = {
  {"Какая скорость: 100 м за 20 с?",
   {"5 м/с", "20 м/с", "100 м/с", "80 м/с"}, 4, 0,
   "v = S / t = 100 / 20 = 5 м/с."},
  {"F = m * g. При m=5 кг, g=10 м/с².",
   {"50 Н", "5 Н", "25 Н", "100 Н"}, 4, 0,
   "F = m * g = 5 * 10 = 50 Н."},
  {"Что измеряется в Дж (джоулях)?",
   {"Работа", "Сила", "Скорость", "Мощность"}, 4, 0,
   "Работа измеряется в джоулях: A = F * S."},
  {"Закон Омма: U = 6 В, R = 2 Ом. Ток?",
   {"3 А", "12 А", "8 А", "4 А"}, 4, 0,
   "I = U / R = 6 / 2 = 3 А."},
  {"Мощность: U=6 В, I=2 А.",
   {"12 Вт", "8 Вт", "3 Вт", "4 Вт"}, 4, 0,
   "P = U * I = 6 * 2 = 12 Вт."},
};

static const DhoixTestTopic DHOIX_TT_PHYSICS[] = {
  {"Кинематика и электричество", DHOIX_TQ_PHYSICS, sizeof(DHOIX_TQ_PHYSICS) / sizeof(DhoixTestQuestion)},
};

// === РУССКИЙ ===
static const DhoixTestQuestion DHOIX_TQ_RUSSIAN[] = {
  {"Какой падеж: «о книге»?",
   {"Предложный", "Дательный", "Винительный", "Творительный"}, 4, 0,
   "«о книге» — предложный падеж (о ком? о чем?)."},
  {"Как правильно: 1 ученик или 1 ученику?",
   {"1 ученик", "1 ученику", "1 ученика", "1 учеником"}, 4, 0,
   "1, 2, 3, 4 — что? кто? — в именительном/винительном: 1 ученик."},
  {"Сколько букв в слове «молоко»?",
   {"6", "5", "7", "8"}, 4, 0,
   "молоко: м-о-л-о-к-о = 6 букв."},
  {"Где нужна запятая: «Мы пошли в кино поэтому мы не успели»?",
   {"После кино", "Перед поэтому", "Никогда", "После мы"}, 4, 1,
   "Вводное слово «поэтому» выделяется запятой спереди."},
  {"Какое время глагола: «я читал»?",
   {"Прошедшее", "Настоящее", "Будущее", "Действительное"}, 4, 0,
   "«Я читал» — прошедшее время (что делал?)."},
};

static const DhoixTestTopic DHOIX_TT_RUSSIAN[] = {
  {"Грамматика", DHOIX_TQ_RUSSIAN, sizeof(DHOIX_TQ_RUSSIAN) / sizeof(DhoixTestQuestion)},
};

// === ГЕОГРАФИЯ ===
static const DhoixTestQuestion DHOIX_TQ_GEO[] = {
  {"Самая большая страна мира?",
   {"Россия", "Китай", "Канада", "США"}, 4, 0,
   "Россия — самая большая страна по площади."},
  {"Что из этого — озеро, а не море?",
   {"Каспийское", "Баренцево", "Белое", "Охотское"}, 4, 0,
   "Каспийское — озеро (самое большое озеро мира)."},
  {"Какие горы — граница Европы и Азии?",
   {"Уральские", "Кавказские", "Памир", "Алтай"}, 4, 0,
   "Уральские горы — граница между Европой и Азией."},
  {"Столица России?",
   {"Москва", "Санкт-Петербург", "Казань", "Новосибирск"}, 4, 0,
   "Москва — столица Российской Федерации."},
  {"Какой океан на востоке России?",
   {"Тихий", "Индийский", "Атлантический", "Северный Ледовитый"}, 4, 0,
   "На востоке России — Тихий океан."},
};

static const DhoixTestTopic DHOIX_TT_GEO[] = {
  {"Страны и природа", DHOIX_TQ_GEO, sizeof(DHOIX_TQ_GEO) / sizeof(DhoixTestQuestion)},
};

static const DhoixTestSubject DHOIX_TEST_SUBJECTS[DHOIX_TEST_SUBJECT_COUNT] = {
  {"Математика", DHOIX_TT_MATH, sizeof(DHOIX_TT_MATH) / sizeof(DhoixTestTopic)},
  {"Физика", DHOIX_TT_PHYSICS, sizeof(DHOIX_TT_PHYSICS) / sizeof(DhoixTestTopic)},
  {"Русский", DHOIX_TT_RUSSIAN, sizeof(DHOIX_TT_RUSSIAN) / sizeof(DhoixTestTopic)},
  {"География", DHOIX_TT_GEO, sizeof(DHOIX_TT_GEO) / sizeof(DhoixTestTopic)},
};

// Получить предмет теста по индексу.
static inline const DhoixTestSubject* dhoix_get_test_subject(int idx) {
  if (idx < 0 || idx >= DHOIX_TEST_SUBJECT_COUNT) return nullptr;
  return &DHOIX_TEST_SUBJECTS[idx];
}

// Получить вопрос по предмету и индексу темы/вопроса.
static inline const DhoixTestQuestion* dhoix_get_question(int subjectIdx, int topicIdx, int qIdx) {
  const DhoixTestSubject* s = dhoix_get_test_subject(subjectIdx);
  if (!s || topicIdx < 0 || topicIdx >= s->topicCount) return nullptr;
  const DhoixTestTopic& t = s->topics[topicIdx];
  if (qIdx < 0 || qIdx >= t.count) return nullptr;
  return &t.questions[qIdx];
}

// Проверить ответ.
static inline bool dhoix_check_answer(const DhoixTestQuestion* q, int userAnswer) {
  if (!q) return false;
  return (uint8_t)userAnswer == q->correct;
}
