#pragma once

#include <QHash>
#include <QJsonObject>
#include <QString>

// Возможности моделей из ответа {base}/models. У DeepSeek и Ollama в списке
// только id — по имени поддержку картинок не угадать (llava понимает,
// deepseek нет). Но часть серверов сообщает возможности явно: OpenRouter
// отдаёт architecture.input_modalities, обёртки llama.cpp/vLLM — capabilities
// или modalities. Отдельный юнит: разбор проверяется тестами без сети,
// а «сервер молчит» остаётся «неизвестно», а не догадкой.
namespace ModelCaps {

// id модели -> понимает ли она изображения. В карте только те модели, про
// которые сервер сказал явно; пустая карта — сервер ничего не сообщил.
QHash<QString, bool> visionModels(const QJsonObject &modelsReply);

} // namespace ModelCaps
