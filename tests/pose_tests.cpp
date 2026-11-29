// Tests for P4: pose templates and ranking (pure), the pose prompt,
// characters and their store, and the commands `pixgen character`, `pixgen
// pose` and `pixgen sheet`, run through the built app against
// bin/fake-sd-cli. Every command runs in a sandbox of temporary folders, XDG
// ones included, so no test writes into the real library or characters.

#include "catalogue.h"
#include "character.h"
#include "finish.h"
#include "library.h"
#include "pose.h"
#include "prompt.h"
#include "sheetjob.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <signal.h>
#include <sys/types.h>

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
    return blobs;
}

// Two image models of the same files that draw at 128x128: "ref" (the
// default) takes reference images, "plain" does not. The LoRA "pix" suits
// both, has a trigger word and is sellable, so the only licence that can
// make pixgen warn is a template of the user's own.
QByteArray catalogueJson(const QMap<QString, Blob> &blobs) {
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
    const QJsonObject installed{{"diffusion-model", "dm"}, {"llm", "llm"}, {"vae", "vae"}};
    auto model = [&](const QString &id, bool isDefault, bool references) {
        QJsonObject o{{"id", id}, {"name", id}, {"publisher", "Test"}, {"kind", "image"}, {"licence", sellable},
                      {"native", QJsonArray{128, 128}}, {"steps", 3}, {"cfg", 1.0}, {"sampler", "euler"},
                      {"levels", QJsonArray{QJsonObject{{"id", "q8"}, {"minFreeMiB", 100}, {"minFreeRamMiB", 100},
                                                        {"files", installed}}}}};
        if (isDefault)
            o["default"] = true;
        if (references)
            o["references"] = true;
        return o;
    };
    const QJsonObject pix{{"id", "pix"}, {"name", "Pixel"}, {"publisher", "Test"}, {"licence", sellable},
                          {"bases", QJsonArray{"ref", "plain"}}, {"files", QJsonObject{{"lora", "pix"}}},
                          {"strength", 0.8}, {"trigger", "PXART"}, {"default", true}};
    return QJsonDocument(QJsonObject{{"engine", "master-1106-532d2c1"}, {"files", files},
                                     {"models", QJsonArray{model("ref", true, true), model("plain", false, false)}},
                                     {"loras", QJsonArray{pix}}})
        .toJson(QJsonDocument::Compact);
}

// --- A sandbox for the commands -------------------------------------------

struct Sandbox {
    QTemporaryDir dir;
    QMap<QString, Blob> blobs = makeBlobs();
    QProcessEnvironment env;

