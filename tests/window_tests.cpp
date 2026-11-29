// Tests for P6, the window: Library::take, the drafts, PixelImage's zoom, the
// three desks driven through their properties and slots as QML drives them
// (against bin/fake-sd-cli, in this process), and Main.qml loaded offscreen
// with every screen shown. Every test runs in a sandbox of temporary
// folders, XDG ones included, so nothing touches the real library, drafts,
// characters, models or settings; the environment is put back afterwards.

#include "animationdesk.h"
#include "backend.h"
#include "characterdesk.h"
#include "drafts.h"
#include "library.h"
#include "pixelimage.h"
#include "spritedesk.h"
#include "theme.h"
#include "translator.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QPainter>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QStorageInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QtQml>
#include <QFileInfo>
#include <QUrl>
#include <QtTest>

#include <functional>
#include <memory>

namespace {

QString fakeEngine() { return QStringLiteral(SOURCE_ROOT) + "/bin/fake-sd-cli"; }

QByteArray readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool writeFile(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

// Polls with the event loop running (jobs, signals and worker threads all
// need it). A plain bool so that callers can QVERIFY2 it with a message.
bool waitFor(const std::function<bool()> &condition, int timeoutMs = 60000) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs)
            return false;
        QTest::qWait(10);
    }
    return true;
}

// --- A catalogue of small files with real checksums (as animation_tests) ---

struct Blob {
    QString folder, name;
    QByteArray data;
    bool shared = false;
};

QMap<QString, Blob> makeBlobs() {
    auto data = [](int size, quint32 seed) {
        QRandomGenerator random(seed);
        QByteArray bytes(size, '\0');
        for (char &c : bytes)
            c = char(random.bounded(256));
        return bytes;
    };
    QMap<QString, Blob> blobs;
    blobs["dm"] = {"img", "dm.gguf", data(300, 1)};
    blobs["llm"] = {"enc", "llm.gguf", data(200, 2), true};
    blobs["vae"] = {"img", "vae.safetensors", data(100, 3)};
    blobs["pix"] = {"loras", "pix.safetensors", data(80, 5)};
    blobs["vlow"] = {"vid", "wan-low.gguf", data(310, 6)};
    blobs["vhigh"] = {"vid", "wan-high.gguf", data(320, 7)};
    blobs["t5"] = {"enc", "t5.gguf", data(210, 8), true};
    blobs["wvae"] = {"vid", "wan-vae.safetensors", data(110, 9)};
    blobs["lxlow"] = {"loras", "wan-lx-low.safetensors", data(90, 10)};
    blobs["lxhigh"] = {"loras", "wan-lx-high.safetensors", data(95, 11)};
    return blobs;
}

// An image model "ref" that draws at 128x128 with references, and a video
// model "wan" with two experts at 384x384, 33 frames, whose level needs
// `videoRamMiB` of available memory.
QByteArray catalogueJson(const QMap<QString, Blob> &blobs, int videoRamMiB) {
    QJsonObject files;
    for (auto it = blobs.begin(); it != blobs.end(); ++it) {
        QJsonObject o{{"folder", it->folder}, {"name", it->name}, {"bytes", it->data.size()},
                      {"sha256", sha256Hex(it->data)}, {"licence", "Apache-2.0"},
                      {"url", "https://models.example.test/" + it->name}, {"source", "https://models.example.test/"}};
        if (it->shared)
            o["shared"] = true;
        files.insert(it.key(), o);
    }
    const QJsonObject sellable{{"id", "Apache-2.0"}, {"class", "sellable"}, {"summary", "Made up for tests."},
                               {"url", "https://example.test/licence"}};
    const QJsonObject pairLicence{{"id", "Pair-Test-1.0"}, {"class", "sellable"}, {"summary", "Made up for the pair."},
                                  {"url", "https://example.test/pair"}};
    const QJsonObject image{{"id", "ref"}, {"name", "ref"}, {"publisher", "Test"}, {"kind", "image"},
                            {"licence", sellable}, {"native", QJsonArray{128, 128}}, {"steps", 3}, {"cfg", 1.0},
                            {"sampler", "euler"}, {"default", true}, {"references", true},
                            {"levels", QJsonArray{QJsonObject{{"id", "q8"}, {"minFreeMiB", 100}, {"minFreeRamMiB", 100},
                                                              {"files", QJsonObject{{"diffusion-model", "dm"},
                                                                                    {"llm", "llm"},
                                                                                    {"vae", "vae"}}}}}}};
    const QJsonObject video{{"id", "wan"}, {"name", "Wan test"}, {"publisher", "Test"}, {"kind", "video"},
                            {"licence", sellable}, {"native", QJsonArray{384, 384}}, {"steps", 4}, {"cfg", 1.0},
                            {"sampler", "euler"}, {"frames", 33}, {"highNoiseSteps", 4}, {"highNoiseCfg", 1.0},
                            {"flowShift", 3.0}, {"default", true},
                            {"levels", QJsonArray{QJsonObject{{"id", "q3"}, {"minFreeMiB", 100},
                                                              {"minFreeRamMiB", videoRamMiB},
                                                              {"files", QJsonObject{{"diffusion-model", "vlow"},
                                                                                    {"high-noise-diffusion-model", "vhigh"},
                                                                                    {"t5xxl", "t5"},
                                                                                    {"vae", "wvae"}}}}}}};
    const QJsonObject pix{{"id", "pix"}, {"name", "Pixel"}, {"publisher", "Test"}, {"licence", sellable},
                          {"bases", QJsonArray{"ref"}}, {"files", QJsonObject{{"lora", "pix"}}}, {"strength", 0.8},
                          {"trigger", "PXART"}, {"default", true}};
    const QJsonObject pair{{"id", "wanpair"}, {"name", "Wan pair"}, {"publisher", "Test"}, {"licence", pairLicence},
                           {"bases", QJsonArray{"wan"}}, {"files", QJsonObject{{"low", "lxlow"}, {"high", "lxhigh"}}},
                           {"strength", 1.0}, {"default", true}};
    return QJsonDocument(QJsonObject{{"engine", "master-1106-532d2c1"}, {"files", files},
                                     {"models", QJsonArray{image, video}}, {"loras", QJsonArray{pix, pair}}})
        .toJson(QJsonDocument::Compact);
}

// Everything the desks read from the environment points into a temporary
// folder. The desks run in this process, so the variables are set in it, and
// put back as they were when the sandbox goes.
struct Sandbox {
    QTemporaryDir dir;
    QMap<QString, Blob> blobs = makeBlobs();
    QMap<QString, QByteArray> saved; // name -> old value; a null array was unset

    explicit Sandbox(int videoRamMiB = 100) {
        writeFile(dir.filePath("catalogue.json"), catalogueJson(blobs, videoRamMiB));
        // A variable of the harness's own that could reach the fake engine or
        // the paths is cleared; PIXGEN_BINARY is the harness's and stays.
        for (const QString &name : QProcessEnvironment::systemEnvironment().keys())
            if (name.startsWith("FAKE_SD_CLI_") || (name.startsWith("PIXGEN_") && name != "PIXGEN_BINARY"))
                set(name, nullptr);
        set("PIXGEN_SD_CLI", fakeEngine());
        set("PIXGEN_MODELS", dir.filePath("models"));
        set("LIMGEN_MODELS", dir.filePath("limgen"));
        set("PIXGEN_CATALOGUE", dir.filePath("catalogue.json"));
        set("PIXGEN_DOWNLOAD_BASE", "http://127.0.0.1:1"); // nothing can be downloaded
        set("PIXGEN_NVIDIA_SMI", dir.filePath("nvidia-smi"));
        set("PIXGEN_DRM_ROOT", dir.filePath("drm"));
        set("PIXGEN_MEMINFO", dir.filePath("meminfo"));
        set("HOME", dir.filePath("home"));
        set("XDG_CONFIG_HOME", dir.filePath("config"));
        set("XDG_DATA_HOME", dir.filePath("data"));
        set("XDG_STATE_HOME", dir.filePath("state"));
        set("XDG_CACHE_HOME", dir.filePath("cache"));
        set("FAKE_SD_CLI_LOG", engineLog());
        set("FAKE_SD_CLI_STEP_SECONDS", "0.02");
        writeFile(dir.filePath("nvidia-smi"), "#!/bin/sh\necho 'Fake GPU, 8192, 1024'\n");
        QFile::setPermissions(dir.filePath("nvidia-smi"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        setAvailableMiB(20000);
        for (auto it = blobs.begin(); it != blobs.end(); ++it)
            writeFile(dir.filePath(blobPath(it.key())), it->data);
    }
    ~Sandbox() {
        for (auto it = saved.begin(); it != saved.end(); ++it) {
            if (it->isNull())
                qunsetenv(qPrintable(it.key()));
            else
                qputenv(qPrintable(it.key()), *it);
        }
    }

    // nullptr unsets the variable.
    void set(const QString &name, const QString &value) { setBytes(name, value.toLocal8Bit(), false); }
    void set(const QString &name, std::nullptr_t) { setBytes(name, {}, true); }
    void setBytes(const QString &name, const QByteArray &value, bool unset) {
        if (!saved.contains(name))
            saved.insert(name, qEnvironmentVariableIsSet(qPrintable(name)) ? qgetenv(qPrintable(name)) : QByteArray());
        if (unset)
            qunsetenv(qPrintable(name));
        else
            qputenv(qPrintable(name), value);
    }

    QString blobPath(const QString &key) const {
        const Blob &blob = blobs[key];
        return (blob.shared ? "limgen/" : "models/") + blob.folder + "/" + blob.name;
    }
    void setAvailableMiB(int mib) {
        writeFile(dir.filePath("meminfo"),
                  QStringLiteral("MemTotal:       32768000 kB\nMemAvailable:   %1 kB\n").arg(qint64(mib) * 1024).toUtf8());
    }

    QString library() const { return dir.filePath("data/pixgen/library"); }
    QString drafts() const { return dir.filePath("data/pixgen/drafts"); }
    QString characters() const { return dir.filePath("data/pixgen/characters"); }
    QString palettes() const { return dir.filePath("data/pixgen/palettes"); }
    QString engineLog() const { return dir.filePath("engine.log"); }

    // The engine's image and video calls (not its probes), oldest first.
    QList<QStringList> imageCalls() const {
        QList<QStringList> calls;
        for (const QByteArray &line : readFile(engineLog()).split('\n')) {
            if (line.trimmed().isEmpty())
                continue;
            QStringList args;
            for (const QJsonValue &v : QJsonDocument::fromJson(line).array())
                args << v.toString();
            if (args.contains("--prompt"))
                calls << args;
        }
        return calls;
    }
    int videoCalls() const {
        int n = 0;
        for (const QStringList &call : imageCalls())
            n += call.contains("vid_gen") ? 1 : 0;
        return n;
    }
};

// The three desks on one backend, as main.cpp builds them.
struct Rig {
    Backend backend;
    SpriteDesk sprites;
    CharacterDesk characters;
    AnimationDesk animation;
    explicit Rig(const Sandbox &sb)
        : backend(fakeEngine(), sb.drafts()), sprites(&backend), characters(&backend), animation(&backend) {}
};

Library libraryOf(const Sandbox &sb) { return Library(sb.library()); }

// A fixed look for each colour, so that two images differ in their bytes.
QImage solid(QRgb colour, int w = 4, int h = 4) {
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(colour);
    return image;
}

LibraryEntry addEntry(Library &library, const QString &kind, const QJsonObject &metadata = {}, QRgb colour = qRgb(200, 30, 30)) {
    QString error;
    const LibraryEntry entry = library.addImage(kind, solid(colour), metadata, QDateTime::currentDateTimeUtc(), &error);
    if (!entry.isValid())
        qWarning("addEntry: %s", qPrintable(error));
    return entry;
}

QJsonObject readJson(const QString &path) { return QJsonDocument::fromJson(readFile(path)).object(); }

// Rewrites an entry's sidecar, for the damaged ones the drafts must survive.
void rewriteSidecar(const LibraryEntry &entry, const QJsonObject &changes) {
    QJsonObject metadata = readJson(entry.sidecar);
    for (auto it = changes.begin(); it != changes.end(); ++it)
        metadata.insert(it.key(), it.value());
    writeFile(entry.sidecar, QJsonDocument(metadata).toJson());
}

// A lock file in QLockFile's own format, as a window with process id `pid`
// would have left it: a real lock of this process, with the pid replaced.
QString lockFileFor(const QString &path, qint64 pid, const QString &scratch) {
    QLockFile real(scratch);
    real.setStaleLockTime(0);
    if (!real.lock())
        return QStringLiteral("could not make a model lock");
    QList<QByteArray> lines = readFile(scratch).split('\n');
    if (lines.size() < 3)
        return QStringLiteral("unexpected lock file format");
    lines[0] = QByteArray::number(pid);
    return writeFile(path, lines.join('\n')) ? QString() : QStringLiteral("could not write the lock");
}

// A process id that no process has now: a child that has been reaped.
qint64 deadPid() {
    QProcess child;
    child.start("true", {});
    const qint64 pid = child.processId();
    child.waitForFinished();
    return pid;
}

bool exists(const QString &path) { return QFileInfo::exists(path); }

QStringList ids(const Library &library) {
    QStringList list;
    for (const LibraryEntry &e : library.list())
        list << e.id;
    list.sort();
    return list;
}

QStringList warnings;
QtMessageHandler previousHandler = nullptr;

void collectWarnings(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    if (type == QtWarningMsg || type == QtCriticalMsg || type == QtFatalMsg)
        warnings << message;
    else if (previousHandler)
        previousHandler(type, context, message);
}

} // namespace

class WindowTests : public QObject {
    Q_OBJECT

