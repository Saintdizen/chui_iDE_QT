// CodeDocument — модель текстового документа для редактора кода.
// Владеет QTextDocument: один документ на модель и на виджет, без второй копии
// текста. Тяжёлая работа с текстом (буфер, undo, подсветка) выполняется
// QPlainTextEdit; CodeDocument отвечает за файловый жизненный цикл и
// уведомляет QML об изменениях. В QML документ попадает не напрямую, а через
// QQuickTextDocument, который выдаёт ApplicationController.
#pragma once

#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QUrl>

#include <memory>

class CppHighlighter;
namespace Ast { class Session; }
class QTextDocument;
class QTimer;

class CodeDocument : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Created by ApplicationController")
    Q_PROPERTY(QString filePath READ filePath NOTIFY filePathChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY filePathChanged)
    Q_PROPERTY(QString title READ title NOTIFY filePathChanged)
    Q_PROPERTY(bool modified READ isModified NOTIFY modifiedChanged)
    Q_PROPERTY(bool readOnly READ isReadOnly CONSTANT)
    Q_PROPERTY(QUrl fileUrl READ fileUrl NOTIFY filePathChanged)
    Q_PROPERTY(int lineCount READ lineCount NOTIFY contentsChanged)
    // Полный текст документа для QML (контекст AI-чата).
    Q_PROPERTY(QString text READ contents NOTIFY contentsChanged)
public:
    explicit CodeDocument(QObject *parent = nullptr);
    explicit CodeDocument(const QString &filePath, QObject *parent = nullptr);
    ~CodeDocument() override;

    // Создать документ из уже прочитанного содержимого (контроллер читает файл сам).
    void setFileContent(const QString &filePath, const QString &contents);
    // Имя для документа без файла на диске («Без имени N»).
    void setDisplayName(const QString &name);

    QString filePath() const { return m_filePath; }
    QString fileName() const;
    int lineCount() const;
    QString title() const;
    bool isModified() const { return m_modified; }
    bool isReadOnly() const { return m_readOnly; }
    QUrl fileUrl() const;

    // Документ Qt, общий для модели и редактора: подсветка и правки применяются
    // к нему напрямую, без пересылки содержимого между двумя копиями.
    QTextDocument *textDocument() const { return m_textDocument; }
    // Подсветка документа: нужна, чтобы положить поверх неё семантические
    // токены языкового сервера (LspManager → ApplicationController).
    CppHighlighter *highlighter() const { return m_highlighter; }
    // Текущий текст — всегда берётся из общего QTextDocument.
    QString contents() const;

    bool load(const QString &filePath, QString *error = nullptr);
    bool save(QString *error = nullptr);
    bool saveAs(const QString &filePath, QString *error = nullptr);
    void reload();
    // Перечитывает файл, только если содержимое на диске действительно
    // отличается от буфера (true — перечитали). Нужно наблюдению за файлом:
    // собственное сохранение тоже приходит как fileChanged, а перечитывание
    // на каждое Ctrl+S сбрасывало бы undo и каретку на ровном месте.
    bool reloadIfChanged(QString *error = nullptr);

    // Вызывается из C++ при правке текста в редакторе.
    void setModified(bool modified);
    // Переносит текст в общий QTextDocument (правка приходит извне, например reload).
    void setContents(const QString &contents);

signals:
    void filePathChanged();
    // Документ пересоздаётся при смене файла/перечитывании: редактору нужно
    // перепривязать QQuickTextDocument, иначе он останется смотреть в старый.
    void textDocumentChanged();
    void modifiedChanged();
    void contentsChanged();
    // Та же правка, но с диапазоном: position/removed — как в
    // QTextDocument::contentsChange, inserted — что встало на место удалённого
    // (переводы строк — '\n', как в файле). Языковому серверу этого хватает,
    // чтобы не гонять весь текст на каждый символ.
    void contentsEdited(int position, int removed, const QString &inserted);
    void modificationChanged(bool modified);
    void contentsReloaded(const QString &contents);
    void saved();
    void saveFailed(const QString &error);

private:
    void setFilePath(const QString &path);
    // Чтение файла в текст буфера: снятие BOM (запоминается в m_bom),
    // нормализация CRLF в \n (запоминается в m_crlf), потолок размера и
    // отказ от двоичных файлов. Общий путь для load и reloadIfChanged.
    bool readDiskContents(const QString &filePath, QString *contents, QString *error);
    void initDocument();
    void onTextChanged();
    // Подсветка по AST: перезапускает паузу после правки (0 — сразу, как для
    // только что открытого файла) и делает сам разбор. Полный разбор на каждый
    // символ складывался бы в очередь, а на паузе 150 мс он один и тот же, что
    // и didChange у языкового сервера.
    void scheduleSyntaxParse(int delayMs = 150);
    void reparseSyntax();

    QString m_displayName;
    QString m_filePath;
    QTextDocument *m_textDocument = nullptr;
    // Подсветка живёт вместе с документом (parent = m_textDocument), но
    // указатель нужен снаружи: на неё накладываются семантические токены.
    CppHighlighter *m_highlighter = nullptr;
    // Пауза перед разбором дерева; владелец — документ (parent = this).
    QTimer *m_syntaxTimer = nullptr;
    // Состояние разбора дерева: прошлое дерево и текст, к которому оно
    // относится. Без него каждый разбор шёл бы с нуля (378 мс на 22 тыс.
    // строк), с ним — пересобираются только затронутые правкой поддеревья.
    std::unique_ptr<Ast::Session> m_astSession;
    bool m_applyingContents = false;
    bool m_modified = false;
    bool m_readOnly = false;
    // Файл был с CRLF: сохраняем в том же виде, чтобы не переписывать его целиком.
    bool m_crlf = false;
    // Файл начинался с BOM: без этого первый же Ctrl+S выкидывал бы его из
    // файла, меняя байты, которых пользователь не касался.
    bool m_bom = false;
};
