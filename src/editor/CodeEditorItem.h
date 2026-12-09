#pragma once

#include <QFont>
#include <QPointer>
#include <QTextCursor>
#include <QQmlEngine>
#include <QQuickItem>
#include <QVector>

class QTextDocument;

class CodeDocument;
class QQuickTextDocument;

// CodeEditorItem — QML-обёртка для редактора кода.
//
// Держит общий QTextDocument модели (CodeDocument) и отдаёт его в QML как
// QQuickTextDocument. Само отображение делает TextEdit в CodeEditorItem.qml:
// нативный курсор, IME, выделение и клавиатура — без ручного render() в pixmap.
//
// Почему так: QML TextEdit.textDocument — свойство только для чтения и
// ставится исключительно из C++. Поэтому QML-обёртка передаёт сюда свой
// QQuickTextDocument через attachTextDocument(), а этот item заполняет его
// документом модели.
class CodeEditorItem : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(CodeDocument *document READ document WRITE setDocument NOTIFY documentChanged)
    Q_PROPERTY(int lineCount READ lineCount NOTIFY lineCountChanged)
    // Ширина/высота всего текста по документу. QML берёт их для размера
    // TextEdit и прокрутки: считать это из самого TextEdit нельзя — его
    // contentWidth зависит от его же width, отсюда binding loop.
    Q_PROPERTY(int contentWidth READ contentWidth NOTIFY contentWidthChanged)
    Q_PROPERTY(int contentHeight READ contentHeight NOTIFY contentHeightChanged)
    // Ширина шага отступа (в пробелах) — одна на всё, что отступает: Enter
    // в C++ (insertNewline), сдвиг выделения в QML и ширина таба при
    // рисовании (TextEdit.tabStopDistance). Отдельной копии в QML нет:
    // раньше «4» стояло в четырёх местах, и таб в файле рисовался шириной
    // Qt по умолчанию, а не по отступу проекта (он же TabWidth в .clang-format).
    Q_PROPERTY(int indentWidth READ indentWidth WRITE setIndentWidth NOTIFY indentChanged)
    // Тот же шаг в пикселях — для TextEdit.tabStopDistance: ему нужна ширина,
    // а не число пробелов. Считается по шрифту редактора в C++, а не TextMetrics
    // в QML: без окна метрика отдаёт 0 до первой раскладки, и таб до неё
    // рисуется шириной Qt (80 px) — ровно тот дефект, который здесь и лечится.
    Q_PROPERTY(qreal indentPixels READ indentPixels NOTIFY indentChanged)

