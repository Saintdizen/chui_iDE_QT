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
    void setActiveIndex(int index);

    CodeDocument *documentAt(int row) const;
    int indexOfDocument(const CodeDocument *doc) const;

    // Добавляет документ в конец; возвращает строку.
    int append(CodeDocument *document);
    // Убирает документ из модели и возвращает его (владение — у вызывающего).
    CodeDocument *takeDocument(int row);
    void removeAt(int row);
    void clear();

signals:
    void countChanged();
    void activeIndexChanged();

private slots:
    void onDocumentModifiedChanged(bool modified);

private:
    int rowOfDocument(const CodeDocument *doc) const;

    QVector<CodeDocument *> m_documents;
    int m_active = -1;
};
