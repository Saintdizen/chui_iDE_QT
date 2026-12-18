#include "app/CommandRegistry.h"

#include <algorithm>

namespace {

// Совпадение по-русски — без учёта регистра по правилам юникода: Qt сам
// сопоставляет «СОХР» с «сохр», ручной toLower не нужен.
bool matchesAllWords(const QString &haystack, const QStringList &words)
{
    for (const QString &word : words) {
        if (!haystack.contains(word, Qt::CaseInsensitive))
            return false;
    }
    return true;
}

// Насколько строка подходит под запрос: 0 — заголовок начинается с запроса,
// 1 — запрос внутри заголовка, 2 — все слова запроса есть в заголовке (порядок
// и расстояния не важны: «формат файл» находит «Форматировать файл»),
// 3 — запрос только в названии раздела (по «вид» видно весь раздел),
// -1 — не подходит.
int matchRank(const CommandRegistry::Command &command, const QString &needle,
              const QStringList &words)
{
    if (command.title.startsWith(needle, Qt::CaseInsensitive))
        return 0;
    if (command.title.contains(needle, Qt::CaseInsensitive))
        return 1;
    if (matchesAllWords(command.title, words))
        return 2;
    if (matchesAllWords(command.section, words))
        return 3;
    return -1;
}

} // namespace