    std::unique_ptr<Sandbox> sb;

    // Four sprites at 16 px of a description, drawn on the Sprites desk.
    bool drawSprites(Rig &rig, int size = 16) {
        if (!waitFor([&] { return rig.backend.engineReady(); }, 20000))
            return false;
        rig.sprites.setDescription("a knight with a lantern");
        rig.sprites.setSize(size);
        rig.sprites.draw();
        if (!waitFor([&] { return !rig.sprites.running(); }))
            return false;
        const QVariantList drafts = rig.sprites.drafts();
        if (drafts.size() != 4)
            return false;
        for (const QVariant &d : drafts)
            if (d.toMap().value("state").toString() != "done")
                return false;
        return true;
    }

    // Draws four sprites and makes the first a character; returns its id.
    QString makeCharacter(Rig &rig, const QString &name = "Sir Lantern") {
        if (!drawSprites(rig))
            return {};
        return rig.sprites.makeCharacter(0, name);
    }

    // The sprite ids of a sheet's cells, from its sidecar.
    static QStringList cellSprites(const LibraryEntry &sheet) {
        QStringList list;
        for (const QJsonValue &cell : sheet.metadata.value("cells").toArray())
            list << cell.toObject().value("sprite").toString();
        return list;
    }

    // Waits until every draft of the desk stands on a new sprite, and the
    // re-finishing is over. The watcher's future ends before its finished
    // signal reaches the desk, so "not refinishing" alone is too early.
    static bool refinished(SpriteDesk &desk, const QVariantList &before) {
        return waitFor([&] {
            const QVariantList now = desk.drafts();
            if (desk.refinishing() || now.size() != before.size())
                return false;
            for (int i = 0; i < now.size(); ++i)
                if (now.at(i).toMap().value("spriteId") == before.at(i).toMap().value("spriteId"))
                    return false;
            return true;
        }, 30000);
    }

    // Asks the desk to check again and waits for the result: the check is
    // debounced and runs on a worker thread.
    // Waits for the check a job's end starts, without asking for another.
    static bool settleAfterJob(Desk &desk) {
        QTest::qWait(50);
        return waitFor([&] { return !desk.checking(); }, 20000);
    }

