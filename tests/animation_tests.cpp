// Tests for P5: the motions and their start and end frames (pure), the
// motion prompt, how the engine's own retries are read, and the commands
// `pixgen animate` and `pixgen cycle`, run through the built app against
// bin/fake-sd-cli. Every command runs in a sandbox of temporary folders, XDG
// ones included, so no test writes into the real library, characters or
// cache.

#include "catalogue.h"
#include "library.h"
#include "motion.h"
#include "prompt.h"
#include "sdcppengine.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QRandomGenerator>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <signal.h>
#include <sys/types.h>

namespace {

const QRgb magenta = qRgb(255, 0, 255);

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

QJsonObject readJson(const QString &path) { return QJsonDocument::fromJson(readFile(path)).object(); }

// --- A catalogue of small files with real checksums ----------------------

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

// An image model "ref" that draws at 128x128 (the default, with references),
// and a video model "wan" with two experts at 384x384, 33 frames. The video
// level needs `videoRamMiB` of available memory. The LoRA "wanpair" is a pair
// of files for "wan", under a licence of its own so that the sidecar can be
// told which licence came from where.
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

// --- A sandbox for the commands -------------------------------------------

struct Sandbox {
    QTemporaryDir dir;
    QMap<QString, Blob> blobs = makeBlobs();
    QProcessEnvironment env;

