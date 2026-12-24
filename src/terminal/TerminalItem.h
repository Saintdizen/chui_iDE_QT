#pragma once

#include <array>

#include <QQmlEngine>
#include <QtCore/QTimer>
#include <QtGui/QColor>
#include <QtGui/QFont>
#include <QtQuick/QQuickPaintedItem>

#include "app/OutputLinks.h"

#include "TerminalSearch.h"
#include "TerminalSession.h"
#include "VtScreen.h"

// TerminalItem — видимая сетка терминала: рисует экран VtScreen и отправляет
// ввод в сессию.
//
// Рендер на QPainter (QQuickPaintedItem): ячеек на экране тысячи, но
// перерисовка идёт по сигналу screenChanged порциями вывода и укладывается в
// бюджет; зато шрифты, широкие символы и подчёркивания ведут себя одинаково
// на всех платформах.
class TerminalItem : public QQuickPaintedItem
{
    Q_OBJECT
    QML_ELEMENT

    Q_PROPERTY(TerminalSession *session READ session WRITE setSession NOTIFY sessionChanged)
    Q_PROPERTY(QString fontFamily READ fontFamily WRITE setFontFamily NOTIFY fontChanged)
    Q_PROPERTY(int pixelSize READ pixelSize WRITE setPixelSize NOTIFY fontChanged)
    Q_PROPERTY(QColor backgroundColor READ backgroundColor WRITE setBackgroundColor
                   NOTIFY colorsChanged)
    Q_PROPERTY(QColor foregroundColor READ foregroundColor WRITE setForegroundColor
                   NOTIFY colorsChanged)
    Q_PROPERTY(QColor cursorColor READ cursorColor WRITE setCursorColor NOTIFY colorsChanged)
    Q_PROPERTY(QColor selectionColor READ selectionColor WRITE setSelectionColor
                   NOTIFY colorsChanged)
    // Сколько строк прокрутки уходит на одно деление колеса.
    Q_PROPERTY(int wheelStep READ wheelStep WRITE setWheelStep NOTIFY wheelStepChanged)
    // Корень проекта: от него считаются относительные пути в ссылках
    // «файл:строка» (у каждой вкладки свой рабочий каталог, но путь в выводе
    // значит файл проекта).
    Q_PROPERTY(QString projectRoot READ projectRoot WRITE setProjectRoot NOTIFY projectRootChanged)
    // Поиск по экрану и истории (scrollback): сколько совпадений и какое из них
    // текущее (с нуля, -1 — ни одного). Содержимое терминала меняется само,
    // поэтому попадания пересчитываются после вывода, а не только по запросу.
    Q_PROPERTY(int searchCount READ searchCount NOTIFY searchChanged)
    Q_PROPERTY(int searchCurrent READ searchCurrent NOTIFY searchChanged)

public:
    explicit TerminalItem(QQuickItem *parent = nullptr);

    TerminalSession *session() const { return m_session; }
    void setSession(TerminalSession *session);

    QString fontFamily() const { return m_font.family(); }
    void setFontFamily(const QString &family);
    int pixelSize() const { return m_font.pixelSize(); }
    void setPixelSize(int pixels);

    QColor backgroundColor() const { return m_background; }
    void setBackgroundColor(const QColor &color);
    QColor foregroundColor() const { return m_foreground; }
    void setForegroundColor(const QColor &color);
    QColor cursorColor() const { return m_cursorColor; }
    void setCursorColor(const QColor &color);
    QColor selectionColor() const { return m_selectionColor; }
    void setSelectionColor(const QColor &color);
    int wheelStep() const { return m_wheelStep; }
    void setWheelStep(int step);

    QString projectRoot() const { return m_projectRoot; }
    void setProjectRoot(const QString &root);

    Q_INVOKABLE void copySelection();
    Q_INVOKABLE void pasteClipboard();
    Q_INVOKABLE void selectAll();
    Q_INVOKABLE void focusTerminal();

    // Поиск по истории и экрану. search() ставит иглу и уводит вид к первому
    // совпадению; findNext/findPrev ходят по кругу; clearSearch снимает
    // подсветку. Пустая игла — тот же clearSearch.
    Q_INVOKABLE void search(const QString &needle);
    Q_INVOKABLE void findNext();
    Q_INVOKABLE void findPrev();
    Q_INVOKABLE void clearSearch();
    int searchCount() const { return int(m_hits.size()); }
    int searchCurrent() const { return m_searchCurrent; }

    void paint(QPainter *painter) override;

signals:
    void sessionChanged();
    // Число совпадений или текущее изменилось — панель обновляет «3 из 17».
    void searchChanged();
    void fontChanged();
    void colorsChanged();
    void wheelStepChanged();
    void projectRootChanged();
    // Ctrl+клик по ссылке в выводе: путь уже абсолютный, вкладку открывает и
    // каретку ставит панель (терминал про редактор не знает).
    void linkActivated(const QString &path, int line, int column);

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    // Курсор над ссылкой при зажатом Ctrl: без него не видно, что Ctrl+клик
    // вообще что-то сделает.
    void hoverMoveEvent(QHoverEvent *event) override;
    void hoverLeaveEvent(QHoverEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

private:
    struct Point
    {
        int row = 0; // координата экрана: отрицательная — история
        int column = 0;
        bool operator==(const Point &other) const = default;
    };

    void onScreenChanged();
    // Пересчёт попаданий по текущей игле (экран и история).
    void refreshSearch();
    // Прокрутка к текущему совпадению: строка встаёт к верху экрана.
    void jumpToHit();
    void applyFont();
    void updateGridSize();
    void sendKeySequence(const QByteArray &sequence);
    QByteArray keySequenceFor(QKeyEvent *event) const;
    Point pointFor(const QPointF &position) const;
    // Ссылка в ячейке — общая половина для linkAtCell и Ctrl+клика.
    OutputLinks::Link linkInCell(int row, int column) const;
    QVariantMap linkMap(const OutputLinks::Link &link) const;
    bool selectionContains(int row, int column) const;
    QString selectedText() const;
    void restartBlink();
    QFont runFont(quint16 attrs) const;
    QColor colorFor(const VtScreen::Color &color, bool background) const;

    TerminalSession *m_session = nullptr;
    QFont m_font;
    // Четыре варианта начертания (обычный, жирный, курсив, жирный курсив):
    // runFont() зовётся на каждый прогон текста в каждом кадре, а сборка QFont
    // с осью веса — дорогая операция. Сбрасываются в applyFont().
    mutable std::array<QFont, 4> m_runFonts;
    mutable bool m_runFontsValid = false;
    QColor m_background = QColor(0x1e, 0x1e, 0x1e);
    QColor m_foreground = QColor(0xd4, 0xd4, 0xd4);
    QColor m_cursorColor = QColor(0xd4, 0xd4, 0xd4);
    QColor m_selectionColor = QColor(0x26, 0x4f, 0x78);
    int m_wheelStep = 3;
    QString m_projectRoot;

    qreal m_cellWidth = 8;
    qreal m_cellHeight = 16;
    qreal m_ascent = 12;

    QTimer m_blinkTimer;
    bool m_cursorOn = true;

    // Игла поиска, попадания и текущее из них. Пересчёт — по таймеру после
    // вывода: на каждый пакет байт пересканировать историю (до 5000 строк) незачем.
    QString m_needle;
    QVector<TerminalSearch::Hit> m_hits;
    int m_searchCurrent = -1;
    QTimer m_searchTimer;

    Point m_anchor;
    Point m_cursorPoint;
    bool m_selecting = false;
    bool m_hasSelection = false;
};