    static bool settle(Desk &desk) {
        desk.refresh();
        return waitFor([&] { return !desk.checking(); }, 20000);
    }

private slots:
    void initTestCase() {
        // The software scene graph needs no GPU; it must be chosen before the
        // first window exists.
        QQuickWindow::setSceneGraphBackend("software");
        QQuickStyle::setStyle("Material");
        qmlRegisterType<PixelImage>("Pixgen", 1, 0, "PixelImage");
    }
    void init() {
        sb = std::make_unique<Sandbox>();
        // Every path the window writes must be the sandbox's, never the
        // real library or models.
        QVERIFY(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation).startsWith(sb->dir.path()));
        QVERIFY(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation).startsWith(sb->dir.path()));
        QVERIFY(QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation).startsWith(sb->dir.path()));
        QVERIFY(QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation).startsWith(sb->dir.path()));
    }
    void cleanup() { sb.reset(); }

    // --- Library::take --------------------------------------------------------

    void takeMovesImageAndSidecarWithTheIdAndBytesUnchanged() {
        QTemporaryDir tmp;
        Library from(tmp.filePath("from")), to(tmp.filePath("to"));
        const LibraryEntry entry = addEntry(from, "sprite", {{"description", "made up"}, {"size", QJsonArray{4, 4}}});
        QVERIFY(entry.isValid());
        const QByteArray image = readFile(entry.image), sidecar = readFile(entry.sidecar);
        QVERIFY(!image.isEmpty() && !sidecar.isEmpty());

        QString error;
        const LibraryEntry moved = to.take(from, entry.id, &error);
        QVERIFY2(moved.isValid(), qPrintable(error));
        QCOMPARE(moved.id, entry.id);
        QCOMPARE(moved.image, to.directory() + "/" + entry.id.left(7) + "/" + entry.id + ".png");
        QCOMPARE(readFile(moved.image), image);
        QCOMPARE(readFile(moved.sidecar), sidecar);
        QCOMPARE(moved.metadata, entry.metadata);
        QCOMPARE(to.find(entry.id).metadata, entry.metadata);
        // The source no longer has it, neither as an entry nor as files.
        QVERIFY(!from.find(entry.id).isValid());
        QVERIFY(!exists(entry.image));
        QVERIFY(!exists(entry.sidecar));
        QCOMPARE(ids(to), QStringList{entry.id});
        QCOMPARE(from.list().size(), 0);
    }

    void takeTakesOnlyTheEntryAskedFor() {
        QTemporaryDir tmp;
        Library from(tmp.filePath("from")), to(tmp.filePath("to"));
        const LibraryEntry a = addEntry(from, "sprite"), b = addEntry(from, "sprite", {}, qRgb(1, 2, 3));
        QVERIFY(to.take(from, a.id).isValid());
        QCOMPARE(ids(from), QStringList{b.id});
        QCOMPARE(ids(to), QStringList{a.id});
    }

    void takeRefusesAnIdThatIsThereAndLeavesBothSidesIntact() {
        QTemporaryDir tmp;
        Library from(tmp.filePath("from")), to(tmp.filePath("to"));
        const LibraryEntry entry = addEntry(from, "sprite", {{"description", "draft"}});
        // The library already has an entry of that id, with other content.
        const QString folder = to.directory() + "/" + entry.id.left(7);
        QVERIFY(writeFile(folder + "/" + entry.id + ".png", "kept image"));
        QVERIFY(writeFile(folder + "/" + entry.id + ".json", "{\"id\": \"" + entry.id.toUtf8() + "\", \"kind\": \"sprite\"}"));
        const QByteArray keptImage = readFile(folder + "/" + entry.id + ".png");
        const QByteArray keptSidecar = readFile(folder + "/" + entry.id + ".json");
        const QByteArray draftImage = readFile(entry.image), draftSidecar = readFile(entry.sidecar);

        QString error;
        const LibraryEntry moved = to.take(from, entry.id, &error);
        QVERIFY(!moved.isValid());
        QVERIFY(error.contains(entry.id));
        QCOMPARE(readFile(folder + "/" + entry.id + ".png"), keptImage);
        QCOMPARE(readFile(folder + "/" + entry.id + ".json"), keptSidecar);
        QCOMPARE(readFile(entry.image), draftImage);
        QCOMPARE(readFile(entry.sidecar), draftSidecar);
        QVERIFY(from.find(entry.id).isValid());
    }

    void takeRefusesAnIdWhoseImageIsThereWithoutItsSidecar() {
        // What a crash between the two writes leaves; it must not be
        // overwritten either.
        QTemporaryDir tmp;
        Library from(tmp.filePath("from")), to(tmp.filePath("to"));
        const LibraryEntry entry = addEntry(from, "sprite");
        const QString leftover = to.directory() + "/" + entry.id.left(7) + "/" + entry.id + ".png";
        QVERIFY(writeFile(leftover, "leftover"));
        QString error;
        QVERIFY(!to.take(from, entry.id, &error).isValid());
        QVERIFY(!error.isEmpty());
        QCOMPARE(readFile(leftover), QByteArray("leftover"));
        QVERIFY(from.find(entry.id).isValid());
    }

    void takeOfAMissingOrMalformedIdIsAnErrorAndCreatesNothing() {
        QTemporaryDir tmp;
        Library from(tmp.filePath("from")), to(tmp.filePath("to"));
        addEntry(from, "sprite");
        for (const QString &id : {QStringLiteral("2026-11-29-abcdef"), QStringLiteral("nope"), QString()}) {
            QString error;
            QVERIFY2(!to.take(from, id, &error).isValid(), qPrintable(id));
            QVERIFY2(!error.isEmpty(), qPrintable(id));
        }
        QVERIFY(!exists(to.directory()));
        QCOMPARE(from.list().size(), 1);
    }

    void takeGivesTheImageBackWhenTheSidecarCannotBeMoved() {
        // A directory where the sidecar must go makes the second move fail.
        QTemporaryDir tmp;
        Library from(tmp.filePath("from")), to(tmp.filePath("to"));
        const LibraryEntry entry = addEntry(from, "sprite");
        const QByteArray image = readFile(entry.image), sidecar = readFile(entry.sidecar);
        QVERIFY(QDir().mkpath(to.directory() + "/" + entry.id.left(7) + "/" + entry.id + ".json"));

        QString error;
        QVERIFY(!to.take(from, entry.id, &error).isValid());
        QVERIFY(!error.isEmpty());
        QCOMPARE(readFile(entry.image), image);
        QCOMPARE(readFile(entry.sidecar), sidecar);
        QVERIFY(from.find(entry.id).isValid());
        QVERIFY(!exists(to.directory() + "/" + entry.id.left(7) + "/" + entry.id + ".png"));
    }

    void takeAcrossFileSystemsCopiesAndThenRemovesTheOriginal() {
        // rename() cannot cross a mount; the fallback must leave one copy
        // only, and no .part file.
        QTemporaryDir here(QDir::tempPath() + "/pixgen-take-XXXXXX");
        QTemporaryDir there("/dev/shm/pixgen-take-XXXXXX");
        if (!here.isValid() || !there.isValid() || QStorageInfo(here.path()).rootPath() == QStorageInfo(there.path()).rootPath())
            QSKIP("no second file system to move across");
        Library from(here.filePath("from")), to(there.filePath("to"));
        const LibraryEntry entry = addEntry(from, "sprite", {{"description", "made up"}});
        const QByteArray image = readFile(entry.image), sidecar = readFile(entry.sidecar);
        QString error;
        const LibraryEntry moved = to.take(from, entry.id, &error);
        QVERIFY2(moved.isValid(), qPrintable(error));
        QCOMPARE(readFile(moved.image), image);
        QCOMPARE(readFile(moved.sidecar), sidecar);
        QVERIFY(!exists(entry.image));
        QVERIFY(!exists(entry.sidecar));
        QVERIFY(!from.find(entry.id).isValid());
        QCOMPARE(QDir(QFileInfo(moved.image).absolutePath()).entryList(QDir::Files).size(), 2);
    }

    // --- Drafts ----------------------------------------------------------------

    void aSessionFolderAndItsLockAreMade() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        QVERIFY2(drafts.isValid(), qPrintable(drafts.error()));
        QVERIFY(QFileInfo(drafts.directory()).isDir());
        QCOMPARE(QFileInfo(drafts.directory()).absolutePath(), QFileInfo(tmp.filePath("drafts")).absoluteFilePath());
        QVERIFY(exists(drafts.directory() + ".lock"));
        QCOMPARE(drafts.library().directory(), drafts.directory());
    }

    void aRootThatCannotBeMadeIsInvalidWithAnError() {
        QTemporaryDir tmp;
        QVERIFY(writeFile(tmp.filePath("file"), "x"));
        Drafts drafts(tmp.filePath("file/drafts"));
        QVERIFY(!drafts.isValid());
        QVERIFY(!drafts.error().isEmpty());
    }

    void aSecondWindowLeavesTheFirstOnesFolderAlone() {
        QTemporaryDir tmp;
        Drafts first(tmp.filePath("drafts"));
        QVERIFY(first.isValid());
        const LibraryEntry entry = addEntry(first.library(), "sprite");
        Drafts second(tmp.filePath("drafts"));
        QVERIFY(second.isValid());
        QVERIFY(first.contains(entry.id));
        QVERIFY(exists(entry.image));
        QVERIFY(exists(first.directory() + ".lock"));
        QVERIFY(first.directory() != second.directory());
    }

    void aFolderWithNoLockIsRemovedByANewWindow() {
        QTemporaryDir tmp;
        const QString orphan = tmp.filePath("drafts/123-abcdef");
        QVERIFY(writeFile(orphan + "/2026-11/x.png", "x"));
        Drafts drafts(tmp.filePath("drafts"));
        QVERIFY(drafts.isValid());
        QVERIFY(!exists(orphan));
        QVERIFY(!exists(orphan + ".lock"));
        QVERIFY(exists(drafts.directory()));
    }

    void aFolderWhoseLockBelongsToADeadProcessIsRemoved() {
        QTemporaryDir tmp;
        const QString folder = tmp.filePath("drafts/dead-1");
        QVERIFY(writeFile(folder + "/2026-11/x.png", "x"));
        const qint64 pid = deadPid();
        QVERIFY(pid > 0);
        QVERIFY2(lockFileFor(folder + ".lock", pid, tmp.filePath("scratch.lock")).isEmpty(), "lock fixture");
        QVERIFY(exists(folder + ".lock"));
        Drafts drafts(tmp.filePath("drafts"));
        QVERIFY(drafts.isValid());
        QVERIFY(!exists(folder));
        QVERIFY(!exists(folder + ".lock"));
    }

    void aFolderWhoseLockBelongsToARunningProcessIsKept() {
        QTemporaryDir tmp;
        const QString folder = tmp.filePath("drafts/alive-1");
        QVERIFY(writeFile(folder + "/2026-11/x.png", "x"));
        QVERIFY2(lockFileFor(folder + ".lock", QCoreApplication::applicationPid(), tmp.filePath("scratch.lock")).isEmpty(),
                 "lock fixture");
        Drafts drafts(tmp.filePath("drafts"));
        QVERIFY(drafts.isValid());
        QVERIFY(exists(folder + "/2026-11/x.png"));
        QVERIFY(exists(folder + ".lock"));
    }

    void removeStaleCountsWhatItRemovesAndSparesTheOneExcepted() {
        QTemporaryDir tmp;
        const QString root = tmp.filePath("drafts");
        QVERIFY(writeFile(root + "/a-1/x", "x"));
        QVERIFY(writeFile(root + "/b-2/x", "x"));
        QVERIFY(writeFile(root + "/c-3/x", "x"));
        QCOMPARE(Drafts::removeStale(root, "b-2"), 2);
        QVERIFY(!exists(root + "/a-1"));
        QVERIFY(exists(root + "/b-2/x"));
        QVERIFY(!exists(root + "/c-3"));
    }

    void closingRemovesItsOwnFolderAndLockAndNoOnesElse() {
        QTemporaryDir tmp;
        Drafts keeper(tmp.filePath("drafts"));
        const LibraryEntry others = addEntry(keeper.library(), "sprite");
        QString folder, lock;
        {
            Drafts drafts(tmp.filePath("drafts"));
            QVERIFY(drafts.isValid());
            addEntry(drafts.library(), "sprite");
            folder = drafts.directory();
            lock = folder + ".lock";
            QVERIFY(exists(folder));
            QVERIFY(exists(lock));
        }
        QVERIFY(!exists(folder));
        QVERIFY(!exists(lock));
        QVERIFY(keeper.contains(others.id));
    }

    void dependenciesAreTheSourceTheCellsAndTheLibraryReferences() {
        const QJsonObject metadata{
            {"source", "2026-11-29-aaaaaa"},
            {"cells", QJsonArray{QJsonObject{{"name", "a"}, {"sprite", "2026-11-29-bbbbbb"}},
                                 QJsonObject{{"name", "b"}, {"sprite", "2026-11-29-cccccc"}},
                                 QJsonObject{{"name", "again"}, {"sprite", "2026-11-29-bbbbbb"}}}},
            {"references", QJsonArray{QJsonObject{{"library", "2026-11-29-dddddd"}},
                                      QJsonObject{{"file", "/some/path.png"}},
                                      QJsonObject{{"library", "not an id"}}}}};
        QCOMPARE(Drafts::dependencies(metadata),
                 (QStringList{"2026-11-29-aaaaaa", "2026-11-29-bbbbbb", "2026-11-29-cccccc", "2026-11-29-dddddd"}));
        QCOMPARE(Drafts::dependencies({}), QStringList());
        QCOMPARE(Drafts::dependencies({{"source", "../../etc/passwd"}}), QStringList());
    }

    void keepingASpriteMovesItsRawImageToo() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const LibraryEntry raw = addEntry(drafts.library(), "raw", {}, qRgb(9, 9, 9));
        const LibraryEntry sprite = addEntry(drafts.library(), "sprite", {{"source", raw.id}}, qRgb(8, 8, 8));
        const LibraryEntry other = addEntry(drafts.library(), "sprite", {}, qRgb(7, 7, 7));
        const QByteArray rawBytes = readFile(raw.image), spriteBytes = readFile(sprite.image);

        QString error;
        const LibraryEntry kept = drafts.keep(sprite.id, real, &error);
        QVERIFY2(kept.isValid(), qPrintable(error));
        QCOMPARE(kept.id, sprite.id);
        QCOMPARE(readFile(kept.image), spriteBytes);
        QCOMPARE(readFile(real.find(raw.id).image), rawBytes);
        QStringList both{raw.id, sprite.id};
        both.sort();
        QCOMPARE(ids(real), both);
        QVERIFY(!drafts.contains(raw.id));
        QVERIFY(!drafts.contains(sprite.id));
        // What was not asked for stays a draft.
        QVERIFY(drafts.contains(other.id));
        QVERIFY(!real.find(other.id).isValid());
    }

    void keepingASheetMovesItsSpritesAndTheirRawImages() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        QStringList moved;
        QJsonArray cells;
        for (int i = 0; i < 3; ++i) {
            const LibraryEntry raw = addEntry(drafts.library(), "raw", {}, qRgb(10 + i, 0, 0));
            const LibraryEntry sprite = addEntry(drafts.library(), "sprite", {{"source", raw.id}}, qRgb(20 + i, 0, 0));
            cells.append(QJsonObject{{"name", QString::number(i)}, {"sprite", sprite.id}});
            moved << raw.id << sprite.id;
        }
        const LibraryEntry sheet = addEntry(drafts.library(), "sheet", {{"cells", cells}}, qRgb(99, 0, 0));
        moved << sheet.id;
        const LibraryEntry spare = addEntry(drafts.library(), "sprite", {}, qRgb(1, 1, 1));

        QString error;
        QVERIFY2(drafts.keep(sheet.id, real, &error).isValid(), qPrintable(error));
        for (const QString &id : moved) {
            QVERIFY2(real.find(id).isValid(), qPrintable(id + " is not in the library"));
            QVERIFY2(!drafts.contains(id), qPrintable(id + " is still a draft"));
        }
        QVERIFY(drafts.contains(spare.id));
        QCOMPARE(real.list().size(), moved.size());
    }

    void aSheetThatSharesASpriteAcrossCellsMovesItOnce() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const LibraryEntry sprite = addEntry(drafts.library(), "sprite");
        const LibraryEntry sheet = addEntry(drafts.library(), "sheet",
                                            {{"cells", QJsonArray{QJsonObject{{"sprite", sprite.id}}, QJsonObject{{"sprite", sprite.id}}}}});
        QString error;
        QVERIFY2(drafts.keep(sheet.id, real, &error).isValid(), qPrintable(error));
        QCOMPARE(real.list().size(), 2);
    }

    void aDependencyAlreadyInTheLibraryIsNotAnError() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const LibraryEntry raw = addEntry(drafts.library(), "raw", {}, qRgb(9, 9, 9));
        const LibraryEntry sprite = addEntry(drafts.library(), "sprite", {{"source", raw.id}}, qRgb(8, 8, 8));
        QVERIFY(real.take(drafts.library(), raw.id).isValid()); // kept earlier, as a character does
        QString error;
        const LibraryEntry kept = drafts.keep(sprite.id, real, &error);
        QVERIFY2(kept.isValid(), qPrintable(error));
        QVERIFY(real.find(sprite.id).isValid());
        QVERIFY(real.find(raw.id).isValid());
    }

    void keepingWhatIsKeptAlreadyReturnsItAsItIsThere() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const LibraryEntry sprite = addEntry(drafts.library(), "sprite");
        QVERIFY(drafts.keep(sprite.id, real).isValid());
        const QByteArray image = readFile(real.find(sprite.id).image);
        QString error;
        const LibraryEntry again = drafts.keep(sprite.id, real, &error);
        QVERIFY2(again.isValid(), qPrintable(error));
        QCOMPARE(again.image, real.find(sprite.id).image);
        QCOMPARE(readFile(again.image), image);
        QCOMPARE(real.list().size(), 1);
    }

    void aMissingDependencyIsAnErrorAndTheEntryStaysADraft() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const QString gone = "2026-11-29-abcdef";
        const LibraryEntry sprite = addEntry(drafts.library(), "sprite", {{"source", gone}});
        QString error;
        QVERIFY(!drafts.keep(sprite.id, real, &error).isValid());
        QVERIFY2(error.contains(gone), qPrintable(error));
        QVERIFY(drafts.contains(sprite.id));
        QCOMPARE(real.list().size(), 0);
    }

    void aSheetWithOneUnkeepableCellMovesNeitherItselfNorTheFailingCell() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const LibraryEntry raw = addEntry(drafts.library(), "raw", {}, qRgb(1, 0, 0));
        const LibraryEntry good = addEntry(drafts.library(), "sprite", {{"source", raw.id}}, qRgb(2, 0, 0));
        const LibraryEntry bad = addEntry(drafts.library(), "sprite", {{"source", "2026-11-29-abcdef"}}, qRgb(3, 0, 0));
        const LibraryEntry never = addEntry(drafts.library(), "sprite", {}, qRgb(4, 0, 0));
        const LibraryEntry sheet = addEntry(
            drafts.library(), "sheet",
            {{"cells", QJsonArray{QJsonObject{{"sprite", good.id}}, QJsonObject{{"sprite", bad.id}}, QJsonObject{{"sprite", never.id}}}}});
        QString error;
        QVERIFY(!drafts.keep(sheet.id, real, &error).isValid());
        QVERIFY(!error.isEmpty());
        QVERIFY(drafts.contains(sheet.id));
        QVERIFY(drafts.contains(bad.id));
        // The cell after the failure was not reached.
        QVERIFY(drafts.contains(never.id));
        QVERIFY(!real.find(sheet.id).isValid());
        QVERIFY(!real.find(bad.id).isValid());
        QVERIFY(!real.find(never.id).isValid());
    }

    void keepingAnIdThatIsNowhereIsAnError() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        QString error;
        QVERIFY(!drafts.keep("2026-11-29-abcdef", real, &error).isValid());
        QVERIFY(error.contains("2026-11-29-abcdef"));
    }

    void anEntryThatRestsOnItselfIsRefusedRatherThanLooped() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const LibraryEntry sprite = addEntry(drafts.library(), "sprite");
        rewriteSidecar(sprite, {{"source", sprite.id}});
        QString error;
        QVERIFY(!drafts.keep(sprite.id, real, &error).isValid());
        QVERIFY(!error.isEmpty());
        QVERIFY(drafts.contains(sprite.id));
        QCOMPARE(real.list().size(), 0);
    }

    void twoEntriesThatRestOnEachOtherAreRefusedRatherThanLooped() {
        QTemporaryDir tmp;
        Drafts drafts(tmp.filePath("drafts"));
        Library real(tmp.filePath("library"));
        const LibraryEntry a = addEntry(drafts.library(), "sprite", {}, qRgb(1, 1, 1));
        const LibraryEntry b = addEntry(drafts.library(), "sprite", {}, qRgb(2, 2, 2));
        rewriteSidecar(a, {{"source", b.id}});
        rewriteSidecar(b, {{"source", a.id}});
        QString error;
        QVERIFY(!drafts.keep(a.id, real, &error).isValid());
        QVERIFY(!error.isEmpty());
        QVERIFY(drafts.contains(a.id) && drafts.contains(b.id));
        QCOMPARE(real.list().size(), 0);
    }

    // --- PixelImage ------------------------------------------------------------

    void fitZoomIsTheLargestWholeZoomThatFits_data() {
        QTest::addColumn<QSizeF>("image");
        QTest::addColumn<QSizeF>("room");
        QTest::addColumn<int>("maxZoom");
        QTest::addColumn<double>("zoom");
        QTest::newRow("whole zoom, width limits") << QSizeF(16, 16) << QSizeF(100, 200) << 0 << 6.0;
        QTest::newRow("whole zoom, height limits") << QSizeF(16, 16) << QSizeF(200, 100) << 0 << 6.0;
        QTest::newRow("not square") << QSizeF(16, 8) << QSizeF(100, 100) << 0 << 6.0;
        QTest::newRow("exact fit") << QSizeF(32, 32) << QSizeF(64, 64) << 0 << 2.0;
        QTest::newRow("one to one") << QSizeF(100, 100) << QSizeF(100, 100) << 0 << 1.0;
        QTest::newRow("cap below the fit") << QSizeF(16, 16) << QSizeF(100, 100) << 4 << 4.0;
        QTest::newRow("cap above the fit") << QSizeF(16, 16) << QSizeF(100, 100) << 10 << 6.0;
        QTest::newRow("cap of zero is no cap") << QSizeF(8, 8) << QSizeF(800, 800) << 0 << 100.0;
        QTest::newRow("fraction when 1 does not fit") << QSizeF(200, 100) << QSizeF(100, 100) << 0 << 0.5;
        QTest::newRow("fraction, tall image") << QSizeF(100, 400) << QSizeF(100, 100) << 0 << 0.25;
        QTest::newRow("fraction is not capped up") << QSizeF(200, 200) << QSizeF(100, 100) << 4 << 0.5;
        QTest::newRow("empty image") << QSizeF(0, 0) << QSizeF(100, 100) << 0 << 0.0;
        QTest::newRow("zero width image") << QSizeF(0, 8) << QSizeF(100, 100) << 0 << 0.0;
        QTest::newRow("empty room") << QSizeF(16, 16) << QSizeF(0, 0) << 0 << 0.0;
        QTest::newRow("room without height") << QSizeF(16, 16) << QSizeF(100, 0) << 0 << 0.0;
    }
    void fitZoomIsTheLargestWholeZoomThatFits() {
        QFETCH(QSizeF, image);
        QFETCH(QSizeF, room);
        QFETCH(int, maxZoom);
        QFETCH(double, zoom);
        QCOMPARE(PixelImage::fitZoom(image, room, maxZoom), zoom);
    }

    void aPixelImageWithARegionReportsTheRegionsSize() {
        QTemporaryDir tmp;
        const QString path = tmp.filePath("sheet.png");
        QVERIFY(solid(qRgb(1, 2, 3), 32, 16).save(path));
        PixelImage item;
        QVERIFY(!item.ready());
        QCOMPARE(item.imageSize(), QSize(0, 0));
        item.setSource(path);
        QVERIFY(item.ready());
        QCOMPARE(item.imageSize(), QSize(32, 16));
        item.setRegion(QRect(8, 0, 8, 16));
        QCOMPARE(item.imageSize(), QSize(8, 16));
        // The region is cut to the image.
        item.setRegion(QRect(24, 0, 16, 16));
        QCOMPARE(item.imageSize(), QSize(8, 16));
        item.setRegion(QRect());
        QCOMPARE(item.imageSize(), QSize(32, 16));
        // The zoom follows the region, not the image.
        item.setSize(QSizeF(80, 80));
        QCOMPARE(item.zoom(), 2.0);
        item.setRegion(QRect(0, 0, 8, 16));
        QCOMPARE(item.zoom(), 5.0);
        item.setMaxZoom(3);
        QCOMPARE(item.zoom(), 3.0);
    }

    void aPixelImageTakesAFileUrlAndSaysWhenTheFileCannotBeRead() {
        QTemporaryDir tmp;
        const QString path = tmp.filePath("one.png");
        QVERIFY(solid(qRgb(1, 2, 3), 4, 4).save(path));
        PixelImage item;
        item.setSource(QUrl::fromLocalFile(path).toString());
        QVERIFY(item.ready());
        QCOMPARE(item.imageSize(), QSize(4, 4));
        item.setSource(tmp.filePath("missing.png"));
        QVERIFY(!item.ready());
        QCOMPARE(item.imageSize(), QSize(0, 0));
        item.setSource(QString());
        QVERIFY(!item.ready());
    }

    void aPixelImageDrawsEveryPixelAsASquareOfTheWholeZoom() {
        QTemporaryDir tmp;
        const QString path = tmp.filePath("two.png");
        QImage image(2, 2, QImage::Format_ARGB32);
        image.setPixel(0, 0, qRgb(255, 0, 0));
        image.setPixel(1, 0, qRgb(0, 255, 0));
        image.setPixel(0, 1, qRgb(0, 0, 255));
        image.setPixel(1, 1, qRgb(255, 255, 0));
        QVERIFY(image.save(path));
        PixelImage item;
        item.setChecker(false);
        item.setSource(path);
        item.setSize(QSizeF(9, 9)); // zoom 4: eight pixels drawn, one left over
        QCOMPARE(item.zoom(), 4.0);
        QImage target(9, 9, QImage::Format_ARGB32_Premultiplied);
        target.fill(qRgb(0, 0, 0));
        QPainter painter(&target);
        item.paint(&painter);
        painter.end();
        // Drawn from the top left corner of the centred 8x8 square.
        for (const QPoint &p : {QPoint(0, 0), QPoint(3, 3), QPoint(0, 3), QPoint(3, 0)})
            QCOMPARE(target.pixel(p) & 0xffffff, 0xff0000u);
        for (const QPoint &p : {QPoint(4, 0), QPoint(7, 3), QPoint(4, 3)})
            QCOMPARE(target.pixel(p) & 0xffffff, 0x00ff00u);
        for (const QPoint &p : {QPoint(0, 4), QPoint(3, 7)})
            QCOMPARE(target.pixel(p) & 0xffffff, 0x0000ffu);
        for (const QPoint &p : {QPoint(4, 4), QPoint(7, 7)})
            QCOMPARE(target.pixel(p) & 0xffffff, 0xffff00u);
    }

    // --- Sprites ---------------------------------------------------------------

    void drawingGivesFourDraftsInTheDraftsLibraryAndNothingInTheRealOne() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        const Library drafts = rig.backend.drafts().library();
        QSet<QString> spriteIds, rawIds;
        for (const QVariant &v : rig.sprites.drafts()) {
            const QVariantMap d = v.toMap();
            const LibraryEntry sprite = drafts.find(d.value("spriteId").toString());
            const LibraryEntry raw = drafts.find(d.value("rawId").toString());
            QVERIFY(sprite.isValid());
            QVERIFY(raw.isValid());
            QCOMPARE(sprite.kind(), QStringLiteral("sprite"));
            QCOMPARE(raw.kind(), QStringLiteral("raw"));
            QCOMPARE(sprite.metadata.value("source").toString(), raw.id);
            QVERIFY(exists(sprite.image));
            QVERIFY(!d.value("kept").toBool());
            QVERIFY(d.value("width").toInt() > 0);
            spriteIds << sprite.id;
            rawIds << raw.id;
        }
        QCOMPARE(spriteIds.size(), 4);
        QCOMPARE(rawIds.size(), 4);
        QCOMPARE(rig.sprites.unkept(), 4);
        QCOMPARE(libraryOf(*sb).list().size(), 0);
        QVERIFY(!exists(sb->library()));
        QCOMPARE(rig.backend.gpuJob(), QString());
    }

    void keepingADraftMovesItsSpriteAndRawImageIntoTheLibrary() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        const QVariantMap draft = rig.sprites.drafts().at(1).toMap();
        const QString spriteId = draft.value("spriteId").toString(), rawId = draft.value("rawId").toString();
        const Library drafts = rig.backend.drafts().library();
        const QByteArray spriteBytes = readFile(drafts.find(spriteId).image);
        const QByteArray sidecar = readFile(drafts.find(spriteId).sidecar);
        const QByteArray rawBytes = readFile(drafts.find(rawId).image);

        QVERIFY(rig.sprites.keep(1));
        const Library real = libraryOf(*sb);
        QVERIFY(real.find(spriteId).isValid());
        QVERIFY(real.find(rawId).isValid());
        QCOMPARE(readFile(real.find(spriteId).image), spriteBytes);
        QCOMPARE(readFile(real.find(spriteId).sidecar), sidecar);
        QCOMPARE(readFile(real.find(rawId).image), rawBytes);
        QVERIFY(!drafts.find(spriteId).isValid());
        QVERIFY(!drafts.find(rawId).isValid());
        QVERIFY(rig.sprites.drafts().at(1).toMap().value("kept").toBool());
        QCOMPARE(rig.sprites.unkept(), 3);
        // The other three are still drafts, and only drafts.
        QCOMPARE(real.list().size(), 2);
        for (int i : {0, 2, 3}) {
            const QVariantMap d = rig.sprites.drafts().at(i).toMap();
            QVERIFY(!d.value("kept").toBool());
            QVERIFY(drafts.find(d.value("spriteId").toString()).isValid());
            QVERIFY(!real.find(d.value("spriteId").toString()).isValid());
        }
        // Keeping it again changes nothing.
        QVERIFY(rig.sprites.keep(1));
        QCOMPARE(real.list().size(), 2);
        QCOMPARE(rig.sprites.unkept(), 3);
        QCOMPARE(readFile(real.find(spriteId).image), spriteBytes);
    }

    void keepingADraftThatDoesNotExistKeepsNothing() {
        Rig rig(*sb);
        QVERIFY(!rig.sprites.keep(0)); // before any batch
        QVERIFY2(drawSprites(rig), "the batch");
        QVERIFY(!rig.sprites.keep(4));
        QVERIFY(!rig.sprites.keep(-1));
        QCOMPARE(libraryOf(*sb).list().size(), 0);
        QCOMPARE(rig.sprites.unkept(), 4);
    }

    void drawingWithoutADescriptionRunsNothingAndSaysSo() {
        Rig rig(*sb);
        QVERIFY(waitFor([&] { return rig.backend.engineReady(); }, 20000));
        rig.sprites.setDescription("   ");
        rig.sprites.draw();
        QVERIFY(!rig.sprites.running());
        QVERIFY(rig.sprites.drafts().isEmpty());
        QVERIFY(rig.backend.statusIsError());
        QVERIFY(!rig.backend.status().isEmpty());
        QCOMPARE(rig.backend.gpuJob(), QString());
        QCOMPARE(sb->imageCalls().size(), 0);
    }

    void aNewSizeFinishesTheRawImagesAgainWithoutTheEngine() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig, 16), "the batch");
        const int calls = sb->imageCalls().size();
        QCOMPARE(calls, 1);
        const QVariantList before = rig.sprites.drafts();
        const Library drafts = rig.backend.drafts().library();
        int longestBefore = 0;
        for (const QVariant &d : before)
            longestBefore = qMax(longestBefore, qMax(d.toMap().value("width").toInt(), d.toMap().value("height").toInt()));
        QCOMPARE(longestBefore, 16);

        rig.sprites.setSize(32);
        QVERIFY2(refinished(rig.sprites, before), "every draft is finished again");
        const QVariantList after = rig.sprites.drafts();
        QCOMPARE(after.size(), 4);
        int longestAfter = 0;
        for (int i = 0; i < 4; ++i) {
            const QVariantMap was = before.at(i).toMap(), now = after.at(i).toMap();
            // The same raw image, a new sprite filed beside the old one.
            QCOMPARE(now.value("rawId").toString(), was.value("rawId").toString());
            QVERIFY(now.value("spriteId").toString() != was.value("spriteId").toString());
            const LibraryEntry sprite = drafts.find(now.value("spriteId").toString());
            QVERIFY(sprite.isValid());
            QCOMPARE(sprite.kind(), QStringLiteral("sprite"));
            QCOMPARE(sprite.metadata.value("source").toString(), now.value("rawId").toString());
            QVERIFY(!now.value("kept").toBool());
            longestAfter = qMax(longestAfter, qMax(now.value("width").toInt(), now.value("height").toInt()));
        }
        QCOMPARE(longestAfter, 32);
        QCOMPARE(sb->imageCalls().size(), calls);
        QCOMPARE(libraryOf(*sb).list().size(), 0);
    }

    void aNewPaletteFinishesTheRawImagesAgainWithoutTheEngine() {
        QVERIFY(writeFile(sb->palettes() + "/duo.hex", "#1a1c2c\n#f4f4f4\n"));
        Rig rig(*sb);
        QCOMPARE(rig.backend.palettes().size(), 2); // "from the sprite", then duo
        QVERIFY2(drawSprites(rig, 16), "the batch");
        const QVariantList before = rig.sprites.drafts();
        for (const QVariant &d : before)
            QVERIFY(d.toMap().value("colors").toInt() > 2);

        rig.sprites.stepPalette(1);
        QCOMPARE(rig.sprites.paletteIndex(), 1);
        QVERIFY2(refinished(rig.sprites, before), "every draft is finished again");
        const Library drafts = rig.backend.drafts().library();
        const QVariantList withDuo = rig.sprites.drafts();
        for (int i = 0; i < 4; ++i) {
            const QVariantMap now = withDuo.at(i).toMap();
            QVERIFY(now.value("spriteId").toString() != before.at(i).toMap().value("spriteId").toString());
            QCOMPARE(now.value("rawId").toString(), before.at(i).toMap().value("rawId").toString());
            QVERIFY2(now.value("colors").toInt() <= 2, "the sprite uses the chosen palette");
            QVERIFY(drafts.find(now.value("spriteId").toString()).isValid());
        }
        QCOMPARE(sb->imageCalls().size(), 1);
        // Back to the first entry: extracted again.
        rig.sprites.stepPalette(-1);
        QCOMPARE(rig.sprites.paletteIndex(), 0);
        QVERIFY2(refinished(rig.sprites, withDuo), "every draft is finished again");
        QVERIFY(rig.sprites.drafts().at(0).toMap().value("colors").toInt() > 2);
        QCOMPARE(sb->imageCalls().size(), 1);
    }

    // A kept sprite stays as it was kept; a new size finishes the others.
    void aKeptDraftStaysAsItWasWhenTheSizeChangesAfterwards() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig, 16), "the batch");
        QVERIFY(rig.sprites.keep(0)); // the raw image moves to the library
        const QVariantList before = rig.sprites.drafts();
        rig.sprites.setSize(32);
        QVERIFY2(waitFor([&] {
                     const QVariantList now = rig.sprites.drafts();
                     for (int i = 1; i < 4; ++i)
                         if (now.at(i).toMap().value("spriteId") == before.at(i).toMap().value("spriteId"))
                             return false;
                     return !rig.sprites.refinishing();
                 }, 30000),
                 "the drafts not kept are finished again");
        const QVariantMap kept = rig.sprites.drafts().at(0).toMap();
        QCOMPARE(kept, before.at(0).toMap());
        QVERIFY(kept.value("kept").toBool());
        QCOMPARE(kept.value("width").toInt(), 16);
        for (int i = 1; i < 4; ++i) {
            const QVariantMap now = rig.sprites.drafts().at(i).toMap();
            QVERIFY(!now.value("kept").toBool());
            QCOMPARE(now.value("width").toInt(), 32);
            QVERIFY(rig.backend.drafts().library().find(now.value("spriteId").toString()).isValid());
        }
        QCOMPARE(rig.sprites.unkept(), 3);
        QCOMPARE(sb->imageCalls().size(), 1);
    }

    // Keeping moves the files; the tile must show them where they are now.
    void aKeptDraftShowsTheFilesInTheLibrary() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig, 16), "the batch");
        QVERIFY(rig.sprites.keep(1));
        const QVariantMap draft = rig.sprites.drafts().at(1).toMap();
        const Library real = libraryOf(*sb);
        QCOMPARE(QUrl(draft.value("sprite").toString()).toLocalFile(),
                 real.find(draft.value("spriteId").toString()).image);
        QCOMPARE(QUrl(draft.value("raw").toString()).toLocalFile(), real.find(draft.value("rawId").toString()).image);
        QVERIFY(QFileInfo::exists(QUrl(draft.value("sprite").toString()).toLocalFile()));
        QVERIFY(QFileInfo::exists(QUrl(draft.value("raw").toString()).toLocalFile()));
    }

    // Keeping moves the raw images a re-finish reads, so it waits for it.
    void keepingWaitsWhileTheDraftsAreFinishedAgain() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig, 16), "the batch");
        bool caught = false;
        for (int attempt = 0; attempt < 20 && !caught; ++attempt) {
            rig.sprites.setSize(attempt % 2 ? 16 : 32);
            if (!rig.sprites.refinishing())
                continue;
            caught = true;
            QVERIFY(!rig.sprites.keep(0));
            QVERIFY(rig.backend.statusIsError());
            QCOMPARE(libraryOf(*sb).list().size(), 0);
            QVERIFY(!rig.sprites.drafts().at(0).toMap().value("kept").toBool());
        }
        if (!caught)
            QSKIP("every re-finish ended before keep() could be tried");
        QVERIFY(waitFor([&] { return !rig.sprites.refinishing(); }, 30000));
        QTest::qWait(200);
        QVERIFY(rig.sprites.keep(0));
        QCOMPARE(rig.sprites.drafts().at(0).toMap().value("state").toString(), QStringLiteral("done"));
    }

    void makingACharacterKeepsTheSpriteAndNamesItFromTheName() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        QSignalSpy changed(&rig.backend, &Backend::charactersChanged);
        const QString id = rig.sprites.makeCharacter(0, "Sir Lantern");
        QCOMPARE(id, QStringLiteral("sir-lantern"));
        const QString spriteId = rig.sprites.drafts().at(0).toMap().value("spriteId").toString();
        const LibraryEntry sprite = libraryOf(*sb).find(spriteId);
        QVERIFY(sprite.isValid());
        QVERIFY(rig.sprites.drafts().at(0).toMap().value("kept").toBool());
        QVERIFY(libraryOf(*sb).find(sprite.metadata.value("source").toString()).isValid());
        QVERIFY(changed.count() >= 1);
        QCOMPARE(rig.backend.characters().size(), 1);
        const QVariantMap character = rig.backend.characters().at(0).toMap();
        QCOMPARE(character.value("id").toString(), id);
        QCOMPARE(character.value("name").toString(), QStringLiteral("Sir Lantern"));
        QVERIFY(Characters(sb->characters()).find(id).isValid());
    }

    void aSecondCharacterWithTheSameNameGetsADashTwo() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        QCOMPARE(rig.sprites.makeCharacter(0, "Sir Lantern"), QStringLiteral("sir-lantern"));
        QCOMPARE(rig.sprites.makeCharacter(1, "Sir Lantern"), QStringLiteral("sir-lantern-2"));
        QCOMPARE(rig.sprites.makeCharacter(2, "  Sir   Lantern "), QStringLiteral("sir-lantern-3"));
        QCOMPARE(rig.backend.characters().size(), 3);
    }

    void aNameWithNoLettersMakesNoCharacterAndSaysWhy() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        QCOMPARE(rig.sprites.makeCharacter(0, "!!! ???"), QString());
        QCOMPARE(rig.backend.characters().size(), 0);
        QVERIFY(rig.backend.statusIsError());
        QCOMPARE(QDir(sb->characters()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size() +
                     QDir(sb->characters()).entryList(QDir::Files).size(), 0);
    }

    void keepingForAnimationReturnsTheKeptSpritesId() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        const QString spriteId = rig.sprites.drafts().at(2).toMap().value("spriteId").toString();
        QCOMPARE(rig.sprites.keepForAnimation(2), spriteId);
        QVERIFY(libraryOf(*sb).find(spriteId).isValid());
        QCOMPARE(rig.sprites.keepForAnimation(9), QString());
        QCOMPARE(libraryOf(*sb).list().size(), 2); // the sprite and its raw image
    }

    void thePrefilledNameDropsTheArticleAndStartsWithACapital() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        QCOMPARE(rig.sprites.suggestedName(0), QStringLiteral("Knight with a lantern"));
    }

    // --- Readiness -------------------------------------------------------------

    // How long the batch took stays shown; the check after it does not
    // replace it until something changes.
    void howLongTheBatchTookStaysUntilTheSettingsChange() {
        Rig rig(*sb);
        QVERIFY2(drawSprites(rig), "the batch");
        QVERIFY(rig.sprites.estimate().startsWith("Made in"));
        QVERIFY2(settleAfterJob(rig.sprites), "the check after the batch");
        QVERIFY2(rig.sprites.estimate().startsWith("Made in"), qPrintable(rig.sprites.estimate()));
        rig.sprites.setDescription("a slime");
        QVERIFY2(waitFor([&] { return !rig.sprites.checking() && rig.sprites.estimate().startsWith("About"); }, 20000),
                 qPrintable(rig.sprites.estimate()));
    }

    // While another screen holds the GPU, a screen says so and drops what it
    // showed for its own next job.
    void aBlockedScreenDropsItsOwnEstimates() {
        Rig rig(*sb);
        QVERIFY2(!makeCharacter(rig).isEmpty(), "a character");
        QVERIFY2(waitFor([&] { return rig.characters.canRun() && !rig.characters.sheetEstimate().isEmpty(); }, 20000),
                 "the walk sheet's estimate");
        sb->set("FAKE_SD_CLI_MODE", "hang");
        rig.sprites.draw();
        QVERIFY(waitFor([&] { return rig.backend.gpuJob() == "sprites"; }, 10000));
        QVERIFY2(settle(rig.characters), "the check");
        QVERIFY(!rig.characters.canRun());
        QVERIFY(rig.characters.sheetEstimate().isEmpty());
        QVERIFY(rig.characters.estimate().isEmpty());
        rig.sprites.cancel();
        QVERIFY(waitFor([&] { return rig.backend.gpuJob().isEmpty(); }, 10000));
        sb->set("FAKE_SD_CLI_MODE", nullptr);
    }

    void spritesCannotRunWithoutADescriptionAndCanWithOne() {
        Rig rig(*sb);
        QVERIFY(waitFor([&] { return rig.backend.engineReady(); }, 20000));
        QVERIFY2(settle(rig.sprites), "the check");
        QVERIFY(!rig.sprites.canRun());
        QVERIFY(!rig.sprites.readiness().isEmpty());
        QVERIFY(!rig.backend.engineChecking());
        rig.sprites.setDescription("a knight with a lantern");
        QVERIFY2(waitFor([&] { return rig.sprites.canRun(); }, 10000), "can run with a description");
        QCOMPARE(rig.sprites.readiness(), QString());
        QVERIFY(!rig.sprites.estimate().isEmpty());
        rig.sprites.setDescription("");
        QVERIFY2(waitFor([&] { return !rig.sprites.canRun(); }, 10000), "cannot run again");
        QVERIFY(!rig.sprites.readiness().isEmpty());
    }

    void spritesCannotRunWithoutEnoughMemoryForTheImageModel() {
        sb->setAvailableMiB(10); // the made-up level needs 100
        Rig rig(*sb);
        QVERIFY(waitFor([&] { return rig.backend.engineReady(); }, 20000));
        rig.sprites.setDescription("a knight with a lantern");
        QVERIFY2(settle(rig.sprites), "the check");
        QVERIFY(!rig.sprites.canRun());
        QVERIFY(!rig.sprites.readiness().isEmpty());
        rig.sprites.draw();
        QVERIFY(!rig.sprites.running());
        QCOMPARE(sb->imageCalls().size(), 0);
        sb->setAvailableMiB(20000);
        QVERIFY2(settle(rig.sprites), "the check");
        QVERIFY2(rig.sprites.canRun(), qPrintable(rig.sprites.readiness()));
    }

    void charactersCannotRunWithoutACharacter() {
        Rig rig(*sb);
        QVERIFY(waitFor([&] { return rig.backend.engineReady(); }, 20000));
        QVERIFY2(settle(rig.characters), "the check");
        QVERIFY(!rig.characters.canRun());
        QVERIFY(!rig.characters.readiness().isEmpty());
        rig.characters.drawPoses();
        QVERIFY(!rig.characters.running());
        QVERIFY(rig.backend.statusIsError());
        rig.characters.drawSheet();
        QVERIFY(!rig.characters.running());
        QCOMPARE(sb->imageCalls().size(), 0);
        QVERIFY2(!makeCharacter(rig).isEmpty(), "a character");
        QVERIFY2(waitFor([&] { return rig.characters.canRun(); }, 10000), qPrintable(rig.characters.readiness()));
        QVERIFY(!rig.characters.sheetEstimate().isEmpty());
    }

    void animationCannotRunWithoutAKeptSpriteNorWithoutEnoughMemory() {
        sb.reset();
        sb = std::make_unique<Sandbox>(30000); // the video level needs 30000 MiB; 20000 are available
        Rig rig(*sb);
        QVERIFY(waitFor([&] { return rig.backend.engineReady(); }, 20000));
        QVERIFY2(settle(rig.animation), "the check");
        QVERIFY(!rig.animation.canRun());
        QVERIFY(!rig.animation.readiness().isEmpty());
        QVERIFY2(drawSprites(rig), "the batch");
        const QString id = rig.sprites.keepForAnimation(0);
        QVERIFY(!id.isEmpty());
        rig.animation.select(id);
        QCOMPARE(rig.animation.sprite().value("id").toString(), id);
        QVERIFY2(settle(rig.animation), "the check");
        QVERIFY(!rig.animation.canRun());
        QVERIFY(!rig.animation.readiness().isEmpty());
        QVERIFY(!rig.animation.memoryText().isEmpty());
        rig.animation.animate();
        QVERIFY(!rig.animation.running());
        QCOMPARE(sb->videoCalls(), 0);
        QCOMPARE(rig.backend.gpuJob(), QString());

        sb->setAvailableMiB(40000);
        rig.backend.refreshMemory();
        QVERIFY2(settle(rig.animation), "the check");
        QVERIFY2(rig.animation.canRun(), qPrintable(rig.animation.readiness()));
        QCOMPARE(rig.animation.readiness(), QString());
    }

    // --- Characters ------------------------------------------------------------

    void drawingPosesGivesRankedCandidatesAndKeepingOneMovesItAndItsRaw() {
        Rig rig(*sb);
        const QString id = makeCharacter(rig);
        QVERIFY2(!id.isEmpty(), "a character");
        QCOMPARE(rig.characters.character().value("id").toString(), id);
        rig.characters.drawPoses();
        QVERIFY(rig.characters.running());
        QCOMPARE(rig.backend.gpuJob(), QStringLiteral("characters"));
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }), "the poses");
        QCOMPARE(rig.characters.mode(), QStringLiteral("poses"));
        const QVariantList candidates = rig.characters.candidates();
        QCOMPARE(candidates.size(), 4);
        const Library drafts = rig.backend.drafts().library();
        double previous = 1e9;
        for (const QVariant &v : candidates) {
            const QVariantMap c = v.toMap();
            QCOMPARE(c.value("state").toString(), QStringLiteral("done"));
            const LibraryEntry sprite = drafts.find(c.value("spriteId").toString());
            QVERIFY(sprite.isValid());
            QCOMPARE(sprite.metadata.value("character").toString(), id);
            QVERIFY(drafts.find(c.value("rawId").toString()).isValid());
            // Best first: the furthest from the reference.
            QVERIFY2(c.value("distance").toDouble() <= previous, "candidates are ranked");
            previous = c.value("distance").toDouble();
        }
        QCOMPARE(rig.backend.gpuJob(), QString());
        QCOMPARE(rig.characters.unkept(), 4);

        const QVariantMap first = candidates.at(0).toMap();
        QVERIFY(rig.characters.keep(0));
        const Library real = libraryOf(*sb);
        QVERIFY(real.find(first.value("spriteId").toString()).isValid());
        QVERIFY(real.find(first.value("rawId").toString()).isValid());
        QVERIFY(!drafts.find(first.value("spriteId").toString()).isValid());
        QVERIFY(rig.characters.candidates().at(0).toMap().value("kept").toBool());
        QCOMPARE(rig.characters.unkept(), 3);
        // The kept list of the character shows it.
        bool listed = false;
        for (const QVariant &k : rig.characters.kept())
            listed = listed || k.toMap().value("id").toString() == first.value("spriteId").toString();
        QVERIFY(listed);
        // And only that one moved: the sprite of the character, its raw, the
        // kept pose and its raw.
        QCOMPARE(real.list().size(), 4);
        QVERIFY(!rig.characters.keep(7));
    }

    void aWalkSheetIsDrawnAndASwappedCellMakesANewSheetDraft() {
        Rig rig(*sb);
        const QString id = makeCharacter(rig);
        QVERIFY2(!id.isEmpty(), "a character");
        rig.characters.drawSheet();
        QVERIFY(rig.characters.running());
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }, 120000), "the sheet");
        QCOMPARE(rig.characters.mode(), QStringLiteral("sheet"));
        QVariantMap sheet = rig.characters.sheet();
        QCOMPARE(sheet.value("state").toString(), QStringLiteral("done"));
        QVariantList cells = sheet.value("cells").toList();
        QCOMPARE(cells.size(), 16);
        const Library drafts = rig.backend.drafts().library();
        const LibraryEntry first = drafts.find(sheet.value("id").toString());
        QVERIFY(first.isValid());
        QCOMPARE(first.kind(), QStringLiteral("sheet"));
        QCOMPARE(cellSprites(first).size(), 16);
        QCOMPARE(rig.characters.unkept(), 1);
        QVERIFY(cells.at(0).toMap().value("choices").toInt() >= 2);
        const int choice = cells.at(0).toMap().value("choice").toInt();

        rig.characters.swapCell(0, 1);
        const QVariantMap swapped = rig.characters.sheet();
        const QVariantList swappedCells = swapped.value("cells").toList();
        QVERIFY(swapped.value("id").toString() != sheet.value("id").toString());
        const LibraryEntry second = drafts.find(swapped.value("id").toString());
        QVERIFY(second.isValid());
        QVERIFY(drafts.find(sheet.value("id").toString()).isValid()); // the first one stays a draft
        QVERIFY(swappedCells.at(0).toMap().value("choice").toInt() != choice);
        QVERIFY(swappedCells.at(0).toMap().value("spriteId").toString() != cells.at(0).toMap().value("spriteId").toString());
        const QStringList was = cellSprites(first), now = cellSprites(second);
        QCOMPARE(now.size(), 16);
        QCOMPARE(now.at(0), swappedCells.at(0).toMap().value("spriteId").toString());
        QVERIFY(now.at(0) != was.at(0));
        for (int i = 1; i < 16; ++i)
            QCOMPARE(now.at(i), was.at(i));
        QVERIFY(!swapped.value("kept").toBool());
        // And back.
        rig.characters.swapCell(0, -1);
        QCOMPARE(cellSprites(drafts.find(rig.characters.sheet().value("id").toString())).at(0), was.at(0));
        // Out of range, or no sheet: nothing happens.
        const QString current = rig.characters.sheet().value("id").toString();
        rig.characters.swapCell(16, 1);
        rig.characters.swapCell(-1, 1);
        QCOMPARE(rig.characters.sheet().value("id").toString(), current);
    }

    void keepingASheetMovesItsSpritesAndTheirRawImagesAndASwapStillWorksAfterwards() {
        Rig rig(*sb);
        const QString id = makeCharacter(rig);
        QVERIFY2(!id.isEmpty(), "a character");
        rig.characters.drawSheet();
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }, 120000), "the sheet");
        const Library drafts = rig.backend.drafts().library();
        const Library real = libraryOf(*sb);
        const QString sheetId = rig.characters.sheet().value("id").toString();
        const QStringList sprites = cellSprites(drafts.find(sheetId));
        QCOMPARE(sprites.size(), 16);

        QVERIFY(rig.characters.keepSheet());
        QVERIFY(rig.characters.sheet().value("kept").toBool());
        QVERIFY(real.find(sheetId).isValid());
        QVERIFY(!drafts.find(sheetId).isValid());
        for (const QString &spriteId : QSet<QString>(sprites.begin(), sprites.end())) {
            const LibraryEntry sprite = real.find(spriteId);
            QVERIFY2(sprite.isValid(), qPrintable(spriteId));
            QVERIFY(!drafts.find(spriteId).isValid());
            const QString raw = sprite.metadata.value("source").toString();
            QVERIFY2(real.find(raw).isValid(), qPrintable("raw of " + spriteId));
            QVERIFY(!drafts.find(raw).isValid());
        }
        QCOMPARE(rig.characters.unkept(), 0);
        QVERIFY(rig.characters.keepSheet()); // again: nothing changes
        const int keptCount = real.list().size();

        // The cells now stand on sprites of the library; the other
        // candidates of a cell are drafts.
        rig.characters.swapCell(0, 1);
        const QString swappedId = rig.characters.sheet().value("id").toString();
        QVERIFY(swappedId != sheetId);
        QVERIFY2(drafts.find(swappedId).isValid(), "the new sheet is a draft");
        QVERIFY(!rig.characters.sheet().value("kept").toBool());
        QCOMPARE(rig.characters.unkept(), 1);
        const QStringList now = cellSprites(drafts.find(swappedId));
        QCOMPARE(now.size(), 16);
        QVERIFY(now.at(0) != sprites.at(0));
        for (int i = 1; i < 16; ++i)
            QCOMPARE(now.at(i), sprites.at(i));
        // Keeping it moves the new sheet and the one new sprite, the rest
        // being kept already.
        QVERIFY(rig.characters.keepSheet());
        QVERIFY(real.find(swappedId).isValid());
        QVERIFY(real.find(now.at(0)).isValid());
        QVERIFY(real.find(real.find(now.at(0)).metadata.value("source").toString()).isValid());
        QCOMPARE(real.list().size(), keptCount + 3);
        QCOMPARE(rig.characters.unkept(), 0);
    }

    // --- Animation -------------------------------------------------------------

