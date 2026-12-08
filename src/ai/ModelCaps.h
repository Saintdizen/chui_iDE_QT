#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>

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
// перечисление возможностей — ответ, молчание — не ответ.
QHash<QString, bool> thinkingModels(const QJsonObject &modelsReply);

} // namespace ModelCaps
