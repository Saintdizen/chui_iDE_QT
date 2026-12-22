#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// Возможности моделей из ответа {base}/models. У DeepSeek и Ollama в списке
// только id — по имени поддержку картинок не угадать (llava понимает,
// deepseek нет). Но часть серверов сообщает возможности явно: OpenRouter
// отдаёт architecture.input_modalities и supported_parameters, обёртки
// llama.cpp/vLLM/Ollama — capabilities. Отдельный юнит: разбор проверяется
// тестами без сети, а «сервер молчит» остаётся «неизвестно», а не догадкой.
namespace ModelCaps {

// id модели -> понимает ли она изображения. В карте только те модели, про
// которые сервер сказал явно; пустая карта — сервер ничего не сообщил.
QHash<QString, bool> visionModels(const QJsonObject &modelsReply);

// id модели -> думает ли она (reasoning/thinking). По имени это угадывается
// плохо: у Ollama думающая модель зовётся как угодно (qwen3:8b), а «…-pro»
// у чужого провайдера — обычная модель. Правила те же, что у картинок: явное
// перечисление возможностей — ответ, молчание — не ответ. Объявленные уровни
// глубины (effort.supported_levels) — тоже ответ: живой DeepSeek отдаёт
// deepseek-flash с effort {"low","high","max"}, и по имени эта модель
// «быстрая», хотя reasoning_content присылает.
QHash<QString, bool> thinkingModels(const QJsonObject &modelsReply);

// id модели -> уровни глубины, которые сервер объявил для неё
// (effort.supported_levels или reasoning_effort.supported_levels). Пустая
// карта — сервер молчит, и параметр reasoning_effort ему слать нечем.
QHash<QString, QStringList> effortLevels(const QJsonObject &modelsReply);

// id модели -> окно входа в токенах (context_window, у части серверов
// context_length). Таблица в ContextBudget — запасной путь: живой DeepSeek
// называет 1048576 там, где в таблице стояло 128000.
QHash<QString, int> contextWindows(const QJsonObject &modelsReply);

// id модели -> умеет ли она вызывать инструменты. Ответ — только явный:
// supported_parameters с "tools" (OpenRouter), capabilities с "tools"/
// "function_calling" (Ollama, vLLM) или флаг. Молчание сервера в карту не
// попадает: там, где он не сказал, решает профиль или человек.
QHash<QString, bool> toolModels(const QJsonObject &modelsReply);

// id модели -> потолок вывода в токенах (top_provider.max_completion_tokens,
// max_output_tokens). Пустая карта — сервер не сказал.
QHash<QString, int> maxOutputs(const QJsonObject &modelsReply);

} // namespace ModelCaps