private:
    // A kept sprite chosen on the Animation desk.
    QString spriteForAnimation(Rig &rig) {
        if (!drawSprites(rig))
            return {};
        const QString id = rig.sprites.keepForAnimation(0);
        rig.animation.select(id);
        return rig.animation.sprite().value("id").toString() == id ? id : QString();
    }

    bool animate(Rig &rig) {
        rig.animation.animate();
        if (!rig.animation.running())
            return false;
        return waitFor([&] { return !rig.animation.running(); }, 120000);
    }

private slots:

    void animatingGivesAClipAndACycleInTheDraftsAndNothingInTheLibrary() {
        Rig rig(*sb);
        const QString sprite = spriteForAnimation(rig);
        QVERIFY2(!sprite.isEmpty(), "a kept sprite");
        const int kept = libraryOf(*sb).list().size();
        QVERIFY2(waitFor([&] { return rig.animation.canRun(); }, 10000), qPrintable(rig.animation.readiness()));
        QVERIFY2(animate(rig), "the clip");
        QCOMPARE(sb->videoCalls(), 1);
        const QVariantMap clip = rig.animation.clip(), cycle = rig.animation.cycle();
        QVERIFY2(cycle.value("error").toString().isEmpty(), qPrintable(cycle.value("error").toString()));
        const Library drafts = rig.backend.drafts().library();
        const LibraryEntry clipEntry = drafts.find(clip.value("id").toString());
        const LibraryEntry cycleEntry = drafts.find(cycle.value("id").toString());
        QVERIFY(clipEntry.isValid());
        QVERIFY(cycleEntry.isValid());
        QCOMPARE(clipEntry.kind(), QStringLiteral("clip"));
        QCOMPARE(cycleEntry.kind(), QStringLiteral("cycle"));
        QCOMPARE(cycleEntry.metadata.value("source").toString(), clipEntry.id);
        QCOMPARE(clip.value("frames").toInt(), 33);
        QVERIFY(!clip.value("kept").toBool());
        QVERIFY(!cycle.value("kept").toBool());
        QVERIFY(cycle.value("count").toInt() >= 2);
        QCOMPARE(cycle.value("frames").toList().size(), cycle.value("count").toInt());
        QCOMPARE(rig.animation.unkept(), 1);
        QCOMPARE(libraryOf(*sb).list().size(), kept);
        QCOMPARE(rig.backend.gpuJob(), QString());
    }

    void changingTheCycleMakesANewDraftCycleWithoutRunningTheEngine() {
        Rig rig(*sb);
        QVERIFY2(!spriteForAnimation(rig).isEmpty(), "a kept sprite");
        QVERIFY2(animate(rig), "the clip");
        QCOMPARE(sb->videoCalls(), 1);
        const Library drafts = rig.backend.drafts().library();
        const QString clipId = rig.animation.clip().value("id").toString();
        QString previous = rig.animation.cycle().value("id").toString();
        QVERIFY(!previous.isEmpty());
        const int start = rig.animation.cycle().value("start").toInt();

        auto remade = [&](const char *what) {
            if (!waitFor([&] { return !rig.animation.remaking() && rig.animation.cycle().value("id").toString() != previous; }, 30000)) {
                qWarning("no new cycle after %s", what);
                return false;
            }
            const LibraryEntry cycle = drafts.find(rig.animation.cycle().value("id").toString());
            const bool ok = cycle.isValid() && cycle.kind() == "cycle" &&
                            cycle.metadata.value("source").toString() == clipId;
            previous = cycle.id;
            return ok;
        };
        rig.animation.moveStart(1);
        QVERIFY(remade("moveStart"));
        QCOMPARE(rig.animation.cycle().value("start").toInt(), (start + 1) % 33);
        const int period = rig.animation.cycle().value("period").toInt();
        rig.animation.stepPeriod(1);
        QVERIFY(remade("stepPeriod"));
        QCOMPARE(rig.animation.cycle().value("period").toInt(), qMin(period + 1, 33));
        const int count = rig.animation.cycle().value("count").toInt();
        rig.animation.stepPick(-1);
        QVERIFY(remade("stepPick"));
        QCOMPARE(rig.animation.cycle().value("count").toInt(), count - 1);
        const bool pingpong = rig.animation.cycle().value("pingpong").toBool();
        rig.animation.togglePingpong();
        QVERIFY(remade("togglePingpong"));
        QCOMPARE(rig.animation.cycle().value("pingpong").toBool(), !pingpong);
        // The clip is the same one, and the engine was not asked again.
        QCOMPARE(rig.animation.clip().value("id").toString(), clipId);
        QCOMPARE(sb->videoCalls(), 1);
        QCOMPARE(sb->imageCalls().size(), 2); // the sprite batch and the one clip
        QCOMPARE(rig.animation.unkept(), 1);
    }

    void keepingTheCycleMovesItAndItsClipAndAMoreChangeStillWorks() {
        Rig rig(*sb);
        QVERIFY2(!spriteForAnimation(rig).isEmpty(), "a kept sprite");
        QVERIFY(!rig.animation.keep()); // nothing to keep yet
        QVERIFY2(animate(rig), "the clip");
        const Library drafts = rig.backend.drafts().library();
        const Library real = libraryOf(*sb);
        const QString clipId = rig.animation.clip().value("id").toString();
        const QString cycleId = rig.animation.cycle().value("id").toString();
        const QByteArray clipBytes = readFile(drafts.find(clipId).image);
        const QByteArray cycleBytes = readFile(drafts.find(cycleId).image);

        QVERIFY(rig.animation.keep());
        QVERIFY(real.find(clipId).isValid());
        QVERIFY(real.find(cycleId).isValid());
        QCOMPARE(readFile(real.find(clipId).image), clipBytes);
        QCOMPARE(readFile(real.find(cycleId).image), cycleBytes);
        QVERIFY(!drafts.find(clipId).isValid());
        QVERIFY(!drafts.find(cycleId).isValid());
        QVERIFY(rig.animation.cycle().value("kept").toBool());
        QVERIFY(rig.animation.clip().value("kept").toBool());
        // The screen shows the files where they are now.
        QCOMPARE(QUrl(rig.animation.cycle().value("image").toString()).toLocalFile(), real.find(cycleId).image);
        QCOMPARE(QUrl(rig.animation.clip().value("image").toString()).toLocalFile(), real.find(clipId).image);
        QCOMPARE(rig.animation.unkept(), 0);
        const int count = real.list().size();
        QVERIFY(rig.animation.keep()); // again: nothing changes
        QCOMPARE(real.list().size(), count);

        // The clip lives in the library now; the cycle is made from it there.
        rig.animation.togglePingpong();
        QVERIFY2(waitFor([&] { return !rig.animation.remaking() && rig.animation.cycle().value("id").toString() != cycleId; }, 30000),
                 "a new cycle after keeping");
        const QString newId = rig.animation.cycle().value("id").toString();
        QVERIFY(drafts.find(newId).isValid());
        QCOMPARE(drafts.find(newId).metadata.value("source").toString(), clipId);
        QCOMPARE(rig.animation.unkept(), 1);
        QVERIFY(rig.animation.keep());
        QVERIFY(real.find(newId).isValid());
        QCOMPARE(real.list().size(), count + 1);
        QCOMPARE(sb->videoCalls(), 1);
    }

    // --- One job at a time -----------------------------------------------------

    void oneGpuJobRunsAtATimeAndStoppingItFreesTheGpu() {
        Rig rig(*sb);
        const QString id = makeCharacter(rig);
        QVERIFY2(!id.isEmpty(), "a character");
        const QString sprite = rig.sprites.keepForAnimation(1);
        QVERIFY(!sprite.isEmpty());
        rig.animation.select(sprite);
        const int calls = sb->imageCalls().size();

        sb->set("FAKE_SD_CLI_MODE", "hang");
        rig.sprites.setDescription("a second knight");
        rig.sprites.draw();
        QVERIFY(rig.sprites.running());
        QCOMPARE(rig.backend.gpuJob(), QStringLiteral("sprites"));
        QVERIFY2(waitFor([&] { return sb->imageCalls().size() == calls + 1; }, 20000), "the engine started");

        rig.characters.drawPoses();
        QVERIFY(!rig.characters.running());
        QVERIFY(rig.backend.statusIsError());
        QVERIFY2(rig.backend.status().contains("Sprites"), qPrintable(rig.backend.status()));
        rig.characters.drawSheet();
        QVERIFY(!rig.characters.running());
        rig.animation.animate();
        QVERIFY(!rig.animation.running());
        QVERIFY2(rig.backend.status().contains("Sprites"), qPrintable(rig.backend.status()));
        QCOMPARE(rig.backend.gpuJob(), QStringLiteral("sprites"));
        QTest::qWait(300);
        QCOMPARE(sb->imageCalls().size(), calls + 1); // the refused ones never reached the engine
        QVERIFY(rig.characters.candidates().isEmpty());

        // Its own desk is not started twice either.
        rig.sprites.draw();
        QCOMPARE(sb->imageCalls().size(), calls + 1);

        rig.sprites.cancel();
        QVERIFY2(waitFor([&] { return !rig.sprites.running(); }, 20000), "stopped");
        QCOMPARE(rig.backend.gpuJob(), QString());
        QVERIFY(rig.sprites.drafts().isEmpty());

        // The GPU is free: the poses run now.
        sb->set("FAKE_SD_CLI_MODE", nullptr);
        QVERIFY2(waitFor([&] { return rig.characters.canRun(); }, 10000), qPrintable(rig.characters.readiness()));
        rig.characters.drawPoses();
        QVERIFY(rig.characters.running());
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }), "the poses");
        QCOMPARE(rig.characters.candidates().size(), 4);
    }

    void aCharacterJobBlocksTheOtherDesksAndCancelFreesIt() {
        Rig rig(*sb);
        QVERIFY2(!makeCharacter(rig).isEmpty(), "a character");
        const QString sprite = rig.sprites.keepForAnimation(1);
        QVERIFY(!sprite.isEmpty());
        rig.animation.select(sprite);
        sb->set("FAKE_SD_CLI_MODE", "hang");
        rig.characters.drawPoses();
        QVERIFY(rig.characters.running());
        QCOMPARE(rig.backend.gpuJob(), QStringLiteral("characters"));
        const int calls = sb->imageCalls().size();
        rig.sprites.setDescription("another");
        rig.sprites.draw();
        QVERIFY(!rig.sprites.running());
        QVERIFY(rig.backend.statusIsError());
        QVERIFY2(rig.backend.status().contains("Characters"), qPrintable(rig.backend.status()));
        rig.animation.animate();
        QVERIFY(!rig.animation.running());
        QCOMPARE(sb->imageCalls().size(), calls);
        // Sprites' readiness says what holds the GPU, too.
        QVERIFY2(settle(rig.sprites), "the check");
        QVERIFY(!rig.sprites.canRun());
        QVERIFY2(rig.sprites.readiness().contains("Characters"), qPrintable(rig.sprites.readiness()));

        rig.characters.cancel();
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }, 20000), "stopped");
        QCOMPARE(rig.backend.gpuJob(), QString());
        sb->set("FAKE_SD_CLI_MODE", nullptr);
        QVERIFY2(waitFor([&] { return rig.sprites.canRun(); }, 10000), qPrintable(rig.sprites.readiness()));
    }

    // --- Main.qml --------------------------------------------------------------