public:
    explicit CodeEditorItem(QQuickItem *parent = nullptr);
    ~CodeEditorItem() override;

    CodeDocument *document() const { return m_document; }
    void setDocument(CodeDocument *document);

    int lineCount() const;
    int contentWidth() const;
    int contentHeight() const;

    // Шаг отступа в пробелах. Значение по умолчанию — kDefaultIndentWidth
    // (4 — как TabWidth в .clang-format проекта). Меньше 1 и больше 8 не
    // бывает: такой отступ нечитаем, и это уже не отступ.
    static constexpr int kDefaultIndentWidth = 4;
    int indentWidth() const { return m_indentWidth; }
    void setIndentWidth(int width);
    qreal indentPixels() const;

    // Позиция каретки для статусбара (строка и столбец — с единицы) и начало
    // строки для перехода из панели поиска по проекту. Считает документ:
    // прежний QML-вариант брал view.text (копия всего файла) и бежал по нему
    // циклом в JS на каждое движение каретки и на каждый переход к строке.
    Q_INVOKABLE int lineAt(int position) const;
    Q_INVOKABLE int columnAt(int position) const;
    Q_INVOKABLE int positionAtLine(int line) const;
    // Начало слова под позицией — граница для замены набранного префикса при
    // автодополнении. Прежний QML-вариант брал view.text (копия всего файла)
    // на каждый запрос вариантов; здесь достаточно одной строки блока.
    Q_INVOKABLE int wordStartAt(int position) const;

    // Вызывается QML-обёрткой, когда TextEdit создал свой QQuickTextDocument:
    // только тогда есть куда отдать документ модели.
    Q_INVOKABLE void attachTextDocument(QObject *quickDocument);

    // Правка через документ, а не через TextEdit: так корректно работает
    // undo-стек QTextDocument и не теряется форматирование подсветки.
    Q_INVOKABLE void insertPlainText(const QString &text);
    // Enter: перевод строки с отступом текущей, на шаг глубже после открывающей
    // скобки и на шаг наружу перед закрывающей. Считает документ, а не копия
    // текста в QML (прежний typeNewline брал view.text на каждое нажатие).
    Q_INVOKABLE void insertNewline();
    Q_INVOKABLE void surroundSelection(const QString &prefix, const QString &suffix);
    Q_INVOKABLE void toggleLineComment(const QString &prefix);
    Q_INVOKABLE bool isUndoAvailable() const;
    Q_INVOKABLE bool isRedoAvailable() const;
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    Q_INVOKABLE void beginUndoBlock();
    Q_INVOKABLE void endUndoBlock();

    // Шрифт, которым TextEdit рисует текст. setTextDocument() НЕ переносит его
    // в документ модели: тот приходит со своим defaultFont ("Sans Serif"), и
    // редактор молча рисует системным шрифтом вместо JetBrains Mono.
    Q_INVOKABLE void setEditorFont(const QFont &font);

    // Позиция каретки и выделения приходят из QML перед правкой: владеет
    // кареткой TextEdit, а не документ. Без этого insertPlainText вставлял
    // бы в начало документа.
    Q_INVOKABLE void setSelection(int start, int end);

    // Удаление выделения через документ, а не typeText в QML: только так
    // правка попадает в undo-стек одной записью.
    Q_INVOKABLE void deleteSelectedText();

    // Поиск в файле. Возвращает список {start, length} — QML считает счётчик
    // и переводит каретку, а подсветку кладёт C++ форматом символов
    // (ExtraSelection есть только у QTextEdit, у QTextDocument его нет).
    Q_INVOKABLE QVariantList findMatches(const QString &needle, bool caseSensitive = false) const;
    Q_INVOKABLE void highlightMatches(const QString &needle, const QVariantList &hits, int current);
    Q_INVOKABLE void clearHighlights();

    // Смещение в документе → строка и колонка с нуля (как в LSP). Нужно
    // наведению: мышь даёт позицию в TextEdit, а запрос идёт в LSP-координатах.
    Q_INVOKABLE QVariantMap lineColumnAt(int position) const;

signals:
    void documentChanged();
    void lineCountChanged();
    void contentWidthChanged();
    void contentHeightChanged();
    // Один сигнал на оба свойства: они меняются вместе — шаг или шрифт.
    void indentChanged();
    // Курсор сдвинулся после правки через документ — QML должен вернуть
    // каретку TextEdit на место, иначе она откатится на старую позицию.
    void cursorMoved();

private:
    void applyDocument();
    void applyDocumentFont();

    // Курсор правки — от самого TextEdit: он один знает и позицию каретки,
    // и якорь выделения. Возвращает null-курсор, если sink уже отвязан.
    QTextCursor editCursor() const;
    void pushCursor(const QTextCursor &cursor);

    // QPointer: документ модели и QQuickTextDocument живут на стороне C++/QML
    // и могут умереть раньше item (закрыли вкладку, TextEdit пересоздали).
    QPointer<CodeDocument> m_document;
    QPointer<QQuickTextDocument> m_sink;
    // Пустой документ-«парковка»: QRTextEdit нельзя оставлять привязанным к
    // QTextDocument, который сейчас удалят (см. applyDocument).
    QTextDocument *m_park = nullptr;
    QFont m_editorFont;
    int m_indentWidth = kDefaultIndentWidth;

    // Зеркало выделения TextEdit на стороне C++. Ставится setSelection().
    int m_selStart = 0;
    int m_selEnd = 0;

    // Открытый блок редактирования для beginUndoBlock()/endUndoBlock().
    // Держим курсор на объекте: QTextCursor::beginEditBlock() группирует правки
    // до парного endEditBlock(), и курсор должен ждать между вызовами.
    QTextCursor m_undoBlock;
    bool m_undoBlockOpen = false;

    // Диапазоны наложенной подсветки вхождений в координатах документа.
    // По ним highlightMatches() помечает грязными только свои блоки, а
    // clearHighlights() снимает фон только там, где он был: проход по всему
    // документу на каждый символ набора — это перерисовка файла целиком.
    struct HighlightRange {
        int start = 0;
        int end = 0;
    };
    QVector<HighlightRange> m_highlightRanges;
};
