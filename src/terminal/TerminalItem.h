#pragma once

#include <QQmlEngine>
#include <QtCore/QTimer>
#include <QtGui/QColor>
#include <QtGui/QFont>
#include <QtQuick/QQuickPaintedItem>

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

    Q_INVOKABLE void copySelection();
    Q_INVOKABLE void pasteClipboard();
    Q_INVOKABLE void selectAll();
    Q_INVOKABLE void focusTerminal();

    void paint(QPainter *painter) override;

signals:
    void sessionChanged();
    void fontChanged();
    void colorsChanged();
    void wheelStepChanged();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;

private:
    struct Point {
        int row = 0; // координата экрана: отрицательная — история
        int column = 0;
        bool operator==(const Point &other) const = default;
    };

    void onScreenChanged();
    void applyFont();
    void updateGridSize();
    void sendKeySequence(const QByteArray &sequence);
    QByteArray keySequenceFor(QKeyEvent *event) const;
    Point pointFor(const QPointF &position) const;
    bool selectionContains(int row, int column) const;
    QString selectedText() const;
    void clearSelection();
    void restartBlink();
    QFont runFont(quint16 attrs) const;
    QColor colorFor(const VtScreen::Color &color, bool background) const;

    TerminalSession *m_session = nullptr;
    QFont m_font;
    QColor m_background = QColor(0x1e, 0x1e, 0x1e);
    QColor m_foreground = QColor(0xd4, 0xd4, 0xd4);
    QColor m_cursorColor = QColor(0xd4, 0xd4, 0xd4);
    QColor m_selectionColor = QColor(0x26, 0x4f, 0x78);
    int m_wheelStep = 3;

    qreal m_cellWidth = 8;
    qreal m_cellHeight = 16;
    qreal m_ascent = 12;

    QTimer m_blinkTimer;
    bool m_cursorOn = true;

    Point m_anchor;
    Point m_cursorPoint;
    bool m_selecting = false;
    bool m_hasSelection = false;
};
