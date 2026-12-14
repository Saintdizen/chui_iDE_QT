#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

class QFileInfo;
class QImage;
class QMimeData;

// Буфер обмена для QML: в QML до QClipboard не добраться, поэтому и чтение,
// и запись живут здесь.
//
// Чтение — для композера чата, где вложение это путь файла: отдаём ровно то,
// что ждёт ChatPanel,
// [{ name, path, type, sizeBytes, previewUrl, width, height, tokens }].
//
// Источников два, и они разные:
//  * файлы (QClipboard url) — как их кладёт файловый менеджер или дерево
//    проекта, вложение указывает на файл на диске;
//  * изображение без файла (скриншот, копия картинки из браузера) — его
//    нельзя «приложить путём», поэтому ClipboardHelper сам сохраняет PNG
//    во временный каталог и отдаёт вложение уже на него.
//
// Картинка ужимается до разумной стороны (kImageMaxSide) и получает оценку
// в токенах: 4K-скриншот в base64 — это мегабайты запроса и тысячи токенов,
// а vision-модели всё равно режут кадр на тайлы.
//
// Временные файлы живут в каталоге сессии run-<pid>-<время>: нормальный выход
// убирает каталог целиком (пост-процедура + деструктор), а после падения
// его убирает следующий запуск — по мёртвому pid в имени.
//
// classify() — единственная точка разбора буфера: и Ctrl+V в поле, и пункт
// «+ → из буфера», и подсказка меню ходят сюда, поэтому разбор один.
//
// Запись — общая: setText() для любого текста, copyPath() для путей из дерева,
// вкладки и палитры команд (сам текст считает PathText).
class ClipboardHelper : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // «В буфере вложение» для Ctrl+V в композере. Свойство с сигналом, а не
    // вызов classify() из привязки QML: привязка без сигнала вычисляется
    // один раз при создании панели, и скриншот, скопированный позже, Ctrl+V
    // не ловил. classify() тут не годится и по цене: он кодирует PNG, а
    // dataChanged летит на каждое копирование, в том числе текста.
    Q_PROPERTY(bool hasAttachment READ hasAttachment NOTIFY clipboardChanged)

public:
    explicit ClipboardHelper(QObject *parent = nullptr);
    ~ClipboardHelper() override;

    // Локальные файлы из буфера (папки и битые пути пропускаем: контекст
    // хода — это содержимое файла, каталог читать нечего).
    Q_INVOKABLE QVariantList files() const;

    // Что лежит в буфере прямо сейчас:
    //   type        — none | text | file | image
    //   attachments — готовые вложения, как их ждёт ChatPanel
    //   hasText     — в буфере есть текст (браузер кладёт его вместе с
    //                 картинкой: по этому признаку QML предлагает Ctrl+Alt+V)
    //   error       — причина, по которой вложения не получились (одна строка)
    // Порядок разбора важен: файловые url приоритетнее картинки, потому что
    // скопированный файл-картинка может отдавать и то, и другое.
    Q_INVOKABLE QVariantMap classify() const;

    // Быстрая проверка по mime, без кодирования картинки: файловые url или
    // изображение — ровно те два случая, в которых classify() даёт file/image.
    bool hasAttachment() const;

    // Проверка файла из диалога или перетаскивания: существование, размер,
    // тип (image | file) и ссылка для превью. Зовётся по одному пути.
    Q_INVOKABLE QVariantMap validateFile(const QString &path) const;

    // ── текст в буфер ──────────────────────────────────────────────────
    // Запись, а не только чтение: QML своего доступа к QClipboard не имеет,
    // поэтому «копировать путь/имя» из дерева, из вкладки и из палитры команд
    // идёт сюда же. Пустой текст не копируется — буфер не затирается впустую
    // (false).
    Q_INVOKABLE bool setText(const QString &text) const;

    // Копировать путь файла. form — "path" | "relative" | "name", projectRoot
    // нужен только относительной форме (у дерева он свой, у вкладки —
    // projectPath контроллера). Возвращает {ok, text, reason}: text — что легло
    // в буфер, его же показывает подсказка; reason — почему не вышло, словами
    // (пусто при ok). Разбор текста — PathText, здесь только буфер.
    Q_INVOKABLE QVariantMap copyPath(const QString &path, const QString &form,
                                     const QString &projectRoot = QString()) const;

    // То же для пачки (мультивыбор в дереве): строки по одной на путь, через
    // перевод строки — так их принимает терминал и чат. {ok, text, reason, count}:
    // reason — почему не скопировано ни одной (пусто при ok).
    Q_INVOKABLE QVariantMap copyPaths(const QStringList &paths, const QString &form,
                                      const QString &projectRoot = QString()) const;

signals:
    // Буфер поменялся извне (скриншот, копия файла в проводнике).
    void clipboardChanged();

private:
    // Вложение по файлу на диске. Пустой map — файл не подходит.
    QVariantMap attachmentForFile(const QString &path, QString *error) const;
    // Ужатая копия тяжёлой картинки с диска. Пустой map — ужимать нечего
    // или не получилось (тогда вложение решает по исходному размеру).
    QVariantMap optimizedImageFile(const QFileInfo &info, QString *error) const;
    // Сохранение изображения из буфера в PNG во временном каталоге.
    // Имя файла — префикс хэша содержимого, поэтому один и тот же скриншот
    // не плодит копии; последнее вложение кэшируется, чтобы меню «+» и Ctrl+V
    // не кодировали PNG заново.
    QVariantMap saveImage(const QImage &image, QString *error) const;
    // Кодирование + запись во временный файл: общий путь для буфера и диска.
    QVariantMap storeImage(const QImage &image, const QString &name, QString *error) const;
    // Корень временных каталогов (без сессии этого запуска).
    QString baseDir() const;
    // Каталог сессии run-<pid>-<время>: здесь лежат PNG этого запуска.
    QString tempDir() const { return m_sessionDir; }

    mutable QVariantMap m_imageAttachment;
    // Временные файлы этого запуска (для деструктора; каталог уходит целиком).
    mutable QStringList m_tempFiles;
    QString m_sessionDir;
};