    // `videoRamMiB` is the video level's minFreeRamMiB; the made-up meminfo
    // says 20000 MiB are available, so the default never refuses.
    explicit Sandbox(int videoRamMiB = 100) {
        writeFile(dir.filePath("catalogue.json"), catalogueJson(blobs, videoRamMiB));
        env = QProcessEnvironment::systemEnvironment();
        for (const QString &name : env.keys())
            if (name.startsWith("FAKE_SD_CLI_") || name.startsWith("PIXGEN_") || name.startsWith("XDG_"))
                env.remove(name);
        env.insert("PIXGEN_SD_CLI", fakeEngine());
        env.insert("PIXGEN_MODELS", dir.filePath("models"));
        env.insert("LIMGEN_MODELS", dir.filePath("limgen"));
        env.insert("PIXGEN_CATALOGUE", dir.filePath("catalogue.json"));
        env.insert("PIXGEN_DOWNLOAD_BASE", "http://127.0.0.1:1"); // nothing can be downloaded
        env.insert("PIXGEN_NVIDIA_SMI", dir.filePath("nvidia-smi"));
        env.insert("PIXGEN_DRM_ROOT", dir.filePath("drm"));
        env.insert("PIXGEN_MEMINFO", dir.filePath("meminfo"));
        // Without these the commands would write into the real library,
        // characters, bench file and cache.
        env.insert("HOME", dir.filePath("home"));
        env.insert("XDG_CONFIG_HOME", dir.filePath("config"));
        env.insert("XDG_DATA_HOME", dir.filePath("data"));
        env.insert("XDG_STATE_HOME", dir.filePath("state"));
        env.insert("XDG_CACHE_HOME", dir.filePath("cache"));
        env.insert("FAKE_SD_CLI_LOG", engineLog());
        env.insert("FAKE_SD_CLI_KEEP_DIR", keptFrames());
        env.insert("FAKE_SD_CLI_STEP_SECONDS", "0.02");
        writeFile(dir.filePath("nvidia-smi"), "#!/bin/sh\necho 'Fake GPU, 8192, 1024'\n");
        QFile::setPermissions(dir.filePath("nvidia-smi"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        setAvailableMiB(20000);
        for (auto it = blobs.begin(); it != blobs.end(); ++it)
            writeFile(dir.filePath(blobPath(it.key())), it->data);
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
    QString characters() const { return dir.filePath("data/pixgen/characters"); }
    QString jobs() const { return dir.filePath("cache/pixgen"); }
    QString engineLog() const { return dir.filePath("engine.log"); }
    QString keptFrames() const { return dir.filePath("kept"); }
    QString benchFile() const { return dir.filePath("state/pixgen/bench.json"); }
    QStringList jobFolders() const { return QDir(jobs()).entryList({"job-*"}, QDir::Dirs | QDir::NoDotAndDotDot); }

    // The engine's image and video calls (not its --version or
    // --list-devices probes), as argument lists, oldest first.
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
    QList<QStringList> videoCalls() const {
        QList<QStringList> calls;
        for (const QStringList &call : imageCalls())
            if (call.contains("vid_gen"))
                calls << call;
        return calls;
    }
    static QString after(const QStringList &args, const QString &option) {
        const int i = args.indexOf(option);
        return i >= 0 && i + 1 < args.size() ? args.at(i + 1) : QString();
    }
};

struct Cli {
    int exit = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
    QString errText() const { return QString::fromUtf8(err); }
};

Cli pixgen(const QStringList &arguments, const QProcessEnvironment &env) {
    Cli run;
    QProcess process;
    process.setProcessEnvironment(env);
    process.start(qEnvironmentVariable("PIXGEN_BINARY"), arguments);
    if (!process.waitForFinished(120000)) {
        process.kill();
        process.waitForFinished();
    }
    run.exit = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    run.out = process.readAllStandardOutput();
    run.err = process.readAllStandardError();
    return run;
}

QStringList libraryIds(const Sandbox &sb) {
    QStringList ids;
    for (const LibraryEntry &e : Library(sb.library()).list())
        ids << e.id;
    ids.sort();
    return ids;
}

// Every file of the library with its checksum, to show nothing was changed.
QMap<QString, QString> libraryDigest(const Sandbox &sb) {
    QMap<QString, QString> digest;
    QDirIterator it(sb.library(), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        digest.insert(path, sha256Hex(readFile(path)));
    }
    return digest;
}

QSet<QRgb> hexSet(const QJsonValue &colours) {
    QSet<QRgb> set;
    for (const QJsonValue &v : colours.toArray())
        set.insert(QColor(v.toString()).rgb() | 0xff000000);
    return set;
}

// A sprite of `w` x `h` pixels, each its own colour, with the pixels of the
// last column transparent, so a test can tell where each one went.
QImage patterned(int w, int h) {
    QImage image(w, h, QImage::Format_ARGB32);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            image.setPixel(x, y, x == w - 1 ? qRgba(0, 0, 0, 0) : qRgb(x * 3 % 251 + 1, y * 5 % 241 + 1, (x + y) % 200 + 20));
    return image;
}

// A transparent image with an opaque rectangle `figure` of one colour.
QImage figureIn(int w, int h, const QRect &figure, QRgb colour = qRgb(10, 200, 30)) {
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    for (int y = figure.top(); y <= figure.bottom(); ++y)
        for (int x = figure.left(); x <= figure.right(); ++x)
            image.setPixel(x, y, colour);
    return image;
}

// The rectangle of pixels that are not transparent.
QRect opaqueRect(const QImage &image) {
    int left = image.width(), top = image.height(), right = -1, bottom = -1;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            if (qAlpha(image.pixel(x, y)) != 0) {
                left = std::min(left, x);
                top = std::min(top, y);
                right = std::max(right, x);
                bottom = std::max(bottom, y);
            }
    return right < 0 ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
}

// Whether `frame` shows `sprite` enlarged by `factor` at (`left`, `top`) and
// `key` everywhere else. Returns "" or what differs first.
QString checkFrame(const QImage &frame, const QImage &sprite, int factor, int left, int top, QRgb key) {
    const QRect where(left, top, sprite.width() * factor, sprite.height() * factor);
    for (int y = 0; y < frame.height(); ++y)
        for (int x = 0; x < frame.width(); ++x) {
            QRgb want = key;
            if (where.contains(x, y)) {
                const QRgb p = sprite.pixel((x - left) / factor, (y - top) / factor);
                want = qAlpha(p) == 0 ? key : p;
            }
            if ((frame.pixel(x, y) | 0xff000000) != (want | 0xff000000))
                return QStringLiteral("pixel %1,%2 is %3, expected %4")
                    .arg(x).arg(y).arg(frame.pixel(x, y), 0, 16).arg(want, 0, 16);
        }
    return {};
}

QByteArray readData(const QString &name) { return readFile(QStringLiteral(SOURCE_ROOT) + "/tests/data/" + name); }

} // namespace

class AnimationTests : public QObject {
    Q_OBJECT

    static bool haveBinary() { return !qEnvironmentVariableIsEmpty("PIXGEN_BINARY"); }

    struct Made {
        QString id;
        QJsonObject metadata;
    };
    // A 16 px sprite of seed 100 made through the app, as a user would.
    static Made makeSprite(const Sandbox &sb, const QString &description = "a knight with a lantern", int seed = 100) {
        const Cli run = pixgen({"sprite", description, "--size", "16", "--count", "1", "--seed", QString::number(seed), "--json"}, sb.env);
        if (run.exit != 0) {
            qWarning("sprite failed: %s", run.err.constData());
            return {};
        }
        const QString id = run.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        return {id, Library(sb.library()).find(id).metadata};
    }

    static LibraryEntry entry(const Sandbox &sb, const QString &id) { return Library(sb.library()).find(id); }

    // The `n`th frame of a clip entry, cut out by hand.
    static QImage clipFrame(const LibraryEntry &clip, int n) {
        const QJsonArray size = clip.metadata["frame"].toArray();
        const int w = size[0].toInt(), h = size[1].toInt(), columns = clip.metadata["columns"].toInt();
        return QImage(clip.image).copy((n % columns) * w, (n / columns) * h, w, h);
    }

    // The text of the prompt before its LoRA tags.
    static QString promptText(const QStringList &call) {
        const QString prompt = Sandbox::after(call, "--prompt");
        return prompt.left(prompt.indexOf("<lora:"));
    }

    // After a refusal: the library holds what it held, the engine was not
    // asked for a video, and no job folder is left.
    static void verifyNothingHappened(const Sandbox &sb, const QStringList &before) {
        QCOMPARE(libraryIds(sb), before);
        QCOMPARE(sb.videoCalls().size(), 0);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

private slots:
    // --- Motion: specs --------------------------------------------------------

    void motionsAreListedInTheDocumentedOrder() {
        QCOMPARE(Motion::motions(), (QStringList{"walk", "idle", "bounce", "attack"}));
        QCOMPARE(Motion::fps, 16);
        QCOMPARE(Motion::maxSpriteSide, 384);
    }

    void everyMotionAndDirectionHasItsWordsEndPickAndPlayingOrder_data() {
        QTest::addColumn<QString>("motion");
        QTest::addColumn<QString>("direction");
        QTest::addColumn<QString>("words");
        QTest::addColumn<int>("end");
        QTest::addColumn<int>("pick");
        QTest::addColumn<bool>("pingpong");
        using E = Motion::End;
        const QMap<QString, QString> views{{"front", "front view"}, {"back", "back view"}, {"left", "side view"}, {"right", "side view"}};
        const QMap<QString, QString> walks{{"front", "walking towards the viewer"},
                                           {"back", "walking away from the viewer"},
                                           {"left", "walking to the left"},
                                           {"right", "walking to the right"}};
        for (const QString &d : {"front", "back", "left", "right"}) {
            QTest::newRow(qPrintable("walk " + d)) << "walk" << d << walks[d] + ", " + views[d] + ", walking in place"
                                                   << int(E::Same) << 8 << false;
            QTest::newRow(qPrintable("idle " + d))
                << "idle" << d << "standing, idle animation, breathing, bobbing gently up and down, " + views[d]
                << int(E::Lowered) << 4 << true;
            QTest::newRow(qPrintable("bounce " + d))
                << "bounce" << d << "squashing down and bouncing, idle animation, squash and stretch, " + views[d]
                << int(E::Squashed) << 6 << true;
            QTest::newRow(qPrintable("attack " + d))
                << "attack" << d << "attacking, striking forward and returning to the stance, " + views[d] << int(E::Same)
                << 6 << false;
        }
    }
    void everyMotionAndDirectionHasItsWordsEndPickAndPlayingOrder() {
        QFETCH(QString, motion);
        QFETCH(QString, direction);
        QFETCH(QString, words);
        QFETCH(int, end);
        QFETCH(int, pick);
        QFETCH(bool, pingpong);
        const Motion::Spec spec = Motion::spec(motion, direction);
        QVERIFY(spec.isValid());
        QCOMPARE(spec.motion, motion);
        QCOMPARE(spec.words, words);
        QCOMPARE(int(spec.end), end);
        QCOMPARE(spec.pick, pick);
        QCOMPARE(spec.pingpong, pingpong);
    }

    void anUnknownMotionIsInvalidAndAnUnknownDirectionIsTakenAsFront() {
        QVERIFY(!Motion::spec("run", "front").isValid());
        QVERIFY(!Motion::spec("", "front").isValid());
        QVERIFY(!Motion::spec("Walk", "front").isValid()); // ids are lower case
        const Motion::Spec up = Motion::spec("walk", "up");
        QVERIFY(up.isValid());
        QCOMPARE(up.words, Motion::spec("walk", "front").words);
    }

    void frameCountsAreFourMoreEachTimeFromFiveToEightyOne_data() {
        QTest::addColumn<int>("frames");
        QTest::addColumn<bool>("valid");
        for (int n : {5, 9, 13, 17, 33, 49, 77, 81})
            QTest::newRow(qPrintable(QString::number(n))) << n << true;
        for (int n : {-3, 0, 1, 4, 6, 7, 8, 16, 32, 34, 80, 82, 85, 161})
            QTest::newRow(qPrintable(QString::number(n))) << n << false;
    }
    void frameCountsAreFourMoreEachTimeFromFiveToEightyOne() {
        QFETCH(int, frames);
        QFETCH(bool, valid);
        QCOMPARE(Motion::isValidFrameCount(frames), valid);
    }

    // --- Motion: frames -------------------------------------------------------

    void aSixtyFourPixelSpriteIsEnlargedSixfoldOntoExactCells() {
        const QImage sprite = patterned(64, 64);
        const Motion::Frame frame = Motion::startFrame(sprite, magenta);
        QCOMPARE(frame.factor, 6);
        QCOMPARE(frame.image.size(), QSize(384, 384));
        QCOMPARE(checkFrame(frame.image, sprite, 6, 0, 0, magenta), QString());
    }

    void aHundredPixelSpriteIsPaddedToAMultipleOfSixteenOnWholeCells() {
        const QImage sprite = patterned(100, 100);
        const Motion::Frame frame = Motion::startFrame(sprite, magenta);
        QCOMPARE(frame.factor, 3);
        QCOMPARE(frame.image.size(), QSize(304, 304)); // 300 up to the next multiple of 16
        // (304 - 300) / 2 = 2 is not a whole cell, so the sprite starts at 0.
        QCOMPARE(checkFrame(frame.image, sprite, 3, 0, 0, magenta), QString());
        QCOMPARE(frame.image.pixel(303, 303) | 0xff000000, magenta | 0xff000000);
    }

    void aNonSquareSpriteIsCentredOnWholeCells() {
        const QImage sprite = patterned(100, 40);
        const Motion::Frame frame = Motion::startFrame(sprite, magenta);
        QCOMPARE(frame.factor, 3); // from the longer side
        QCOMPARE(frame.image.size(), QSize(304, 128));
        // Vertical slack is 8 px, half of it 4, down to the cell boundary 3.
        QCOMPARE(checkFrame(frame.image, sprite, 3, 0, 3, magenta), QString());
    }

    void aSpriteLargerThanTheTargetIsNotShrunk() {
        const QImage sprite = patterned(500, 300);
        const Motion::Frame frame = Motion::startFrame(sprite, magenta);
        QCOMPARE(frame.factor, 1);
        QCOMPARE(frame.image.size(), QSize(512, 304));
        QCOMPARE(checkFrame(frame.image, sprite, 1, 6, 2, magenta), QString());
    }

    void theTargetIsTheLongerSidesBudget() {
        const QImage sprite = patterned(64, 64);
        QCOMPARE(Motion::startFrame(sprite, magenta, 128).factor, 2);
        QCOMPARE(Motion::startFrame(sprite, magenta, 128).image.size(), QSize(128, 128));
        QCOMPARE(Motion::startFrame(sprite, magenta, 64).factor, 1);
        QCOMPARE(Motion::startFrame(sprite, magenta, 63).factor, 1); // never below 1
    }

    void everyFrameSideIsAMultipleOfSixteenAndTheSpriteSitsOnWholeCells_data() {
        QTest::addColumn<int>("w");
        QTest::addColumn<int>("h");
        for (const QSize &size : {QSize(1, 1), QSize(3, 3), QSize(17, 23), QSize(23, 17), QSize(48, 31), QSize(65, 64), QSize(127, 5),
                                  QSize(383, 100), QSize(384, 384), QSize(385, 50)})
            QTest::newRow(qPrintable(QString("%1x%2").arg(size.width()).arg(size.height()))) << size.width() << size.height();
    }
    void everyFrameSideIsAMultipleOfSixteenAndTheSpriteSitsOnWholeCells() {
        QFETCH(int, w);
        QFETCH(int, h);
        QImage sprite(w, h, QImage::Format_ARGB32);
        sprite.fill(qRgb(10, 200, 30)); // opaque and unlike the key, so the figure's box is found
        const Motion::Frame frame = Motion::startFrame(sprite, magenta);
        QCOMPARE(frame.factor, std::max(1, 384 / std::max(w, h)));
        QCOMPARE(frame.image.width() % 16, 0);
        QCOMPARE(frame.image.height() % 16, 0);
        QVERIFY(frame.image.width() >= w * frame.factor && frame.image.width() < w * frame.factor + 16);
        QVERIFY(frame.image.height() >= h * frame.factor && frame.image.height() < h * frame.factor + 16);
        int left = frame.image.width(), top = frame.image.height(), right = -1, bottom = -1;
        for (int y = 0; y < frame.image.height(); ++y)
            for (int x = 0; x < frame.image.width(); ++x)
                if ((frame.image.pixel(x, y) & 0xffffff) != (magenta & 0xffffff)) {
                    left = std::min(left, x);
                    top = std::min(top, y);
                    right = std::max(right, x);
                    bottom = std::max(bottom, y);
                }
        QCOMPARE(left % frame.factor, 0);
        QCOMPARE(top % frame.factor, 0);
        QCOMPARE(right - left + 1, w * frame.factor);
        QCOMPARE(bottom - top + 1, h * frame.factor);
        // Centred to within a cell.
        QVERIFY(std::abs((frame.image.width() - (right + 1)) - left) <= frame.factor);
        QVERIFY(std::abs((frame.image.height() - (bottom + 1)) - top) <= frame.factor);
    }

    void theBackgroundIsTheKeyColourWhateverItIs() {
        const QImage sprite = patterned(16, 16);
        const QRgb green = qRgb(0, 255, 0);
        const Motion::Frame frame = Motion::startFrame(sprite, green);
        QCOMPARE(checkFrame(frame.image, sprite, 24, 0, 0, green), QString());
    }

    void aNullSpriteMakesNoFrame() {
        QVERIFY(Motion::startFrame(QImage(), magenta).image.isNull());
        QVERIFY(Motion::endFrame(QImage(), magenta, Motion::End::Lowered).image.isNull());
    }

    void aLoweredFigureMovesDownOneRowAndTheTopRowIsEmpty() {
        // Rows 1 to 4 of 6 and columns 2 to 5 of 8 are the figure.
        const QImage sprite = patterned(8, 6);
        QImage framed(8, 6, QImage::Format_ARGB32);
        framed.fill(Qt::transparent);
        for (int y = 1; y <= 4; ++y)
            for (int x = 2; x <= 5; ++x)
                framed.setPixel(x, y, sprite.pixel(x, y));
        const QImage lowered = Motion::endSprite(framed, Motion::End::Lowered);
        QCOMPARE(lowered.size(), framed.size());
        QCOMPARE(opaqueRect(lowered), QRect(QPoint(2, 2), QPoint(5, 5)));
        for (int y = 2; y <= 5; ++y)
            for (int x = 2; x <= 5; ++x)
                QCOMPARE(lowered.pixel(x, y), framed.pixel(x, y - 1));
    }

    void aFigureOnTheBottomRowIsRaisedInsteadOfLowered() {
        const QImage sprite = figureIn(8, 6, QRect(QPoint(2, 2), QPoint(5, 5))); // touches the bottom
        const QImage moved = Motion::endSprite(sprite, Motion::End::Lowered);
        QCOMPARE(moved.size(), sprite.size());
        QCOMPARE(opaqueRect(moved), QRect(QPoint(2, 1), QPoint(5, 4))); // nothing is lost off the bottom
        // A figure of full height is raised by one too, losing nothing but a row of transparency.
        const QImage full = Motion::endSprite(patterned(8, 6), Motion::End::Lowered);
        for (int x = 0; x < 7; ++x)
            QCOMPARE(qAlpha(full.pixel(x, 5)), 0);
        QCOMPARE(qAlpha(full.pixel(0, 4)), 255);
    }

    void aSquashedFigureIsShorterOnTheSameGroundAndWiderWithinItsRoom() {
        // Figure of 8 x 8 at columns 4..11, rows 4..11 of a 16 x 16 sprite:
        // 9 wide, 7 tall, feet still on row 11.
        const QImage sprite = figureIn(16, 16, QRect(QPoint(4, 4), QPoint(11, 11)));
        const QImage squashed = Motion::endSprite(sprite, Motion::End::Squashed);
        QCOMPARE(squashed.size(), sprite.size());
        const QRect box = opaqueRect(squashed);
        QCOMPARE(box.bottom(), 11);
        QCOMPARE(box.height(), 7);
        QCOMPARE(box.width(), 9);
        // Nothing but the figure's colour, no gaps.
        for (int y = box.top(); y <= box.bottom(); ++y)
            for (int x = box.left(); x <= box.right(); ++x)
                QCOMPARE(squashed.pixel(x, y), qRgb(10, 200, 30));
    }

    void aSquashedFigureDoesNotWidenPastTheEdgeOfItsSprite_data() {
        QTest::addColumn<QRect>("figure");
        QTest::addColumn<int>("width");
        // A figure 16 wide in a sprite 20 wide: room is the smaller margin.
        QTest::newRow("on the left edge") << QRect(QPoint(0, 2), QPoint(15, 17)) << 16;
        QTest::newRow("on the right edge") << QRect(QPoint(4, 2), QPoint(19, 17)) << 16;
        QTest::newRow("one pixel left, three right") << QRect(QPoint(1, 2), QPoint(16, 17)) << 18;
        QTest::newRow("one pixel each side, exactly enough") << QRect(QPoint(1, 2), QPoint(18, 17)) << 20;
        QTest::newRow("one pixel left, none right") << QRect(QPoint(1, 2), QPoint(19, 17)) << 19;
    }
    void aSquashedFigureDoesNotWidenPastTheEdgeOfItsSprite() {
        QFETCH(QRect, figure);
        QFETCH(int, width);
        const QImage squashed = Motion::endSprite(figureIn(20, 20, figure), Motion::End::Squashed);
        QCOMPARE(squashed.size(), QSize(20, 20));
        const QRect box = opaqueRect(squashed);
        QCOMPARE(box.width(), width);
        QCOMPARE(box.bottom(), figure.bottom()); // the same ground
        QCOMPARE(box.height(), int(std::lround(figure.height() * 0.875)));
        QVERIFY(box.left() >= 0 && box.right() <= 19);
    }

    void squashingAFigureThatFillsItsSpriteOnlyShortensIt() {
        QImage sprite(16, 16, QImage::Format_ARGB32);
        sprite.fill(qRgb(10, 200, 30));
        for (int y = 14; y < 16; ++y) // the feet
            for (int x = 0; x < 16; ++x)
                sprite.setPixel(x, y, qRgb(200, 10, 10));
        const QImage squashed = Motion::endSprite(sprite, Motion::End::Squashed);
        QCOMPARE(squashed.size(), sprite.size());
        QCOMPARE(opaqueRect(squashed), QRect(QPoint(0, 2), QPoint(15, 15)));
        for (int x = 0; x < 16; ++x)
            QCOMPARE(squashed.pixel(x, 15), qRgb(200, 10, 10));
    }

    void aSpriteWithNothingInItIsLeftAlone() {
        QImage empty(8, 8, QImage::Format_ARGB32);
        empty.fill(Qt::transparent);
        for (Motion::End end : {Motion::End::Lowered, Motion::End::Squashed})
            QCOMPARE(Motion::endSprite(empty, end), empty);
    }

    void theSameEndIsTheSpriteItself() {
        const QImage sprite = patterned(12, 9);
        QCOMPARE(Motion::endSprite(sprite, Motion::End::Same), sprite);
    }

    void endFramesAreStartFramesOfTheEndSprite_data() {
        QTest::addColumn<int>("end");
        QTest::newRow("same") << int(Motion::End::Same);
        QTest::newRow("lowered") << int(Motion::End::Lowered);
        QTest::newRow("squashed") << int(Motion::End::Squashed);
    }
    void endFramesAreStartFramesOfTheEndSprite() {
        QFETCH(int, end);
        const QImage sprite = figureIn(40, 40, QRect(QPoint(8, 6), QPoint(30, 33)));
        const Motion::End kind = Motion::End(end);
        const Motion::Frame start = Motion::startFrame(sprite, magenta);
        const Motion::Frame last = Motion::endFrame(sprite, magenta, kind);
        const Motion::Frame expected = Motion::startFrame(Motion::endSprite(sprite, kind), magenta);
        QCOMPARE(last.factor, start.factor); // the same cells, so the model sees the same grid
        QCOMPARE(last.image.size(), start.image.size());
        QCOMPARE(last.image, expected.image);
        // The clip loops on a Same end, and moves between two frames otherwise.
        QCOMPARE(last.image == start.image, kind == Motion::End::Same);
    }

    // --- Prompt ---------------------------------------------------------------

    void theMotionPromptIsDescriptionMotionWordsThenTheFixedTail() {
        QCOMPARE(Prompt::motion("a knight with a lantern", "walking to the left, side view, walking in place"),
                 QStringLiteral("a knight with a lantern walking to the left, side view, walking in place, pixel art, flat "
                                "solid magenta background, fixed camera"));
        QCOMPARE(Prompt::motion("a slime", "bouncing", Prompt::Background::Green),
                 QStringLiteral("a slime bouncing, pixel art, flat solid green background, fixed camera"));
    }

    void theMotionPromptCleansTheDescriptionAndTrimsTheWords() {
        QCOMPARE(Prompt::motion("  a  knight,\n with a lantern. ", "  waving  "),
                 QStringLiteral("a knight, with a lantern waving, pixel art, flat solid magenta background, fixed camera"));
    }

    void theBackgroundColourMatchesTheBackgroundAsked() {
        QCOMPARE(Prompt::backgroundColour(Prompt::Background::Magenta), qRgb(255, 0, 255));
        QCOMPARE(Prompt::backgroundColour(Prompt::Background::Green), qRgb(0, 255, 0));
    }

    // --- How the engine's own retries are read --------------------------------

    void aDecodeThatRetriedItselfAndSavedEveryFrameIsNotAnError() {
        const QString log = QString::fromUtf8(readData("sd-cli-wan-decode-retry.log"));
        QVERIFY2(log.contains("[E] vae decode compute failed"), "the fixture must hold the errors the engine logged");
        QVERIFY(log.contains("; retrying with "));
        QCOMPARE(SdCppEngine::classify(0, QProcess::NormalExit, log).kind, EngineError::None);
    }

    void anErrorAfterTheRetryIsAnErrorAndNamesOnlyWhatFollowedIt() {
        const QString log = QString::fromUtf8(readData("sd-cli-wan-decode-retry.log")) + "[E] disk full --- main.cpp:501\n";
        const EngineError error = SdCppEngine::classify(0, QProcess::NormalExit, log);
        QVERIFY(error.kind != EngineError::None);
        QVERIFY2(error.detail.contains("disk full"), qPrintable(error.detail));
        // What the engine recovered from is not listed as the failure.
        QVERIFY2(!error.detail.contains("vae decode compute failed"), qPrintable(error.detail));
    }

    void theSameFailuresWithoutTheRetryLineAreOutOfMemory() {
        QStringList kept;
        for (const QString &line : QString::fromUtf8(readData("sd-cli-wan-decode-retry.log")).split('\n'))
            if (!line.contains("retrying with"))
                kept << line;
        const QString log = kept.join('\n');
        QVERIFY(log.contains("[E] vae decode compute failed"));
        QCOMPARE(SdCppEngine::classify(1, QProcess::NormalExit, log).kind, EngineError::OutOfMemory);
        // Exit 0 does not hide the errors when nothing says the engine recovered.
        QCOMPARE(SdCppEngine::classify(0, QProcess::NormalExit, log).kind, EngineError::OutOfMemory);
    }

    void aRetryThatFailsToo_isStillOutOfMemoryFromWhatCameBefore() {
        // Everything up to and including the retry line, then a failure that
        // says nothing about memory: the whole output is read to name it.
        QString log;
        for (const QString &line : QString::fromUtf8(readData("sd-cli-wan-decode-retry.log")).split('\n')) {
            log += line + "\n";
            if (line.contains("retrying with"))
                break;
        }
        QVERIFY(log.contains("cannot make enough memory available"));
        // A failed exit with nothing logged after the retry: the whole output
        // names it.
        QCOMPARE(SdCppEngine::classify(1, QProcess::NormalExit, log).kind, EngineError::OutOfMemory);
        // An error line after the retry speaks for itself: memory when it
        // says so again, a plain failure (not the earlier memory) when not.
        QCOMPARE(SdCppEngine::classify(1, QProcess::NormalExit,
                                       log + "[W] execution engine cannot make enough memory available on Vulkan0 --- "
                                             "e.cpp:944\n[E] generate failed --- main.cpp:1001\n")
                     .kind,
                 EngineError::OutOfMemory);
        QCOMPARE(SdCppEngine::classify(1, QProcess::NormalExit, log + "[E] cannot write the frame: disk full --- m.cpp:1\n")
                     .kind,
                 EngineError::Failed);
        // A crash after the retry, with nothing more logged, is the same.
        QCOMPARE(SdCppEngine::classify(6, QProcess::CrashExit, log).kind, EngineError::OutOfMemory);
        // A crash once it was saving frames: the retry had worked, and the
        // memory trouble before it is not the cause.
        QCOMPARE(SdCppEngine::classify(6, QProcess::CrashExit,
                                       log + "[I] save result image 0 to '/tmp/pixgen-job/frame-000.png' (success)\n")
                     .kind,
                 EngineError::Failed);
    }

    void aFailureAfterTheRetryNamesItselfNotTheEarlierErrors() {
        const QString log = "[E] decode went wrong --- a.cpp:1\n[W] VAE decode failed; retrying with tiles --- b.cpp:2\n"
                            "[E] generate failed --- main.cpp:1001\n";
        const EngineError error = SdCppEngine::classify(1, QProcess::NormalExit, log);
        QCOMPARE(error.kind, EngineError::Failed);
        QVERIFY2(error.detail.contains("generate failed"), qPrintable(error.detail));
        QVERIFY2(!error.detail.contains("decode went wrong"), qPrintable(error.detail));
    }

    void onlyTheOutputAfterTheLastRetryDecidesWhetherAnExitZeroRunWorked() {
        const QString first = "[E] decode went wrong --- a.cpp:1\n[W] VAE decode failed; retrying with spatial tiling --- b.cpp:2\n";
        const QString second = "[E] decode went wrong again --- a.cpp:1\n[W] VAE decode failed; retrying with smaller tiles --- b.cpp:2\n";
        QCOMPARE(SdCppEngine::classify(0, QProcess::NormalExit, first + second + "[I] 33/33 images saved\n").kind, EngineError::None);
        QCOMPARE(SdCppEngine::classify(0, QProcess::NormalExit, first + second + "[E] third failure\n").kind, EngineError::Failed);
    }

    void onlyAWarningLineCountsAsARetry() {
        // An error that merely mentions retrying is not the engine recovering.
        const QString log = "[E] cannot go on; retrying with nothing --- a.cpp:1\n[I] 1/1 images saved\n";
        QCOMPARE(SdCppEngine::classify(0, QProcess::NormalExit, log).kind, EngineError::Failed);
    }

    // --- animate: the clip ----------------------------------------------------

    void animateFilesAClipOfThirtyThreeFramesInRowsOfEleven() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QVERIFY(!sprite.id.isEmpty());
        const Cli run = pixgen({"animate", sprite.id, "--seed", "7", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        QCOMPARE(json["clip"].toObject()["frames"].toInt(), 33);
        const LibraryEntry clip = entry(sb, json["clip"].toObject()["id"].toString());
        QVERIFY(clip.isValid());
        QCOMPARE(clip.kind(), QStringLiteral("clip"));
        QCOMPARE(clip.image, json["clip"].toObject()["path"].toString());

        const QJsonObject m = clip.metadata;
        QCOMPARE(m["frames"].toInt(), 33);
        QCOMPARE(m["columns"].toInt(), 11);
        QCOMPARE(m["fps"].toInt(), 16);
        QCOMPARE(m["seed"].toDouble(), 7.0);
        QCOMPARE(m["factor"].toInt(), 24); // 16 px up to 384
        QCOMPARE(m["frame"].toArray(), (QJsonArray{384, 384}));
        QCOMPARE(m["size"].toArray(), (QJsonArray{11 * 384, 3 * 384}));
        QCOMPARE(m["steps"].toArray(), (QJsonArray{4, 4})); // high noise, low noise
        QCOMPARE(m["references"].toArray(), (QJsonArray{QJsonObject{{"library", sprite.id}}}));
        QCOMPARE(m["background"].toString(), QStringLiteral("magenta"));
        QCOMPARE(m["model"].toObject()["id"].toString(), QStringLiteral("wan"));
        const QJsonObject motion = m["motion"].toObject();
        QCOMPARE(motion["motion"].toString(), QStringLiteral("walk"));
        QCOMPARE(motion["direction"].toString(), QStringLiteral("front"));
        QCOMPARE(motion["end"].toString(), QStringLiteral("same"));
        QCOMPARE(motion["pingpong"].toBool(), false);
        QCOMPARE(motion["pick"].toInt(), 8);
        QCOMPARE(motion["words"].toString(), Motion::spec("walk", "front").words);
        QCOMPARE(m["prompt"].toString(), Prompt::motion(sprite.metadata["description"].toString(), motion["words"].toString()));
        // The recipe its cycles are finished with has the clip's cell.
        QCOMPARE(m["finish"].toObject()["grid"].toObject()["cell"].toInt(), 24);

        // The image is the frames as the engine drew them: 33 cells of 384 x
        // 384, on the key colour, the body changing shade every four frames.
        const QImage sheet(clip.image);
        QCOMPARE(sheet.size(), QSize(11 * 384, 3 * 384));
        const QImage first = clipFrame(clip, 0);
        QCOMPARE(first.pixel(0, 0) & 0xffffff, magenta & 0xffffff);
        QVERIFY(first != clipFrame(clip, 4));
        QCOMPARE(clipFrame(clip, 0), clipFrame(clip, 3));
        QCOMPARE(clipFrame(clip, 0), clipFrame(clip, 8));
        QCOMPARE(clipFrame(clip, 4), clipFrame(clip, 12));
        QCOMPARE(clipFrame(clip, 32), clipFrame(clip, 0)); // 32 / 4 = 8, even
        // Frames 11 and 15 open and sit in the second row: the order is row by row.
        QCOMPARE(clipFrame(clip, 11), clipFrame(clip, 3)); // 11 / 4 = 2 and 3 / 4 = 0, both even
        QCOMPARE(clipFrame(clip, 15), clipFrame(clip, 4)); // 15 / 4 = 3 and 4 / 4 = 1, both odd
    }

    void theClipRecordsTheLicencesAndTheLoraPairOfTheVideoModel() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject m = entry(sb, run.json()["clip"].toObject()["id"].toString()).metadata;

        QMap<QString, QJsonObject> byExpert;
        for (const QJsonValue &v : m["loras"].toArray())
            byExpert.insert(v.toObject()["expert"].toString(), v.toObject());
        QCOMPARE(byExpert.size(), 2);
        QCOMPARE(byExpert["low"]["file"].toString(), QStringLiteral("wan-lx-low.safetensors"));
        QCOMPARE(byExpert["high"]["file"].toString(), QStringLiteral("wan-lx-high.safetensors"));
        QCOMPARE(byExpert["low"]["sha256"].toString(), sha256Hex(sb.blobs["lxlow"].data));
        QCOMPARE(byExpert["high"]["sha256"].toString(), sha256Hex(sb.blobs["lxhigh"].data));
        for (const QJsonObject &lora : byExpert) {
            QCOMPARE(lora["id"].toString(), QStringLiteral("wanpair"));
            QCOMPARE(lora["strength"].toDouble(), 1.0);
            QCOMPARE(lora["licence"].toObject()["id"].toString(), QStringLiteral("Pair-Test-1.0"));
        }

        // One licence for the model and one for the pair, not one per file,
        // and none from the image model or its LoRA.
        QStringList licences;
        for (const QJsonValue &v : m["licences"].toArray())
            licences << v.toObject()["for"].toString() + ":" + v.toObject()["id"].toString() + ":" +
                            v.toObject()["licence"].toObject()["id"].toString() + ":" +
                            v.toObject()["licence"].toObject()["class"].toString();
        licences.sort();
        QCOMPARE(licences, (QStringList{"lora:wanpair:Pair-Test-1.0:sellable", "model:wan:Apache-2.0:sellable"}));
        QCOMPARE(run.json()["licences"], m["licences"]);
    }

    void theClipsCycleIsEightFramesFromTheLoopOfEightAndPlaysForward() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        const LibraryEntry clip = entry(sb, json["clip"].toObject()["id"].toString());
        const LibraryEntry cycle = entry(sb, json["cycle"].toObject()["id"].toString());
        QVERIFY(cycle.isValid());
        QCOMPARE(cycle.kind(), QStringLiteral("cycle"));
        QCOMPARE(cycle.image, json["cycle"].toObject()["path"].toString());

        const QJsonObject m = cycle.metadata;
        QCOMPARE(m["source"].toString(), clip.id);
        const QJsonObject c = m["cycle"].toObject();
        QCOMPARE(c["period"].toInt(), 8);
        QCOMPARE(c["found"].toBool(), true);
        QCOMPARE(c["start"].toInt(), 0);
        QCOMPARE(c["pingpong"].toBool(), false);
        QCOMPARE(c["frames"].toArray().size(), 8);
        QVERIFY(c["score"].isDouble());
        // The kept frames are spread over one loop, in order, none twice.
        int previous = -1;
        for (const QJsonValue &v : c["frames"].toArray()) {
            QVERIFY(v.toInt() > previous);
            QVERIFY(v.toInt() < 8);
            previous = v.toInt();
        }
        QCOMPARE(json["cycle"].toObject()["frames"].toArray(), c["frames"].toArray());

        // One row of sprites the size of the source sprite.
        const QJsonArray size = sprite.metadata["size"].toArray();
        QCOMPARE(m["frame"].toArray(), size);
        const QImage image(cycle.image);
        QCOMPARE(image.size(), QSize(8 * size[0].toInt(), size[1].toInt()));
        QCOMPARE(m["size"].toArray(), (QJsonArray{image.width(), image.height()}));

        // The atlas: eight frames of 1000 * 8 / 16 / 8 ms, one forward tag named after the motion.
        const QJsonArray frames = m["atlas"].toObject()["frames"].toArray();
        QCOMPARE(frames.size(), 8);
        for (int i = 0; i < 8; ++i) {
            QCOMPARE(frames[i].toObject()["duration"].toInt(), 63); // 62.5 rounded
            QCOMPARE(frames[i].toObject()["frame"].toObject()["x"].toInt(), i * size[0].toInt());
            QCOMPARE(frames[i].toObject()["frame"].toObject()["w"].toInt(), size[0].toInt());
        }
        const QJsonArray tags = m["atlas"].toObject()["meta"].toObject()["frameTags"].toArray();
        QCOMPARE(tags.size(), 1);
        QCOMPARE(tags[0].toObject()["name"].toString(), QStringLiteral("walk"));
        QCOMPARE(tags[0].toObject()["from"].toInt(), 0);
        QCOMPARE(tags[0].toObject()["to"].toInt(), 7);
        QCOMPARE(tags[0].toObject()["direction"].toString(), QStringLiteral("forward"));

        // Finished with the sprite's palette, and said so in the sidecar.
        QCOMPARE(m["palette"].toObject()["source"].toString(), QStringLiteral("given"));
        QCOMPARE(hexSet(m["palette"].toObject()["colors"]), hexSet(sprite.metadata["palette"].toObject()["colors"]));
        QVERIFY(m["flicker"].toObject().contains("before") && m["flicker"].toObject().contains("after"));
        QVERIFY(m.contains("grid") && m.contains("key"));
        QCOMPARE(m["motion"], clip.metadata["motion"]);
        QCOMPARE(m["licences"], clip.metadata["licences"]);
        QVERIFY(!m.contains("columns"));
        QVERIFY(!m.contains("frames")); // the clip's count would mislead
        // Every opaque pixel of every kept frame is one of the sprite's colours.
        const QSet<QRgb> allowed = hexSet(sprite.metadata["palette"].toObject()["colors"]);
        const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
        int opaque = 0;
        for (int y = 0; y < argb.height(); ++y)
            for (int x = 0; x < argb.width(); ++x) {
                const QRgb p = argb.pixel(x, y);
                if (qAlpha(p) == 0)
                    continue;
                ++opaque;
                QVERIFY2(allowed.contains(p | 0xff000000), qPrintable(QString::number(p, 16)));
            }
        QVERIFY2(opaque > 0, "the cycle is empty");
    }

    void anIdleCycleIsFourFramesPlayedForwardAndBack() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--motion", "idle", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        const LibraryEntry clip = entry(sb, json["clip"].toObject()["id"].toString());
        const QJsonObject cycle = entry(sb, json["cycle"].toObject()["id"].toString()).metadata;
        QCOMPARE(clip.metadata["motion"].toObject()["end"].toString(), QStringLiteral("lowered"));
        QCOMPARE(clip.metadata["motion"].toObject()["pingpong"].toBool(), true);
        QCOMPARE(clip.metadata["motion"].toObject()["pick"].toInt(), 4);
        QCOMPARE(cycle["cycle"].toObject()["frames"].toArray().size(), 4);
        QCOMPARE(cycle["cycle"].toObject()["pingpong"].toBool(), true);
        const QJsonArray frames = cycle["atlas"].toObject()["frames"].toArray();
        QCOMPARE(frames.size(), 4);
        QCOMPARE(frames[0].toObject()["duration"].toInt(), 125); // 1000 * 8 / 16 / 4
        const QJsonObject tag = cycle["atlas"].toObject()["meta"].toObject()["frameTags"].toArray()[0].toObject();
        QCOMPARE(tag["name"].toString(), QStringLiteral("idle"));
        QCOMPARE(tag["direction"].toString(), QStringLiteral("pingpong"));
        QCOMPARE(tag["to"].toInt(), 3);
    }

    // --- animate: what the engine is asked ------------------------------------

    void theEngineIsAskedForAVideoWithTheDocumentedOptions() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--seed", "7", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(sb.videoCalls().size(), 1);
        const QStringList call = sb.videoCalls().first();
        QCOMPARE(Sandbox::after(call, "-M"), QStringLiteral("vid_gen"));
        QCOMPARE(Sandbox::after(call, "--video-frames"), QStringLiteral("33"));
        QCOMPARE(Sandbox::after(call, "--width"), QStringLiteral("384"));
        QCOMPARE(Sandbox::after(call, "--height"), QStringLiteral("384"));
        QCOMPARE(Sandbox::after(call, "--seed"), QStringLiteral("7"));
        QCOMPARE(Sandbox::after(call, "--steps"), QStringLiteral("4"));
        QCOMPARE(Sandbox::after(call, "--cfg-scale"), QStringLiteral("1"));
        QCOMPARE(Sandbox::after(call, "--sampling-method"), QStringLiteral("euler"));
        QCOMPARE(Sandbox::after(call, "--high-noise-steps"), QStringLiteral("4"));
        QCOMPARE(Sandbox::after(call, "--high-noise-cfg-scale"), QStringLiteral("1"));
        QCOMPARE(Sandbox::after(call, "--high-noise-sampling-method"), QStringLiteral("euler"));
        QCOMPARE(Sandbox::after(call, "--flow-shift"), QStringLiteral("3"));
        QVERIFY(call.contains("--vae-tiling"));
        QVERIFY(call.contains("--temporal-tiling"));
        QCOMPARE(Sandbox::after(call, "--diffusion-model"), sb.dir.filePath(sb.blobPath("vlow")));
        QCOMPARE(Sandbox::after(call, "--high-noise-diffusion-model"), sb.dir.filePath(sb.blobPath("vhigh")));
        QCOMPARE(Sandbox::after(call, "--t5xxl"), sb.dir.filePath(sb.blobPath("t5")));
        QCOMPARE(Sandbox::after(call, "--vae"), sb.dir.filePath(sb.blobPath("wvae")));
        QCOMPARE(Sandbox::after(call, "--lora-model-dir"), sb.dir.filePath("models/loras"));

        // One LoRA tag for each expert, the high-noise one marked.
        const QString prompt = Sandbox::after(call, "--prompt");
        QVERIFY2(prompt.contains("<lora:wan-lx-low:1>"), qPrintable(prompt));
        QVERIFY2(prompt.contains("<lora:|high_noise|wan-lx-high:1>"), qPrintable(prompt));
        QCOMPARE(prompt.count("<lora:"), 2);
        QVERIFY(!prompt.contains("<lora:pix")); // the image model's LoRA is not used
        QVERIFY(!prompt.contains("PXART")); // nor its trigger word
        QCOMPARE(promptText(call), Prompt::motion(sprite.metadata["description"].toString(), Motion::spec("walk", "front").words));

        // The images are in the job's folder, which is gone afterwards.
        const QString init = Sandbox::after(call, "--init-img"), end = Sandbox::after(call, "--end-img");
        QVERIFY(!init.isEmpty() && !end.isEmpty() && init != end);
        QVERIFY2(init.startsWith(sb.jobs() + "/job-"), qPrintable(init));
        QVERIFY2(end.startsWith(sb.jobs() + "/job-"), qPrintable(end));
        QVERIFY2(Sandbox::after(call, "--output").startsWith(sb.jobs() + "/job-"), qPrintable(Sandbox::after(call, "--output")));
        QCOMPARE(sb.jobFolders(), QStringList());
        QVERIFY(!QFileInfo::exists(init));
        QVERIFY(!QFileInfo::exists(end));
    }

