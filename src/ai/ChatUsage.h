#pragma once

#include <QJsonObject>
#include <QString>

// usage в ответе /chat/completions у OpenAI-совместимых серверов выглядит
// по-разному: у OpenAI и DeepSeek — prompt_tokens/completion_tokens плюс
// детали (кэш промпта, токены размышлений), у Ollama — prompt_eval_count/
// eval_count, у старых llama.cpp — tokens_evaluated/tokens_predicted.
// Отдельный юнит намеренно: разбор и формат строки проверяются тестами
// без сети и без модели, а ChatController только копит сумму по шагам.
namespace ChatUsage {

struct Usage
{
    int prompt = 0;     // вход: prompt_tokens (input_tokens, prompt_eval_count…)
    int completion = 0; // выход: completion_tokens (output_tokens, eval_count…)
    int cached = 0;     // часть prompt, взятая сервером из кэша
    int reasoning = 0;  // часть completion, ушедшая в цепочку размышлений
    int reported = 0;   // total_tokens: нужен, если сервер прислал только итог

    bool isEmpty() const { return prompt <= 0 && completion <= 0 && reported <= 0; }
    // Кэш и размышления — подмножества prompt/completion, поэтому в сумму они
    // не входят: иначе «стоимость» хода удвоилась бы. total_tokens сервера —
    // запасной путь для ответов, где компонентов нет вовсе.
    int total() const { return prompt + completion > 0 ? prompt + completion : reported; }

    Usage &operator+=(const Usage &other);
};

// Разбор одного объекта usage. Неизвестные и отсутствующие поля — ноль:
// догадок нет, «нет данных» остаётся «нет данных».
Usage parse(const QJsonObject &usage);

// Разбор ответа целиком: сначала объект usage, а если его нет — сам ответ
// (локальные серверы кладут счётчики в корень).
Usage fromReply(const QJsonObject &root);

// Строка индикатора хода: «ход: 1500 ток. (1200 → 300 · из кэша 1000) ·
// вложения ≈ 170». Оценка вложений не суммируется с usage: серверный
// prompt_tokens картинки уже посчитал.
QString formatTurn(const Usage &turn, int attachmentTokens);

// Строка шага агентского хода: «шаг 2 · 1500 ток. (1200 → 300 · из кэша 1000)».
// Пустая строка — за этот шаг сервер usage не прислал.
QString formatStep(int step, const Usage &usage);

// Оценка токенов в тексте без токенизатора: считается по сериям символов
// (слова, числа, группы пунктуации, отступы), веса подобраны по настоящим
// токенизаторам cl100k_base и o200k_base на текстах проекта — средняя ошибка
// ≈5% и ≈10% на кусок в 1.5 тыс. символов (как считается — в ChatUsage.cpp).
// Серия из одного и того же символа (padding, разделитель, хвост base64) — не
// слово: у неё своя цена по живому замеру (8 символов на токен у латиницы,
// 3 у цифр, 1 у кириллицы) — см. repeatRate в ChatUsage.cpp.
// Нужна для замера цены вывода инструментов (пороги read_file/file_skeleton)
// и для бюджета контекста; живой prompt_tokens сервера точнее, но там
// коэффициент смешан с промптом — эта оценка годится для сравнения вариантов
// порогов между собой.
int estimateTokens(const QString &text);

} // namespace ChatUsage
