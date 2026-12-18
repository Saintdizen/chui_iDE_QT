#include "ai/ProjectIndex.h"

// Список шумных каталогов один на поиск, дерево и агента; .gitignore проекта
// читается там же — правила скрывают одно и то же во всех трёх.
#include "project/IgnoreRules.h"
#include "project/ProjectPath.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHash>
#include <QMetaObject>
#include <QMutex>
#include <QRegularExpression>
#include <QMutexLocker>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QStringView>
#include <QThread>

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace ProjectIndex {
namespace {

// ── триграммы ───────────────────────────────────────────────────────────────
// Ключ триграммы — 32-битный хеш трёх символов, а не сам текст: хранить сами
// триграммы стоило бы 6 байт на запись. Коллизия добавляет лишнего кандидата
// (его отсеивает проверка подстрокой), но пропустить совпадение не может —
// поэтому хеша достаточно.
quint32 trigramKey(QChar a, QChar b, QChar c)
{
    quint32 key = quint32(a.unicode()) * 0x9E3779B1u;
    key ^= quint32(b.unicode()) * 0x85EBCA77u;
    key ^= quint32(c.unicode()) * 0xC2B2AE3Du;
    return key;
}

// ── сегмент постингов на диске ──────────────────────────────────────────────
// Очень большой репозиторий не влезает в бюджет текста, и такие файлы раньше
// читались с диска на КАЖДОМ поиске: по триграммам их не отобрать, а список
// путей без текста ничего не говорит. Сегмент хранит постинги по триграммам без
// самого текста, поэтому по нему видно, каких триграмм в файле нет вовсе, — и
// такие файлы даже не читаются. Живёт в файле кэша и поднимается mmap-окном:
// постинги на диске, а не в памяти процесса.
//
// Раскладка файла (все числа — little-endian quint32, смещения — от начала):
//   0   "CHUIIDX1"          8 байт
//   8   покрытых файлов (сколько первых файлов списка описаны постингами)
//   12  число триграмм в таблице
//   16  смещение таблицы триграмм
//   20  смещение постингов
//   24  подпись списка файлов (quint64: путь, размер, mtime)
//   32  таблица: триграмма, первый постинг, сколько их — по 12 байт, по ключу
//   …   постинги: id файлов (позиция в списке путей) по возрастанию
constexpr auto kSegmentMagic = "CHUIIDX1";
constexpr int kSegmentHeaderSize = 32;
constexpr int kSegmentEntrySize = 12;
// Потолки сегмента: файл больше этого не читаем ради постингов (всё равно
// обычно данные), а пар «триграмма-файл» больше потолка — сегмент обрезается.
constexpr qsizetype kMaxSegmentFile = 4 * 1024 * 1024;
constexpr qsizetype kMaxSegmentPairs = 16 * 1024 * 1024;

// Окно сегмента. Владение mmap — у QFile: пока жив хоть один владелец
// shared_ptr, файл открыт, а окно действительно; деструктор QFile снимает его.
struct DiskSegment
{
    std::shared_ptr<QFile> file;
    const uchar *data = nullptr;
    qsizetype size = 0;
    int fileCount = 0; // сколько первых файлов списка покрыто постингами
    int trigramCount = 0; // записей в таблице
    qsizetype tableOffset = 0;
    qsizetype postingsOffset = 0;
    bool valid() const { return file && data && size >= kSegmentHeaderSize && trigramCount >= 0; }
};

// Чтение и запись quint32 без выравнивания: таблицы в mmap идут подряд, а
// релевантные адреса могут быть не кратны четырём.
quint32 u32(const DiskSegment &seg, qsizetype offset)
{
    quint32 value = 0;
    if (offset < 0 || offset + 4 > seg.size)
        return 0;
    std::memcpy(&value, seg.data + offset, 4);
    return value;
}

void putU32(QByteArray &bytes, qsizetype offset, quint32 value)
{
    if (offset < 0 || offset + 4 > bytes.size())
        return;
    std::memcpy(bytes.data() + offset, &value, 4);
}

// Стабильный хеш (FNV-1a): qHash в Qt рандомизирован по процессу, а имя файла
// кэша и подпись должны совпадать между запусками.
quint64 fnv1a(const QByteArray &bytes, quint64 seed = 1469598103934665603ULL)
{
    quint64 hash = seed;
    for (const char byte : bytes) {
        hash ^= quint8(byte);
        hash *= 1099511628211ULL;
    }
    return hash;
}

quint64 fnvU64(quint64 seed, quint64 value)
{
    return fnv1a(QByteArray(reinterpret_cast<const char *>(&value), 8), seed);
}

// Файл сегмента в кэше: по одному на корень проекта. CHUI_INDEX_CACHE —
// подмена каталога для замеров и тестов (иначе пишем в ~/.cache).
QString segmentPath(const QString &key)
{
    QString dir = qEnvironmentVariable("CHUI_INDEX_CACHE");
    if (dir.isEmpty()) {
        dir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
              QStringLiteral("/ai-index");
    }
    return dir + QLatin1Char('/') + QString::number(fnv1a(key.toUtf8()), 16) +
           QStringLiteral(".idx");
}

DiskSegment mapSegment(const QString &path, quint64 signature)
{
    DiskSegment seg;
    // Кэш индекса может лежать в каталоге, открытом для всей машины
    // (CHUI_INDEX_CACHE, общий /tmp): чужой файл с тем же именем или симлинк на
    // чужой — это чужой текст в поиске по проекту и чужие байты в map(). Берём
    // только свой обычный файл без групповой и общей записи (TASKS.md, P1.8); не
    // сошлось — сегмента просто нет, поиск идёт по тексту файлов.
    const QFileInfo info(path);
    if (!info.exists() || info.isSymLink() || !info.isFile())
        return seg;
#ifdef Q_OS_UNIX
    if (info.ownerId() != ::geteuid())
        return seg;
    if (info.permissions() & (QFileDevice::WriteGroup | QFileDevice::WriteOther))
        return seg;
#endif
    auto file = std::make_shared<QFile>(path);
    if (!file->open(QIODevice::ReadOnly))
        return seg;
    const qint64 size = file->size();
    if (size < kSegmentHeaderSize)
        return seg;
    uchar *raw = file->map(0, size, QFileDevice::MapPrivateOption);
    if (!raw)
        return seg;
    if (std::memcmp(raw, kSegmentMagic, 8) != 0)
        return seg;
    // Подпись: сегмент от другого состояния списка (файлы менялись) не годится.
    quint64 stored = 0;
    std::memcpy(&stored, raw + 24, 8);
    if (stored != signature)
        return seg;

    seg.file = file;
    seg.data = raw;
    seg.size = qsizetype(size);
    seg.fileCount = int(u32(seg, 8));
    seg.trigramCount = int(u32(seg, 12));
    seg.tableOffset = u32(seg, 16);
    seg.postingsOffset = u32(seg, 20);
    const qsizetype needTable = seg.tableOffset + qsizetype(seg.trigramCount) * kSegmentEntrySize;
    if (seg.fileCount <= 0 || seg.trigramCount < 0 || needTable > seg.size ||
        seg.postingsOffset > seg.size) {
        return DiskSegment();
    }
    return seg;
}

// Запись триграммы в таблице: смещение и длина списка постингов.
struct DiskRange
{
    qsizetype offset = 0;
    quint32 count = 0;
    bool empty() const { return count == 0; }
};

DiskRange segmentRange(const DiskSegment &seg, quint32 key3)
{
    DiskRange range;
    int low = 0;
    int high = seg.trigramCount - 1;
    while (low <= high) {
        const int mid = (low + high) / 2;
        const qsizetype pos = seg.tableOffset + qsizetype(mid) * kSegmentEntrySize;
        const quint32 midKey = u32(seg, pos);
        if (midKey == key3) {
            const quint32 count = u32(seg, pos + 8);
            const qsizetype offset = seg.postingsOffset + qsizetype(u32(seg, pos + 4)) * 4;
            // Счётчик и смещение — из файла на диске. u32() сам за границу не
            // читает, но огромный count (битый или подменённый кэш) — это
            // миллиарды итераций в поиске и переполнение int в reserve().
            // Список постингов обязан целиком влезать в сегмент.
            if (offset < 0 || offset > seg.size || qsizetype(count) > (seg.size - offset) / 4) {
                return range;
            }
            range.count = count;
            range.offset = offset;
            return range;
        }
        if (midKey < key3)
            low = mid + 1;
        else
            high = mid - 1;
    }
    return range;
}

bool rangeHas(const DiskSegment &seg, const DiskRange &range, quint32 id)
{
    quint32 low = 0;
    quint32 high = range.count;
    while (low < high) {
        const quint32 mid = (low + high) / 2;
        const quint32 value = u32(seg, range.offset + qsizetype(mid) * 4);
        if (value < id)
            low = mid + 1;
        else
            high = mid;
    }
    return low < range.count && u32(seg, range.offset + qsizetype(low) * 4) == id;
}

// Кандидаты из сегмента: id файлов, в которых есть ВСЕ триграммы запроса.
// true — сегмент знает ответ (пустой список — совпадений в непокрытых памятью
// файлах быть не может); false — сегмента нет и файлы читаются с диска.
bool segmentCandidates(const DiskSegment &seg, const QVector<quint32> &keys, QVector<quint32> *out)
{
    if (!seg.valid() || keys.isEmpty())
        return false;

    QVector<DiskRange> ranges;
    ranges.reserve(keys.size());
    int rarest = -1;
    for (const quint32 key3 : keys) {
        const DiskRange range = segmentRange(seg, key3);
        if (range.empty())
            return true; // такой триграммы нет ни в одном файле сегмента
        ranges.append(range);
        if (rarest < 0 || range.count < ranges.at(rarest).count)
            rarest = int(ranges.size()) - 1;
    }

    // Пересекаем по самой редкой: её список короче всех, остальные проверяем
    // двоичным поиском по отсортированным постингам.
    const DiskRange &rare = ranges.at(rarest);
    out->reserve(int(rare.count));
    for (quint32 i = 0; i < rare.count; ++i) {
        const quint32 id = u32(seg, rare.offset + qsizetype(i) * 4);
        bool everywhere = true;
        for (int index = 0; index < ranges.size(); ++index) {
            if (index == rarest)
                continue;
            if (!rangeHas(seg, ranges.at(index), id)) {
                everywhere = false;
                break;
            }
        }
        if (everywhere)
            out->append(id);
    }
    return true;
}

// Файл, чей текст лежит в индексе.
struct IndexedText
{
    QString relative; // путь от корня
    QString text; // содержимое как в read_file (переводы строк — \n)
    qint64 mtime = 0; // сверка с диском: файл могли изменить в обход инструментов
    qint64 size = 0;
};

struct Cached
{
    QStringList files;
    // Тот же обход без отбора по расширению — для палитры файлов.
    QStringList allFiles;
    bool truncated = false;
    // Список путей устарел: в дереве что-то появилось или исчезло.
    bool listStale = false;
    // Текст в индексе устарел: пересобрать, не обходя дерево заново.
    bool rebuild = false;
    QElapsedTimer taken; // когда дерево обходили

    QVector<IndexedText> indexed;          // id — позиция в files-порядке
    QHash<QString, int> ids;               // путь от корня → id в indexed
    QHash<quint32, QVector<int>> postings; // триграмма → id (по возрастанию)
    qsizetype bytes = 0;                   // занятая текстом память (UTF-16)
    int pairs = 0;                         // пар (триграмма, файл)
    bool covered = false; // бюджет не исчерпан: индексирован весь список
    bool watchCapped = false; // наблюдений не хватило на весь индекс
    // Постинги файлов, не влезших в бюджет текста (см. DiskSegment), и подпись
    // списка файлов, по которой сегмент с диска признаётся своим.
    DiskSegment disk;
    quint64 signature = 0;
};

// Кэш общий на процесс: в одном окне один проект, а инструменты работают
// в пуле потоков — поэтому состояние под мьютексом, а не в контроллере.
QHash<QString, Cached> &cache()
{
    static QHash<QString, Cached> store;
    return store;
}

QMutex &mutex()
{
    static QMutex lock;
    return lock;
}

int &scans()
{
    static int count = 0;
    return count;
}

// Сколько раз сегмент постингов собирался заново (а не был поднят с диска).
int &segmentBuilds()
{
    static int count = 0;
    return count;
}

// Бюджет текста в памяти: замер и тесты подменяют его, чтобы увидеть ветку
// «список не влез» на маленьком проекте, а не на гигабайтах.
qsizetype &textBudgetOverride()
{
    static qsizetype bytes = 0;
    return bytes;
}

qsizetype textBudget()
{
    return textBudgetOverride() > 0 ? textBudgetOverride() : kMaxTextBytes;
}

// Наблюдение за деревом создаётся в потоке с циклом событий (UI) и живёт там же:
// из рабочих потоков к нему обращаются только через invokeMethod.
QFileSystemWatcher *&watcher()
{
    static QFileSystemWatcher *object = nullptr;
    return object;
}

QSet<QString> &watchedDirs()
{
    static QSet<QString> set;
    return set;
}

QSet<QString> &watchedFiles()
{
    static QSet<QString> set;
    return set;
}

// Сколько обновлений наблюдений ещё не применено (один — весь пакет add/remove
// из syncWatchesLocked). Рабочий поток ставит наблюдения отложенно, и до
// применения событий по этим путям не будет: пока счётчик не ноль, свежесть
// держит TTL, а не наблюдение (см. snapshotFresh).
int &pendingWatchUpdates()
{
    static int count = 0;
    return count;
}

// Действующий TTL: замер и тесты подменяют его, чтобы не ждать три секунды.
int &ttlOverride()
{
    static int ms = 0;
    return ms;
}

// Каталоги, в которых поиск по исходникам бессмысленен, а файлов бывает
// больше, чем в самом проекте. Список один на поиск, дерево и агента —
// ProjectPath::noisyNames().
bool isNoisyPath(const QString &path)
{
    return ProjectPath::isNoisy(path);
}

// Расширения, которые имеет смысл искать: языки этого проекта и соседних,
// разметка и конфиги. Список шире, чем у старого search_text (там были только
// cpp/h/c/qml/md/txt/json/ini/sh): чужой репозиторий на Rust или Go иначе
// искался бы «нигде».
bool hasTextSuffix(const QString &suffix)
{
    static const QSet<QString> textSuffixes{
        QStringLiteral("c"),         QStringLiteral("cc"),      QStringLiteral("cpp"),
        QStringLiteral("cxx"),       QStringLiteral("h"),       QStringLiteral("hh"),
        QStringLiteral("hpp"),       QStringLiteral("hxx"),     QStringLiteral("m"),
        QStringLiteral("mm"),        QStringLiteral("qml"),     QStringLiteral("js"),
        QStringLiteral("mjs"),       QStringLiteral("cjs"),     QStringLiteral("ts"),
        QStringLiteral("tsx"),       QStringLiteral("jsx"),     QStringLiteral("py"),
        QStringLiteral("rs"),        QStringLiteral("go"),      QStringLiteral("java"),
        QStringLiteral("kt"),        QStringLiteral("kts"),     QStringLiteral("cs"),
        QStringLiteral("rb"),        QStringLiteral("php"),     QStringLiteral("swift"),
        QStringLiteral("lua"),       QStringLiteral("pl"),      QStringLiteral("sh"),
        QStringLiteral("bash"),      QStringLiteral("zsh"),     QStringLiteral("bat"),
        QStringLiteral("ps1"),       QStringLiteral("md"),      QStringLiteral("markdown"),
        QStringLiteral("rst"),       QStringLiteral("txt"),     QStringLiteral("json"),
        QStringLiteral("yaml"),      QStringLiteral("yml"),     QStringLiteral("toml"),
        QStringLiteral("ini"),       QStringLiteral("conf"),    QStringLiteral("cfg"),
        QStringLiteral("cmake"),     QStringLiteral("pro"),     QStringLiteral("pri"),
        QStringLiteral("qrc"),       QStringLiteral("ui"),      QStringLiteral("html"),
        QStringLiteral("css"),       QStringLiteral("scss"),    QStringLiteral("sql"),
        QStringLiteral("xml"),       QStringLiteral("desktop"), QStringLiteral("service"),
        QStringLiteral("gitignore"), QStringLiteral("env"),     QStringLiteral("in")};
    return textSuffixes.contains(suffix);
}

// Файлы без расширения: их немного, но именно там живут сборка и лицензии.
bool hasTextName(const QString &name)
{
    static const QSet<QString> names{
        QStringLiteral("makefile"),       QStringLiteral("gnumakefile"),
        QStringLiteral("cmakelists.txt"), QStringLiteral("meson.build"),
        QStringLiteral("dockerfile"),     QStringLiteral("license"),
        QStringLiteral("readme"),         QStringLiteral("changelog"),
        QStringLiteral("authors"),        QStringLiteral("todo")};
    return names.contains(name.toLower());
}

bool isIndexable(const QFileInfo &info)
{
    if (info.size() > kMaxFileSize)
        return false;
    const QString suffix = info.suffix().toLower();
    if (suffix.isEmpty())
        return hasTextName(info.fileName());
    return hasTextSuffix(suffix);
}

// Текст файла в том виде, в каком его видит модель: CRLF и одиночный CR — как
// \n, иначе строка «…#include <x>\r» не совпала бы с запросом.
QString normalizeText(QString text)
{
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text;
}

// Свежесть снимка путей. Наблюдение подключено — свежесть держат события
// файловой системы, а не таймер. Если индекс содержимого неполный или
// наблюдений не хватило на все каталоги, события покрывают не всё дерево,
// и таймер остаётся запасным путём (как и без наблюдения вовсе).
bool snapshotFresh(const Cached &entry)
{
    if (entry.listStale)
        return false;
    // Наблюдения уже стоят и покрывают весь индекс — событиям можно верить.
    // Фоновый путь ставит их отложенно: пока пакет не применён, события
    // дерева не придут вовсе, и верить наблюдению нельзя (иначе правка
    // между поиском и addPaths потерялась бы молча — окно в TTL не попадает).
    if (watcher() && entry.covered && !entry.watchCapped && pendingWatchUpdates() == 0)
        return true;
    // Пока наблюдение не покрывает дерево (или не применено), свежесть держит
    // только таймер — его же подменяют замер и тесты (см. ttlMs).
    const int ttl = ttlOverride() > 0 ? ttlOverride() : kTtlMs;
    return entry.taken.isValid() && entry.taken.elapsed() < ttl;
}

// Наблюдения приводятся в соответствие с индексом: каталог, где лежит
// проиндексированный файл (появление и удаление соседа), и сам файл (правка на
// месте). Больше потолков inotify не переварит, поэтому списки ограничены —
// упёрлись, значит за этот корень отвечает ещё и таймер.
void syncWatchesLocked();

// Событие файловой системы: в дереве что-то появилось, исчезло или изменилось.
// Точный адрес правки QFileSystemWatcher не сообщает, поэтому корень целиком
// помечается на пересборку — она ограничена бюджетом индекса, а не размером
// репозитория. Событие каталога меняет и список путей (файл мог появиться или
// исчезнуть), событие файла — только текст.
void onChanged(const QString &path, bool listToo)
{
    QMutexLocker lock(&mutex());
    const QString clean = QDir::cleanPath(path);
    for (auto it = cache().begin(); it != cache().end(); ++it) {
        const QString root = QDir::cleanPath(it.key());
        if (clean != root && !clean.startsWith(root + QLatin1Char('/')))
            continue;
        // Событий бывает десятки подряд (git checkout, генератор): лог пишем
        // только на переходе, а не на каждом.
        if (!it->listStale && listToo) {
            qInfo("[INFO] INDEX event root=%s path=%s", qUtf8Printable(root),
                  qUtf8Printable(clean));
        }
        it->listStale = it->listStale || listToo;
        it->rebuild = true;
    }
}

void syncWatchesLocked()
{
    QFileSystemWatcher *object = watcher();
    if (!object)
        return;

    QSet<QString> wantDirs;
    QSet<QString> wantFiles;
    for (auto it = cache().begin(); it != cache().end(); ++it) {
        Cached &entry = it.value();
        const QDir base(it.key());
        QSet<QString> dirs;
        bool capped = false;
        // Каталоги — все, где лежат файлы списка (в том числе не попавшие
        // в бюджет текста): так виден и новый файл рядом, а не только правка
        // уже проиндексированного.
        for (const QString &relative : std::as_const(entry.files)) {
            if (dirs.size() >= kMaxWatchedDirs) {
                capped = true;
                break;
            }
            dirs.insert(QFileInfo(base.absoluteFilePath(relative)).absolutePath());
        }
        wantDirs.unite(dirs);
        // Файлы — только проиндексированные: их текст может устареть, и правку
        // на месте событие каталога не покажет.
        int files = 0;
        for (const IndexedText &file : std::as_const(entry.indexed)) {
            if (files >= kMaxWatchedFiles) {
                capped = true;
                break;
            }
            wantFiles.insert(base.absoluteFilePath(file.relative));
            ++files;
        }
        entry.watchCapped = capped;
    }
    if (wantDirs == watchedDirs() && wantFiles == watchedFiles())
        return;

    QStringList add;
    QStringList remove;
    for (const QString &path : std::as_const(wantDirs)) {
        if (!watchedDirs().contains(path))
            add.append(path);
    }
    for (const QString &path : std::as_const(wantFiles)) {
        if (!watchedFiles().contains(path))
            add.append(path);
    }
    for (const QString &path : std::as_const(watchedDirs())) {
        if (!wantDirs.contains(path))
            remove.append(path);
    }
    for (const QString &path : std::as_const(watchedFiles())) {
        if (!wantFiles.contains(path))
            remove.append(path);
    }
    watchedDirs() = wantDirs;
    watchedFiles() = wantFiles;
    // Сколько каталогов и файлов реально ушло в наблюдение: по этой строке
    // видно, упёрлись ли в потолки inotify (capped=1 — за корень отвечает
    // ещё и TTL) и насколько велико отложенное обновление в фоновом пути.
    bool capped = false;
    for (const Cached &entry : std::as_const(cache()))
        capped = capped || entry.watchCapped;
    qInfo("[INFO] INDEX watch dirs=%d files=%d add=%d remove=%d capped=%d",
          int(watchedDirs().size()), int(watchedFiles().size()), int(add.size()),
          int(remove.size()), int(capped));

    const auto apply = [object, add, remove]() {
        if (!remove.isEmpty())
            object->removePaths(remove);
        if (!add.isEmpty())
            object->addPaths(add);
    };
    // addPaths/removePaths трогают не потокобезопасное состояние объекта:
    // из рабочего потока их можно звать только отложенно. Пока пакет не
    // применён, событий по этим путям не будет — счётчик pendingWatchUpdates
    // не даёт индексу считать себя свежим (см. snapshotFresh).
    if (QThread::currentThread() == object->thread()) {
        apply();
        return;
    }
    ++pendingWatchUpdates();
    QMetaObject::invokeMethod(
        object,
        [object, apply]() {
            apply();
            QMutexLocker lock(&mutex());
            if (pendingWatchUpdates() > 0)
                --pendingWatchUpdates();
        },
        Qt::QueuedConnection);
}

// Индекс содержимого: текст файлов в память плюс триграммы для отбора
// кандидатов. Бюджеты (текст, пары постингов, размер одного файла) — не
// пожелание: очень большой репозиторий индексируется частично, а остальное
// уходит в сегмент постингов на диске (buildSegment) — оно больше не читается
// с диска на каждом поиске.
// Подпись списка файлов (путь, размер, mtime): по ней сегмент с диска
// признаётся своим. Один stat на файл — это дешевле полной пересборки постингов.
quint64 listSignature(const QString &key, const QStringList &files)
{
    const QDir base(key);
    quint64 hash = 1469598103934665603ULL;
    for (const QString &relative : files) {
        hash = fnv1a(relative.toUtf8(), hash);
        const QFileInfo info(base.absoluteFilePath(relative));
        hash = fnvU64(hash, quint64(info.size()));
        hash = fnvU64(hash, quint64(info.lastModified().toMSecsSinceEpoch()));
    }
    return hash;
}

// Сборка сегмента: постинги для файлов, которых нет в бюджете текста. Тело
// собирается целиком в памяти (идёт файлами по порядку, поэтому постинги уже
// отсортированы), пишется атомарно и тут же поднимается окном — недописанный
// файл кэша не читается никогда.
DiskSegment buildSegment(const QString &key, const Cached &entry)
{
    QElapsedTimer clock;
    clock.start();
    const QDir base(key);

    // Триграмма → id файлов. QHash здесь временный: на диск уходит отсортированная
    // таблица, а это единственное место, где постинги занимают память.
    QHash<quint32, QVector<quint32>> postings;
    qsizetype pairs = 0;
    int coveredFiles = 0;
    bool capped = false;
    for (int index = 0; index < entry.files.size(); ++index) {
        const QString &relative = entry.files.at(index);
        // Текст в памяти уже есть — его постинги считает reindexLocked.
        if (entry.ids.contains(relative)) {
            coveredFiles = index + 1;
            continue;
        }
        const QString absolute = base.absoluteFilePath(relative);
        const QFileInfo info(absolute);
        if (info.size() <= 0 || info.size() > kMaxSegmentFile) {
            // Дальше id не покрыт: такой файл читается с диска, как раньше.
            capped = true;
            break;
        }
        QFile file(absolute);
        if (!file.open(QIODevice::ReadOnly)) {
            capped = true;
            break;
        }
        const QString text = normalizeText(QString::fromUtf8(file.read(kMaxSegmentFile)));
        const QString folded = text.toCaseFolded();
        QSet<quint32> unique;
        for (int i = 0; i + 2 < folded.size(); ++i) {
            unique.insert(trigramKey(folded.at(i), folded.at(i + 1), folded.at(i + 2)));
        }
        if (pairs + unique.size() > kMaxSegmentPairs) {
            capped = true;
            break;
        }
        pairs += unique.size();
        const quint32 id = quint32(index);
        for (const quint32 key3 : std::as_const(unique))
            postings[key3].append(id);
        coveredFiles = index + 1;
    }
    if (postings.isEmpty())
        return DiskSegment();

    QVector<quint32> keys = postings.keys().toVector();
    std::sort(keys.begin(), keys.end());
    qsizetype totalPostings = 0;
    for (const quint32 key3 : std::as_const(keys))
        totalPostings += postings.value(key3).size();

    const qsizetype tableOffset = kSegmentHeaderSize;
    const qsizetype postingsOffset = tableOffset + qsizetype(keys.size()) * kSegmentEntrySize;
    QByteArray body(postingsOffset + totalPostings * 4, Qt::Uninitialized);
    std::memcpy(body.data(), kSegmentMagic, 8);
    putU32(body, 8, quint32(coveredFiles));
    putU32(body, 12, quint32(keys.size()));
    putU32(body, 16, quint32(tableOffset));
    putU32(body, 20, quint32(postingsOffset));
    std::memcpy(body.data() + 24, &entry.signature, 8);

    qsizetype tablePos = tableOffset;
    qsizetype postPos = postingsOffset;
    quint32 first = 0;
    for (const quint32 key3 : std::as_const(keys)) {
        const QVector<quint32> &list = postings[key3];
        putU32(body, tablePos, key3);
        putU32(body, tablePos + 4, first);
        putU32(body, tablePos + 8, quint32(list.size()));
        tablePos += kSegmentEntrySize;
        for (const quint32 id : list) {
            putU32(body, postPos, id);
            postPos += 4;
        }
        first += quint32(list.size());
    }

    const QString path = segmentPath(key);
    QDir().mkpath(QFileInfo(path).absolutePath());
    // Подложенную ссылку (и всё, что не обычный файл) снимаем: QSaveFile
    // пишет сквозь симлинк, а чужой файл по ту сторону трогать нельзя.
    // Снимаем саму ссылку и пишем свой файл с нуля (P1.8).
    const QFileInfo target(path);
    if (target.isSymLink() || (target.exists() && !target.isFile()))
        QFile::remove(path);
    QSaveFile out(path);
    // Свой кэш — только для себя: 0600, без групповой записи (umask 002 на
    // рабочем столе даёт 0664). По этим же правам сегмент принимается обратно
    // (mapSegment, P1.8), так что чужой файл с тем же именем не пройдёт.
    const bool opened = out.open(QIODevice::WriteOnly);
    if (opened)
        out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (!opened || out.write(body) != body.size() || !out.commit()) {
        qInfo("[INFO] INDEX segment write failed path=%s", qUtf8Printable(path));
        return DiskSegment();
    }

    ++segmentBuilds();
    qInfo("[INFO] INDEX segment files=%d trigrams=%d postings=%lld size=%lldKB capped=%d "
          "ms=%lld path=%s",
          coveredFiles, int(keys.size()), qlonglong(totalPostings), qlonglong(body.size() / 1024),
          int(capped), qlonglong(clock.elapsed()), qUtf8Printable(path));
    return mapSegment(path, entry.signature);
}

void reindexLocked(const QString &key, Cached &entry)
{
    entry.indexed.clear();
    entry.ids.clear();
    entry.postings.clear();
    entry.bytes = 0;
    entry.pairs = 0;
    entry.covered = true;
    entry.watchCapped = false;

    QElapsedTimer clock;
    clock.start();
    const QDir base(key);
    const qsizetype budget = textBudget();
    for (const QString &relative : std::as_const(entry.files)) {
        const QString absolute = base.absoluteFilePath(relative);
        const QFileInfo info(absolute);
        const qint64 size = info.size();
        // Крупный файл и пропавший посреди обхода — не повод бросать индекс:
        // они уходят в сегмент постингов или читаются с диска.
        if (size <= 0 || size > kMaxIndexedFile)
            continue;
        if (entry.bytes + size * 2 > budget || entry.pairs >= kMaxPostings) {
            entry.covered = false;
            break;
        }
        QFile file(absolute);
        if (!file.open(QIODevice::ReadOnly))
            continue;
        IndexedText cached;
        cached.relative = relative;
        cached.text = normalizeText(QString::fromUtf8(file.readAll()));
        cached.size = size;
        cached.mtime = info.lastModified().toMSecsSinceEpoch();
        if (entry.bytes + cached.text.size() * 2 > budget) {
            entry.covered = false;
            break;
        }

        // Ключи триграмм без повторов: файл даёт их тысячи, а в постингах
        // нужен один id на триграмму.
        const QString folded = cached.text.toCaseFolded();
        QSet<quint32> unique;
        for (int i = 0; i + 2 < folded.size(); ++i) {
            unique.insert(trigramKey(folded.at(i), folded.at(i + 1), folded.at(i + 2)));
        }

        const int id = int(entry.indexed.size());
        for (const quint32 key3 : std::as_const(unique)) {
            entry.postings[key3].append(id); // id растут — списки отсортированы
        }
        entry.pairs += int(unique.size());
        entry.bytes += cached.text.size() * 2;
        entry.ids.insert(relative, id);
        entry.indexed.append(cached);
    }
    entry.rebuild = false;

    // Бюджет текста не покрыл весь список — остальное живёт постингами на диске.
    // Сегмент с прошлого раза годится, если подпись списка та же (тогда его
    // не пересобираем и не перечитываем файлы).
    // Сегмент с прошлого раза годится: scanLocked поднял его только при
    // совпадении подписи списка, а список не менялся — тот и состав памяти.
    if (entry.covered)
        entry.disk = DiskSegment();
    else if (!entry.disk.valid())
        entry.disk = buildSegment(key, entry);

    qInfo("[INFO] INDEX files=%d truncated=%d indexed=%d text=%lldKB trigrams=%d covered=%d "
          "segment=%d ms=%lld root=%s",
          int(entry.files.size()), int(entry.truncated), int(entry.indexed.size()),
          qlonglong(entry.bytes / 1024), int(entry.postings.size()), int(entry.covered),
          int(entry.disk.valid()), qlonglong(clock.elapsed()), qUtf8Printable(key));
    syncWatchesLocked();
}

void scanLocked(const QString &key, Cached &entry)
{
    entry.files.clear();
    entry.allFiles.clear();
    entry.truncated = false;
    entry.taken.start();
    // Обход под мьютексом: два search_text в пуле потоков не должны устраивать
    // два прохода по одному дереву — второй подождёт и возьмёт готовый список.
    const QDir base(key);
    // Правила .gitignore проекта: раньше был только жёсткий список имён, и
    // venv, dist, target, vendor, out попадали и в индекс, и в поиск, и в обзор
    // агента. Снимок собирается здесь и только читается во время обхода.
    const QSharedPointer<const IgnoreRules> ignore = IgnoreRules::load(key);
    // Обход рекурсией, а не QDirIterator с Subdirectories: скрытый каталог надо
    // не пропускать построчно, а не заходить в него вовсе — иначе десятки тысяч
    // путей из venv и target всё равно прочитались бы с диска. Порядок тот же,
    // что у итератора: каталог, затем его содержимое по мере встречи.
    std::function<void(const QString &)> walk = [&](const QString &dir) {
        QDirIterator it(dir, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
        while (it.hasNext()) {
            const QString path = it.next();
            const QFileInfo info = it.fileInfo();
            const bool isDir = info.isDir();
            if (isNoisyPath(path) || ignore->ignores(path, isDir))
                continue;
            if (isDir) {
                walk(path);
                continue;
            }
            if (entry.allFiles.size() >= kMaxFiles) {
                entry.truncated = true;
                return;
            }
            const QString relative = base.relativeFilePath(path);
            entry.allFiles.append(relative);
            // Индексу нужен только текст: двоичные и слишком большие файлы в его
            // список не попадают, а в allFiles — попадают.
            if (isIndexable(info))
                entry.files.append(relative);
        }
    };
    walk(key);
    entry.listStale = false;
    ++scans();
    // Подпись списка и сегмент с диска: если список файлов не изменился, а
    // файлы те же (размер и mtime в подписи) — постинги прошлого запуска годятся.
    entry.signature = listSignature(key, entry.files);
    entry.disk = mapSegment(segmentPath(key), entry.signature);
    reindexLocked(key, entry);
}

// Совпадения строк одного файла. true — лимит выбран, дальше искать незачем.
bool appendMatches(const QString &relative, const QString &text, const QString &query, int limit,
                   Search *result)
{
    int line = 0;
    int start = 0;
    while (start <= text.size()) {
        int end = text.indexOf(QLatin1Char('\n'), start);
        if (end < 0)
            end = text.size();
        ++line;
        const QStringView lineText(text.constData() + start, end - start);
        if (lineText.contains(query, Qt::CaseInsensitive)) {
            result->matches.append(
                Match{relative, line, lineText.toString().trimmed().left(kMatchLineLimit)});
            if (result->matches.size() >= limit) {
                result->more = true;
                return true;
            }
        }
        start = end + 1;
    }
    return false;
}

// ── обязательные литералы шаблона ───────────────────────────────────────────
// Регулярку триграммами не отобрать, но почти в любом шаблоне есть куски,
// которые обязаны встретиться в совпадении: у `foo\s*bar` это «foo» и «bar»,
// у `\bfindNeedle\(` — «findNeedle(». Такой кусок и работает фильтром: файл
// без него даже не читается, а движок регулярки по нему не запускается.
//
// Разбор намеренно неполный и осторожный: как только обязательность куска под
// сомнением (альтернация, `?`/`*`/`{0,3}` у атома, негативный lookaround,
// инлайн-флаги вроде `(?i)`, `(?x)`), кусок перестаёт считаться обязательным.
// Фильтр от этого слабеет, а совпадение потеряться не может.
struct LiteralPrefilter
{
    QStringList required; // каждый обязан встретиться; длинные — первыми
    bool ignoreCase = false;
    bool usable() const { return !required.isEmpty(); }
};

// Квантор `{…}`: 1 — атом обязателен, 0 — опционален, -1 — это не квантор
// (тогда `{` — обычный литерал, как его и понимает PCRE).
int braceQuantifier(const QString &source, int pos, int *next)
{
    int i = pos + 1;
    const int digitsStart = i;
    while (i < source.size() && source.at(i).isDigit())
        ++i;
    if (i == digitsStart)
        return -1;
    const int minimum = source.mid(digitsStart, i - digitsStart).toInt();
    if (i < source.size() && source.at(i) == QLatin1Char(',')) {
        ++i;
        while (i < source.size() && source.at(i).isDigit())
            ++i;
    }
    if (i >= source.size() || source.at(i) != QLatin1Char('}'))
        return -1;
    *next = i + 1;
    return minimum > 0 ? 1 : 0;
}

LiteralPrefilter patternLiterals(const QRegularExpression &pattern)
{
    LiteralPrefilter filter;
    if (!pattern.isValid())
        return filter;
    filter.ignoreCase =
        pattern.patternOptions().testFlag(QRegularExpression::CaseInsensitiveOption);
    const QString source = pattern.pattern();

    // Открытые группы: сколько литералов было собрано до неё (чтобы выбросить
    // содержимое необязательной или альтернативной группы) и надо ли выбрасывать.
    struct Frame
    {
        int literals = 0;
        bool drop = false;
    };
    QVector<Frame> stack;
    QStringList collected;
    QString run;          // текущий литеральный кусок
    int atomLiterals = 0; // сколько собрано до текущего атома
    bool bail = false;

    // У QList нет truncate: лишние куски снимаются с конца (их немного).
    auto forgetFrom = [&](int count) {
        while (collected.size() > count)
            collected.removeLast();
    };
    auto flush = [&] {
        if (run.size() >= 2)
            collected.append(run);
        run.clear();
    };
    // Квантор «ноль и больше»: последний атом не обязателен. Внутри куска это
    // последний символ, после группы или класса — всё, что группа добавила.
    auto dropAtom = [&] {
        if (!run.isEmpty())
            run.chop(1);
        else
            forgetFrom(atomLiterals);
    };

    for (int i = 0; i < source.size() && !bail; ++i) {
        const QChar ch = source.at(i);
        if (ch == QLatin1Char('\\')) {
            if (++i >= source.size()) {
                flush();
                break;
            }
            const QChar escaped = source.at(i);
            if (escaped == QLatin1Char('Q')) {
                // \Q…\E — литерал целиком, шаблон в нём не действует.
                const int end = source.indexOf(QLatin1String("\\E"), i + 1);
                run += source.mid(i + 1, end < 0 ? -1 : end - i - 1);
                i = end < 0 ? source.size() : end + 1;
                continue;
            }
            if (escaped.isLetterOrNumber()) {
                // \d, \w, \b, \1, \x41 — не литерал: кусок на этом кончается.
                flush();
                atomLiterals = int(collected.size());
                continue;
            }
            switch (escaped.unicode()) {
            case 'n': run += QLatin1Char('\n'); break;
            case 'r': run += QLatin1Char('\r'); break;
            case 't': run += QLatin1Char('\t'); break;
            case 'f': run += QLatin1Char('\f'); break;
            default: run += escaped; break; // \. \\ \/ \$ …
            }
            continue;
        }
        if (ch == QLatin1Char('[')) {
            // Класс символов: один из них, поэтому литералом не становится.
            flush();
            atomLiterals = int(collected.size());
            ++i;
            if (i < source.size() && source.at(i) == QLatin1Char('^'))
                ++i;
            if (i < source.size() && source.at(i) == QLatin1Char(']'))
                ++i; // первый ] сразу после [ или [^ — литерал
            for (; i < source.size(); ++i) {
                const QChar inside = source.at(i);
                if (inside == QLatin1Char('\\')) {
                    ++i;
                    continue;
                }
                if (inside == QLatin1Char('[') && i + 1 < source.size()
                    && (source.at(i + 1) == QLatin1Char(':') || source.at(i + 1) == QLatin1Char('.')
                        || source.at(i + 1) == QLatin1Char('='))) {
                    // [[:alpha:]], [[.ch.]] — закрывающая скобка своя, не внешняя.
                    const QChar closing(source.at(i + 1));
                    const int end = source.indexOf(QString(closing) + QLatin1Char(']'), i + 2);
                    i = end < 0 ? source.size() : end + 1;
                    continue;
                }
                if (inside == QLatin1Char(']'))
                    break;
            }
            continue;
        }
        if (ch == QLatin1Char('(')) {
            flush();
            Frame frame;
            frame.literals = int(collected.size());
            if (i + 1 < source.size() && source.at(i + 1) == QLatin1Char('?')) {
                const QChar kind = i + 2 < source.size() ? source.at(i + 2) : QChar();
                if (kind == QLatin1Char('<') && i + 3 < source.size()
                    && (source.at(i + 3) == QLatin1Char('=') || source.at(i + 3) == QLatin1Char('!')))
                    frame.drop = source.at(i + 3) == QLatin1Char('!');
                else if (kind == QLatin1Char('!'))
                    frame.drop = true;

                if (kind == QLatin1Char(':') || kind == QLatin1Char('=') || kind == QLatin1Char('!'))
                    i += 2;
                else if (kind == QLatin1Char('<') && (i + 3 >= source.size()
                                                      || source.at(i + 3) == QLatin1Char('=')
                                                      || source.at(i + 3) == QLatin1Char('!')))
                    i += 3;
                else if (kind == QLatin1Char('<')) {
                    // (?<name>…): имя группы в шаблон не входит, содержимое — входит.
                    const int close = source.indexOf(QLatin1Char('>'), i + 3);
                    if (close < 0)
                        bail = true;
                    else
                        i = close;
                    if (bail)
                        break;
                } else {
                    // (?i), (?x), (?| …: угадывать, что из этого следует, не будем.
                    bail = true;
                    break;
                }
            }
            stack.append(frame);
            atomLiterals = int(collected.size());
            continue;
        }
        if (ch == QLatin1Char(')')) {
            flush();
            if (stack.isEmpty()) {
                bail = true;
                break;
            }
            const Frame frame = stack.takeLast();
            if (frame.drop)
                forgetFrom(frame.literals);
            atomLiterals = frame.literals;
            continue;
        }
        if (ch == QLatin1Char('|')) {
            flush();
            if (stack.isEmpty()) {
                bail = true; // верхняя альтернация: обязательного куска нет
                break;
            }
            // Ветви одной группы: общее у них бывает разным, проще забыть группу.
            stack.last().drop = true;
            atomLiterals = int(collected.size());
            continue;
        }
        if (ch == QLatin1Char('?') || ch == QLatin1Char('*')) {
            dropAtom();
            continue;
        }
        if (ch == QLatin1Char('{')) {
            int next = i;
            const int kind = braceQuantifier(source, i, &next);
            if (kind < 0) {
                run += ch; // не квантор — обычный литерал
                continue;
            }
            if (kind == 0)
                dropAtom();
            i = next - 1;
            continue;
        }
        if (ch == QLatin1Char('.') || ch == QLatin1Char('^') || ch == QLatin1Char('$')) {
            flush();
            atomLiterals = int(collected.size());
            continue;
        }
        if (ch == QLatin1Char('+'))
            continue; // квантор «хотя бы один»: атом остаётся обязательным
        run += ch;
    }
    flush();

    if (bail || !stack.isEmpty()) {
        filter.required.clear();
        return filter;
    }

    // Длинные — первыми: они отсеивают раньше. Кусок, который целиком лежит
    // в другом обязательном куске, ничего не добавляет к фильтру.
    std::sort(collected.begin(), collected.end(), [](const QString &left, const QString &right) {
        return left.size() != right.size() ? left.size() > right.size() : left < right;
    });
    const Qt::CaseSensitivity cs = filter.ignoreCase ? Qt::CaseInsensitive : Qt::CaseSensitive;
    for (const QString &literal : std::as_const(collected)) {
        bool redundant = false;
        for (const QString &kept : std::as_const(filter.required)) {
            if (kept.contains(literal, cs)) {
                redundant = true;
                break;
            }
        }
        // Хвост списка не отсеивает почти ничего, а стоит столько же проверок.
        if (!redundant && filter.required.size() < 8)
            filter.required.append(literal);
    }
    return filter;
}

// Совпадения строк файла по регулярке. Шаблон может захватить несколько строк,
// поэтому проверяется весь текст сразу, а номер строки считается по смещению
// начала совпадения.
bool appendRegexMatches(const QString &relative, const QString &text,
                        const QRegularExpression &pattern, int limit, Search *result)
{
    auto matches = pattern.globalMatch(text);
    while (matches.hasNext()) {
        const QRegularExpressionMatch match = matches.next();
        const int start = match.capturedStart();
        // Совпадение с нулевой позиции: lastIndexOf с from = -1 ищет С КОНЦА
        // строки, и текст строки вышел бы пустым.
        const int lineStart = start <= 0 ? 0 : text.lastIndexOf(QLatin1Char('\n'), start - 1) + 1;
        int lineEnd = text.indexOf(QLatin1Char('\n'), start);
        if (lineEnd < 0)
            lineEnd = text.size();
        const int line = int(text.left(start).count(QLatin1Char('\n'))) + 1;
        const QString lineText = text.mid(lineStart, lineEnd - lineStart);
        result->matches.append(Match{relative, line, lineText.trimmed().left(kMatchLineLimit)});
        if (result->matches.size() >= limit) {
            result->more = true;
            return true;
        }
    }
    return false;
}

} // namespace

namespace {

// Общая часть files()/allFiles(): свежесть снимка и выбор списка из кэша.
QStringList cachedList(const QString &root, bool all, bool *truncated)
{
    if (truncated)
        *truncated = false;
    if (root.isEmpty())
        return {};

    const QString key = QDir(root).absolutePath();
    QMutexLocker lock(&mutex());
    Cached &entry = cache()[key];
    if (!snapshotFresh(entry))
        scanLocked(key, entry);
    else if (entry.rebuild)
        reindexLocked(key, entry);

    if (truncated)
        *truncated = entry.truncated;
    return all ? entry.allFiles : entry.files;
}

} // namespace

QStringList files(const QString &root, bool *truncated)
{
    return cachedList(root, false, truncated);
}

QStringList allFiles(const QString &root, bool *truncated)
{
    return cachedList(root, true, truncated);
}

// Общая проверка области: папка, «файлы» и «кроме». Одна на оба поиска —
// иначе подстрочный и регулярный отбирали бы файлы по-разному.
bool acceptsPath(const Filters &filters, const QString &relative)
{
    if (!filters.subdir.isEmpty() && filters.subdir != QLatin1String(".")) {
        const QString prefix = filters.subdir.endsWith(QLatin1Char('/'))
                                   ? filters.subdir
                                   : filters.subdir + QLatin1Char('/');
        if (!relative.startsWith(prefix))
            return false;
    }
    if (!filters.include.isEmpty()) {
        bool any = false;
        for (const QString &glob : filters.include) {
            if (IgnoreRules::globMatches(glob, relative)) {
                any = true;
                break;
            }
        }
        if (!any)
            return false;
    }
    // «Кроме» сильнее «файлов»: исключённое не ищется, даже если подошло.
    for (const QString &glob : filters.exclude) {
        if (IgnoreRules::globMatches(glob, relative))
            return false;
    }
    return true;
}

Search search(const QString &root, const QString &query, const Filters &filters, int limit)
{
    Search result;
    if (root.isEmpty() || query.isEmpty() || limit <= 0)
        return result;

    const QString key = QDir(root).absolutePath();
    const QDir base(key);
    // Снимок под блокировкой, сопоставление — уже без неё. Копия Cached не
    // копирует текст: QString/QVector/QHash разделяемые (copy-on-write), а
    // сегмент на диске — shared_ptr на открытый файл. Поэтому два поиска больше
    // не стоят в очереди друг за другом, а вызов из UI-потока не ждёт чужой
    // проход с чтением диска. Запись в кэш (rebuild) — отдельно и снова под
    // мьютексом, см. ниже.
    Cached entry;
    {
        QMutexLocker lock(&mutex());
        Cached &cached = cache()[key];
        if (!snapshotFresh(cached))
            scanLocked(key, cached);
        else if (cached.rebuild)
            reindexLocked(key, cached);
        entry = cached;
    }
    result.listTruncated = entry.truncated;

    QElapsedTimer clock;
    clock.start();

    // ── кандидаты по триграммам ─────────────────────────────────────────────
    // Запрос короче трёх символов триграммами не отбирается — такой ищется по
    // всему тексту (индексированному в памяти или прочитанному с диска).
    const QString foldedQuery = query.toCaseFolded();
    // Ключи триграмм запроса без повторов: по ним отбирают и память,
    // и сегмент постингов на диске.
    QVector<quint32> keys;
    for (int i = 0; i + 2 < foldedQuery.size(); ++i) {
        const quint32 key3 =
            trigramKey(foldedQuery.at(i), foldedQuery.at(i + 1), foldedQuery.at(i + 2));
        if (!keys.contains(key3))
            keys.append(key3);
    }

    QVector<int> candidates;
    bool narrowed = false;
    if (foldedQuery.size() >= 3 && !entry.postings.isEmpty()) {
        // Пересекаем по самой редкой триграмме: её список короче всех.
        quint32 rarest = 0;
        const QVector<int> *rare = nullptr;
        bool impossible = false;
        for (const quint32 key3 : std::as_const(keys)) {
            const auto post = entry.postings.constFind(key3);
            if (post == entry.postings.constEnd()) {
                impossible = true; // такой триграммы нет ни в одном файле индекса
                break;
            }
            if (!rare || post->size() < rare->size()) {
                rare = &*post;
                rarest = key3;
            }
        }
        narrowed = true;
        if (!impossible && rare) {
            candidates.reserve(rare->size());
            for (const int id : *rare) {
                bool everywhere = true;
                for (const quint32 key3 : std::as_const(keys)) {
                    if (key3 == rarest)
                        continue;
                    const auto post = entry.postings.constFind(key3);
                    if (post == entry.postings.constEnd() ||
                        !std::binary_search(post->cbegin(), post->cend(), id)) {
                        everywhere = false;
                        break;
                    }
                }
                if (everywhere)
                    candidates.append(id);
            }
        }
    }

    // ── кандидаты из сегмента на диске ──────────────────────────────────────
    // Файлы, не влезшие в бюджет текста, раньше читались на каждом поиске.
    // Сегмент знает их триграммы: если запрос к ним не подходит, файл вообще
    // не читается. Вне покрытия сегмента — читаем с диска, как раньше.
    QVector<quint32> diskCandidates;
    const bool diskNarrowed =
        foldedQuery.size() >= 3 && segmentCandidates(entry.disk, keys, &diskCandidates);

    // ── проверка по порядку файлов ──────────────────────────────────────────
    // Порядок вывода — как в списке путей (сортированный обход): модель видит
    // совпадения в стабильном порядке, а не в порядке постингов.
    int candidatePos = 0;
    int diskPos = 0;
    // Нашли файл, изменённый в обход индекса: снимок этого не меняет —
    // отметим кэш после сопоставления, под мьютексом.
    bool stale = false;
    for (int index = 0; index < entry.files.size(); ++index) {
        const QString &relative = entry.files.at(index);
        if (!acceptsPath(filters, relative))
            continue;
        const auto idIt = entry.ids.constFind(relative);
        QString text;
        if (idIt != entry.ids.constEnd()) {
            const int id = *idIt;
            while (candidatePos < candidates.size() && candidates.at(candidatePos) < id)
                ++candidatePos;
            // Проиндексированный файл может совпасть только если попал
            // в кандидаты: его текст с диска уже прочитан при индексации.
            if (narrowed &&
                (candidatePos >= candidates.size() || candidates.at(candidatePos) != id)) {
                continue;
            }
            const IndexedText &cached = entry.indexed.at(id);
            const QString absolute = base.absoluteFilePath(relative);
            const QFileInfo info(absolute);
            if (info.size() == cached.size &&
                info.lastModified().toMSecsSinceEpoch() == cached.mtime) {
                text = cached.text;
                ++result.indexed;
            } else {
                // Файл изменили в обход инструментов: отвечаем по диску, а
                // индекс просим пересобрать — его триграммы по этому файлу врут.
                stale = true;
                QFile file(absolute);
                if (!file.open(QIODevice::ReadOnly))
                    continue;
                text = normalizeText(QString::fromUtf8(file.readAll()));
                ++result.fromDisk;
            }
        } else {
            // Файл вне бюджета текста: сегмент покрывает его постингами.
            if (diskNarrowed && index < entry.disk.fileCount) {
                while (diskPos < diskCandidates.size() && int(diskCandidates.at(diskPos)) < index)
                    ++diskPos;
                if (diskPos >= diskCandidates.size() || int(diskCandidates.at(diskPos)) != index) {
                    continue; // нужных триграмм в файле нет — читать незачем
                }
            }
            QFile file(base.absoluteFilePath(relative));
            if (!file.open(QIODevice::ReadOnly))
                continue;
            text = normalizeText(QString::fromUtf8(file.readAll()));
            ++result.fromDisk;
        }
        if (appendMatches(relative, text, query, limit, &result))
            break;
    }

    // Пересборка — под мьютексом и только если запись кэша всё ещё та же:
    // пока шёл поиск, другой поток мог уже заменить её новым снимком.
    if (stale) {
        QMutexLocker lock(&mutex());
        const auto it = cache().find(key);
        if (it != cache().end())
            it->rebuild = true;
    }

    qInfo("[INFO] INDEX search hits=%d indexed=%d disk=%d ms=%lld query=\"%s\"",
          int(result.matches.size()), result.indexed, result.fromDisk, qlonglong(clock.elapsed()),
          qUtf8Printable(query));
    return result;
}

// Регулярка: целиком шаблон триграммами не отобрать (в нём может не быть ни
// одного литерала), поэтому проверяются все файлы списка — текст из индекса,
// а не влезший в бюджет с диска. Зато от шаблона остаются обязательные куски
// (`patternLiterals`): по ним файл отсеивается до чтения и до запуска движка
// регулярки, а для файлов вне бюджета текста работает ещё и сегмент постингов —
// как у подстрочного поиска.
Search searchRegex(const QString &root, const QRegularExpression &pattern, const Filters &filters,
                   int limit)
{
    Search result;
    if (root.isEmpty() || !pattern.isValid() || limit <= 0)
        return result;

    const QString key = QDir(root).absolutePath();
    const QDir base(key);
    // Снимок под блокировкой, сопоставление — уже без неё. Копия Cached не
    // копирует текст: QString/QVector/QHash разделяемые (copy-on-write), а
    // сегмент на диске — shared_ptr на открытый файл. Поэтому два поиска больше
    // не стоят в очереди друг за другом, а вызов из UI-потока не ждёт чужой
    // проход с чтением диска. Запись в кэш (rebuild) — отдельно и снова под
    // мьютексом, см. ниже.
    Cached entry;
    {
        QMutexLocker lock(&mutex());
        Cached &cached = cache()[key];
        if (!snapshotFresh(cached))
            scanLocked(key, cached);
        else if (cached.rebuild)
            reindexLocked(key, cached);
        entry = cached;
    }
    result.listTruncated = entry.truncated;

    QElapsedTimer clock;
    clock.start();

    // ── фильтр по обязательным литералам ─────────────────────────────────
    // Файл без обязательного куска совпасть не может: его не надо ни читать,
    // ни скармливать движку регулярки.
    const LiteralPrefilter filter = patternLiterals(pattern);
    const Qt::CaseSensitivity cs = filter.ignoreCase ? Qt::CaseInsensitive : Qt::CaseSensitive;
    auto mayMatch = [&filter, cs](const QString &text) {
        for (const QString &literal : filter.required) {
            if (!text.contains(literal, cs))
                return false;
        }
        return true;
    };

    // Те же литералы триграммами — для сегмента: файлы вне бюджета текста
    // отбираются по нему и без литерала не читаются с диска вовсе.
    QVector<quint32> literalKeys;
    for (const QString &literal : std::as_const(filter.required)) {
        const QString folded = literal.toCaseFolded();
        for (int i = 0; i + 2 < folded.size() && literalKeys.size() < 64; ++i) {
            const quint32 key3 = trigramKey(folded.at(i), folded.at(i + 1), folded.at(i + 2));
            if (!literalKeys.contains(key3))
                literalKeys.append(key3);
        }
    }
    QVector<quint32> diskCandidates;
    const bool diskNarrowed =
        !literalKeys.isEmpty() && segmentCandidates(entry.disk, literalKeys, &diskCandidates);

    int diskPos = 0;
    // Как и у подстрочного поиска: изменённый в обход файл просит пересборку,
    // но снимок не трогаем — отметим кэш после сопоставления, под мьютексом.
    bool stale = false;
    for (int index = 0; index < entry.files.size(); ++index) {
        const QString &relative = entry.files.at(index);
        if (!acceptsPath(filters, relative))
            continue;

        // Текст — тем же порядком, что у подстрочного поиска: свежий индекс
        // читать с диска не заставляет, а изменённый в обход файл — заставляет
        // и просит пересобрать индексацию.
        const QString absolute = base.absoluteFilePath(relative);
        QString text;
        const auto idIt = entry.ids.constFind(relative);
        if (idIt != entry.ids.constEnd()) {
            const IndexedText &cached = entry.indexed.at(*idIt);
            const QFileInfo info(absolute);
            if (info.size() == cached.size
                && info.lastModified().toMSecsSinceEpoch() == cached.mtime) {
                text = cached.text;
                ++result.indexed;
            } else {
                stale = true;
                QFile file(absolute);
                if (!file.open(QIODevice::ReadOnly))
                    continue;
                text = normalizeText(QString::fromUtf8(file.readAll()));
                ++result.fromDisk;
            }
        } else {
            // Файл вне бюджета текста: сегмент покрывает его постингами, и без
            // обязательного литерала его даже не открываем.
            if (diskNarrowed && index < entry.disk.fileCount) {
                while (diskPos < diskCandidates.size() && int(diskCandidates.at(diskPos)) < index)
                    ++diskPos;
                if (diskPos >= diskCandidates.size() || int(diskCandidates.at(diskPos)) != index) {
                    ++result.filtered;
                    continue;
                }
            }
            QFile file(absolute);
            if (!file.open(QIODevice::ReadOnly))
                continue;
            text = normalizeText(QString::fromUtf8(file.readAll()));
            ++result.fromDisk;
        }
        if (!mayMatch(text)) {
            ++result.filtered;
            continue;
        }
        if (appendRegexMatches(relative, text, pattern, limit, &result))
            break;
    }

    if (stale) {
        QMutexLocker lock(&mutex());
        const auto it = cache().find(key);
        if (it != cache().end())
            it->rebuild = true;
    }

    qInfo("[INFO] INDEX search hits=%d indexed=%d disk=%d filtered=%d ms=%lld pattern=\"%s\"",
          int(result.matches.size()), result.indexed, result.fromDisk, result.filtered,
          qlonglong(clock.elapsed()), qUtf8Printable(pattern.pattern()));
    return result;
}

// Короткие формы — для тех, кому нужна только папка: обход агента и прежние
// вызовы остаются как были.
Search search(const QString &root, const QString &query, const QString &subdir, int limit)
{
    Filters filters;
    filters.subdir = subdir;
    return search(root, query, filters, limit);
}

Search searchRegex(const QString &root, const QRegularExpression &pattern, const QString &subdir,
                   int limit)
{
    Filters filters;
    filters.subdir = subdir;
    return searchRegex(root, pattern, filters, limit);
}

Stats stats(const QString &root)
{
    Stats st;
    QMutexLocker lock(&mutex());
    st.watching = watcher() != nullptr;
    if (root.isEmpty())
        return st;
    const auto it = cache().constFind(QDir(root).absolutePath());
    if (it == cache().constEnd())
        return st;
    st.files = int(it->files.size());
    st.indexed = int(it->indexed.size());
    st.bytes = it->bytes;
    st.postings = int(it->postings.size());
    st.covered = it->covered;
    st.watchCapped = it->watchCapped;
    st.segment = it->disk.valid();
    st.segmentFiles = it->disk.valid() ? it->disk.fileCount : 0;
    return st;
}

void invalidate(const QString &root)
{
    QMutexLocker lock(&mutex());
    if (root.isEmpty())
        cache().clear();
    else
        cache().remove(QDir(root).absolutePath());
    syncWatchesLocked();
}

int scanCount()
{
    QMutexLocker lock(&mutex());
    return scans();
}

int segmentBuildCount()
{
    QMutexLocker lock(&mutex());
    return segmentBuilds();
}

// Замер и тесты: 0 — вернуть kMaxTextBytes.
void setTextBudget(qsizetype bytes)
{
    QMutexLocker lock(&mutex());
    textBudgetOverride() = qMax<qsizetype>(0, bytes);
}

// Замер и тесты: длинный TTL не даёт проверить, что запасной путь реально
// включается. 0 — вернуть значение по умолчанию (kTtlMs).
void setTtlMs(int ms)
{
    QMutexLocker lock(&mutex());
    ttlOverride() = qMax(0, ms);
}

int ttlMs()
{
    QMutexLocker lock(&mutex());
    return ttlOverride() > 0 ? ttlOverride() : kTtlMs;
}

bool attachWatcher()
{
    QMutexLocker lock(&mutex());
    if (watcher())
        return true;
    auto *app = QCoreApplication::instance();
    // Сигналы приходят в поток, где создан объект: создать его в рабочем потоке
    // без цикла событий бессмысленно — останется опрос по таймеру.
    if (!app || QThread::currentThread() != app->thread()) {
        qInfo("[INFO] INDEX watch=off: нет цикла событий в текущем потоке, остаётся TTL");
        return false;
    }
    auto *object = new QFileSystemWatcher;
    QObject::connect(object, &QFileSystemWatcher::directoryChanged, object,
                     [](const QString &path) { onChanged(path, true); });
    QObject::connect(object, &QFileSystemWatcher::fileChanged, object,
                     [](const QString &path) { onChanged(path, false); });
    watcher() = object;
    // Уже собранные индексы тоже надо взять под наблюдение.
    syncWatchesLocked();
    qInfo("[INFO] INDEX watch=on");
    return true;
}

void detachWatcher()
{
    QMutexLocker lock(&mutex());
    QFileSystemWatcher *object = watcher();
    if (!object)
        return;
    watcher() = nullptr;
    watchedDirs().clear();
    watchedFiles().clear();
    pendingWatchUpdates() = 0;
    for (Cached &entry : cache())
        entry.watchCapped = false;
    // Удалять объект можно только в его потоке; тесты зовут отсюда же, где
    // создавали, поэтому ветка с deleteLater — на всякий случай.
    if (QThread::currentThread() == object->thread())
        delete object;
    else
        object->deleteLater();
    qInfo("[INFO] INDEX watch=off");
}

bool watching()
{
    QMutexLocker lock(&mutex());
    return watcher() != nullptr;
}

} // namespace ProjectIndex