CommandRegistry::CommandRegistry(QObject *parent)
    : QAbstractListModel(parent)
{
    // Список — тот же, что раньше стоял разметкой в Main.qml: порядок строк и
    // сочетания клавиш перенесены один в один, поэтому знакомое меню не
    // поехало, а палитра показала те же команды.
    auto add = [this](const QString &id, const QString &title, const QString &section,
                      const QString &shortcut, bool separatorBefore = false) {
        m_commands.append(Command{id, title, section, shortcut, separatorBefore});
    };

    const QString file = tr("Файл");
    add(QStringLiteral("new"), tr("Новый файл"), file, QStringLiteral("Ctrl+N"));
    add(QStringLiteral("save"), tr("Сохранить"), file, QStringLiteral("Ctrl+S"));
    add(QStringLiteral("saveAs"), tr("Сохранить как…"), file, QStringLiteral("Ctrl+Shift+S"));
    // История сессии: вернуть закрытое и посмотреть недавнее — рядом с
    // открытием/сохранением, потому что это тоже про файлы, а не про вид.
    add(QStringLiteral("reopenClosed"), tr("Вернуть закрытую вкладку"), file,
        QStringLiteral("Ctrl+Shift+U"));
    // Только с Shift: Ctrl+E в терминале — readline «конец строки» (та же
    // причина, по которой Ctrl+F не занят поиском в файле).
    add(QStringLiteral("recent"), tr("Недавние файлы…"), file, QStringLiteral("Ctrl+Shift+E"));
    // Сравнение с диском стоит рядом с сохранением: это тоже про «что в файле,
    // а что в буфере».
    add(QStringLiteral("compareDisk"), tr("Сравнить с диском…"), file,
        QStringLiteral("Ctrl+Shift+D"));
    // Local History — рядом со сравнением с диском: обе про то, каким файл
    // был раньше. Без сочетания: Ctrl+Shift+H — «заменить» в терминале.
    add(QStringLiteral("fileHistory"), tr("История файла…"), file, QString());
    // «Перечитать с диска» и вид записи — рядом со сравнением: всё это про то,
    // что лежит на диске, а не в буфере. Из статусбара то же самое одним щелчком.
    add(QStringLiteral("revertDisk"), tr("Перечитать с диска"), file, QString());
    add(QStringLiteral("eol"), tr("Перевод строки: CRLF / LF"), file, QString());
    add(QStringLiteral("bom"), tr("BOM: включить / убрать"), file, QString());
    add(QStringLiteral("quit"), tr("Выход"), file, QString(), true);

    const QString view = tr("Вид");
    // Палитра — первым пунктом раздела: она и есть способ добраться до всего
    // остального, не запоминая, в каком разделе что лежит.
    add(QStringLiteral("palette"), tr("Палитра команд…"), view, QStringLiteral("Ctrl+Shift+P"));
    add(QStringLiteral("chat"), tr("AI-чат"), view, QStringLiteral("Ctrl+Shift+A"));
    add(QStringLiteral("terminal"), tr("Терминал"), view, QStringLiteral("Ctrl+`"));
    add(QStringLiteral("projectSearch"), tr("Поиск по проекту"), view,
        QStringLiteral("Ctrl+Shift+F"));
    // Дерево — панель, поэтому «показать в дереве» лежит в «Виде», рядом с
    // поиском по проекту: оба про место файла в проекте, а не про его текст.
    add(QStringLiteral("reveal"), tr("Показать в дереве"), view, QStringLiteral("Alt+F1"));
    add(QStringLiteral("problems"), tr("Проблемы"), view, QStringLiteral("Ctrl+Shift+M"));
    // Список ссылок — рядом с проблемами: обе панели — нижний список строк.
    add(QStringLiteral("references"), tr("Ссылки"), view, QStringLiteral("Shift+F12"));
    // Переход по диагностике — без открытия панели: он про файл, а не про список.
    add(QStringLiteral("nextProblem"), tr("Следующая проблема"), view, QStringLiteral("F8"));
    add(QStringLiteral("prevProblem"), tr("Предыдущая проблема"), view,
        QStringLiteral("Shift+F8"));
    add(QStringLiteral("runPanel"), tr("Вывод"), view, QString());
    add(QStringLiteral("maximize"), tr("Развернуть"), view, QString(), true);

    // Форматирование — для любого языка: .py идёт через ruff, остальным зовётся
    // форматирование языкового сервера (разбирается в контроллере). Заголовок
    // говорит оба случая: с выделением выравнивается только оно.
    const QString edit = tr("Правка");
    add(QStringLiteral("goto"), tr("Перейти к строке…"), edit, QStringLiteral("Ctrl+G"));
    // Карта файла — рядом с переходом к строке: оба про «где я в файле», только
    // этот — по объявлениям, а не по номеру.
    add(QStringLiteral("outline"), tr("Символ в файле…"), edit, QStringLiteral("Ctrl+Shift+O"));
    // Просмотр определения — рядом с картой файла: обе команды про «показать,
    // не уходя из файла», только одна — про объявления, а вторая — про одно.
    add(QStringLiteral("peek"), tr("Определение в просмотре"), edit, QStringLiteral("Alt+F12"));
    // Реализация и тип — рядом с просмотром определения: та же просьба к
    // серверу, только про другое место того же символа. Ctrl+F12 — как в
    // VS Code; тип — Ctrl+Alt+F12 (Alt+F12 уже занят просмотром).
    add(QStringLiteral("implementation"), tr("Переход к реализации"), edit,
        QStringLiteral("Ctrl+F12"));
    add(QStringLiteral("typeDefinition"), tr("Переход к типу"), edit,
        QStringLiteral("Ctrl+Alt+F12"));
    // Подсветка вхождений — рядом с ними: не переход и не список, а «покажи
    // все такие же в этом файле». Заголовок без слова «файл»: тогда поиск по
    // нему не путается с командами про файлы целиком.
    add(QStringLiteral("occurrences"), tr("Подсветка вхождений слова"), edit,
        QStringLiteral("Ctrl+Shift+F7"));
    add(QStringLiteral("format"), tr("Форматировать файл или выделение"), edit,
        QStringLiteral("Shift+Alt+F"));
    // Сворачивание по отступу — рядом с форматированием: тоже про вид текста, а
    // не про переход. Сочетания как в VS Code: Ctrl+Shift+[ у области у каретки;
    // «всё разом» — Ctrl+Alt+[ и ] (у VS Code это Ctrl+K Ctrl+0/J, а двойных
    // нажатий наш Shortcut не умеет).
    add(QStringLiteral("fold"), tr("Свернуть или развернуть область"), edit,
        QStringLiteral("Ctrl+Shift+["));
    add(QStringLiteral("foldAll"), tr("Свернуть все области"), edit, QStringLiteral("Ctrl+Alt+["));
    add(QStringLiteral("unfoldAll"), tr("Развернуть все области"), edit,
        QStringLiteral("Ctrl+Alt+]"));
    // Копирование пути и имени активной вкладки — рядом с «перейти»: всё это
    // про место файла и его имя, а не про текст внутри. Заголовки те же, что в
    // меню дерева и в меню вкладки: одна вещь — одно имя. Без сочетаний:
    // Ctrl+Shift+C — это копирование в терминале, как Ctrl+C в редакторе.
    add(QStringLiteral("copyPath"), tr("Копировать путь"), edit, QString());
    add(QStringLiteral("copyRelativePath"), tr("Копировать относительный путь"), edit, QString());
    add(QStringLiteral("copyName"), tr("Копировать имя"), edit, QString());

    const QString python = tr("Python");
    add(QStringLiteral("runFile"), tr("Запустить файл"), python, QStringLiteral("F5"));
    add(QStringLiteral("runTests"), tr("Тесты (pytest)"), python, QStringLiteral("Ctrl+Shift+T"));
    add(QStringLiteral("lint"), tr("Линт (ruff check)"), python, QString());

    const QString node = tr("NodeJS");
    add(QStringLiteral("runNodeFile"), tr("Запустить файл (node)"), node, QString());
    add(QStringLiteral("stopRun"), tr("Остановить"), node, QString());

    const QString ai = tr("AI");
    add(QStringLiteral("aiClear"), tr("Очистить переписку"), ai, QString());
    add(QStringLiteral("aiFind"), tr("Поиск по переписке"), ai, QStringLiteral("Ctrl+Shift+K"));
    add(QStringLiteral("aiThreads"), tr("Разговоры…"), ai, QString());
    add(QStringLiteral("aiWrites"), tr("Правки хода…"), ai, QString());
    // Правила подтверждений — рядом с правками хода: то, что агент прошёл
    // без вопроса, и то, что можно снять (TASKS.md, P6). Без сочетания.
    add(QStringLiteral("aiApprovals"), tr("Правила подтверждений…"), ai, QString());

    // Проект и проводник — один раздел меню: сначала сам корень (открыть,
    // история, обновить, файловый менеджер), ниже — файлы на диске. Своих
    // сочетаний у команд нет: те же клавиши работают в дереве (Enter, F2,
    // Delete), а здесь — путь мышью — для меню и палитры.
    const QString project = tr("Проект");
    // Корень проекта — из меню, а не только аргументом запуска: «Открыть
    // проект…» зовёт диалог выбора папки, а строки истории подставляют путь
    // без диалога (их добавляет menuSections).
    add(QStringLiteral("projectOpen"), tr("Открыть проект…"), project, QString());
    // «Закрыть проект» — сразу под историей (строки недавних встают между
    // «Открыть…» и чертой, см. menuSections): открыть, выбрать из недавних,
    // закрыть — один столбец про то, какой корень сейчас открыт.
    add(QStringLiteral("projectClose"), tr("Закрыть проект"), project, QString());
    add(QStringLiteral("projectRefresh"), tr("Обновить дерево"), project, QString(), true);
    add(QStringLiteral("projectTerminal"), tr("Открыть терминал в проекте"), project, QString());
    add(QStringLiteral("projectReveal"), tr("Показать в файловом менеджере"), project, QString());
    add(QStringLiteral("projectCopyPath"), tr("Копировать путь проекта"), project, QString());
    // Команды проводника — с чертой от проекта в целом: выше — что открыто, ниже —
    // что сделать с файлами на диске. Сочетаний нет: те же клавиши работают в
    // дереве (Enter, F2, Delete), а здесь — путь мышью — для меню и палитры.
    add(QStringLiteral("treeNewFile"), tr("Новый файл в проводнике…"), project, QString(), true);
    add(QStringLiteral("treeNewFolder"), tr("Новая папка в проводнике…"), project, QString());
    add(QStringLiteral("treeRename"), tr("Переименовать в проводнике…"), project, QString());
    add(QStringLiteral("treeRemove"), tr("Удалить в проводнике"), project, QString());

    const QString settings = tr("Настройки");
    add(QStringLiteral("settings"), tr("Настройки…"), settings, QStringLiteral("Ctrl+,"));

    rebuild();
}

