// DocumentModel — список открытых документов (вкладок) поверх CodeDocument.
// Модель НЕ владеет текстом: каждая строка ссылается на CodeDocument, который
// держит общий QTextDocument для редактора. Модель отвечает только за порядок
// вкладок, активную вкладку и роль modified (точка в TabStrip).
#pragma once

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QVector>

class CodeDocument;

class DocumentModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Created by ApplicationController")
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int activeIndex READ activeIndex WRITE setActiveIndex NOTIFY activeIndexChanged)
    // Сколько открытых вкладок помечены «есть несохранённое». Сводное число для
    // заголовка проводника: считать по ролям в QML — значит перебирать вкладки
    // на каждую правку.
    Q_PROPERTY(int modifiedCount READ modifiedCount NOTIFY modifiedCountChanged)

public:
    enum Roles {
        FileNameRole = Qt::UserRole + 1,
        FilePathRole,
        TooltipRole,
        ModifiedRole,
        ActiveRole,
    };
    Q_ENUM(Roles)

    explicit DocumentModel(QObject *parent = nullptr);
    ~DocumentModel() override;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_documents.size(); }
    int activeIndex() const { return m_active; }
    int modifiedCount() const { return m_modifiedCount; }
    void setActiveIndex(int index);

    // История активаций (MRU): впереди та вкладка, где работали последней.
    // Ctrl+Tab идёт по ней, а не по порядку полосы: «предыдущая вкладка» — та,
    // из которой пришли, а не соседняя слева. Зовётся на каждую смену активной
    // вкладки; fromMru — когда смена пришла от самого обхода (тогда порядок
    // обхода на время пачки нажатий сохраняется).
    void noteActivated(CodeDocument *document, bool fromMru = false);
    // Строка следующей вкладки по истории: step +1 — вглубь, -1 — назад;
    // -1 — переключать нечего. Обход помнит свой снимок: без него второе
    // нажатие Ctrl+Tab возвращало бы туда, откуда только что пришли.
    int nextMruRow(int step);
    // Клик, открытие или закрытие вкладки — обход начинается заново.
    void resetMruCycle();

    CodeDocument *documentAt(int row) const;
    int indexOfDocument(const CodeDocument *doc) const;

    // Добавляет документ в конец; возвращает строку.
    int append(CodeDocument *document);
    // Убирает документ из модели и возвращает его (владение — у вызывающего).
    CodeDocument *takeDocument(int row);
    // Перестановка вкладки вдоль полосы (перетаскивание мышью): строка from
    // встаёт на место to, активная вкладка остаётся собой — её номер
    // пересчитывается. false — номера те же или вне полосы.
    bool moveRow(int from, int to);
    void removeAt(int row);
    void clear();

signals:
    void countChanged();
    void activeIndexChanged();
    void modifiedCountChanged();

private slots:
    void onDocumentModifiedChanged(bool modified);

private:
    int rowOfDocument(const CodeDocument *doc) const;
    // Пересчёт m_modifiedCount по вкладкам; сигнал — только при смене числа.
    void refreshModifiedCount();
    // Приводит историю в согласие с моделью: выкидывает закрытые документы,
    // ставит активный впереди, недостающие добирает в конец (по полосе).
    void normalizeMru();

    QVector<CodeDocument *> m_documents;
    int m_active = -1;
    int m_modifiedCount = 0;
    // История активаций: свежая вкладка впереди.
    QVector<CodeDocument *> m_mru;
    // Снимок истории на время обхода Ctrl+Tab и место в нём.
    QVector<CodeDocument *> m_cycle;
    int m_cyclePos = 0;
};
