#pragma once

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QString>
#include <QVariantList>
#include <QVector>

// DiagnosticsModel — диагностика языковых серверов для панели «Проблемы».
//
// Серверы присылают диагностику по файлу целиком (publishDiagnostics), поэтому
// модель хранит её сгруппированной по файлам: приход по файлу заменяет прежние
// строки этого файла, пустой список — «файл чист». Для интерфейса всё
// разворачивается в один список, отсортированный по пути и строке.
//
// Строки и колонки — как их прислал сервер: с нуля (LSP-координаты). Перевод
// в «человеческие» (с 1) делает только интерфейс.
class DiagnosticsModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Provided by ApplicationController")
    Q_PROPERTY(QString rootPath READ rootPath WRITE setRootPath NOTIFY rootPathChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int errorCount READ errorCount NOTIFY countChanged)
    Q_PROPERTY(int warningCount READ warningCount NOTIFY countChanged)
    // Номер текущей проблемы (F8/Shift+F8); -1 — ещё не выбирали.
    Q_PROPERTY(int currentRow READ currentRow NOTIFY currentRowChanged)

public:
    enum Roles {
        // Путь от корня проекта — его видно в панели.
        FileRole = Qt::UserRole + 1,
        // Абсолютный путь: его получает openPath() при переходе.
        PathRole,
        LineRole,   // с нуля, как в LSP
        ColumnRole, // с нуля
        // Конец диапазона: в панели не нужен, а редактору нужен — по нему
        // рисуется волна на всё слово, а не на один символ.
        EndLineRole,
        EndCharacterRole,
        SeverityRole, // 1 ошибка, 2 предупреждение, 3 информация, 4 подсказка
        MessageRole,
        SourceRole, // чей это сервер: qmllint, clangd…
    };
    Q_ENUM(Roles)

    explicit DiagnosticsModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString rootPath() const { return m_root; }
    void setRootPath(const QString &path);

    int count() const { return int(m_entries.size()); }
    int errorCount() const { return m_errors; }
    int warningCount() const { return m_warnings; }

    // Замена диагностики одного файла. items — как их отдаёт LspClient.
    void setFileDiagnostics(const QString &path, const QVariantList &items);
    void clearFile(const QString &path);
    void clearAll();

    // Курсор по проблемам. Номер строки модели живёт здесь, а не в панели: по
    // списку ходят и мышью (клик по строке), и клавиатурой (F8), а список у
    // них один — этот. Вне списка номер не бывает (-1), поэтому проверять
    // его на «меньше нуля» тому, кто читает, не нужно.
    int currentRow() const { return m_currentRow; }
    Q_INVOKABLE void setCurrentRow(int row);

    // Строка целиком для QML (Enter в панели): {file, path, line, column,
    // severity, message, source}.
    Q_INVOKABLE QVariantMap rowInfo(int row) const;

    // Диагностика одного файла в том же виде, в каком её прислал сервер.
    // Нужна тому, кто открывает файл позже прихода диагностики: модель хранит
    // её и после закрытия вкладки (до clearFile).
    QVariantList diagnosticsFor(const QString &path) const;

    // Все строки модели одним списком — для инструмента `diagnostics`:
    // агенту нужен срез всего проекта, а не строка по индексу. Поля те же,
    // что у rowInfo (path — абсолютный, file — от корня).
    QVariantList allDiagnostics() const;

    // Сколько ошибок (severity = 1) в одном файле — цифра «новых ошибок N» в
    // ответе инструмента правки. Сверка каноническими путями: путь из URI
    // сервера и путь записи приходят из разных мест, и проект, открытый через
    // ссылку (на macOS /tmp — это /private/tmp), иначе отвечал бы «ошибок нет»,
    // хотя они есть. Считается по m_entries, без QVariantList на диагностику:
    // вызов идёт дважды на каждую правку, а записей в модели бывают тысячи.
    int errorCountFor(const QString &path) const;

    // Диагностика строки (LSP-координата, с нуля) в той форме, в какой её ждёт
    // context.diagnostics запроса codeAction: {range, severity, message, source}.
    // Без контекста многие серверы отвечают пустым списком быстрых правок, а
    // форма одна на всех спрашивающих: агент (`code_action`) и панель «Проблемы».
    QVariantList codeActionContext(const QString &path, int line) const;

signals:
    void rootPathChanged();
    void countChanged();
    void currentRowChanged();

private:
    struct Entry
    {
        QString path;
        // Тот же файл каноническим путём: сервер присылает путь из URI, а
        // инструмент правки — путь записи, и у проекта, открытого через ссылку,
        // они разные. Считается один раз при загрузке (setFileDiagnostics).
        QString canonical;
        int line = 0;
        int column = 0;
        int endLine = 0;
        int endCharacter = 0;
        int severity = 3;
        QString message;
        QString source;
        // code диагностики (у clangd — "-W…", у tsserver — "6133") строкой:
        // протокол разрешает и число, и строку. Нужен не для показа, а для
        // контекста codeAction — tsserver без него быстрых правок не
        // предлагает вовсе, только refactor (проверено живьём).
        QString code;
    };

    void rebuild();

    QString m_root;
    QVector<Entry> m_entries;
    int m_errors = 0;
    int m_warnings = 0;
    int m_currentRow = -1;
};