    Sandbox() {
        writeFile(dir.filePath("catalogue.json"), catalogueJson(blobs));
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
        env.insert("FAKE_SD_CLI_STEP_SECONDS", "0.02");
        writeFile(dir.filePath("nvidia-smi"), "#!/bin/sh\necho 'Fake GPU, 8192, 1024'\n");
        QFile::setPermissions(dir.filePath("nvidia-smi"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        writeFile(dir.filePath("meminfo"), "MemTotal:       32768000 kB\nMemAvailable:   20480000 kB\n");
        for (const QString &key : {"dm", "llm", "vae", "pix"}) {
            const Blob &blob = blobs[key];
            writeFile(dir.filePath((blob.shared ? "limgen/" : "models/") + blob.folder + "/" + blob.name), blob.data);
        }
    }

    QString library() const { return dir.filePath("data/pixgen/library"); }
    QString characters() const { return dir.filePath("data/pixgen/characters"); }
    QString jobs() const { return dir.filePath("cache/pixgen"); }
    QString engineLog() const { return dir.filePath("engine.log"); }
    QStringList jobFolders() const { return QDir(jobs()).entryList({"job-*"}, QDir::Dirs | QDir::NoDotAndDotDot); }

    // The engine's image calls (not its --version or --list-devices probes),
    // as argument lists, oldest first.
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
    static QString after(const QStringList &args, const QString &option) {
        const int i = args.indexOf(option);
        return i >= 0 && i + 1 < args.size() ? args.at(i + 1) : QString();
    }
    // Every value that follows `option` in the call (for -r, which repeats).
    static QStringList allAfter(const QStringList &args, const QString &option) {
        QStringList values;
        for (int i = 0; i + 1 < args.size(); ++i)
            if (args[i] == option)
                values << args[i + 1];
        return values;
    }
};

struct Cli {
    int exit = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
    QString errText() const { return QString::fromUtf8(err); }
    QString outText() const { return QString::fromUtf8(out); }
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

QStringList lower(const QJsonArray &values) {
    QStringList out;
    for (const QJsonValue &v : values)
        out << v.toString().toLower();
    return out;
}

QSet<QRgb> colourSet(const QJsonArray &hex) {
    QSet<QRgb> set;
    for (const QJsonValue &v : hex)
        set.insert(QColor(v.toString()).rgb());
    return set;
}

// How many opaque pixels there are, and how many of them are not in `allowed`.
void countColours(const QImage &image, const QSet<QRgb> &allowed, int *opaque, int *outside) {
    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    *opaque = *outside = 0;
    for (int y = 0; y < argb.height(); ++y)
        for (int x = 0; x < argb.width(); ++x) {
            const QRgb p = argb.pixel(x, y);
            if (qAlpha(p) == 0)
                continue;
            ++*opaque;
            if (!allowed.contains(qRgb(qRed(p), qGreen(p), qBlue(p))))
                ++*outside;
        }
}

QImage solid(int w, int h, QRgb colour) {
    QImage image(w, h, QImage::Format_RGB32);
    image.fill(colour);
    return image;
}

// A made-up sprite entry with what Character::fromSprite reads.
LibraryEntry fakeSprite(const QStringList &palette, const QString &description = "a knight with a lantern") {
    FinishRecipe recipe;
    recipe.colors = 6;
    recipe.palette = {qRgb(1, 2, 3)}; // not the sprite's own palette on purpose
    LibraryEntry sprite;
    sprite.id = "2026-11-29-aaaaaa";
    sprite.metadata = QJsonObject{{"description", description},
                                  {"size", QJsonArray{16, 24}},
                                  {"background", "green"},
                                  {"palette", QJsonObject{{"colors", QJsonArray::fromStringList(palette)}}},
                                  {"finish", recipeToJson(recipe)},
                                  {"loras", QJsonArray{QJsonObject{{"id", "pix"}, {"strength", 0.6}}}}};
    return sprite;
}

LibraryEntry fakeRaw() {
    LibraryEntry raw;
    raw.id = "2026-11-29-bbbbbb";
    return raw;
}

} // namespace

class PoseTests : public QObject {
    Q_OBJECT

    static bool haveBinary() { return !qEnvironmentVariableIsEmpty("PIXGEN_BINARY"); }

    // A character "sir-lantern" made from one 16 px sprite of seed 100.
    struct Made {
        QString sprite, raw;
        QJsonArray palette;
    };
    static Made makeCharacter(const Sandbox &sb, const QString &id = "sir-lantern") {
        Made made;
        const Cli sprite = pixgen({"sprite", "a knight with a lantern", "--size", "16", "--count", "1", "--seed", "100", "--json"}, sb.env);
        if (sprite.exit != 0) {
            qWarning("sprite failed: %s", sprite.err.constData());
            return made;
        }
        const QJsonObject s = sprite.json()["sprites"].toArray().at(0).toObject();
        made.sprite = s["id"].toString();
        made.raw = s["raw"].toObject()["id"].toString();
        const Cli character = pixgen({"character", "new", made.sprite, "--name", id, "--json"}, sb.env);
        if (character.exit != 0) {
            qWarning("character new failed: %s", character.err.constData());
            return Made{};
        }
        made.palette = character.json()["palette"].toArray();
        return made;
    }

    static QStringList libraryIds(const Sandbox &sb) {
        QStringList ids;
        for (const LibraryEntry &e : Library(sb.library()).list())
            ids << e.id;
        ids.sort();
        return ids;
    }

    // After a refusal: the library holds what it held, and the engine was
    // not asked for an image beyond the `calls` made while setting up.
    static void verifyNothingHappened(const Sandbox &sb, const QStringList &before, int calls) {
        QCOMPARE(libraryIds(sb), before);
        QCOMPARE(sb.imageCalls().size(), calls);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

private slots:
    // --- Pose: templates and specs ------------------------------------------

    void everyDirectionAndPoseHasATemplateExactlyWhereTheDocsSay_data() {
        QTest::addColumn<QString>("direction");
        QTest::addColumn<QString>("pose");
        QTest::addColumn<QString>("templateName"); // empty: there is no such pose
        QTest::addColumn<QString>("view");
        auto row = [](const QString &d, const QString &p, const QString &t, const QString &view) {
            QTest::newRow(qPrintable(d + " " + p)) << d << p << t << view;
        };
        const QMap<QString, QString> views{{"front", "front view, facing the viewer"},
                                           {"back", "back view, facing away from the viewer"},
                                           {"left", "side view, facing left"},
                                           {"right", "side view, facing right"}};
        for (const QString &d : {"front", "back", "left", "right"}) {
            const bool side = d == "left" || d == "right";
            row(d, "stand", d + "-stand", views[d]);
            row(d, "walk", side ? d + "-walk" : d + "-walk-a", views[d]);
            row(d, "walk-b", side ? d + "-walk" : d + "-walk-b", views[d]);
            row(d, "arms-raised", d == "front" ? "arms-raised" : "", views[d]);
            row(d, "jump", side ? "jump-" + d : "", views[d]);
            row(d, "lying", "lying", "seen from the side");
        }
    }
    void everyDirectionAndPoseHasATemplateExactlyWhereTheDocsSay() {
        QFETCH(QString, direction);
        QFETCH(QString, pose);
        QFETCH(QString, templateName);
        QFETCH(QString, view);
        const Pose::Spec spec = Pose::spec(direction, pose);
        QCOMPARE(spec.templateName, templateName);
        QCOMPARE(spec.isValid(), !templateName.isEmpty());
        if (templateName.isEmpty())
            return;
        QCOMPARE(spec.view, view);
        QVERIFY(!spec.action.isEmpty());
        QCOMPARE(spec.direction, direction);
        QCOMPARE(spec.pose, pose);
        const QImage image(Pose::templatePath(templateName));
        QVERIFY2(!image.isNull(), qPrintable("no resource " + Pose::templatePath(templateName)));
        QCOMPARE(image.size(), QSize(512, 512));
    }

    void unknownDirectionsAndPosesHaveNoSpec() {
        QVERIFY(!Pose::spec("up", "stand").isValid());
        QVERIFY(!Pose::spec("front", "dance").isValid());
        QVERIFY(!Pose::spec("", "").isValid());
        QVERIFY(!Pose::spec("Front", "stand").isValid()); // ids are lower case
    }

    void directionsAndPosesAreListedInTheDocumentedOrder() {
        QCOMPARE(Pose::directions(), (QStringList{"front", "back", "left", "right"}));
        QCOMPARE(Pose::poses(), (QStringList{"stand", "walk", "walk-b", "arms-raised", "jump", "lying"}));
        QCOMPARE(Pose::directionsFor("arms-raised"), (QStringList{"front"}));
        QCOMPARE(Pose::directionsFor("jump"), (QStringList{"left", "right"}));
        QCOMPARE(Pose::directionsFor("lying"), (QStringList{"front", "back", "left", "right"}));
        QCOMPARE(Pose::directionsFor("walk"), (QStringList{"front", "back", "left", "right"}));
        QCOMPARE(Pose::directionsFor("dance"), QStringList());
    }

    void thereAreFourteenTemplatesAndEachFileIsOneOfThem() {
        const QStringList names = Pose::templateNames();
        QCOMPARE(names.size(), 14);
        QCOMPARE(QSet<QString>(names.begin(), names.end()).size(), 14);
        const QDir folder(QStringLiteral(SOURCE_ROOT) + "/src/templates");
        const QStringList files = folder.entryList({"*.png"}, QDir::Files, QDir::Name);
        QStringList stems;
        for (const QString &file : files)
            stems << QFileInfo(file).completeBaseName();
        stems.sort();
        QStringList sorted = names;
        sorted.sort();
        // Neither a template without a file nor a file no pose uses.
        QCOMPARE(stems, sorted);
        QVERIFY(QFileInfo(folder.filePath("LICENSE")).isFile()); // CC0 notice travels with them
        QCOMPARE(Pose::templatePath("front-stand"), QStringLiteral(":/templates/front-stand.png"));
    }

    void theWalkSheetHasSixteenCellsInTheDocumentedLayout() {
        const QList<Pose::Cell> cells = Pose::walkSheet();
        QCOMPARE(Pose::sheetColumns, 4);
        QCOMPARE(Pose::sheetRows, 4);
        const QStringList expected = {"front-walk-1", "front-stand", "front-walk-2", "arms-raised",
                                      "left-walk-1",  "left-stand",  "left-walk-2",  "jump-left",
                                      "right-walk-1", "right-stand", "right-walk-2", "jump-right",
                                      "back-walk-1",  "back-stand",  "back-walk-2",  "lying"};
        QStringList names;
        for (const Pose::Cell &cell : cells)
            names << cell.name;
        QCOMPARE(names, expected);
        const QStringList poses = {"walk", "stand", "walk-b", "", "walk", "stand", "walk-b", "", "walk", "stand", "walk-b", "",
                                   "walk", "stand", "walk-b", ""};
        const QStringList rows = {"front", "left", "right", "back"};
        const QStringList extras = {"arms-raised", "jump", "jump", "lying"};
        for (int i = 0; i < 16; ++i) {
            QCOMPARE(cells[i].direction, rows[i / 4]);
            QCOMPARE(cells[i].pose, i % 4 == 3 ? extras[i / 4] : poses[i]);
            // Every cell is something the poses can draw.
            QVERIFY2(Pose::spec(cells[i].direction, cells[i].pose).isValid(), qPrintable(cells[i].name));
        }
    }

    // --- Pose: distance, near-copies, ranking ---------------------------------

    void distanceIsZeroForTheSameImageAndOneForBlackAgainstWhite() {
        const QImage a = solid(8, 8, qRgb(10, 200, 30));
        QCOMPARE(Pose::distance(a, a), 0.0);
        QVERIFY(qFuzzyCompare(Pose::distance(solid(8, 8, qRgb(0, 0, 0)), solid(8, 8, qRgb(255, 255, 255))), 1.0));
        // One channel of three fully apart: sqrt(1/3).
        QVERIFY(qAbs(Pose::distance(solid(4, 4, qRgb(0, 0, 0)), solid(4, 4, qRgb(255, 0, 0))) - 0.57735) < 1e-4);
        // The same either way round.
        const QImage b = solid(8, 8, qRgb(200, 20, 90));
        QVERIFY(qFuzzyCompare(Pose::distance(a, b), Pose::distance(b, a)));
        QVERIFY(Pose::distance(a, b) > 0.1);
    }

    void aCandidateOfAnotherSizeIsComparedScaledToTheReference() {
        QImage reference(8, 8, QImage::Format_RGB32);
        reference.fill(Qt::white);
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 4; ++x)
                reference.setPixel(x, y, qRgb(0, 0, 0));
        QImage big = reference.scaled(32, 32); // the same picture, four times the size
        QCOMPARE(Pose::distance(reference, big), 0.0);
        QImage small = reference.scaled(2, 2);
        QCOMPARE(Pose::distance(reference, small), 0.0);
        QVERIFY(qFuzzyCompare(Pose::distance(solid(8, 8, qRgb(255, 255, 255)), solid(2, 2, qRgb(0, 0, 0))), 1.0));
        // Only the colours count, so a wrong scale shows up as a distance.
        QVERIFY(Pose::distance(reference, solid(32, 32, qRgb(128, 128, 128))) > 0.4);
    }

    void nearCopiesAreUnderHalfTheMedianInRunsOfThreeOrMore_data() {
        QTest::addColumn<QList<double>>("distances");
        QTest::addColumn<QList<bool>>("expected");
        QTest::newRow("empty") << QList<double>{} << QList<bool>{};
        QTest::newRow("one") << QList<double>{0.0} << QList<bool>{false};
        QTest::newRow("two, even a perfect copy") << QList<double>{0.0, 0.5} << QList<bool>{false, false};
        QTest::newRow("three, odd median") << QList<double>{0.0, 0.2, 0.4} << QList<bool>{true, false, false};
        QTest::newRow("order does not matter") << QList<double>{0.8, 0.0, 0.4} << QList<bool>{false, true, false};
        QTest::newRow("exactly half is not under") << QList<double>{0.1, 0.2, 0.2} << QList<bool>{false, false, false};
        QTest::newRow("all alike") << QList<double>{0.3, 0.3, 0.3} << QList<bool>{false, false, false};
        QTest::newRow("all zero") << QList<double>{0.0, 0.0, 0.0} << QList<bool>{false, false, false};
        QTest::newRow("five") << QList<double>{0.05, 0.5, 0.6, 0.7, 0.9}
                              << QList<bool>{true, false, false, false, false};
        // Even count: the median is the mean of the middle two, 0.25 here,
        // so half of it is 0.125.
        QTest::newRow("four, just above half") << QList<double>{0.14, 0.2, 0.3, 0.9}
                                               << QList<bool>{false, false, false, false};
        QTest::newRow("four, just below half") << QList<double>{0.12, 0.2, 0.3, 0.9}
                                               << QList<bool>{true, false, false, false};
        // A raw image the library could not file has distance -1: it is not
        // in the median and never a copy.
        QTest::newRow("negative ignored in the median") << QList<double>{-1.0, 0.0, 0.2, 0.4}
                                                        << QList<bool>{false, true, false, false};
        QTest::newRow("negative would move the median") << QList<double>{-1.0, 0.1, 0.3, 0.5}
                                                        << QList<bool>{false, true, false, false};
        QTest::newRow("too few left after the negatives") << QList<double>{-1.0, -1.0, 0.0, 0.5}
                                                          << QList<bool>{false, false, false, false};
        QTest::newRow("two copies in four") << QList<double>{0.0, 0.01, 0.5, 0.9}
                                            << QList<bool>{true, true, false, false};
    }
    void nearCopiesAreUnderHalfTheMedianInRunsOfThreeOrMore() {
        QFETCH(QList<double>, distances);
        QFETCH(QList<bool>, expected);
        QCOMPARE(Pose::nearCopies(distances), expected);
    }

    void rankedPutsTheFurthestFirstAndKeepsTiesInTheirOrder() {
        QCOMPARE(Pose::ranked({}), QList<int>());
        QCOMPARE(Pose::ranked({0.1, 0.5, 0.5, 0.9}), (QList<int>{3, 1, 2, 0}));
        QCOMPARE(Pose::ranked({0.3, 0.3, 0.3}), (QList<int>{0, 1, 2}));
        QCOMPARE(Pose::ranked({0.0, 0.2, 0.1}), (QList<int>{1, 2, 0}));
        QCOMPARE(Pose::ranked({0.3, -1.0, 0.1, -1.0}), (QList<int>{0, 2, 1, 3})); // unfiled ones last
        QCOMPARE(Pose::ranked({0.7, 0.7, 0.1, 0.7}), (QList<int>{0, 1, 3, 2}));
    }

    // --- The pose prompt ------------------------------------------------------

    void poseWordingIsExactlyWhatP4Measured() {
        QCOMPARE(Prompt::pose("a knight holding a lantern", "side view, facing left",
                              "walking, mid-stride with the legs wide apart", {"PXART"}),
                 QStringLiteral("PXART. The knight holding a lantern from image 1, drawn in the pose of the figure in "
                                "image 2, walking, mid-stride with the legs wide apart, side view, facing left, full "
                                "body, same pixel art style, same colours, flat solid magenta background"));
    }
    void poseWithoutTriggersStartsAtTheSubject() {
        QCOMPARE(Prompt::pose("a knight", "front view, facing the viewer", "standing still", {}),
                 QStringLiteral("The knight from image 1, drawn in the pose of the figure in image 2, standing still, "
                                "front view, facing the viewer, full body, same pixel art style, same colours, flat "
                                "solid magenta background"));
        QVERIFY(Prompt::pose("a knight", "v", "a", {"", "  "}).startsWith("The knight"));
    }
    void poseTriggersAreJoinedInOrder() {
        QVERIFY(Prompt::pose("a knight", "v", "a", {"ONE", "", "TWO"}).startsWith("ONE, TWO. The knight from"));
    }
    void poseDropsOnlyALeadingArticleOfTheDescription_data() {
        QTest::addColumn<QString>("description");
        QTest::addColumn<QString>("subject");
        QTest::newRow("a") << "a knight" << "The knight from image 1";
        QTest::newRow("an") << "an owl wizard" << "The owl wizard from image 1";
        QTest::newRow("the") << "the red fox" << "The red fox from image 1";
        QTest::newRow("capital") << "A Knight" << "The Knight from image 1";
        QTest::newRow("The") << "The fox" << "The fox from image 1";
        QTest::newRow("none") << "knight with a shield" << "The knight with a shield from image 1";
        QTest::newRow("word that starts like an article") << "anchor golem" << "The anchor golem from image 1";
        QTest::newRow("another") << "theodore the bard" << "The theodore the bard from image 1";
        QTest::newRow("inner article kept") << "knight with a lantern" << "The knight with a lantern from image 1";
        QTest::newRow("spaces and full stop") << "  a   knight  with a lantern. " << "The knight with a lantern from image 1";
    }
    void poseDropsOnlyALeadingArticleOfTheDescription() {
        QFETCH(QString, description);
        QFETCH(QString, subject);
        QVERIFY2(Prompt::pose(description, "v", "a").startsWith(subject), qPrintable(Prompt::pose(description, "v", "a")));
    }
    void poseOnGreenSaysGreen() {
        const QString text = Prompt::pose("a frog", "v", "a", {}, Prompt::Background::Green);
        QVERIFY(text.endsWith("flat solid green background"));
        QVERIFY(!text.contains("magenta"));
    }

    // --- Characters (pure) ------------------------------------------------------

    void idForMakesASlug_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("id");
        QTest::newRow("plain") << "Sir Lantern" << "sir-lantern";
        QTest::newRow("punctuation") << "Sir Lantern!" << "sir-lantern";
        QTest::newRow("accents") << QString::fromUtf8("Élodie Çedille") << "elodie-cedille";
        QTest::newRow("runs of separators") << "  --Hello,   World--  " << "hello-world";
        QTest::newRow("digits") << "R2 D2" << "r2-d2";
        QTest::newRow("underscore") << "a_b" << "a-b";
        QTest::newRow("nothing usable") << "!!!" << "";
        QTest::newRow("only other scripts") << QString::fromUtf8("日本") << "";
        QTest::newRow("empty") << "" << "";
        QTest::newRow("long") << QString(60, 'x') << QString(40, 'x');
        // The cut falls on the dash: the id must not end with it.
        QTest::newRow("cut on a dash") << QString(39, 'a') + " bbb" << QString(39, 'a');
    }
    void idForMakesASlug() {
        QFETCH(QString, name);
        QFETCH(QString, id);
        QCOMPARE(Characters::idFor(name), id);
        if (!id.isEmpty())
            QVERIFY(Characters::isValidId(id));
    }

    void isValidIdIsStrict_data() {
        QTest::addColumn<QString>("id");
        QTest::addColumn<bool>("valid");
        QTest::newRow("one letter") << "a" << true;
        QTest::newRow("slug") << "sir-lantern" << true;
        QTest::newRow("digits") << "r2-d2" << true;
        QTest::newRow("forty") << QString(40, 'a') << true;
        QTest::newRow("forty-one") << QString(41, 'a') << false;
        QTest::newRow("empty") << "" << false;
        QTest::newRow("leading dash") << "-a" << false;
        QTest::newRow("trailing dash") << "a-" << false;
        QTest::newRow("double dash") << "a--b" << false;
        QTest::newRow("upper case") << "A" << false;
        QTest::newRow("space") << "a b" << false;
        QTest::newRow("underscore") << "a_b" << false;
        QTest::newRow("accent") << QString::fromUtf8("é") << false;
        QTest::newRow("extension") << "a.json" << false;
        QTest::newRow("path") << "../x" << false;
        QTest::newRow("slash") << "a/b" << false;
        QTest::newRow("newline at the end") << "a\n" << false;
    }
    void isValidIdIsStrict() {
        QFETCH(QString, id);
        QFETCH(bool, valid);
        QCOMPARE(Characters::isValidId(id), valid);
    }

    void fromSpriteLocksThePaletteIntoTheRecipe() {
        const QStringList palette = {"#102030", "#a0b0c0", "#ff8800"};
        QString error;
        const Character c = Character::fromSprite(fakeSprite(palette), fakeRaw(), "sir-lantern", "Sir Lantern", "", &error);
        QVERIFY2(c.isValid(), qPrintable(error));
        QCOMPARE(c.palette, (QList<QRgb>{qRgb(0x10, 0x20, 0x30), qRgb(0xa0, 0xb0, 0xc0), qRgb(0xff, 0x88, 0x00)}));
        // The stored recipe had another palette; the character's wins.
        QCOMPARE(c.recipe.palette, c.palette);
        QCOMPARE(c.recipe.colors, 6); // the rest of the recipe is the sprite's
        // The sprite's grid was left to detection: poses are pinned to its size.
        QCOMPARE(c.recipe.grid.columns, 16);
        QCOMPARE(c.recipe.grid.rows, 24);
        QCOMPARE(c.spriteId, QStringLiteral("2026-11-29-aaaaaa"));
        QCOMPARE(c.rawId, QStringLiteral("2026-11-29-bbbbbb"));
        QCOMPARE(c.size, QSize(16, 24));
        QCOMPARE(c.background, QStringLiteral("green"));
        QCOMPARE(c.description, QStringLiteral("a knight with a lantern"));
        QCOMPARE(c.loras.size(), 1);
        QCOMPARE(c.loras[0].first, QStringLiteral("pix"));
        QCOMPARE(c.loras[0].second, 0.6);
    }

    void fromSpriteKeepsAGridThatWasPinned() {
        LibraryEntry sprite = fakeSprite({"#102030"});
        FinishRecipe recipe;
        recipe.grid.longest = 24;
        sprite.metadata["finish"] = recipeToJson(recipe);
        const Character c = Character::fromSprite(sprite, fakeRaw(), "a", "A", "", nullptr);
        QVERIFY(c.isValid());
        QCOMPARE(c.recipe.grid.longest, 24);
        QCOMPARE(c.recipe.grid.columns, 0);
    }

    void fromSpriteTakesAGivenDescriptionAndRefusesWhatCannotBeLocked() {
        QString error;
        const Character given =
            Character::fromSprite(fakeSprite({"#102030"}), fakeRaw(), "a", "A", "  a   tall   owl ", &error);
        QCOMPARE(given.description, QStringLiteral("a tall owl"));

        error.clear();
        QVERIFY(!Character::fromSprite(fakeSprite({}), fakeRaw(), "a", "A", "", &error).isValid());
        QVERIFY(!error.isEmpty());

        error.clear();
        QVERIFY(!Character::fromSprite(fakeSprite({"#102030"}, ""), fakeRaw(), "a", "A", "  ", &error).isValid());
        QVERIFY(!error.isEmpty());

        LibraryEntry noRecipe = fakeSprite({"#102030"});
        noRecipe.metadata["finish"] = QJsonObject{{"key", QJsonObject{{"mode", "nonsense"}}}};
        error.clear();
        QVERIFY(!Character::fromSprite(noRecipe, fakeRaw(), "a", "A", "", &error).isValid());
        QVERIFY(!error.isEmpty());
    }

    void characterJsonRoundTrips() {
        Character c = Character::fromSprite(fakeSprite({"#102030", "#a0b0c0"}), fakeRaw(), "sir-lantern", "Sir Lantern", "", nullptr);
        QVERIFY(c.isValid());
        c.created = QDateTime(QDate(2026, 11, 29), QTime(10, 20, 30), Qt::UTC);
        QString error;
        const Character back = Character::fromJson(c.toJson(), &error);
        QVERIFY2(back.isValid(), qPrintable(error));
        QCOMPARE(back.id, c.id);
        QCOMPARE(back.name, c.name);
        QCOMPARE(back.description, c.description);
        QCOMPARE(back.created, c.created);
        QCOMPARE(back.spriteId, c.spriteId);
        QCOMPARE(back.rawId, c.rawId);
        QCOMPARE(back.size, c.size);
        QCOMPARE(back.background, c.background);
        QCOMPARE(back.palette, c.palette);
        QCOMPARE(back.loras, c.loras);
        QCOMPARE(QJsonDocument(recipeToJson(back.recipe)).toJson(), QJsonDocument(recipeToJson(c.recipe)).toJson());
        QCOMPARE(back.toJson(), c.toJson());
    }

    void characterFromJsonKeepsThePaletteWhateverTheRecipeSays() {
        Character c = Character::fromSprite(fakeSprite({"#102030", "#a0b0c0"}), fakeRaw(), "a", "A", "", nullptr);
        QJsonObject json = c.toJson();
        FinishRecipe other;
        other.palette = {qRgb(9, 9, 9)};
        json["finish"] = recipeToJson(other);
        const Character back = Character::fromJson(json);
        QVERIFY(back.isValid());
        QCOMPARE(back.palette, c.palette);
        QCOMPARE(back.recipe.palette, c.palette);
    }

    void characterFromJsonRefusesWhatCannotBeUsed_data() {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("no id") << "id" << QJsonValue("");
        QTest::newRow("bad id") << "id" << QJsonValue("../x");
        QTest::newRow("bad colour") << "palette" << QJsonValue(QJsonArray{"#102030", "nonsense"});
        QTest::newRow("no palette") << "palette" << QJsonValue(QJsonArray());
        QTest::newRow("no reference") << "raw" << QJsonValue("");
        QTest::newRow("bad sprite id") << "sprite" << QJsonValue("nope");
    }
    void characterFromJsonRefusesWhatCannotBeUsed() {
        QFETCH(QString, key);
        QFETCH(QJsonValue, value);
        Character c = Character::fromSprite(fakeSprite({"#102030", "#a0b0c0"}), fakeRaw(), "a", "A", "", nullptr);
        QJsonObject json = c.toJson();
        json[key] = value;
        QString error;
        QVERIFY(!Character::fromJson(json, &error).isValid());
        QVERIFY(!error.isEmpty());
    }

    // --- The character store --------------------------------------------------

    void addWritesOnceAndFindReadsItBack() {
        QTemporaryDir dir;
        Characters store(dir.filePath("characters"));
        Character c = Character::fromSprite(fakeSprite({"#102030", "#a0b0c0"}), fakeRaw(), "sir-lantern", "Sir Lantern", "", nullptr);
        QString error;
        QVERIFY2(store.add(c, &error), qPrintable(error));
        QVERIFY(QFileInfo(dir.filePath("characters/sir-lantern.json")).isFile());
        QVERIFY(!QFileInfo(dir.filePath("characters/sir-lantern.json.part")).exists());
        const Character back = store.find("sir-lantern", &error);
        QVERIFY2(back.isValid(), qPrintable(error));
        QCOMPARE(back.toJson(), Character::fromJson(c.toJson()).toJson());
        QCOMPARE(store.list().size(), 1);
        QCOMPARE(store.list().first().id, QStringLiteral("sir-lantern"));
    }

    void addRefusesAnIdInUseAndLeavesTheFileUntouched() {
        QTemporaryDir dir;
        Characters store(dir.filePath("characters"));
        Character first = Character::fromSprite(fakeSprite({"#102030", "#a0b0c0"}), fakeRaw(), "sir-lantern", "Sir Lantern", "", nullptr);
        QVERIFY(store.add(first));
        const QString path = dir.filePath("characters/sir-lantern.json");
        const QByteArray before = readFile(path);
        QVERIFY(!before.isEmpty());

        Character second = Character::fromSprite(fakeSprite({"#ff0000"}, "a different knight"), fakeRaw(), "sir-lantern", "Impostor", "", nullptr);
        QString error;
        QVERIFY(!store.add(second, &error));
        QVERIFY2(error.contains("sir-lantern"), qPrintable(error));
        QCOMPARE(readFile(path), before);
        QCOMPARE(store.find("sir-lantern").name, QStringLiteral("Sir Lantern"));
        // No half-written file stays behind.
        QCOMPARE(QDir(dir.filePath("characters")).entryList(QDir::Files), QStringList{"sir-lantern.json"});
    }

    void addRefusesAnInvalidIdAndWritesNothing() {
        QTemporaryDir dir;
        Characters store(dir.filePath("characters"));
        Character c = Character::fromSprite(fakeSprite({"#102030"}), fakeRaw(), "../evil", "Evil", "", nullptr);
        QString error;
        QVERIFY(!store.add(c, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!QFileInfo(dir.filePath("evil.json")).exists());
        QVERIFY(QDir(dir.filePath("characters")).entryList(QDir::Files).isEmpty());
    }

    void findAndListHandleDamagedFiles() {
        QTemporaryDir dir;
        Characters store(dir.filePath("characters"));
        for (const QString &id : {"alpha", "gamma"}) {
            Character c = Character::fromSprite(fakeSprite({"#102030"}), fakeRaw(), id, id, "", nullptr);
            QVERIFY(store.add(c));
        }
        writeFile(dir.filePath("characters/bad.json"), "{not json");
        // A file that names another id than its own.
        Character other = Character::fromSprite(fakeSprite({"#102030"}), fakeRaw(), "other", "other", "", nullptr);
        writeFile(dir.filePath("characters/liar.json"), QJsonDocument(other.toJson()).toJson());

        QString error;
        QVERIFY(!store.find("bad", &error).isValid());
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(!store.find("liar", &error).isValid());
        QVERIFY(!error.isEmpty());
        error.clear();
        QVERIFY(!store.find("missing", &error).isValid());
        QVERIFY(error.isEmpty()); // absent is not damaged
        QStringList ids;
        for (const Character &c : store.list())
            ids << c.id;
        QCOMPARE(ids, (QStringList{"alpha", "gamma"}));
    }

    void findDoesNotLeaveTheFolder() {
        QTemporaryDir dir;
        Character c = Character::fromSprite(fakeSprite({"#102030"}), fakeRaw(), "x", "x", "", nullptr);
        writeFile(dir.filePath("x.json"), QJsonDocument(c.toJson()).toJson());
        QDir().mkpath(dir.filePath("characters"));
        Characters store(dir.filePath("characters"));
        QVERIFY(!store.find("../x").isValid());
    }

    // --- pixgen character -------------------------------------------------------

    void characterNewListShowEndToEnd() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli sprite = pixgen({"sprite", "a knight with a lantern", "--size", "16", "--count", "1", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(sprite.exit == 0, sprite.err.constData());
        const QJsonObject s = sprite.json()["sprites"].toArray().at(0).toObject();
        const QString spriteId = s["id"].toString(), rawId = s["raw"].toObject()["id"].toString();
        const QJsonArray spritePalette = s["palette"].toObject()["colors"].toArray();
        QVERIFY(!spritePalette.isEmpty());

        const Cli made = pixgen({"character", "new", spriteId, "--name", "Sir Lantern!", "--json"}, sb.env);
        QVERIFY2(made.exit == 0, made.err.constData());
        const QJsonObject c = made.json();
        QCOMPARE(c["id"].toString(), QStringLiteral("sir-lantern"));
        QCOMPARE(c["name"].toString(), QStringLiteral("Sir Lantern!"));
        QCOMPARE(c["description"].toString(), QStringLiteral("a knight with a lantern"));
        QCOMPARE(c["sprite"].toString(), spriteId);
        QCOMPARE(c["raw"].toString(), rawId);
        QCOMPARE(c["size"].toArray(), (QJsonArray{16, 16}));
        QCOMPARE(c["background"].toString(), QStringLiteral("magenta"));
        QCOMPARE(lower(c["palette"].toArray()), lower(spritePalette));
        QCOMPARE(lower(c["finish"].toObject()["palette"].toArray()), lower(spritePalette));
        QCOMPARE(c["loras"].toArray().size(), 1);
        QCOMPARE(c["loras"].toArray().at(0).toObject()["id"].toString(), QStringLiteral("pix"));
        QCOMPARE(c["loras"].toArray().at(0).toObject()["strength"].toDouble(), 0.8);

        // It is a file in the sandbox's data folder, and the same as show says.
        const QString file = sb.characters() + "/sir-lantern.json";
        QVERIFY(QFileInfo(file).isFile());
        QCOMPARE(QJsonDocument::fromJson(readFile(file)).object(), c);
        const Cli shown = pixgen({"character", "show", "sir-lantern", "--json"}, sb.env);
        QCOMPARE(shown.exit, 0);
        QCOMPARE(shown.json(), c);
        const Cli list = pixgen({"character", "list", "--json"}, sb.env);
        QCOMPARE(list.exit, 0);
        QCOMPARE(list.json()["characters"].toArray(), QJsonArray{c});
        const Cli text = pixgen({"character", "list"}, sb.env);
        QCOMPARE(text.exit, 0);
        QVERIFY(text.outText().contains("sir-lantern"));
        QVERIFY(pixgen({"character", "show", "sir-lantern"}, sb.env).outText().contains("a knight with a lantern"));

        // The character took nothing from the library and ran no model.
        QCOMPARE(Library(sb.library()).list().size(), 2);
        QCOMPARE(sb.imageCalls().size(), 1);
    }

    void characterNewRefusals() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made made = makeCharacter(sb);
        QVERIFY(!made.sprite.isEmpty());
        const QString file = sb.characters() + "/sir-lantern.json";
        const QByteArray before = readFile(file);
        QVERIFY(!before.isEmpty());

        // The id is taken: exit 2 and the file is as it was.
        const Cli again = pixgen({"character", "new", made.sprite, "--name", "Sir Lantern"}, sb.env);
        QCOMPARE(again.exit, 2);
        QVERIFY2(again.errText().contains("sir-lantern"), qPrintable(again.errText()));
        QCOMPARE(readFile(file), before);

        struct Row {
            QStringList args;
            QString why;
        };
        const QList<Row> rows = {
            {{"character", "new", made.sprite}, "no --name"},
            {{"character", "new", made.sprite, "--name", "   "}, "blank name"},
            {{"character", "new", made.sprite, "--name", "!!!"}, "no id can be made"},
            {{"character", "new", made.sprite, "--name", "X", "--id", "Bad_Id"}, "bad --id"},
            {{"character", "new", "2026-11-29-ffffff", "--name", "Ghost"}, "unknown sprite"},
            {{"character", "new", made.raw, "--name", "Ghost"}, "a raw image is not a sprite"},
            {{"character", "show", "nobody"}, "unknown character"},
            {{"character", "dance"}, "unknown action"},
        };
        for (const Row &row : rows) {
            const Cli run = pixgen(row.args, sb.env);
            QVERIFY2(run.exit == 2, qPrintable(row.why + ": " + run.errText()));
        }
        // Nothing but the first character exists.
        QCOMPARE(QDir(sb.characters()).entryList(QDir::Files), QStringList{"sir-lantern.json"});
    }

    // --- pixgen pose --------------------------------------------------------------

    void poseRanksCandidatesFurthestFirstAndMarksTheCopy() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made made = makeCharacter(sb);
        QVERIFY(!made.sprite.isEmpty());
        const QByteArray rawPng = readFile(Library(sb.library()).find(made.raw).image);
        const QByteArray rawSidecar = readFile(Library(sb.library()).find(made.raw).sidecar);

        // The same seed as the reference, so the fake draws the reference
        // again: the first candidate is a perfect copy, then seeds 101, 102.
        const Cli run = pixgen({"pose", "sir-lantern", "--direction", "left", "--pose", "walk", "--count", "3", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        QCOMPARE(json["character"].toString(), QStringLiteral("sir-lantern"));
        QCOMPARE(json["pose"].toObject(),
                 (QJsonObject{{"direction", "left"}, {"pose", "walk"}, {"template", "left-walk"}}));
        QCOMPARE(json["prompt"].toString(),
                 QStringLiteral("PXART. The knight with a lantern from image 1, drawn in the pose of the figure in "
                                "image 2, walking, mid-stride with the legs wide apart, side view, facing left, full "
                                "body, same pixel art style, same colours, flat solid magenta background"));
        const QJsonArray sprites = json["sprites"].toArray();
        QCOMPARE(sprites.size(), 3);
        // Furthest first, strictly, and the copy is last and the only one marked.
        QVERIFY(sprites[0].toObject()["distance"].toDouble() > sprites[1].toObject()["distance"].toDouble());
        QVERIFY(sprites[1].toObject()["distance"].toDouble() > 0.0);
        QCOMPARE(sprites[2].toObject()["distance"].toDouble(), 0.0);
        QCOMPARE(sprites[0].toObject()["nearCopy"].toBool(), false);
        QCOMPARE(sprites[1].toObject()["nearCopy"].toBool(), false);
        QCOMPARE(sprites[2].toObject()["nearCopy"].toBool(), true);
        QCOMPARE(sprites[2].toObject()["seed"].toInt(), 100);
        QCOMPARE(QSet<int>({sprites[0].toObject()["seed"].toInt(), sprites[1].toObject()["seed"].toInt()}), QSet<int>({101, 102}));

        // One engine call for the sprite, one for the poses: two -r in the
        // order reference, template, and the flag that numbers them.
        const QList<QStringList> calls = sb.imageCalls();
        QCOMPARE(calls.size(), 2);
        const QStringList &call = calls.last();
        const QStringList refs = Sandbox::allAfter(call, "--ref-image");
        QCOMPARE(refs.size(), 2);
        QCOMPARE(refs[0], Library(sb.library()).find(made.raw).image);
        QVERIFY2(refs[1].endsWith("/template.png"), qPrintable(refs[1]));
        QVERIFY(call.contains("--increase-ref-index"));
        QCOMPARE(Sandbox::after(call, "--batch-count"), QStringLiteral("3"));
        QCOMPARE(Sandbox::after(call, "--seed"), QStringLiteral("100"));
        QVERIFY(Sandbox::after(call, "--prompt").contains("<lora:pix:0.8>"));
        // The sprite's call has no reference.
        QVERIFY(!calls.first().contains("--ref-image"));
        QVERIFY(!calls.first().contains("--increase-ref-index"));
        QCOMPARE(sb.jobFolders(), QStringList());

        // Library: reference, its sprite, then 3 raws and 3 sprites; the
        // reference's own files are as they were.
        Library library(sb.library());
        QCOMPARE(library.list().size(), 8);
        QCOMPARE(readFile(library.find(made.raw).image), rawPng);
        QCOMPARE(readFile(library.find(made.raw).sidecar), rawSidecar);

        // The best candidate's sidecar, and its raw's.
        const QJsonObject first = sprites[0].toObject();
        const LibraryEntry sprite = library.find(first["id"].toString());
        const LibraryEntry raw = library.find(first["raw"].toObject()["id"].toString());
        QVERIFY(sprite.isValid() && raw.isValid());
        for (const LibraryEntry &entry : {sprite, raw}) {
            const QJsonObject &m = entry.metadata;
            QCOMPARE(m["character"].toString(), QStringLiteral("sir-lantern"));
            QCOMPARE(m["references"].toArray(),
                     (QJsonArray{QJsonObject{{"library", made.raw}}, QJsonObject{{"template", "left-walk"}}}));
            QCOMPARE(m["pose"].toObject(),
                     (QJsonObject{{"direction", "left"}, {"pose", "walk"}, {"template", "left-walk"}}));
            QCOMPARE(m["description"].toString(), QStringLiteral("a knight with a lantern"));
            // The licences name the model, the LoRA and the template.
            QMap<QString, QJsonObject> byKind;
            for (const QJsonValue &l : m["licences"].toArray())
                byKind.insert(l.toObject()["for"].toString(), l.toObject());
            QCOMPARE(byKind.size(), 3);
            QCOMPARE(byKind["template"]["id"].toString(), QStringLiteral("left-walk"));
            QCOMPARE(byKind["template"]["licence"].toObject()["id"].toString(), QStringLiteral("CC0-1.0"));
            QCOMPARE(byKind["template"]["licence"].toObject()["class"].toString(), QStringLiteral("sellable"));
            QCOMPARE(byKind["model"]["id"].toString(), QStringLiteral("ref"));
            QCOMPARE(byKind["lora"]["id"].toString(), QStringLiteral("pix"));
        }
        QCOMPARE(sprite.metadata["source"].toString(), raw.id);

        // Finished with the character's palette and size: every opaque pixel
        // of every pose sprite is one of the locked colours.
        const QSet<QRgb> locked = colourSet(made.palette);
        QVERIFY(!locked.isEmpty());
        for (const QJsonValue &v : sprites) {
            const QImage image(v.toObject()["path"].toString());
            QCOMPARE(image.size(), QSize(16, 16));
            QCOMPARE(v.toObject()["size"].toArray(), (QJsonArray{16, 16}));
            int opaque = 0, outside = 0;
            countColours(image, locked, &opaque, &outside);
            QVERIFY2(opaque > 0, "the sprite is empty");
            QCOMPARE(outside, 0);
            // The sprite's recorded palette is a subset of the locked one.
            for (const QString &hex : lower(v.toObject()["palette"].toObject()["colors"].toArray()))
                QVERIFY2(lower(made.palette).contains(hex), qPrintable(hex));
        }
    }

    void poseNearCopiesNeedARunOfThree() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const Cli run = pixgen({"pose", "sir-lantern", "--count", "2", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonArray sprites = run.json()["sprites"].toArray();
        QCOMPARE(sprites.size(), 2);
        QCOMPARE(sprites[0].toObject()["seed"].toInt(), 101);
        QCOMPARE(sprites[1].toObject()["distance"].toDouble(), 0.0);
        QCOMPARE(sprites[0].toObject()["nearCopy"].toBool(), false);
        QCOMPARE(sprites[1].toObject()["nearCopy"].toBool(), false);
    }

    void poseDefaultsAreFrontStandingAndFourImages() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const Cli run = pixgen({"pose", "sir-lantern", "--seed", "5", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["pose"].toObject(),
                 (QJsonObject{{"direction", "front"}, {"pose", "stand"}, {"template", "front-stand"}}));
        QCOMPARE(run.json()["sprites"].toArray().size(), 4);
        QVERIFY(run.json()["prompt"].toString().contains(", standing still, front view, facing the viewer, full body,"));
    }

    void poseTextOutputMarksNearCopiesAndWarnsOfNothingSellable() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const Cli run = pixgen({"pose", "sir-lantern", "--count", "3", "--seed", "100"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QStringList lines = run.outText().split('\n', Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), 3);
        QVERIFY(!lines[0].contains("near-copy"));
        QVERIFY(!lines[1].contains("near-copy"));
        QVERIFY2(lines[2].contains("near-copy"), qPrintable(run.outText()));
        // Everything here is sellable: no licence warning.
        QVERIFY2(!run.errText().contains("restricted") && !run.errText().contains("CC0"), qPrintable(run.errText()));
    }

    void poseLoraNoneDropsTheCharactersLoraAndItsTrigger() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const Cli run = pixgen({"pose", "sir-lantern", "--count", "1", "--seed", "7", "--lora", "none", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QVERIFY(run.json()["loras"].toArray().isEmpty());
        QVERIFY(!run.json()["prompt"].toString().contains("PXART"));
        QVERIFY(!Sandbox::after(sb.imageCalls().last(), "--prompt").contains("<lora:"));
    }

    void poseWithAnOwnTemplateIsRestrictedAndSaysSo() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QString own = sb.dir.filePath("mine.png");
        QVERIFY(solid(64, 64, qRgb(255, 255, 255)).save(own));

        const Cli run = pixgen({"pose", "sir-lantern", "--template", own, "--count", "1", "--seed", "9"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QVERIFY2(run.errText().contains("restricted"), qPrintable(run.errText()));
        QVERIFY2(run.errText().contains("mine.png"), qPrintable(run.errText()));
        const QString id = run.outText().split("  ").first().trimmed();
        const LibraryEntry sprite = Library(sb.library()).find(id);
        QVERIFY2(sprite.isValid(), qPrintable(run.outText()));
        const QJsonArray references = sprite.metadata["references"].toArray();
        QCOMPARE(references.size(), 2);
        QCOMPARE(references[1].toObject(), (QJsonObject{{"file", "mine.png"}}));
        QVERIFY(!references[1].toObject().contains("template"));
        QCOMPARE(sprite.metadata["pose"].toObject()["template"].toString(), QStringLiteral("mine.png"));
        QJsonObject templateLicence;
        for (const QJsonValue &l : sprite.metadata["licences"].toArray())
            if (l.toObject()["for"].toString() == "template")
                templateLicence = l.toObject();
        QCOMPARE(templateLicence["id"].toString(), QStringLiteral("mine.png"));
        QCOMPARE(templateLicence["licence"].toObject()["id"].toString(), QStringLiteral("unknown"));
        QCOMPARE(templateLicence["licence"].toObject()["class"].toString(), QStringLiteral("restricted"));
        // The engine got two references still.
        QCOMPARE(Sandbox::allAfter(sb.imageCalls().last(), "--ref-image").size(), 2);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void poseRefusalsChangeNothing_data() {
        QTest::addColumn<QStringList>("args");
        QTest::addColumn<int>("status");
        QTest::addColumn<QString>("mentions"); // a stable fragment of the message
        QTest::newRow("unknown character") << QStringList{"pose", "nobody"} << 2 << "nobody";
        QTest::newRow("bad direction") << QStringList{"pose", "sir-lantern", "--direction", "up"} << 2 << "up";
        QTest::newRow("bad pose") << QStringList{"pose", "sir-lantern", "--pose", "dance"} << 2 << "dance";
        QTest::newRow("arms raised from the left")
            << QStringList{"pose", "sir-lantern", "--direction", "left", "--pose", "arms-raised"} << 2 << "it has: front";
        QTest::newRow("jump from the front")
            << QStringList{"pose", "sir-lantern", "--pose", "jump"} << 2 << "it has: left, right";
        QTest::newRow("model without references") << QStringList{"pose", "sir-lantern", "--model", "plain"} << 2
                                                    << "does not draw from reference";
        QTest::newRow("unknown model") << QStringList{"pose", "sir-lantern", "--model", "nope"} << 2 << "nope";
        QTest::newRow("template file missing") << QStringList{"pose", "sir-lantern", "--template", "/nonexistent/figure.png"} << 2
                                               << "figure.png";
        QTest::newRow("count 0") << QStringList{"pose", "sir-lantern", "--count", "0"} << 2 << "count";
        QTest::newRow("count 9") << QStringList{"pose", "sir-lantern", "--count", "9"} << 2 << "count";
    }
    void poseRefusalsChangeNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QStringList, args);
        QFETCH(int, status);
        QFETCH(QString, mentions);
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen(args, sb.env);
        QVERIFY2(run.exit == status, qPrintable(run.errText()));
        QVERIFY2(run.errText().contains(mentions), qPrintable(run.errText()));
        QVERIFY(run.out.isEmpty());
        verifyNothingHappened(sb, before, 1);
    }

    void poseWithAnUnreadableTemplateIsRefusedBeforeTheEngine() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QString notAnImage = sb.dir.filePath("figure.png");
        QVERIFY(writeFile(notAnImage, "this is not a PNG"));
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen({"pose", "sir-lantern", "--template", notAnImage}, sb.env);
        QCOMPARE(run.exit, 2);
        QVERIFY2(run.errText().contains("figure.png"), qPrintable(run.errText()));
        verifyNothingHappened(sb, before, 1);
    }

    void poseWhoseReferenceIsGoneFailsWithoutTheEngine() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made made = makeCharacter(sb);
        QVERIFY(!made.sprite.isEmpty());
        const LibraryEntry raw = Library(sb.library()).find(made.raw);
        QVERIFY(QFile::remove(raw.image));
        QVERIFY(QFile::remove(raw.sidecar));
        const QStringList before = libraryIds(sb);
        const Cli run = pixgen({"pose", "sir-lantern"}, sb.env);
        QCOMPARE(run.exit, 1);
        QVERIFY2(run.errText().contains(made.raw), qPrintable(run.errText()));
        verifyNothingHappened(sb, before, 1);
    }

    // --- pixgen refinish and characters ------------------------------------------

    void refinishOfAPoseSpriteKeepsTheLockedPalette() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const Cli pose = pixgen({"pose", "sir-lantern", "--count", "1", "--seed", "40", "--json"}, sb.env);
        QVERIFY2(pose.exit == 0, pose.err.constData());
        const QString id = pose.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const QStringList before = libraryIds(sb);

        QStringList palette = {"refinish", id, "--palette", "#112233,#445566"};
        for (const QStringList &args : {palette, QStringList{"refinish", id, "--colors", "4"}}) {
            const Cli run = pixgen(args, sb.env);
            QCOMPARE(run.exit, 2);
            QVERIFY2(run.errText().contains("sir-lantern"), qPrintable(run.errText()));
            QCOMPARE(libraryIds(sb), before); // nothing was filed
        }
        // Another size is fine, and keeps the locked palette.
        const Cli sized = pixgen({"refinish", id, "--size", "8", "--json"}, sb.env);
        QVERIFY2(sized.exit == 0, sized.err.constData());
        const QJsonObject result = sized.json()["sprites"].toArray().at(0).toObject();
        QCOMPARE(result["size"].toArray(), (QJsonArray{8, 8}));
        QCOMPARE(libraryIds(sb).size(), before.size() + 1);
        const QJsonObject made = Library(sb.library()).find(result["id"].toString()).metadata;
        QCOMPARE(made["character"].toString(), QStringLiteral("sir-lantern"));
        const QJsonObject character = pixgen({"character", "show", "sir-lantern", "--json"}, sb.env).json();
        const QSet<QRgb> locked = colourSet(character["palette"].toArray());
        int opaque = 0, outside = 0;
        countColours(QImage(result["path"].toString()), locked, &opaque, &outside);
        QVERIFY(opaque > 0);
        QCOMPARE(outside, 0);
    }

    void refinishOfARawImageOfACharacterStartsFromTheCharactersFinish() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made made = makeCharacter(sb);
        QVERIFY(!made.sprite.isEmpty());
        const Cli pose = pixgen({"pose", "sir-lantern", "--count", "1", "--seed", "77", "--json"}, sb.env);
        QVERIFY2(pose.exit == 0, pose.err.constData());
        const QString raw = pose.json()["sprites"].toArray().at(0).toObject()["raw"].toObject()["id"].toString();
        const QStringList before = libraryIds(sb);

        QCOMPARE(pixgen({"refinish", raw, "--colors", "3"}, sb.env).exit, 2);
        QCOMPARE(libraryIds(sb), before);

        const Cli run = pixgen({"refinish", raw, "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject result = run.json()["sprites"].toArray().at(0).toObject();
        QCOMPARE(result["size"].toArray(), (QJsonArray{16, 16}));
        int opaque = 0, outside = 0;
        countColours(QImage(result["path"].toString()), colourSet(made.palette), &opaque, &outside);
        QVERIFY(opaque > 0);
        QCOMPARE(outside, 0);

        // The character gone: the palette cannot be locked, so nothing is made.
        QVERIFY(QFile::remove(sb.characters() + "/sir-lantern.json"));
        const QStringList mid = libraryIds(sb);
        const Cli gone = pixgen({"refinish", raw}, sb.env);
        QCOMPARE(gone.exit, 1);
        QVERIFY2(gone.errText().contains("sir-lantern"), qPrintable(gone.errText()));
        QCOMPARE(libraryIds(sb), mid);
    }

    void poseWithAJpegTemplateGivesTheEngineAPng() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QString own = sb.dir.filePath("figure.jpg");
        QVERIFY(solid(64, 64, qRgb(200, 200, 200)).save(own, "JPG"));
        QVERIFY(readFile(own).startsWith("\xff\xd8"));
        // The fake engine refuses a reference that is not a PNG, as sd-cli does.
        const Cli run = pixgen({"pose", "sir-lantern", "--template", own, "--count", "1", "--seed", "9", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["pose"].toObject()["template"].toString(), QStringLiteral("figure.jpg"));
        const QStringList refs = Sandbox::allAfter(sb.imageCalls().last(), "--ref-image");
        QCOMPARE(refs.size(), 2);
        QVERIFY(refs[1].endsWith("/template.png"));
    }

    // --- pixgen sheet ---------------------------------------------------------------

    void sheetDrawsFourteenRunsAndPacksSixteenCells() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made made = makeCharacter(sb);
        QVERIFY(!made.sprite.isEmpty());
        // --count 1: a run of one cell draws one image, the two side strides
        // share a run of two.
        const Cli run = pixgen({"sheet", "sir-lantern", "--count", "1", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        QCOMPARE(json["character"].toString(), QStringLiteral("sir-lantern"));

        const QList<QStringList> calls = sb.imageCalls();
        QCOMPARE(calls.size(), 1 + 14);
        struct Expect {
            const char *direction, *pose;
        };
        const QList<Expect> order = {{"front", "walk"}, {"front", "stand"}, {"front", "walk-b"}, {"front", "arms-raised"},
                                     {"left", "walk"},  {"left", "stand"},  {"left", "jump"},    {"right", "walk"},
                                     {"right", "stand"}, {"right", "jump"}, {"back", "walk"},    {"back", "stand"},
                                     {"back", "walk-b"}, {"back", "lying"}};
        for (int i = 0; i < 14; ++i) {
            const QStringList &call = calls[1 + i];
            const Pose::Spec spec = Pose::spec(order[i].direction, order[i].pose);
            QVERIFY(spec.isValid());
            const QString prompt = Sandbox::after(call, "--prompt");
            QVERIFY2(prompt.contains(", " + spec.action + ", " + spec.view + ", full body,"),
                     qPrintable(QString("run %1: %2").arg(i).arg(prompt)));
            QCOMPARE(Sandbox::allAfter(call, "--ref-image").size(), 2);
            QVERIFY(call.contains("--increase-ref-index"));
            QCOMPARE(Sandbox::after(call, "--batch-count"), QString::number(i == 4 || i == 7 ? 2 : 1));
            // Seeds count up across the runs, one per image.
            QCOMPARE(Sandbox::after(call, "--seed"), QString::number(100 + i + (i > 4 ? 1 : 0) + (i > 7 ? 1 : 0)));
        }
        QCOMPARE(sb.jobFolders(), QStringList());

        // The report: 16 cells in layout order, each with a sprite.
        const QJsonArray cells = json["cells"].toArray();
        QCOMPARE(cells.size(), 16);
        const QList<Pose::Cell> layout = Pose::walkSheet();
        QStringList cellSprites;
        for (int i = 0; i < 16; ++i) {
            QCOMPARE(cells[i].toObject()["name"].toString(), layout[i].name);
            QVERIFY(!cells[i].toObject()["sprite"].isNull());
            cellSprites << cells[i].toObject()["sprite"].toString();
        }
        QVERIFY(cellSprites[4] != cellSprites[6]); // the two side strides are two images
        QVERIFY(cellSprites[8] != cellSprites[10]);

        // Every candidate is in the library as a sprite of the character.
        Library library(sb.library());
        for (const QJsonValue &c : cells) {
            const QJsonArray list = c.toObject()["candidates"].toArray();
            for (const QJsonValue &v : list)
                QVERIFY(library.find(v.toObject()["id"].toString()).isValid());
        }
        int sprites = 0, raws = 0, sheets = 0;
        for (const LibraryEntry &e : library.list()) {
            if (e.kind() == "sprite" && e.metadata["character"].toString() == "sir-lantern")
                ++sprites;
            else if (e.kind() == "raw" && e.metadata["character"].toString() == "sir-lantern")
                ++raws;
            else if (e.kind() == "sheet")
                ++sheets;
        }
        QCOMPARE(sprites, 16); // 12 runs of one image and 2 of two
        QCOMPARE(raws, 16);
        QCOMPARE(sheets, 1);

        // The sheet: 4x4 cells of the character's size, each cell its sprite.
        const LibraryEntry sheet = library.find(json["id"].toString());
        QVERIFY(sheet.isValid());
        QCOMPARE(sheet.kind(), QStringLiteral("sheet"));
        QCOMPARE(sheet.image, json["path"].toString());
        const QImage packed(sheet.image);
        QCOMPARE(packed.size(), QSize(64, 64));
        const QJsonObject &m = sheet.metadata;
        QCOMPARE(m["character"].toString(), QStringLiteral("sir-lantern"));
        QCOMPARE(m["frame"].toArray(), (QJsonArray{16, 16}));
        QCOMPARE(m["size"].toArray(), (QJsonArray{64, 64}));
        QCOMPARE(m["columns"].toInt(), 4);
        QCOMPARE(m["rows"].toInt(), 4);
        const QJsonArray metaCells = m["cells"].toArray();
        QCOMPARE(metaCells.size(), 16);
        for (int i = 0; i < 16; ++i) {
            QCOMPARE(metaCells[i].toObject()["name"].toString(), layout[i].name);
            QCOMPARE(metaCells[i].toObject()["sprite"].toString(), cellSprites[i]);
            const QImage sprite = QImage(library.find(cellSprites[i]).image).convertToFormat(QImage::Format_ARGB32);
            const QImage cell = packed.copy((i % 4) * 16, (i / 4) * 16, 16, 16).convertToFormat(QImage::Format_ARGB32);
            QVERIFY2(cell == sprite, qPrintable("cell " + layout[i].name + " is not its sprite"));
        }

        // The atlas: frames named after the cells, a ping-pong tag per row.
        const QJsonObject atlas = m["atlas"].toObject();
        const QJsonArray frames = atlas["frames"].toArray();
        QCOMPARE(frames.size(), 16);
        for (int i = 0; i < 16; ++i) {
            QCOMPARE(frames[i].toObject()["filename"].toString(), layout[i].name);
            const QJsonObject rect = frames[i].toObject()["frame"].toObject();
            QCOMPARE(rect["x"].toInt(), (i % 4) * 16);
            QCOMPARE(rect["y"].toInt(), (i / 4) * 16);
            QCOMPARE(rect["w"].toInt(), 16);
        }
        const QJsonArray tags = atlas["meta"].toObject()["frameTags"].toArray();
        QCOMPARE(tags.size(), 4);
        const QStringList tagNames = {"walk-front", "walk-left", "walk-right", "walk-back"};
        for (int r = 0; r < 4; ++r) {
            QCOMPARE(tags[r].toObject()["name"].toString(), tagNames[r]);
            QCOMPARE(tags[r].toObject()["from"].toInt(), r * 4);
            QCOMPARE(tags[r].toObject()["to"].toInt(), r * 4 + 2);
            QCOMPARE(tags[r].toObject()["direction"].toString(), QStringLiteral("pingpong"));
        }

        // Licences: the model, the LoRA and each of the 14 templates, once.
        QStringList keys;
        QSet<QString> templates;
        for (const QJsonValue &l : m["licences"].toArray()) {
            keys << l.toObject()["for"].toString() + "/" + l.toObject()["id"].toString();
            if (l.toObject()["for"].toString() == "template")
                templates.insert(l.toObject()["id"].toString());
        }
        QCOMPARE(keys.size(), 16);
        QCOMPARE(QSet<QString>(keys.begin(), keys.end()).size(), 16);
        QVERIFY(keys.contains("model/ref"));
        QVERIFY(keys.contains("lora/pix"));
        const QStringList all = Pose::templateNames();
        QCOMPARE(templates, QSet<QString>(all.begin(), all.end()));
        QCOMPARE(json["licences"].toArray(), m["licences"].toArray());

        // The sheet's palette is the union of its cells' colours, all of them
        // the character's.
        QSet<QString> union_;
        for (const QString &id : cellSprites)
            for (const QString &hex : lower(library.find(id).metadata["palette"].toObject()["colors"].toArray()))
                union_.insert(hex);
        const QStringList sheetColours = lower(m["palette"].toObject()["colors"].toArray());
        QCOMPARE(QSet<QString>(sheetColours.begin(), sheetColours.end()), union_);
        QCOMPARE(sheetColours.size(), union_.size()); // each once
        QVERIFY(!union_.isEmpty());
        const QStringList locked = lower(made.palette);
        for (const QString &hex : sheetColours)
            QVERIFY2(locked.contains(hex), qPrintable(hex));
    }

    void sheetPicksTheBestNonCopyForEachCell() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        // Seed 100 is the reference's own, so run 0 holds a near-copy among
        // its three candidates; the sprites come from the others.
        const Cli run = pixgen({"sheet", "sir-lantern", "--count", "3", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QList<QStringList> calls = sb.imageCalls();
        QCOMPARE(calls.size(), 1 + 14);
        for (int i = 0; i < 14; ++i) {
            QCOMPARE(Sandbox::after(calls[1 + i], "--batch-count"), QStringLiteral("3"));
            QCOMPARE(Sandbox::after(calls[1 + i], "--seed"), QString::number(100 + 3 * i));
        }
        const QJsonArray cells = run.json()["cells"].toArray();
        QCOMPARE(cells.size(), 16);
        int copies = 0;
        for (int i = 0; i < 16; ++i) {
            const QJsonObject cell = cells[i].toObject();
            QStringList usable;
            for (const QJsonValue &c : cell["candidates"].toArray()) {
                if (c.toObject()["nearCopy"].toBool())
                    ++copies;
                else
                    usable << c.toObject()["id"].toString();
            }
            // The two strides of a side row take the first two of the run.
            const int within = (i == 6 || i == 10) ? 1 : 0;
            QVERIFY2(usable.size() > within, qPrintable(cell["name"].toString()));
            QCOMPARE(cell["sprite"].toString(), usable[within]);
        }
        QVERIFY2(copies > 0, "the seed of the reference should give a near-copy somewhere");
        // The copy of run 0 is never in the front-walk-1 cell.
        for (const QJsonValue &c : cells[0].toObject()["candidates"].toArray())
            if (c.toObject()["nearCopy"].toBool())
                QVERIFY(c.toObject()["id"].toString() != cells[0].toObject()["sprite"].toString());
    }

    // Sixteen distinct sprites of the character, from two pose runs.
    static QStringList characterSprites(const Sandbox &sb) {
        QStringList ids;
        for (const QString &seed : {"1", "20"}) {
            const Cli run = pixgen({"pose", "sir-lantern", "--count", "8", "--seed", seed, "--json"}, sb.env);
            if (run.exit != 0)
                return {};
            for (const QJsonValue &s : run.json()["sprites"].toArray())
                ids << s.toObject()["id"].toString();
        }
        return ids;
    }

    void sheetFromChosenCellsDrawsNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QStringList ids = characterSprites(sb);
        QCOMPARE(ids.size(), 16);
        const int callsBefore = sb.imageCalls().size();
        const Cli run = pixgen({"sheet", "sir-lantern", "--cells", ids.join(","), "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(sb.imageCalls().size(), callsBefore); // no engine call
        QCOMPARE(sb.jobFolders(), QStringList());
        const QJsonObject json = run.json();
        Library library(sb.library());
        const LibraryEntry sheet = library.find(json["id"].toString());
        QVERIFY(sheet.isValid());
        QCOMPARE(sheet.kind(), QStringLiteral("sheet"));
        const QImage packed(sheet.image);
        QCOMPARE(packed.size(), QSize(64, 64));
        const QList<Pose::Cell> layout = Pose::walkSheet();
        const QJsonArray cells = sheet.metadata["cells"].toArray();
        QCOMPARE(cells.size(), 16);
        for (int i = 0; i < 16; ++i) {
            QCOMPARE(cells[i].toObject()["name"].toString(), layout[i].name);
            QCOMPARE(cells[i].toObject()["sprite"].toString(), ids[i]);
            const QImage sprite = QImage(library.find(ids[i]).image).convertToFormat(QImage::Format_ARGB32);
            QVERIFY2(packed.copy((i % 4) * 16, (i / 4) * 16, 16, 16).convertToFormat(QImage::Format_ARGB32) == sprite,
                     qPrintable(layout[i].name));
        }
        QCOMPARE(sheet.metadata["character"].toString(), QStringLiteral("sir-lantern"));
        // The poses were all front-stand: model, LoRA and that template, once.
        QStringList keys;
        for (const QJsonValue &l : sheet.metadata["licences"].toArray())
            keys << l.toObject()["for"].toString() + "/" + l.toObject()["id"].toString();
        keys.sort();
        QCOMPARE(keys, (QStringList{"lora/pix", "model/ref", "template/front-stand"}));
        QCOMPARE(sheet.metadata["atlas"].toObject()["meta"].toObject()["frameTags"].toArray().size(), 4);
    }

    void sheetFromCellsRefusals() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made made = makeCharacter(sb);
        QVERIFY(!made.sprite.isEmpty());
        const QStringList ids = characterSprites(sb);
        QCOMPARE(ids.size(), 16);
        // A sprite of the character in another size, and one of no character.
        const Cli refined = pixgen({"refinish", ids[0], "--size", "8", "--json"}, sb.env);
        const Cli plain = pixgen({"sprite", "a knight", "--size", "16", "--count", "1", "--seed", "50", "--json"}, sb.env);
        QVERIFY(refined.exit == 0 && plain.exit == 0);
        const QString smallId = refined.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const QString plainId = plain.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const QStringList before = libraryIds(sb);
        const int calls = sb.imageCalls().size();

        auto cellsArg = [&](QStringList list) { return list.join(","); };
        auto with = [&](int at, const QString &id) {
            QStringList list = ids;
            list[at] = id;
            return list;
        };
        struct Row {
            QStringList args;
            int status;
            QString why;
        };
        const QList<Row> rows = {
            {{"sheet", "sir-lantern", "--cells", cellsArg(ids.mid(0, 15))}, 2, "15 ids"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(ids + QStringList{ids[0]})}, 2, "17 ids"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(with(3, "2026-11-29-ffffff"))}, 2, "unknown id"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(with(0, made.raw))}, 2, "a raw image is not a sprite"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(with(5, plainId))}, 2, "a sprite of no character"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(with(7, made.raw))}, 2, "the character's raw image"},
            {{"sheet", "nobody", "--cells", cellsArg(ids)}, 2, "unknown character"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(ids), "--seed", "5"}, 2, "--seed"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(ids), "--count", "2"}, 2, "--count"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(ids), "--model", "ref"}, 2, "--model"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(ids), "--lora", "none"}, 2, "--lora"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(ids), "--engine", "x"}, 2, "--engine"},
            {{"sheet", "sir-lantern", "--cells", cellsArg(with(7, smallId))}, 2, "mixed sizes"},
        };
        for (const Row &row : rows) {
            const Cli run = pixgen(row.args, sb.env);
            QVERIFY2(run.exit == row.status, qPrintable(row.why + ": exit " + QString::number(run.exit) + " " + run.errText()));
            QVERIFY2(!run.errText().isEmpty(), qPrintable(row.why));
            QVERIFY2(run.out.isEmpty(), qPrintable(row.why));
            QCOMPARE(libraryIds(sb), before); // no sheet, nothing else
            QCOMPARE(sb.imageCalls().size(), calls);
        }
        QVERIFY(pixgen({"sheet", "sir-lantern", "--cells", cellsArg(with(7, smallId))}, sb.env).errText().contains(smallId));
        QVERIFY(pixgen({"sheet", "sir-lantern", "--cells", cellsArg(with(5, plainId))}, sb.env).errText().contains(plainId));
    }

    void sheetThatFailsPartWayReportsItsCellsInLayoutOrder() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        // Call 1 was the sprite, calls 2 to 5 the first four runs; from call
        // 6, the run of the two left strides, nothing can be finished.
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_BLANK_FROM", "6");
        const Cli run = pixgen({"sheet", "sir-lantern", "--count", "1", "--seed", "100", "--json"}, env);
        QCOMPARE(run.exit, 1);
        QVERIFY(!run.errText().isEmpty());
        const QJsonObject json = run.json();
        QVERIFY(!json.contains("id"));
        const QJsonArray cells = json["cells"].toArray();
        QStringList names;
        int withSprite = 0;
        for (const QJsonValue &c : cells) {
            names << c.toObject()["name"].toString();
            withSprite += c.toObject()["sprite"].isNull() ? 0 : 1;
        }
        QCOMPARE(names, (QStringList{"front-walk-1", "front-stand", "front-walk-2", "arms-raised", "left-walk-1", "left-walk-2"}));
        QCOMPARE(withSprite, 4);
        QVERIFY(cells[4].toObject()["sprite"].isNull());
        QVERIFY(cells[5].toObject()["sprite"].isNull());
        // No sheet, the four poses stay, and the engine was not called again.
        int sheets = 0;
        for (const LibraryEntry &e : Library(sb.library()).list())
            sheets += e.kind() == "sheet";
        QCOMPARE(sheets, 0);
        QCOMPARE(sb.imageCalls().size(), 6);
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void sheetImagesAddUpToTheSeedsUsed() {
        QCOMPARE(SheetJob::imagesFor(1), 16);
        QCOMPARE(SheetJob::imagesFor(2), 28);
        QCOMPARE(SheetJob::imagesFor(4), 56);
        const QList<SheetJob::Run> runs = SheetJob::runs();
        QCOMPARE(runs.size(), 14);
        QCOMPARE(SheetJob::countFor(runs[0], 1), 1);
        QCOMPARE(SheetJob::countFor(runs[4], 1), 2); // the two left strides
        QCOMPARE(SheetJob::countFor(runs[4], 3), 3);
    }

    void sheetSeedMustLeaveRoomForEveryImage() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QStringList before = libraryIds(sb);
        // 16 images at --count 1: the highest first seed is 4294967295 - 15.
        const Cli run = pixgen({"sheet", "sir-lantern", "--count", "1", "--seed", "4294967281"}, sb.env);
        QCOMPARE(run.exit, 2);
        verifyNothingHappened(sb, before, 1);
    }

    void sheetJobRefusesSettingsWithoutAPose() {
        SheetJob job{Catalogue(), ModelFolders()};
        SpriteSettings settings;
        QString message;
        QCOMPARE(job.prepare(settings, EngineProbe(), &message), Job::Outcome::UnknownTemplate);
        QVERIFY(!message.isEmpty());
        QVERIFY(job.firstJob() == nullptr);
        job.start();
        QVERIFY(!job.isRunning());
    }

    void sheetFromCellsAcceptsTheCharactersOwnSourceSprite() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Made made = makeCharacter(sb);
        QVERIFY(!made.sprite.isEmpty());
        QStringList ids = characterSprites(sb);
        QCOMPARE(ids.size(), 16);
        ids[1] = made.sprite; // front-stand
        const Cli run = pixgen({"sheet", "sir-lantern", "--cells", ids.join(","), "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const LibraryEntry sheet = Library(sb.library()).find(run.json()["id"].toString());
        QVERIFY(sheet.isValid());
        QCOMPARE(sheet.metadata["cells"].toArray().at(1).toObject()["sprite"].toString(), made.sprite);
        QCOMPARE(sheet.metadata["cells"].toArray().at(1).toObject()["name"].toString(), QStringLiteral("front-stand"));
        // The source sprite has no character of its own; the sheet still
        // belongs to the character it was built for.
        QCOMPARE(sheet.metadata["character"].toString(), QStringLiteral("sir-lantern"));
    }

    void sheetFillsASecondCellFromTheOnlyFinishedImage() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        // The second image of every batch cannot be finished, so the runs of
        // two cells have one sprite for both.
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_BLANK_IMAGES", "1");
        const Cli run = pixgen({"sheet", "sir-lantern", "--count", "1", "--seed", "3", "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonArray cells = run.json()["cells"].toArray();
        QCOMPARE(cells.size(), 16);
        QVERIFY(!run.json()["id"].toString().isEmpty());
        for (int i = 0; i < 16; ++i)
            QVERIFY2(!cells[i].toObject()["sprite"].isNull(), qPrintable(cells[i].toObject()["name"].toString()));
        QCOMPARE(cells[4].toObject()["sprite"].toString(), cells[6].toObject()["sprite"].toString());
        QCOMPARE(cells[8].toObject()["sprite"].toString(), cells[10].toObject()["sprite"].toString());
        QVERIFY(cells[0].toObject()["sprite"].toString() != cells[1].toObject()["sprite"].toString());
    }

    void sheetUsesANearCopyWhenItIsAllThatWasFinished() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        // Run 0 draws seeds 100 to 102; 100 is the reference again, a
        // near-copy, and the other two cannot be finished.
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_BLANK_IMAGES", "1,2");
        const Cli run = pixgen({"sheet", "sir-lantern", "--count", "3", "--seed", "100", "--json"}, env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject cell = run.json()["cells"].toArray().at(0).toObject();
        QCOMPARE(cell["name"].toString(), QStringLiteral("front-walk-1"));
        QString copy;
        for (const QJsonValue &c : cell["candidates"].toArray())
            if (c.toObject()["nearCopy"].toBool() && c.toObject().contains("id"))
                copy = c.toObject()["id"].toString();
        QVERIFY2(!copy.isEmpty(), "the finished candidate should be a near-copy");
        QCOMPARE(cell["sprite"].toString(), copy);
        QVERIFY(!run.json()["id"].toString().isEmpty());
    }

    void sheetSeedBoundIsInclusive() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const Cli run = pixgen({"sheet", "sir-lantern", "--count", "1", "--seed", "4294967280", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(sb.imageCalls().size(), 15);
        QCOMPARE(Sandbox::after(sb.imageCalls().last(), "--seed"), QStringLiteral("4294967295"));
    }

    void poseFromANativeSizedSpriteKeepsTheCharactersSize() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli sprite = pixgen({"sprite", "a knight", "--size", "native", "--count", "1", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(sprite.exit == 0, sprite.err.constData());
        const QJsonObject s = sprite.json()["sprites"].toArray().at(0).toObject();
        const Cli character = pixgen({"character", "new", s["id"].toString(), "--name", "Native", "--json"}, sb.env);
        QVERIFY2(character.exit == 0, character.err.constData());
        QCOMPARE(character.json()["size"].toArray(), s["size"].toArray());
        const Cli pose = pixgen({"pose", "native", "--count", "3", "--seed", "10", "--json"}, sb.env);
        QVERIFY2(pose.exit == 0, pose.err.constData());
        for (const QJsonValue &v : pose.json()["sprites"].toArray())
            QCOMPARE(v.toObject()["size"].toArray(), s["size"].toArray());
    }

    void timingsOfPosesAreKeptApartFromStills() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QString bench = sb.dir.filePath("state/pixgen/bench.json");
        auto keys = [&] { return QJsonDocument::fromJson(readFile(bench)).object().keys(); };
        QStringList afterSprite = keys();
        QVERIFY2(!afterSprite.isEmpty(), "the sprite run must record a timing");
        for (const QString &key : afterSprite)
            QVERIFY2(!key.endsWith("+references") && !key.contains("+references"), qPrintable(key));
        QVERIFY(pixgen({"pose", "sir-lantern", "--count", "1", "--seed", "4"}, sb.env).exit == 0);
        bool posed = false;
        for (const QString &key : keys())
            posed = posed || key.contains("+references");
        QVERIFY2(posed, qPrintable(keys().join(" ")));
        for (const QString &key : afterSprite)
            QVERIFY(keys().contains(key)); // the still's own key is still there
    }

    void missingModelFilesAreNotRunnableForPoseAndSheet() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        QVERIFY(QFile::remove(sb.dir.filePath("models/img/dm.gguf")));
        const QStringList before = libraryIds(sb);
        for (const QStringList &args : {QStringList{"pose", "sir-lantern"}, QStringList{"sheet", "sir-lantern"}}) {
            const Cli run = pixgen(args, sb.env);
            QVERIFY2(run.exit == 3, qPrintable(args.first() + ": " + QString::number(run.exit) + " " + run.errText()));
            QVERIFY2(run.errText().contains("dm.gguf"), qPrintable(run.errText()));
            verifyNothingHappened(sb, before, 1);
        }
    }

    void sheetJobThatCannotBePreparedStartsNothing() {
        Sandbox sb;
        QVERIFY(QFile::remove(sb.dir.filePath("models/img/dm.gguf")));
        // The job reads its folders and catalogue from the environment, as
        // the commands do; every one points into the sandbox.
        struct Env {
            QList<QPair<QByteArray, QByteArray>> old;
            void set(const QByteArray &k, const QByteArray &v) {
                old << qMakePair(k, qgetenv(k));
                qputenv(k, v);
            }
            ~Env() {
                for (auto &o : old)
                    if (o.second.isNull())
                        qunsetenv(o.first);
                    else
                        qputenv(o.first, o.second);
            }
        } env;
        for (const QString &k : sb.env.keys())
            if (k.startsWith("PIXGEN_") || k.startsWith("XDG_") || k == "HOME" || k.startsWith("FAKE_SD_CLI_") || k == "LIMGEN_MODELS")
                env.set(k.toLatin1(), sb.env.value(k).toLocal8Bit());
        env.set("PIXGEN_BINARY", qgetenv("PIXGEN_BINARY"));
        QString error;
        const Catalogue catalogue = Catalogue::fromEnvironment(&error);
        QVERIFY2(catalogue.isValid(), qPrintable(error));
        SheetJob job(catalogue, ModelFolders::fromEnvironment(), Library(sb.library()), fakeEngine());
        SpriteSettings settings;
        settings.description = "a knight";
        settings.count = 1;
        settings.seed = 1;
        PoseSettings pose;
        pose.character = "x";
        pose.referenceId = "2026-11-29-aaaaaa";
        pose.referenceImage = Pose::templatePath("front-stand");
        settings.pose = pose;
        QString message;
        QCOMPARE(job.prepare(settings, EngineProbe(), &message), Job::Outcome::NotRunnable);
        QVERIFY2(message.contains("dm.gguf"), qPrintable(message));
        QVERIFY(job.firstJob() == nullptr);
        job.start();
        QVERIFY(!job.isRunning());
        QVERIFY(sb.imageCalls().isEmpty());
        QVERIFY(Library(sb.library()).list().isEmpty());
    }

    void assembleUnitesThePalettesAndLicencesOfItsCells() {
        QTemporaryDir dir;
        Library library(dir.filePath("library"));
        auto add = [&](const QStringList &colours, const QString &licenceId, QRgb colour) {
            const QJsonObject licence{{"for", "model"}, {"id", licenceId}, {"licence", QJsonObject{{"id", "x"}, {"class", "sellable"}}}};
            const QJsonObject shared{{"for", "lora"}, {"id", "pix"}, {"licence", QJsonObject{{"id", "x"}, {"class", "sellable"}}}};
            QImage image(4, 4, QImage::Format_ARGB32);
            image.fill(colour);
            return library.addImage("sprite", image,
                                    QJsonObject{{"palette", QJsonObject{{"colors", QJsonArray::fromStringList(colours)}}},
                                                {"licences", QJsonArray{licence, shared}}, {"character", "c"}});
        };
        const LibraryEntry a = add({"#111111", "#222222"}, "m1", qRgb(1, 1, 1));
        const LibraryEntry b = add({"#222222", "#333333"}, "m2", qRgb(2, 2, 2));
        QVERIFY(a.isValid() && b.isValid());
        QString error;
        const LibraryEntry sheet = SheetJob::assemble(library, {a, b}, {"one", "two"}, &error);
        QVERIFY2(sheet.isValid(), qPrintable(error));
        QCOMPARE(lower(sheet.metadata["palette"].toObject()["colors"].toArray()),
                 (QStringList{"#111111", "#222222", "#333333"}));
        QStringList keys;
        for (const QJsonValue &l : sheet.metadata["licences"].toArray())
            keys << l.toObject()["for"].toString() + "/" + l.toObject()["id"].toString();
        QCOMPARE(keys, (QStringList{"model/m1", "lora/pix", "model/m2"}));
        QCOMPARE(sheet.metadata["character"].toString(), QStringLiteral("c"));
        QCOMPARE(QImage(sheet.image).size(), QSize(8, 4)); // two cells in one row of four columns
    }

    void sheetCountAndSeedAreChecked() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
        const QStringList before = libraryIds(sb);
        for (const QString &count : {"0", "5"}) {
            const Cli run = pixgen({"sheet", "sir-lantern", "--count", count}, sb.env);
            QVERIFY2(run.exit == 2, qPrintable(count + ": " + run.errText()));
        }
        // Seeds of 14 runs of 4 must fit.
        QCOMPARE(pixgen({"sheet", "sir-lantern", "--count", "4", "--seed", "4294967290"}, sb.env).exit, 2);
        QCOMPARE(pixgen({"sheet", "sir-lantern", "--model", "plain"}, sb.env).exit, 2);
        verifyNothingHappened(sb, before, 1);
    }

    void interruptedSheetExitsWith130KeepsDrawnPosesAndMakesNoSheet() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!makeCharacter(sb).sprite.isEmpty());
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
        // The sprite was call 1; calls 2 and 3 are the first two runs; the
        // fourth image call, the third run, hangs.
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_HANG_FROM", "4");
        process.setProcessEnvironment(env);
        process.start(qEnvironmentVariable("PIXGEN_BINARY"), {"sheet", "sir-lantern", "--count", "1", "--seed", "100"});
        QVERIFY(process.waitForStarted());
        QVERIFY2(QTest::qWaitFor([&] { return sb.imageCalls().size() >= 4 && !sb.jobFolders().isEmpty(); }, 30000),
                 "the third run was never started");
        QCOMPARE(::kill(pid_t(process.processId()), SIGTERM), 0);
        QVERIFY2(process.waitForFinished(30000), "pixgen did not stop on the signal");
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 130);
        QVERIFY2(QString::fromUtf8(process.readAllStandardError()).contains("no sheet"), "the user must be told");

        int sheets = 0, sprites = 0, raws = 0;
        for (const LibraryEntry &e : Library(sb.library()).list()) {
            if (e.kind() == "sheet")
                ++sheets;
            else if (e.kind() == "sprite" && e.metadata["character"].toString() == "sir-lantern")
                ++sprites;
            else if (e.kind() == "raw" && e.metadata["character"].toString() == "sir-lantern")
                ++raws;
        }
        QCOMPARE(sheets, 0);
        QCOMPARE(sprites, 2); // the two runs that were done stay
        QCOMPARE(raws, 2);
        QCOMPARE(sb.jobFolders(), QStringList());
    }
};

QObject *makePoseTests() { return new PoseTests; }

#include "pose_tests.moc"