int CommandRegistry::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid())
        return 0;
    return int(m_visible.size());
}

QVariant CommandRegistry::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_visible.size())
        return {};
    const Command &command = m_commands.at(m_visible.at(index.row()));
    switch (role) {
    case IdRole: return command.id;
    case TitleRole: return command.title;
    case SectionRole: return command.section;
    case ShortcutRole: return command.shortcut;
    default: return {};
    }
}

QHash<int, QByteArray> CommandRegistry::roleNames() const
{
    // Имена ролей — как поля строки палитры: делегат читает title/section/shortcut.
    return {{IdRole, QByteArrayLiteral("id")},
            {TitleRole, QByteArrayLiteral("title")},
            {SectionRole, QByteArrayLiteral("section")},
            {ShortcutRole, QByteArrayLiteral("shortcut")}};
}

void CommandRegistry::setQuery(const QString &query)
{
    if (m_query == query)
        return;
    m_query = query;
    emit queryChanged();
    rebuild();
}

void CommandRegistry::rebuild()
{
    beginResetModel();
    m_visible.clear();
    const QString needle = m_query.trimmed();
    if (needle.isEmpty()) {
        // Без запроса палитра показывает всё: список команд короткий, и
        // прокрутка дешевле, чем догадка «что тут может быть».
        m_visible.reserve(m_commands.size());
        for (int i = 0; i < m_commands.size(); ++i)
            m_visible.append(i);
    } else {
        const QStringList words = needle.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QVector<QPair<int, int>> ranked; // ранг, номер команды
        for (int i = 0; i < m_commands.size(); ++i) {
            const int rank = matchRank(m_commands.at(i), needle, words);
            if (rank >= 0)
                ranked.append({rank, i});
        }
        // Сортировка устойчивая: внутри одного ранга остаётся порядок
        // объявления — иначе «Сохранить» и «Сохранить как…» прыгали бы
        // местами на каждом нажатии клавиши.
        std::stable_sort(ranked.begin(), ranked.end(),
                         [](const QPair<int, int> &left, const QPair<int, int> &right) {
                             return left.first < right.first;
                         });
        m_visible.reserve(ranked.size());
        for (const QPair<int, int> &pair : ranked)
            m_visible.append(pair.second);
    }
    endResetModel();
    emit countChanged();
}