private:
    // Loads Main.qml as src/main.cpp does and shows every screen in turn,
    // grabbing a frame of each. Any QML warning fails the test.
    void loadAndShowEveryScreen(Rig &rig, const QString &when) {
        Translator translator(sb->dir.filePath("language"));
        Theme theme(sb->dir.filePath("theme"));
        QQmlApplicationEngine engine;
        QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        QQmlContext *context = engine.rootContext();
        context->setContextProperty("translator", &translator);
        context->setContextProperty("theme", &theme);
        context->setContextProperty("backend", &rig.backend);
        context->setContextProperty("sprites", &rig.sprites);
        context->setContextProperty("characters", &rig.characters);
        context->setContextProperty("animation", &rig.animation);

        warnings.clear();
        previousHandler = qInstallMessageHandler(collectWarnings);
        // Put back however the test ends, a failed check included.
        const auto restore = qScopeGuard([] { qInstallMessageHandler(previousHandler); });
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml did not load");
        QObject *root = engine.rootObjects().first();
        auto *window = qobject_cast<QQuickWindow *>(root);
        QVERIFY(window != nullptr);
        QTest::qWait(200);
        for (const QString &screen : {"sprites", "characters", "animation", "sprites"}) {
            QVERIFY(QMetaObject::invokeMethod(root, "openScreen", Q_ARG(QVariant, QVariant(screen))));
            QTest::qWait(250);
            QCOMPARE(root->property("screen").toString(), screen);
            const QImage frame = window->grabWindow();
            QVERIFY2(!frame.isNull() && frame.size() == window->size() * window->devicePixelRatio(),
                     qPrintable(when + ": no frame of " + screen));
            // More than one colour: something was drawn on the background.
            QSet<QRgb> colours;
            for (int y = 0; y < frame.height(); y += 7)
                for (int x = 0; x < frame.width(); x += 7)
                    colours.insert(frame.pixel(x, y));
            QVERIFY2(colours.size() > 3, qPrintable(when + ": the " + screen + " screen is blank"));
        }
        // The help overlay and the full view are part of the window too.
        root->setProperty("helpVisible", true);
        QTest::qWait(200);
        root->setProperty("helpVisible", false);
        QVERIFY2(warnings.isEmpty(), qPrintable(when + ": QML warnings:\n" + warnings.join('\n')));
    }

