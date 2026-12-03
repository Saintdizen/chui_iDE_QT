#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QVariantList>

// Буфер обмена для композера чата. В QML до QClipboard не добраться, а
// вложение — это путь файла: отдаём ровно то, что ждёт ChatPanel,
// [{ name, path }]. Источник один и тот же — QMimeData с url: так файл
// копирует и файловый менеджер, и дерево проекта.
class ClipboardHelper : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

public:
    explicit ClipboardHelper(QObject *parent = nullptr);

    // Локальные файлы из буфера. Папки и битые пути пропускаем: контекст
    // хода — это содержимое файла, каталог читать нечего.
    Q_INVOKABLE QVariantList files() const;
};
