// ============================================================================
//  DHOIX STUDY — secrets.example.h
//  Копия этого файла скопируется в secrets.h и заполнить своими данными.
//  secrets.h НЕ включается в Git (добавлен в .gitignore) — ключи/пароли
//  остаются локальными.
//
//  Заполните следующие значения перед сборкой для Real device.
//  Если secrets.h отсутствует — скетч использует fallback-значения
//  (небезопасно для production: API-вызовы блокируются по ошибке TLS).
// ============================================================================
#pragma once

// --- Wi-Fi ---
#define WIFI_SSID     "YOUR_WIFI_SSID"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"

// --- Чат: Zexkora AI Gateway (DeepSeek) ---
#define ZEXKORA_API_KEY  "sk-YOUR-ZEXKORA-API-KEY"
#define ZEXKORA_BASE_URL "https://api.zexkora.cc/v1"
#define CHAT_MODEL       "deepseek-v4.1-flash"

// --- STT: Groq (Whisper) — сохраняется, но в DHOIX STUDY не используется
//     для ввода AI (ввод только с клавиатуры). Ключ остаётся для
//     сохранённой голосовой функции, если нужно её вернуть. ---
#define GROQ_API_KEY   "gsk_YOUR-GROQ-API-KEY"
#define GROQ_BASE_URL  "https://api.groq.com/openai/v1"
#define WHISPER_MODEL  "whisper-large-v3-turbo"

// --- TLS: корневой сертификат (обязательно для production) ---
// Заполните rootCA PEM-строкой. Пустое значение = ОШИБКА КОНФИГУРАЦИИ
// при использовании API (проверка сертификата НЕ отключается silently).
#define TLS_CA_CERT_INIT ""