    void aWalkStartsAndEndsOnTheSameFrameAndAnIdleEndsOneSpritePixelAway() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QVERIFY2(pixgen({"animate", sprite.id}, sb.env).exit == 0, "walk");
        QVERIFY2(pixgen({"animate", sprite.id, "--motion", "idle"}, sb.env).exit == 0, "idle");
        QVERIFY2(pixgen({"animate", sprite.id, "--motion", "bounce"}, sb.env).exit == 0, "bounce");
        const QString kept = sb.keptFrames();
        const QByteArray walkStart = readFile(kept + "/1-init.png"), walkEnd = readFile(kept + "/1-end.png");
        QVERIFY(!walkStart.isEmpty());
        QCOMPARE(walkEnd, walkStart);

        const QImage sourceSprite = QImage(entry(sb, sprite.id).image).convertToFormat(QImage::Format_ARGB32);
        const QImage idleStart(kept + "/2-init.png"), idleEnd(kept + "/2-end.png");
        QCOMPARE(readFile(kept + "/2-init.png"), walkStart); // the start frame does not depend on the motion
        QVERIFY(idleStart != idleEnd);
        QCOMPARE(idleStart.size(), QSize(384, 384));
        QCOMPARE(idleEnd.size(), QSize(384, 384));
        QCOMPARE(idleStart.convertToFormat(QImage::Format_RGB32), Motion::startFrame(sourceSprite, magenta).image);
        QCOMPARE(idleEnd.convertToFormat(QImage::Format_RGB32), Motion::endFrame(sourceSprite, magenta, Motion::End::Lowered).image);
        // One sprite pixel (24 px) away, down, or up when the figure stands on the bottom row.
        const QRect box = opaqueRect(sourceSprite);
        const int shift = box.bottom() + 1 < sourceSprite.height() ? 24 : -24;
        bool moved = false;
        for (int y = 0; y < 384 && !moved; ++y)
            if (y + shift >= 0 && y + shift < 384 &&
                std::memcmp(idleStart.constScanLine(y), idleStart.constScanLine(0), idleStart.bytesPerLine()) != 0)
                moved = std::memcmp(idleStart.constScanLine(y), idleEnd.constScanLine(y + shift), idleStart.bytesPerLine()) == 0;
        QVERIFY(moved);