private slots:
    void mainQmlLoadsOffscreenAndShowsEveryScreen() {
        Rig rig(*sb);
        QVERIFY(waitFor([&] { return rig.backend.engineReady(); }, 20000));
        loadAndShowEveryScreen(rig, "empty");
    }

    void mainQmlShowsEveryScreenWithDraftsPosesASheetAndACycle() {
        Rig rig(*sb);
        const QString id = makeCharacter(rig);
        QVERIFY2(!id.isEmpty(), "a character");
        const QString sprite = rig.sprites.keepForAnimation(1);
        QVERIFY(!sprite.isEmpty());
        rig.characters.drawPoses();
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }), "the poses");
        rig.characters.drawSheet();
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }, 120000), "the sheet");
        QCOMPARE(rig.characters.mode(), QStringLiteral("sheet"));
        rig.animation.select(sprite);
        QVERIFY2(animate(rig), "the clip");
        QVERIFY(!rig.animation.cycle().value("id").toString().isEmpty());
        // Back to poses, so that screen shows its candidates, then the sheet.
        rig.characters.drawPoses();
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }), "the poses again");
        loadAndShowEveryScreen(rig, "with drafts");
        rig.characters.drawSheet();
        QVERIFY2(waitFor([&] { return !rig.characters.running(); }, 120000), "the sheet again");
        loadAndShowEveryScreen(rig, "with a sheet");
    }
};

QObject *makeWindowTests() { return new WindowTests; }

#include "window_tests.moc"