bool CommandRegistry::addCommand(const Command &command)
{
    if (command.id.isEmpty() || command.title.isEmpty())
        return false;
    for (const Command &existing : m_commands) {
        // id — ключ действия: два пункта с одним ключом выполнили бы его дважды.
        if (existing.id == command.id)
            return false;
    }
    m_commands.append(command);
    // Состав команд вырос — видимые строки пересобираются тем же путём, что и
    // при смене запроса (модель при этом сбрасывается целиком).
    rebuild();
    return true;
}

bool CommandRegistry::registerCommand(const QVariantMap &command)
{
    Command entry;
    entry.id = command.value(QStringLiteral("id")).toString();
    entry.title = command.value(QStringLiteral("title")).toString();
    entry.section = command.value(QStringLiteral("section")).toString();
    entry.shortcut = command.value(QStringLiteral("shortcut")).toString();
    entry.separatorBefore = command.value(QStringLiteral("separatorBefore")).toBool();
    return addCommand(entry);
}

QVariantMap CommandRegistry::commandAt(int row) const
{
    if (row < 0 || row >= m_visible.size())
        return {};
    const Command &command = m_commands.at(m_visible.at(row));
    return QVariantMap{{QStringLiteral("id"), command.id},
                       {QStringLiteral("title"), command.title},
                       {QStringLiteral("section"), command.section},
                       {QStringLiteral("shortcut"), command.shortcut}};
}

QString CommandRegistry::trigger(int row)
{
    if (row < 0 || row >= m_visible.size())
        return {};
    const QString id = m_commands.at(m_visible.at(row)).id;
    emit triggered(id);
    return id;
}

QVariantList CommandRegistry::menuSections() const
{
    QVariantList sections;
    QHash<QString, int> where; // раздел → номер в sections

    for (const Command &command : m_commands) {
        auto it = where.constFind(command.section);
        if (it == where.constEnd()) {
            sections.append(QVariantMap{{QStringLiteral("t"), command.section},
                                        {QStringLiteral("items"), QVariantList{}}});
            it = where.insert(command.section, int(sections.size()) - 1);
        }

        QVariantMap section = sections.at(it.value()).toMap();
        QVariantList items = section.value(QStringLiteral("items")).toList();
        if (command.separatorBefore)
            items.append(QVariantMap{{QStringLiteral("sep"), true}});
        items.append(QVariantMap{{QStringLiteral("t"), command.title},
                                 {QStringLiteral("k"), command.shortcut},
                                 {QStringLiteral("a"), command.id}});
        // Под «Открыть проект…» — сама история: путь строкой, текущий проект
        // с галочкой, длинные пути обрезаются слева (у них разный конец, а не
        // начало). Разделитель — только когда история есть.
        if (command.id == QLatin1String("projectOpen") && !m_recentProjects.isEmpty()) {
            items.append(QVariantMap{{QStringLiteral("sep"), true}});
            for (const QString &path : m_recentProjects) {
                items.append(
                    QVariantMap{{QStringLiteral("t"), path},
                                {QStringLiteral("a"), QStringLiteral("projectRecent:") + path},
                                {QStringLiteral("check"), true},
                                {QStringLiteral("checked"), path == m_currentProject},
                                {QStringLiteral("el"), QStringLiteral("left")}});
            }
        }
        section.insert(QStringLiteral("items"), items);
        sections[it.value()] = section;
    }
    return sections;
}

void CommandRegistry::setRecentProjects(const QStringList &paths, const QString &current)
{
    m_recentProjects = paths;
    m_currentProject = current;
}