        const QImage bounceEnd(kept + "/3-end.png");
        QCOMPARE(bounceEnd.convertToFormat(QImage::Format_RGB32), Motion::endFrame(sourceSprite, magenta, Motion::End::Squashed).image);
        QVERIFY(bounceEnd != QImage(kept + "/3-init.png"));
    }

    void wordsReplaceTheMotionWordsInThePrompt() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--words", "  waving   the left hand ", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QString text = promptText(sb.videoCalls().first());
        QCOMPARE(text, Prompt::motion(sprite.metadata["description"].toString(), "waving the left hand"));
        QVERIFY(!text.contains("walking"));
        const QJsonObject motion = entry(sb, run.json()["clip"].toObject()["id"].toString()).metadata["motion"].toObject();
        QCOMPARE(motion["words"].toString(), QStringLiteral("waving the left hand"));
        QCOMPARE(motion["motion"].toString(), QStringLiteral("walk")); // still the walk's end, pick and order
        QCOMPARE(motion["pick"].toInt(), 8);
    }

    void directionOverridesWhatTheSpriteFaces() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--direction", "left", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QString prompt = Sandbox::after(sb.videoCalls().first(), "--prompt");
        QVERIFY2(prompt.contains("walking to the left, side view"), qPrintable(prompt));
        QVERIFY(!prompt.contains("towards the viewer"));
        QCOMPARE(entry(sb, run.json()["clip"].toObject()["id"].toString()).metadata["motion"].toObject()["direction"].toString(),
                 QStringLiteral("left"));
    }

    void aPoseSpriteIsAnimatedFacingItsPoseUnlessToldOtherwiseAndTakesTheCharactersLook() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QVERIFY2(pixgen({"character", "new", sprite.id, "--name", "sir-lantern", "--description", "a paladin with a lantern"}, sb.env).exit == 0,
                 "character new");
        const Cli pose = pixgen({"pose", "sir-lantern", "--direction", "right", "--pose", "walk", "--count", "1", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(pose.exit == 0, pose.err.constData());
        const QString poseId = pose.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        QCOMPARE(entry(sb, poseId).metadata["character"].toString(), QStringLiteral("sir-lantern"));

        // The character's description is changed after the sprite was made:
        // the clip must follow the character, not the sprite.
        const QString file = sb.characters() + "/sir-lantern.json";
        QJsonObject character = readJson(file);
        character["description"] = "a knight of the edited order";
        QVERIFY(writeFile(file, QJsonDocument(character).toJson()));

        const Cli run = pixgen({"animate", poseId, "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QVERIFY2(promptText(sb.videoCalls().first()).startsWith("a knight of the edited order walking to the right, side view"),
                 qPrintable(promptText(sb.videoCalls().first())));
        const LibraryEntry clip = entry(sb, run.json()["clip"].toObject()["id"].toString());
        QCOMPARE(clip.metadata["motion"].toObject()["direction"].toString(), QStringLiteral("right"));
        QCOMPARE(clip.metadata["references"].toArray(), (QJsonArray{QJsonObject{{"library", poseId}}}));
        // The cycle uses the character's palette, locked.
        const QJsonObject cycle = entry(sb, run.json()["cycle"].toObject()["id"].toString()).metadata;
        QCOMPARE(cycle["palette"].toObject()["source"].toString(), QStringLiteral("given"));
        QCOMPARE(hexSet(cycle["palette"].toObject()["colors"]), hexSet(character["palette"]));
        // A walk pose is a mid-stride sprite: nothing to say about it.
        QVERIFY(!run.json().contains("note"));

        // --direction wins over the pose's.
        const Cli other = pixgen({"animate", poseId, "--direction", "back", "--json"}, sb.env);
        QVERIFY2(other.exit == 0, other.err.constData());
        QVERIFY(Sandbox::after(sb.videoCalls().last(), "--prompt").contains("walking away from the viewer, back view"));
    }

    void aSpriteOfAMissingCharacterIsRefusedAndNothingRuns() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QVERIFY2(pixgen({"character", "new", sprite.id, "--name", "sir-lantern"}, sb.env).exit == 0, "character new");
        const Cli pose = pixgen({"pose", "sir-lantern", "--count", "1", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(pose.exit == 0, pose.err.constData());
        const QString poseId = pose.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        QVERIFY(QFile::remove(sb.characters() + "/sir-lantern.json"));
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen({"animate", poseId}, sb.env);
        QCOMPARE(run.exit, 1);
        QVERIFY2(run.errText().contains("sir-lantern"), qPrintable(run.errText()));
        verifyNothingHappened(sb, before);
    }

    void aWalkFromAStandingSpriteSaysSoAndStillRuns() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        // A sprite of no pose: told on stderr, and in the JSON.
        const Cli plain = pixgen({"animate", sprite.id}, sb.env);
        QCOMPARE(plain.exit, 0);
        QVERIFY2(plain.errText().contains("mid-stride"), qPrintable(plain.errText()));
        const Cli json = pixgen({"animate", sprite.id, "--json"}, sb.env);
        QCOMPARE(json.exit, 0);
        QVERIFY2(json.json()["note"].toString().contains("mid-stride"), qPrintable(QString::fromUtf8(json.out)));
        QVERIFY(!json.errText().contains("mid-stride")); // --json keeps stderr for errors
        QCOMPARE(sb.videoCalls().size(), 2);
        // Other motions start from a standing sprite as they should: no note.
        for (const QString &motion : {"idle", "bounce", "attack"}) {
            const Cli other = pixgen({"animate", sprite.id, "--motion", motion, "--json"}, sb.env);
            QCOMPARE(other.exit, 0);
            QVERIFY2(!other.json().contains("note"), qPrintable(motion));
            QVERIFY2(!other.errText().contains("mid-stride"), qPrintable(motion));
        }

        // A character's stand pose names the command that draws the walk pose.
        QVERIFY2(pixgen({"character", "new", sprite.id, "--name", "sir-lantern"}, sb.env).exit == 0, "character new");
        const Cli stand = pixgen({"pose", "sir-lantern", "--direction", "left", "--pose", "stand", "--count", "1", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(stand.exit == 0, stand.err.constData());
        const QString standId = stand.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const Cli run = pixgen({"animate", standId, "--json"}, sb.env);
        QCOMPARE(run.exit, 0);
        const QString note = run.json()["note"].toString();
        QVERIFY2(note.contains("pixgen pose sir-lantern --direction left --pose walk"), qPrintable(note));
        // walk-b is a mid-stride pose as well.
        const Cli walkB = pixgen({"pose", "sir-lantern", "--direction", "left", "--pose", "walk-b", "--count", "1", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(walkB.exit == 0, walkB.err.constData());
        const Cli fromB = pixgen({"animate", walkB.json()["sprites"].toArray().at(0).toObject()["id"].toString(), "--json"}, sb.env);
        QCOMPARE(fromB.exit, 0);
        QVERIFY(!fromB.json().contains("note"));
    }

    void framesGivesThatManyFramesAndPickThatManyInTheCycle() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--frames", "17", "--pick", "3", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(Sandbox::after(sb.videoCalls().first(), "--video-frames"), QStringLiteral("17"));
        const LibraryEntry clip = entry(sb, run.json()["clip"].toObject()["id"].toString());
        QCOMPARE(clip.metadata["frames"].toInt(), 17);
        QCOMPARE(clip.metadata["columns"].toInt(), 11);
        QCOMPARE(clip.metadata["size"].toArray(), (QJsonArray{11 * 384, 2 * 384}));
        QCOMPARE(run.json()["clip"].toObject()["frames"].toInt(), 17);
        QCOMPARE(clip.metadata["motion"].toObject()["pick"].toInt(), 3);
        const LibraryEntry cycle = entry(sb, run.json()["cycle"].toObject()["id"].toString());
        QCOMPARE(cycle.metadata["cycle"].toObject()["frames"].toArray().size(), 3);
        QCOMPARE(cycle.metadata["atlas"].toObject()["frames"].toArray().size(), 3);
        QCOMPARE(QImage(cycle.image).width(), 3 * cycle.metadata["frame"].toArray()[0].toInt());
    }

    void aClipIsTimedApartForEachFrameCount() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QCOMPARE(pixgen({"animate", sprite.id, "--frames", "17"}, sb.env).exit, 0);
        QCOMPARE(pixgen({"animate", sprite.id, "--frames", "33"}, sb.env).exit, 0);
        const QStringList keys = readJson(sb.benchFile()).keys();
        QStringList clipKeys;
        for (const QString &key : keys)
            if (key.contains("wan"))
                clipKeys << key;
        QCOMPARE(clipKeys.size(), 2);
        QVERIFY2(clipKeys.filter("q3+17f").size() == 1, qPrintable(clipKeys.join(" ")));
        QVERIFY2(clipKeys.filter("q3+33f").size() == 1, qPrintable(clipKeys.join(" ")));
        // Not blended with the still sprites, which are timed under the image model.
        QVERIFY2(!keys.filter("wan").filter("ref").size(), qPrintable(keys.join(" ")));
    }

    void aGreenBackgroundSpriteIsAnimatedOnGreen() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli sprite = pixgen({"sprite", "a green knight", "--size", "16", "--count", "1", "--seed", "100", "--background", "green", "--json"}, sb.env);
        QVERIFY2(sprite.exit == 0, sprite.err.constData());
        const QString id = sprite.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        QCOMPARE(entry(sb, id).metadata["background"].toString(), QStringLiteral("green"));
        const Cli run = pixgen({"animate", id, "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QVERIFY(Sandbox::after(sb.videoCalls().first(), "--prompt").contains("flat solid green background"));
        const QImage start(sb.keptFrames() + "/1-init.png");
        QCOMPARE(start.pixel(0, 0) & 0xffffff, quint32(0x00ff00));
    }

    void theCostIsToldOnStderrBeforeItStartsAndTheIdsOnStdout() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id}, sb.env);
        QCOMPARE(run.exit, 0);
        const QString err = run.errText();
        // Both figures: what the level needs and what the machine has.
        QVERIFY2(err.contains("100") && err.contains("20000"), qPrintable(err));
        // stdout carries the clip's id and path, then the cycle's.
        const QStringList lines = QString::fromUtf8(run.out).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), 2);
        const LibraryEntry clip = entry(sb, lines[0].section(' ', 0, 0)), cycle = entry(sb, lines[1].section(' ', 0, 0));
        QCOMPARE(clip.kind(), QStringLiteral("clip"));
        QCOMPARE(cycle.kind(), QStringLiteral("cycle"));
        QVERIFY(lines[0].endsWith(clip.image));
        QVERIFY(lines[1].endsWith(cycle.image));
    }

    void theJsonReportsTheClipTheCycleTheMotionAndTheLicences() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--seed", "5", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        QCOMPARE(json["model"].toString(), QStringLiteral("wan"));
        QCOMPARE(json["level"].toString(), QStringLiteral("q3"));
        QCOMPARE(json["seed"].toDouble(), 5.0);
        QCOMPARE(json["loras"].toArray().size(), 1); // one pair, one entry
        QCOMPARE(json["loras"].toArray()[0].toObject()["id"].toString(), QStringLiteral("wanpair"));
        QCOMPARE(json["motion"].toObject()["motion"].toString(), QStringLiteral("walk"));
        const QJsonObject cycle = json["cycle"].toObject();
        QCOMPARE(cycle["loop"].toObject()["period"].toInt(), 8);
        QCOMPARE(cycle["loop"].toObject()["found"].toBool(), true);
        QVERIFY(cycle["loop"].toObject().contains("score"));
        QVERIFY(cycle["flicker"].toObject()["after"].toDouble() <= cycle["flicker"].toObject()["before"].toDouble() + 1e-9);
        QVERIFY(cycle["palette"].isObject());
        QCOMPARE(cycle["frame"].toArray(), sprite.metadata["size"].toArray());
        QVERIFY(!json.contains("error"));
    }

    void theHelpSpeaksOfTheVideoModelAndTheClipsSeed() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = pixgen({"animate", "--help"}, sb.env);
        QCOMPARE(run.exit, 0);
        const QString text = QString::fromUtf8(run.out).simplified();
        const QString model = text.mid(text.indexOf("--model"), 120);
        QVERIFY2(model.contains("video model"), qPrintable(model));
        QVERIFY2(!model.contains("image model"), qPrintable(model));
        const QString seed = text.mid(text.indexOf("--seed"), 80);
        QVERIFY2(seed.contains("clip"), qPrintable(seed));
        QVERIFY2(!text.contains("--count"), "animate has no --count");
    }

    // --- animate: refusals ----------------------------------------------------

    void animateRefusalsChangeNothing_data() {
        QTest::addColumn<QStringList>("arguments"); // SPRITE, RAW and CLIP stand for ids
        QTest::addColumn<int>("exit");
        QTest::addColumn<QString>("stderrHas");
        QTest::newRow("unknown sprite") << QStringList{"animate", "2026-01-01-nothere"} << 2 << "2026-01-01-nothere";
        QTest::newRow("a raw image") << QStringList{"animate", "RAW"} << 2 << "RAW";
        QTest::newRow("a clip is not a sprite") << QStringList{"animate", "CLIP"} << 2 << "CLIP";
        QTest::newRow("no sprite given") << QStringList{"animate"} << 2 << "";
        QTest::newRow("two sprites given") << QStringList{"animate", "SPRITE", "SPRITE"} << 2 << "";
        QTest::newRow("unknown motion") << QStringList{"animate", "SPRITE", "--motion", "dance"} << 2 << "dance";
        QTest::newRow("motion in capitals") << QStringList{"animate", "SPRITE", "--motion", "Walk"} << 2 << "Walk";
        QTest::newRow("unknown direction") << QStringList{"animate", "SPRITE", "--direction", "up"} << 2 << "up";
        QTest::newRow("frames not 4k+1") << QStringList{"animate", "SPRITE", "--frames", "20"} << 2 << "20";
        QTest::newRow("frames too few") << QStringList{"animate", "SPRITE", "--frames", "1"} << 2 << "1";
        QTest::newRow("frames too many") << QStringList{"animate", "SPRITE", "--frames", "85"} << 2 << "85";
        QTest::newRow("frames not a number") << QStringList{"animate", "SPRITE", "--frames", "many"} << 2 << "many";
        QTest::newRow("pick zero") << QStringList{"animate", "SPRITE", "--pick", "0"} << 2 << "0";
        QTest::newRow("pick over 32") << QStringList{"animate", "SPRITE", "--pick", "33", "--frames", "49"} << 2 << "33";
        QTest::newRow("pick over the frames") << QStringList{"animate", "SPRITE", "--frames", "17", "--pick", "18"} << 2 << "18";
        QTest::newRow("pick not a number") << QStringList{"animate", "SPRITE", "--pick", "six"} << 2 << "six";
        QTest::newRow("empty words") << QStringList{"animate", "SPRITE", "--words", "   "} << 2 << "words";
        QTest::newRow("count is not an option") << QStringList{"animate", "SPRITE", "--count", "2"} << 2 << "count";
        QTest::newRow("an image model") << QStringList{"animate", "SPRITE", "--model", "ref"} << 2 << "ref";
        QTest::newRow("an unknown model") << QStringList{"animate", "SPRITE", "--model", "nope"} << 2 << "nope";
        QTest::newRow("the image model's LoRA") << QStringList{"animate", "SPRITE", "--lora", "pix"} << 2 << "pix";
        QTest::newRow("an unknown LoRA") << QStringList{"animate", "SPRITE", "--lora", "nope"} << 2 << "nope";
    }
    void animateRefusalsChangeNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QStringList, arguments);
        QFETCH(int, exit);
        QFETCH(QString, stderrHas);
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QVERIFY(!sprite.id.isEmpty());
        const QString raw = sprite.metadata["source"].toString();
        QVERIFY(!raw.isEmpty());
        QString clip;
        if (arguments.contains("CLIP")) {
            const Cli made = pixgen({"animate", sprite.id, "--json"}, sb.env);
            QVERIFY2(made.exit == 0, made.err.constData());
            clip = made.json()["clip"].toObject()["id"].toString();
        }
        const int videosBefore = sb.videoCalls().size();
        const QStringList before = libraryIds(sb);
        const QMap<QString, QString> digest = libraryDigest(sb);
        QStringList args;
        for (const QString &a : arguments)
            args << (a == "SPRITE" ? sprite.id : a == "RAW" ? raw : a == "CLIP" ? clip : a);
        const Cli run = pixgen(args, sb.env);
        QCOMPARE(run.exit, exit);
        const QString needle = stderrHas == "RAW" ? raw : stderrHas == "CLIP" ? clip : stderrHas;
        QVERIFY2(run.errText().contains(needle), qPrintable(run.errText()));
        QCOMPARE(run.out, QByteArray());
        QCOMPARE(libraryIds(sb), before);
        QCOMPARE(libraryDigest(sb), digest);
        QCOMPARE(sb.videoCalls().size(), videosBefore);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void aSpriteLargerThanTheClipSizeIsRefusedAndTheMessageSaysHowToMakeItSmaller() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        // A made-up entry like the sprite, but 385 pixels wide.
        QJsonObject record = sprite.metadata;
        for (const char *key : {"id", "kind", "created"})
            record.remove(key);
        QImage big(385, 100, QImage::Format_ARGB32);
        big.fill(qRgb(10, 200, 30));
        record["size"] = QJsonArray{385, 100};
        Library library(sb.library());
        QString error;
        const LibraryEntry added = library.addImage("sprite", big, record, QDateTime::currentDateTimeUtc(), &error);
        QVERIFY2(added.isValid(), qPrintable(error));
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen({"animate", added.id}, sb.env);
        QCOMPARE(run.exit, 2);
        QVERIFY2(run.errText().contains("refinish"), qPrintable(run.errText()));
        verifyNothingHappened(sb, before);
        // Exactly 384 is allowed.
        QImage fits(384, 100, QImage::Format_ARGB32);
        fits.fill(qRgb(10, 200, 30));
        record["size"] = QJsonArray{384, 100};
        const LibraryEntry ok = library.addImage("sprite", fits, record, QDateTime::currentDateTimeUtc(), &error);
        QVERIFY2(ok.isValid(), qPrintable(error));
        QCOMPARE(pixgen({"animate", ok.id}, sb.env).exit, 0);
        QCOMPARE(Sandbox::after(sb.videoCalls().last(), "--width"), QStringLiteral("384"));
    }

    void tooLittleMemoryIsRefusedWithBothFigures() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb(18000);
        const Made sprite = makeSprite(sb); // the image level needs 100 MiB only
        sb.setAvailableMiB(12345);
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen({"animate", sprite.id}, sb.env);
        QCOMPARE(run.exit, 3);
        QVERIFY2(run.errText().contains("18000") && run.errText().contains("12345"), qPrintable(run.errText()));
        verifyNothingHappened(sb, before);
        // The same with --json: still refused, and nothing on stdout to read as a success.
        const Cli json = pixgen({"animate", sprite.id, "--json"}, sb.env);
        QCOMPARE(json.exit, 3);
        QVERIFY(!json.json().contains("clip"));
        verifyNothingHappened(sb, before);
        // Just enough memory is enough.
        sb.setAvailableMiB(18000);
        QCOMPARE(pixgen({"animate", sprite.id}, sb.env).exit, 0);
    }

    void missingVideoModelFilesAreRefusedAsNotRunnable_data() {
        QTest::addColumn<QString>("missing");
        QTest::newRow("high-noise expert") << "vhigh";
        QTest::newRow("low-noise expert") << "vlow";
        QTest::newRow("text encoder") << "t5";
        QTest::newRow("VAE") << "wvae";
    }
    void missingVideoModelFilesAreRefusedAsNotRunnable() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QString, missing);
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QVERIFY(QFile::remove(sb.dir.filePath(sb.blobPath(missing))));
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen({"animate", sprite.id}, sb.env);
        QCOMPARE(run.exit, 3);
        verifyNothingHappened(sb, before);
    }

    void aMissingLoraFileIsRefusedAsNotRunnable_data() {
        QTest::addColumn<QString>("missing");
        QTest::newRow("low expert's LoRA") << "lxlow";
        QTest::newRow("high expert's LoRA") << "lxhigh";
    }
    void aMissingLoraFileIsRefusedAsNotRunnable() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QString, missing);
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QVERIFY(QFile::remove(sb.dir.filePath(sb.blobPath(missing))));
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen({"animate", sprite.id}, sb.env);
        QCOMPARE(run.exit, 3);
        QVERIFY2(run.errText().contains("wanpair") || run.errText().contains("Wan pair"), qPrintable(run.errText()));
        verifyNothingHappened(sb, before);
        // Without LoRAs the clip can be made.
        QCOMPARE(pixgen({"animate", sprite.id, "--lora", "none"}, sb.env).exit, 0);
        QVERIFY(!Sandbox::after(sb.videoCalls().last(), "--prompt").contains("<lora:"));
    }

    void anEngineFailureExitsWithOneAndFilesNothing_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("error, exit 1") << "fail";
        QTest::newRow("error logged, exit 0") << "error-exit0";
        QTest::newRow("dies before saving") << "crash-before-save";
    }
    void anEngineFailureExitsWithOneAndFilesNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QString, mode);
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const QStringList before = libraryIds(sb);
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_MODE", mode);
        const Cli run = pixgen({"animate", sprite.id}, env);
        QCOMPARE(run.exit, 1);
        QVERIFY2(!run.errText().isEmpty(), "the user must be told");
        QCOMPARE(libraryIds(sb), before);
        QCOMPARE(sb.jobFolders(), QStringList());
        QVERIFY(sb.videoCalls().size() >= 1);
    }

    void anEngineThatSavedEverythingAndThenDiedIsTakenAsHavingWorked() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_MODE", "crash-at-exit");
        const Cli run = pixgen({"animate", sprite.id, "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(entry(sb, run.json()["clip"].toObject()["id"].toString()).metadata["frames"].toInt(), 33);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void anEngineThatRetriesItsDecodeAndSavesEverythingHasWorked() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        // The pinned release logs [E] lines for a decode that ran out of
        // video memory, retries with smaller tiles on its own and saves every
        // frame (P5): a clip and its cycle, not a failure.
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_MODE", "retry-ok");
        const Cli run = pixgen({"animate", sprite.id, "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(entry(sb, run.json()["clip"].toObject()["id"].toString()).metadata["frames"].toInt(), 33);
        QVERIFY(!run.json()["cycle"].toObject()["id"].toString().isEmpty());
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void anEngineWhoseRetryFailsIsOutOfMemoryAndFilesNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const QStringList before = libraryIds(sb);
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_MODE", "retry-fails");
        const Cli run = pixgen({"animate", sprite.id}, env);
        QCOMPARE(run.exit, 3);
        QVERIFY2(run.errText().contains("video memory"), run.err.constData());
        QCOMPARE(libraryIds(sb), before);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void sigtermWhileTheEngineHangsExitsWith130FilesNothingAndRemovesTheJobFolder() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made sprite = makeSprite(sb);
        const QStringList before = libraryIds(sb);
        QProcess process;
        struct Reaper {
            QProcess &process;
            ~Reaper() {
                if (process.state() != QProcess::NotRunning) {
                    process.kill();
                    process.waitForFinished(5000);
                }
            }
        } reaper{process};
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_MODE", "hang");
        process.setProcessEnvironment(env);
        process.start(qEnvironmentVariable("PIXGEN_BINARY"), {"animate", sprite.id});
        QVERIFY(process.waitForStarted());
        QVERIFY2(QTest::qWaitFor([&] { return !sb.videoCalls().isEmpty() && !sb.jobFolders().isEmpty(); }, 30000),
                 "the engine was never started");
        QCOMPARE(::kill(pid_t(process.processId()), SIGTERM), 0);
        QVERIFY2(process.waitForFinished(30000), "pixgen did not stop on the signal");
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 130);
        QVERIFY2(QString::fromUtf8(process.readAllStandardError()).contains("nothing was added"), "the user must be told");
        QCOMPARE(libraryIds(sb), before);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    // --- cycle ----------------------------------------------------------------

private:
    // A clip and its first cycle, and the library as it stood then.
    struct Clip {
        QString clip, cycle;
        QMap<QString, QString> digest;
        QStringList ids;
    };
    static Clip makeClip(const Sandbox &sb, const QString &motion = "walk") {
        Clip made;
        const Made sprite = makeSprite(sb);
        const Cli run = pixgen({"animate", sprite.id, "--motion", motion, "--json"}, sb.env);
        if (run.exit != 0) {
            qWarning("animate failed: %s", run.err.constData());
            return made;
        }
        made.clip = run.json()["clip"].toObject()["id"].toString();
        made.cycle = run.json()["cycle"].toObject()["id"].toString();
        made.digest = libraryDigest(sb);
        made.ids = libraryIds(sb);
        return made;
    }
    // The one entry added since `made`.
    static LibraryEntry added(const Sandbox &sb, const Clip &made) {
        QStringList fresh;
        for (const QString &id : libraryIds(sb))
            if (!made.ids.contains(id))
                fresh << id;
        return fresh.size() == 1 ? entry(sb, fresh.first()) : LibraryEntry();
    }
    // What was in the library is still there, byte for byte.
    static void verifyUntouched(const Sandbox &sb, const Clip &made) {
        const QMap<QString, QString> now = libraryDigest(sb);
        for (auto it = made.digest.begin(); it != made.digest.end(); ++it) {
            QVERIFY2(now.contains(it.key()), qPrintable(it.key()));
            QCOMPARE(now.value(it.key()), it.value());
        }
    }

private slots:
    void cycleWithNoOptionsRemakesTheClipsOwnCycleAsANewEntry() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Clip made = makeClip(sb);
        QVERIFY(!made.clip.isEmpty());
        const Cli run = pixgen({"cycle", made.clip, "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const LibraryEntry fresh = added(sb, made);
        QVERIFY(fresh.isValid());
        QVERIFY(fresh.id != made.cycle);
        QCOMPARE(fresh.kind(), QStringLiteral("cycle"));
        const QJsonObject original = entry(sb, made.cycle).metadata["cycle"].toObject();
        const QJsonObject again = fresh.metadata["cycle"].toObject();
        QCOMPARE(again["period"], original["period"]);
        QCOMPARE(again["frames"], original["frames"]);
        QCOMPARE(again["pingpong"], original["pingpong"]);
        QCOMPARE(again["found"], original["found"]);
        QCOMPARE(QImage(fresh.image), QImage(entry(sb, made.cycle).image));
        QCOMPARE(sb.videoCalls().size(), 1); // no model ran
        QCOMPARE(sb.jobFolders(), QStringList());
        verifyUntouched(sb, made);
    }

    void pickStartAndPeriodChangeTheNewCyclesFramesAndTimes() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Clip made = makeClip(sb);
        QVERIFY(!made.clip.isEmpty());

        const Cli two = pixgen({"cycle", made.clip, "--pick", "2", "--json"}, sb.env);
        QVERIFY2(two.exit == 0, two.err.constData());
        LibraryEntry fresh = entry(sb, two.json()["id"].toString());
        QVERIFY(fresh.isValid());
        QCOMPARE(fresh.metadata["cycle"].toObject()["frames"].toArray().size(), 2);
        QCOMPARE(fresh.metadata["cycle"].toObject()["period"].toInt(), 8);
        QCOMPARE(fresh.metadata["cycle"].toObject()["found"].toBool(), true); // the loop was found, not given
        QCOMPARE(QImage(fresh.image).width(), 2 * fresh.metadata["frame"].toArray()[0].toInt());
        QCOMPARE(fresh.metadata["atlas"].toObject()["frames"].toArray()[0].toObject()["duration"].toInt(), 250); // 1000 * 8 / 16 / 2
        QCOMPARE(two.json()["frames"].toArray(), fresh.metadata["cycle"].toObject()["frames"].toArray());

        const Cli start = pixgen({"cycle", made.clip, "--start", "3", "--period", "4", "--pick", "4", "--json"}, sb.env);
        QVERIFY2(start.exit == 0, start.err.constData());
        fresh = entry(sb, start.json()["id"].toString());
        const QJsonObject c = fresh.metadata["cycle"].toObject();
        QCOMPARE(c["start"].toInt(), 3);
        QCOMPARE(c["period"].toInt(), 4);
        QCOMPARE(c["frames"], (QJsonArray{3, 4, 5, 6}));
        // A period given by hand was not found, and the record says so.
        QCOMPARE(c["found"].toBool(), false);
        QCOMPARE(start.json()["loop"].toObject()["found"].toBool(), false);
        QCOMPARE(start.json()["loop"].toObject()["period"].toInt(), 4);
        QCOMPARE(fresh.metadata["atlas"].toObject()["frames"].toArray()[0].toObject()["duration"].toInt(), 63); // 1000 * 4 / 16 / 4 = 62.5
        QCOMPARE(fresh.metadata["atlas"].toObject()["meta"].toObject()["frameTags"].toArray()[0].toObject()["to"].toInt(), 3);

        // A start too late for the loop is moved back, and the sidecar says
        // where the cycle really starts.
        const Cli late = pixgen({"cycle", made.clip, "--start", "30", "--period", "8", "--pick", "8", "--json"}, sb.env);
        QVERIFY2(late.exit == 0, late.err.constData());
        QCOMPARE(late.json()["frames"].toArray().size(), 8);
        QCOMPARE(late.json()["frames"].toArray().first().toInt(), 25);
        QCOMPARE(late.json()["frames"].toArray().last().toInt(), 32);
        QCOMPARE(entry(sb, late.json()["id"].toString()).metadata["cycle"].toObject()["start"].toInt(), 25);

        // A pick larger than the loop is cut to it.
        const Cli many = pixgen({"cycle", made.clip, "--period", "4", "--pick", "20", "--json"}, sb.env);
        QVERIFY2(many.exit == 0, many.err.constData());
        QCOMPARE(many.json()["frames"].toArray().size(), 4);
        verifyUntouched(sb, made);
    }

    void pingpongAndForwardSetTheTagAndTheSidecarAndDefaultToTheMotion() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Clip walk = makeClip(sb, "walk");
        const Clip idle = makeClip(sb, "idle");
        QVERIFY(!walk.clip.isEmpty() && !idle.clip.isEmpty());
        auto direction = [&](const QStringList &args) {
            const Cli run = pixgen(QStringList{"cycle"} + args + QStringList{"--json"}, sb.env);
            if (run.exit != 0)
                return QString("exit " + QString::number(run.exit) + ": " + run.errText());
            const QJsonObject m = entry(sb, run.json()["id"].toString()).metadata;
            const QString tag = m["atlas"].toObject()["meta"].toObject()["frameTags"].toArray()[0].toObject()["direction"].toString();
            return tag + (m["cycle"].toObject()["pingpong"].toBool() ? " true" : " false");
        };
        QCOMPARE(direction({walk.clip}), QStringLiteral("forward false"));
        QCOMPARE(direction({walk.clip, "--pingpong"}), QStringLiteral("pingpong true"));
        QCOMPARE(direction({walk.clip, "--forward"}), QStringLiteral("forward false"));
        QCOMPARE(direction({idle.clip}), QStringLiteral("pingpong true"));
        QCOMPARE(direction({idle.clip, "--forward"}), QStringLiteral("forward false"));
        QCOMPARE(direction({idle.clip, "--pingpong"}), QStringLiteral("pingpong true"));
        // The tag keeps the motion's name.
        const Cli run = pixgen({"cycle", idle.clip, "--json"}, sb.env);
        QCOMPARE(entry(sb, run.json()["id"].toString()).metadata["atlas"].toObject()["meta"].toObject()["frameTags"].toArray()[0].toObject()["name"].toString(),
                 QStringLiteral("idle"));
    }

    void holdIsKeptInTheNewCyclesRecipeAndNotInTheOldOnes() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Clip made = makeClip(sb);
        QVERIFY(!made.clip.isEmpty());
        const double original = entry(sb, made.cycle).metadata["finish"].toObject()["hold"].toDouble(-1);
        QVERIFY(original > 0 && original != 0.5);
        const Cli off = pixgen({"cycle", made.clip, "--hold", "0", "--json"}, sb.env);
        QVERIFY2(off.exit == 0, off.err.constData());
        QCOMPARE(entry(sb, off.json()["id"].toString()).metadata["finish"].toObject()["hold"].toDouble(-1), 0.0);
        const Cli high = pixgen({"cycle", made.clip, "--hold", "0.5", "--json"}, sb.env);
        QVERIFY2(high.exit == 0, high.err.constData());
        QCOMPARE(entry(sb, high.json()["id"].toString()).metadata["finish"].toObject()["hold"].toDouble(-1), 0.5);
        // Holding a pixel's colour cannot make the clip flicker more.
        QVERIFY(high.json()["flicker"].toObject()["after"].toDouble() <= off.json()["flicker"].toObject()["after"].toDouble() + 1e-9);
        QVERIFY(off.json()["flicker"].toObject()["after"].toDouble() <= off.json()["flicker"].toObject()["before"].toDouble() + 1e-9);
        QCOMPARE(off.json()["flicker"].toObject()["before"].toDouble(), high.json()["flicker"].toObject()["before"].toDouble());
        verifyUntouched(sb, made);
        QCOMPARE(entry(sb, made.cycle).metadata["finish"].toObject()["hold"].toDouble(-1), original);
    }

    void theCycleJsonHasTheDocumentedFields() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Clip made = makeClip(sb);
        QVERIFY(!made.clip.isEmpty());
        const Cli run = pixgen({"cycle", made.clip, "--pick", "5", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        const LibraryEntry fresh = added(sb, made);
        QCOMPARE(json["id"].toString(), fresh.id);
        QCOMPARE(json["path"].toString(), fresh.image);
        QCOMPARE(json["clip"].toString(), made.clip);
        QCOMPARE(json["frame"], fresh.metadata["frame"]);
        QCOMPARE(json["frames"], fresh.metadata["cycle"].toObject()["frames"]);
        QCOMPARE(json["frames"].toArray().size(), 5);
        QCOMPARE(json["loop"].toObject()["period"].toInt(), 8);
        QCOMPARE(json["loop"].toObject()["found"].toBool(), true);
        QCOMPARE(json["loop"].toObject()["score"].toDouble(), fresh.metadata["cycle"].toObject()["score"].toDouble());
        QVERIFY(json["flicker"].toObject().contains("before") && json["flicker"].toObject().contains("after"));
        QCOMPARE(json["palette"], fresh.metadata["palette"]);
        QCOMPARE(json["licences"], entry(sb, made.clip).metadata["licences"]);
        QCOMPARE(json["licences"].toArray().size(), 2);
    }

    void cycleRefusalsChangeNothing_data() {
        QTest::addColumn<QStringList>("arguments"); // CLIP, SPRITE, CYCLE stand for ids
        QTest::addColumn<QString>("stderrHas");
        QTest::newRow("unknown clip") << QStringList{"cycle", "2026-01-01-nothere"} << "2026-01-01-nothere";
        QTest::newRow("a sprite is not a clip") << QStringList{"cycle", "SPRITE"} << "SPRITE";
        QTest::newRow("a cycle is not a clip") << QStringList{"cycle", "CYCLE"} << "CYCLE";
        QTest::newRow("no clip") << QStringList{"cycle"} << "";
        QTest::newRow("both orders") << QStringList{"cycle", "CLIP", "--pingpong", "--forward"} << "pingpong";
        QTest::newRow("start below 0") << QStringList{"cycle", "CLIP", "--start", "-1"} << "-1";
        QTest::newRow("start past the clip") << QStringList{"cycle", "CLIP", "--start", "33"} << "33";
        QTest::newRow("start not a number") << QStringList{"cycle", "CLIP", "--start", "soon"} << "soon";
        QTest::newRow("period 1") << QStringList{"cycle", "CLIP", "--period", "1"} << "1";
        QTest::newRow("period 0") << QStringList{"cycle", "CLIP", "--period", "0"} << "0";
        QTest::newRow("period past the clip") << QStringList{"cycle", "CLIP", "--period", "34"} << "34";
        QTest::newRow("period not a number") << QStringList{"cycle", "CLIP", "--period", "long"} << "long";
        QTest::newRow("pick 0") << QStringList{"cycle", "CLIP", "--pick", "0"} << "0";
        QTest::newRow("pick 33") << QStringList{"cycle", "CLIP", "--pick", "33"} << "33";
        QTest::newRow("pick not a number") << QStringList{"cycle", "CLIP", "--pick", "few"} << "few";
        QTest::newRow("hold below 0") << QStringList{"cycle", "CLIP", "--hold", "-0.1"} << "-0.1";
        QTest::newRow("hold above 1") << QStringList{"cycle", "CLIP", "--hold", "2"} << "2";
        QTest::newRow("hold not a number") << QStringList{"cycle", "CLIP", "--hold", "tight"} << "tight";
        QTest::newRow("hold not finite") << QStringList{"cycle", "CLIP", "--hold", "nan"} << "nan";
        QTest::newRow("an unknown option") << QStringList{"cycle", "CLIP", "--count", "2"} << "count";
    }
    void cycleRefusalsChangeNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QStringList, arguments);
        QFETCH(QString, stderrHas);
        Sandbox sb;
        const Clip made = makeClip(sb);
        QVERIFY(!made.clip.isEmpty());
        const QString sprite = entry(sb, made.clip).metadata["references"].toArray()[0].toObject()["library"].toString();
        QStringList args;
        for (const QString &a : arguments)
            args << (a == "CLIP" ? made.clip : a == "CYCLE" ? made.cycle : a == "SPRITE" ? sprite : a);
        const Cli run = pixgen(args, sb.env);
        QCOMPARE(run.exit, 2);
        const QString needle = stderrHas == "CLIP" ? made.clip : stderrHas == "CYCLE" ? made.cycle : stderrHas == "SPRITE" ? sprite : stderrHas;
        QVERIFY2(run.errText().contains(needle), qPrintable(run.errText()));
        QCOMPARE(run.out, QByteArray());
        QCOMPARE(libraryIds(sb), made.ids);
        QCOMPARE(libraryDigest(sb), made.digest);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void aClipWhoseImageCannotBeReadFailsWithOneAndFilesNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Clip made = makeClip(sb);
        QVERIFY(!made.clip.isEmpty());
        QVERIFY(writeFile(entry(sb, made.clip).image, "this is not a PNG"));
        const Cli run = pixgen({"cycle", made.clip}, sb.env);
        QCOMPARE(run.exit, 1);
        QVERIFY2(!run.errText().isEmpty(), "the user must be told");
        QCOMPARE(libraryIds(sb), made.ids);
    }
};

QObject *makeAnimationTests() { return new AnimationTests; }

#include "animation_tests.moc"
