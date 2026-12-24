// Дисциплина токенов (этап ДС-0 разбора дизайн-системы): цвета живут только в
// Theme.qml. Жёсткий «#rrggbb» или Qt.rgba(...) в другом qml-файле означает,
// что цвет прошёл мимо темы: при смене палитры (светлая тема, другой серый)
// он не перекрасится. Проверка читает qml/** с диска (CHUI_SOURCE_DIR), а не
// из ресурса: важен исходник, а не то, что попало в сборку.
//
// Долг записан в kDebt (файл → сколько вхождений разрешено): счётчик не имеет
// права расти. Сократился — впиши новое число; дошёл до нуля — убери строку.
// Пустой kDebt и есть цель этапа ДС-2.
//
// Исключение одно — сам Theme.qml: там Qt.rgba(1, 1, 1, 0.74) и есть токен.

#include "TestCommon.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

namespace {

// Допуск по долгу: сколько «жёстких» цветов осталось в файле.
struct TokenDebt
{
    const char *file;
    int hex;
    int rgba;
};

const TokenDebt kDebt[] = {
    { "qml/ui/WindowControls.qml", 1, 0 },
    { "qml/ui/AppButton.qml", 0, 2 },
    { "qml/sheets/DiskDiffSheet.qml", 0, 2 },
    { "qml/sheets/ApprovalsSheet.qml", 0, 1 },
    { "qml/sheets/FileHistorySheet.qml", 0, 2 },
    { "qml/panels/TerminalPanel.qml", 0, 1 },
    { "qml/panels/CodeEditorView.qml", 0, 2 },
    { "qml/panels/ChatPanel.qml", 0, 1 },
};

const TokenDebt *debtOf(const QString &relativePath)
{
    for (const TokenDebt &d : kDebt) {
        if (relativePath == QLatin1String(d.file))
            return &d;
    }
    return nullptr;
}

int countOf(const QRegularExpression &re, const QString &text)
{
    int n = 0;
    for (auto it = re.globalMatch(text); it.hasNext(); it.next())
        ++n;
    return n;
}

} // namespace

class TestThemeDiscipline : public QObject
{
    Q_OBJECT

private slots:
    void colorsComeFromThemeOnly();
    void debtPointsAtRealFiles();
};

void TestThemeDiscipline::colorsComeFromThemeOnly()
{
    const QDir root(QStringLiteral(CHUI_SOURCE_DIR "/qml"));
    QVERIFY2(root.exists(), "нет каталога qml/ — проверь CHUI_SOURCE_DIR");

    // Литерал в кавычках: «#fff», «#ffffff», «#aabbccdd». Без кавычек «#» —
    // это комментарий, и его в счёт не берём.
    const QRegularExpression hex(QStringLiteral("\"#[0-9a-fA-F]{3,8}\""));
    const QRegularExpression rgba(QStringLiteral("Qt\\.rgba\\("));

    QStringList grown;
    QStringList shrunk;
    QStringList excess;

    QDirIterator it(root.absolutePath(), QStringList{QStringLiteral("*.qml")},
                    QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        // Theme.qml — единственный источник правды, ему цвета можно.
        if (QFileInfo(path).fileName() == QLatin1String("Theme.qml"))
            continue;
        QFile f(path);
        QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(path));
        const QString text = QString::fromUtf8(f.readAll());

        const int hexCount = countOf(hex, text);
        const int rgbaCount = countOf(rgba, text);
        if (hexCount == 0 && rgbaCount == 0)
            continue;

        // kDebt адресует файлы от корня проекта («qml/…»), а обход идёт от qml/.
        const QString relative = QStringLiteral("qml/") + root.relativeFilePath(path);
        const TokenDebt *debt = debtOf(relative);
        const int allowedHex = debt ? debt->hex : 0;
        const int allowedRgba = debt ? debt->rgba : 0;

        if (hexCount > allowedHex) {
            grown << QStringLiteral("%1: «#…» %2, допуск %3").arg(relative).arg(hexCount).arg(allowedHex);
        } else if (hexCount < allowedHex) {
            shrunk << QStringLiteral("%1: «#…» %2 < допуска %3 — впиши новое число")
                           .arg(relative).arg(hexCount).arg(allowedHex);
        }
        if (rgbaCount > allowedRgba) {
            grown << QStringLiteral("%1: Qt.rgba %2, допуск %3").arg(relative).arg(rgbaCount).arg(allowedRgba);
        } else if (rgbaCount < allowedRgba) {
            shrunk << QStringLiteral("%1: Qt.rgba %2 < допуска %3 — впиши новое число")
                            .arg(relative).arg(rgbaCount).arg(allowedRgba);
        }
    }

    QVERIFY2(grown.isEmpty(),
             qPrintable(QStringLiteral("жёсткий цвет в qml мимо Theme: ") + grown.join(QStringLiteral("; "))));
    QVERIFY2(shrunk.isEmpty(),
             qPrintable(QStringLiteral("допуск больше долга: ") + shrunk.join(QStringLiteral("; "))));
}

void TestThemeDiscipline::debtPointsAtRealFiles()
{
    // Переезд файла (этап ДС-1 раскладывает qml/ui/ по уровням) обязан
    // доехать и до kDebt: иначе допуск повиснет, а реальные вхождения
    // всплывут как «жёсткий цвет мимо Theme» на пустом месте.
    for (const TokenDebt &d : kDebt) {
        const QString path = QStringLiteral(CHUI_SOURCE_DIR "/") + QLatin1String(d.file);
        QVERIFY2(QFileInfo::exists(path), qPrintable(QStringLiteral("нет файла из kDebt: %1").arg(path)));
    }
}

namespace test_support {
int runTestThemeDiscipline(int argc, char **argv)
{
    TestThemeDiscipline test;
    return QTest::qExec(&test, argc, argv);
}
} // namespace test_support

#include "ThemeTests.moc"
