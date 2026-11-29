// Tests for P3: the prompt builder, a sprite's stored finish recipe, the
// library, the sprite job and the commands `pixgen sprite` and `pixgen
// refinish`, run through the built app against bin/fake-sd-cli. Every
// command runs in a sandbox of temporary folders, XDG ones included, so no
// test writes into the real library, bench file or cache.

#include "catalogue.h"
#include "finish.h"
#include "library.h"
#include "prompt.h"
#include "timings.h"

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
    blobs["llm"] = {"enc", "llm.gguf", data(200, 2), true}; // lives in limgen's folder
    blobs["vae"] = {"img", "vae.safetensors", data(100, 3)};
    // Never installed: a level that needs it is skipped, a model whose only
    // level needs it is not runnable.
    blobs["ghost"] = {"img", "ghost.gguf", data(100, 4)};
    blobs["pix"] = {"loras", "pix.safetensors", data(80, 5)};
    blobs["otherlora"] = {"loras", "otherlora.safetensors", data(80, 6)};
    return blobs;
}

QString blobPath(const QString &root, const Blob &blob) { return root + "/" + blob.folder + "/" + blob.name; }

// An image model "img" that draws at 128x128 (so the fake's 8 px blocks make
// a 16 px grid) with a first level whose files are missing, then one that is
// installed; "hungry" and "vram" are the same files with levels that ask for
// more RAM and more video memory than the sandbox has; "absent" has only the
// missing level; "other" has a LoRA of its own. The LoRA "pix" has a trigger
// word, a strength other than 1 and a licence that is not sellable.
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
    auto licence = [](const QString &id, const QString &type) {
        return QJsonObject{{"id", id}, {"class", type}, {"summary", "Made up for tests."}, {"url", "https://example.test/licence"}};
    };
    const QJsonObject installed{{"diffusion-model", "dm"}, {"llm", "llm"}, {"vae", "vae"}};
    auto model = [&](const QString &id, const QString &name, bool isDefault, const QJsonArray &levels) {
        QJsonObject o{{"id", id}, {"name", name}, {"publisher", "Test"}, {"kind", "image"},
                      {"licence", licence("Apache-2.0", "sellable")}, {"native", QJsonArray{128, 128}},
                      {"steps", 3}, {"cfg", 1.0}, {"sampler", "euler"}, {"levels", levels}};
        if (isDefault)
            o["default"] = true;
        return o;
    };
    auto level = [](const QString &id, int vram, int ram, const QJsonObject &levelFiles) {
        return QJsonObject{{"id", id}, {"minFreeMiB", vram}, {"minFreeRamMiB", ram}, {"files", levelFiles}};
    };
    const QJsonObject missing{{"diffusion-model", "ghost"}, {"llm", "llm"}, {"vae", "vae"}};
    const QJsonArray models{
        model("img", "Image", true, {level("q4", 100, 100, missing), level("q8", 100, 100, installed)}),
        model("hungry", "Hungry", false, {level("ram", 100, 100000, installed)}),
        model("vram", "Vram", false, {level("big", 20000, 100, installed)}),
        model("absent", "Absent", false, {level("only", 100, 100, missing)}),
        model("other", "Other", false, {level("q8", 100, 100, installed)}),
    };
    QJsonObject pix{{"id", "pix"}, {"name", "Pixel"}, {"publisher", "Test"}, {"licence", licence("Test-NC", "non-commercial")},
                    {"bases", QJsonArray{"img", "hungry", "vram"}}, {"files", QJsonObject{{"lora", "pix"}}},
                    {"strength", 0.8}, {"trigger", "PXART"}, {"default", true}};
    QJsonObject otherLora{{"id", "otherlora"}, {"name", "Other LoRA"}, {"publisher", "Test"},
                          {"licence", licence("Apache-2.0", "sellable")}, {"bases", QJsonArray{"other"}},
                          {"files", QJsonObject{{"lora", "otherlora"}}}};
    return QJsonDocument(QJsonObject{{"engine", "master-1106-532d2c1"}, {"files", files}, {"models", models},
                                     {"loras", QJsonArray{pix, otherLora}}})
        .toJson(QJsonDocument::Compact);
}

// --- A sandbox for the commands -------------------------------------------

struct Sandbox {
    QTemporaryDir dir;
    QMap<QString, Blob> blobs = makeBlobs();
    QProcessEnvironment env;

    explicit Sandbox(const QStringList &install = {"dm", "llm", "vae", "pix", "otherlora"}) {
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
        // Without these the commands would write into the real library, the
        // real bench file and the real cache.
        env.insert("HOME", dir.filePath("home"));
        env.insert("XDG_CONFIG_HOME", dir.filePath("config"));
        env.insert("XDG_DATA_HOME", dir.filePath("data"));
        env.insert("XDG_STATE_HOME", dir.filePath("state"));
        env.insert("XDG_CACHE_HOME", dir.filePath("cache"));
        env.insert("FAKE_SD_CLI_LOG", engineLog());
        env.insert("FAKE_SD_CLI_STEP_SECONDS", "0.02");
        // 8192 MiB in total, 1024 used: 7168 free; 20000 MiB of RAM available.
        writeFile(dir.filePath("nvidia-smi"), "#!/bin/sh\necho 'Fake GPU, 8192, 1024'\n");
        QFile::setPermissions(dir.filePath("nvidia-smi"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        writeFile(dir.filePath("meminfo"), "MemTotal:       32768000 kB\nMemAvailable:   20480000 kB\n");
        for (const QString &key : install)
            installFile(key);
    }

    void installFile(const QString &key) {
        const Blob &blob = blobs[key];
        writeFile(blobPath(dir.filePath(blob.shared ? "limgen" : "models"), blob), blob.data);
    }
    QString library() const { return dir.filePath("data/pixgen/library"); }
    QString jobs() const { return dir.filePath("cache/pixgen"); }
    QString engineLog() const { return dir.filePath("engine.log"); }
    QString benchFile() const { return dir.filePath("state/pixgen/bench.json"); }

    // The job folders left in the cache; none may outlive a run.
    QStringList jobFolders() const { return QDir(jobs()).entryList({"job-*"}, QDir::Dirs | QDir::NoDotAndDotDot); }

    // The engine's image calls (not its --version or --list-devices probes),
    // as argument lists.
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
    if (!process.waitForFinished(60000)) {
        process.kill();
        process.waitForFinished();
    }
    run.exit = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    run.out = process.readAllStandardOutput();
    run.err = process.readAllStandardError();
    return run;
}

QProcessEnvironment withMode(QProcessEnvironment env, const QString &mode) {
    env.insert("FAKE_SD_CLI_MODE", mode);
    return env;
}

// A made-up sprite on magenta, drawn the way the fake engine draws one: a
// figure of 8 px blocks in the middle half of a 128 px image.
QImage blockSprite() {
    QImage image(128, 128, QImage::Format_RGB32);
    image.fill(qRgb(255, 0, 255));
    for (int y = 32; y < 96; ++y)
        for (int x = 32; x < 96; ++x) {
            const bool edge = x < 40 || x >= 88 || y < 40 || y >= 88;
            image.setPixel(x, y, edge ? qRgb(20, 20, 28) : (x / 8 + y / 8) % 2 ? qRgb(90, 120, 160) : qRgb(150, 180, 220));
        }
    return image;
}

QImage plainImage(int size, QRgb colour) {
    QImage image(size, size, QImage::Format_ARGB32);
    image.fill(colour);
    return image;
}

QStringList idsOf(const QList<LibraryEntry> &entries) {
    QStringList ids;
    for (const LibraryEntry &entry : entries)
        ids << entry.id;
    return ids;
}

QString recipeText(const FinishRecipe &recipe) { return QJsonDocument(recipeToJson(recipe)).toJson(QJsonDocument::Compact); }

// The recipe with every field changed from its default.
FinishRecipe changedRecipe() {
    FinishRecipe recipe;
    recipe.key.mode = Key::Options::Mode::Colour;
    recipe.key.colour = qRgb(0x12, 0xab, 0x34);
    recipe.method = GridFit::Method::Dominant;
    recipe.alphaThreshold = 0.25;
    recipe.palette = {qRgb(0x10, 0x20, 0x30), qRgb(0xa0, 0xb0, 0xc0)};
    recipe.colors = 7;
    recipe.map.dither = Palette::Dither::Bayer4;
    recipe.hold = 0.125f;
    return recipe;
}

} // namespace

class SpriteTests : public QObject {
    Q_OBJECT

    static bool haveBinary() { return !qEnvironmentVariableIsEmpty("PIXGEN_BINARY"); }

    // A run that adds nothing and starts no image call: the state after
    // every refusal.
    static void verifyNothingHappened(const Sandbox &sb) {
        QVERIFY2(Library(sb.library()).list().isEmpty(), "the library must stay empty");
        QVERIFY(sb.imageCalls().isEmpty());
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    // The sidecar of the first sprite a run made or refinished.
    static QJsonObject spriteRecord(const Sandbox &sb, const Cli &run) {
        const QString id = run.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        return Library(sb.library()).find(id).metadata;
    }

    // One finished `pixgen sprite` run, with its JSON.
    static Cli makeSprites(const Sandbox &sb, const QStringList &extra = {}, const QString &description = "a knight") {
        return pixgen(QStringList{"sprite", description, "--json"} + extra, sb.env);
    }

private slots:
    // --- The prompt ---------------------------------------------------------

    void promptReproducesWhatP0Measured() {
        QCOMPARE(Prompt::sprite("a knight holding a lantern", {"PXART4"}),
                 QStringLiteral("PXART4. A pixel art sprite of a knight holding a lantern, game asset, full body, "
                                "centered, on a flat solid magenta background"));
        QCOMPARE(Prompt::sprite("a knight holding a lantern", {"pixel art sprite"}),
                 QStringLiteral("pixel art sprite, a knight holding a lantern, game asset, full body, centered, on a "
                                "flat solid magenta background"));
    }

    void promptWithoutTrigger() {
        QCOMPARE(Prompt::sprite("a knight"), QStringLiteral("A pixel art sprite of a knight, game asset, full body, "
                                                            "centered, on a flat solid magenta background"));
    }

    void promptGreenBackground() {
        const QString prompt = Prompt::sprite("a pink slime", {"PXART4"}, Prompt::Background::Green);
        QVERIFY(prompt.endsWith("on a flat solid green background"));
        QVERIFY(!prompt.contains("magenta"));
    }

    void promptCleansTheDescription_data() {
        QTest::addColumn<QString>("typed");
        QTest::addColumn<QString>("cleaned");
        QTest::newRow("spaces") << "  a   knight \t with\n a lantern  " << "a knight with a lantern";
        QTest::newRow("full stop") << "a knight." << "a knight";
        QTest::newRow("several full stops") << "a knight..." << "a knight";
        QTest::newRow("comma") << "a knight," << "a knight";
        QTest::newRow("mixed trailing") << "a knight ,. " << "a knight";
        QTest::newRow("inner punctuation stays") << "a knight, with a lantern." << "a knight, with a lantern";
        QTest::newRow("only punctuation") << " . , " << "";
        QTest::newRow("empty") << "" << "";
    }
    void promptCleansTheDescription() {
        QFETCH(QString, typed);
        QFETCH(QString, cleaned);
        QCOMPARE(Prompt::cleanDescription(typed), cleaned);
        // The prompt carries the cleaned text, never the typed one.
        if (!cleaned.isEmpty())
            QVERIFY(Prompt::sprite(typed).contains("sprite of " + cleaned + ", game asset"));
    }

    void promptSkipsEmptyTriggers() {
        QCOMPARE(Prompt::sprite("a knight", {"", "  ", "PXART4"}), Prompt::sprite("a knight", {"PXART4"}));
        QCOMPARE(Prompt::sprite("a knight", {"", " "}), Prompt::sprite("a knight"));
    }

    void backgroundIdsRoundTrip() {
        QCOMPARE(Prompt::backgroundIds(), (QStringList{"magenta", "green"}));
        for (const QString &id : Prompt::backgroundIds()) {
            Prompt::Background background = Prompt::Background::Magenta;
            QVERIFY(Prompt::backgroundFromId(id, &background));
            QCOMPARE(Prompt::backgroundId(background), id);
        }
    }

    void unknownBackgroundIsRefusedAndLeavesTheValueAlone() {
        for (const QString &id : {QStringLiteral("blue"), QStringLiteral(""), QStringLiteral("Magenta")}) {
            Prompt::Background background = Prompt::Background::Green;
            QVERIFY2(!Prompt::backgroundFromId(id, &background), qPrintable(id));
            QCOMPARE(background, Prompt::Background::Green);
        }
    }

    // --- The stored recipe --------------------------------------------------

    void recipeRoundTripsEveryField_data() {
        QTest::addColumn<int>("form"); // 0 detected, 1 cell, 2 longest, 3 size
        QTest::newRow("cell") << 1;
        QTest::newRow("longest") << 2;
        QTest::newRow("size") << 3;
        QTest::newRow("detected") << 0;
    }
    void recipeRoundTripsEveryField() {
        QFETCH(int, form);
        FinishRecipe original = changedRecipe();
        if (form == 1)
            original.grid.period = 4.5;
        else if (form == 2)
            original.grid.longest = 48;
        else if (form == 3)
            original.grid.columns = 20, original.grid.rows = 30;
        const QJsonObject json = recipeToJson(original);

        FinishRecipe back; // from the defaults, so a field that is not read stays visibly different
        QString error;
        QVERIFY2(recipeFromJson(json, &back, &error), qPrintable(error));
        QCOMPARE(back.key.mode, Key::Options::Mode::Colour);
        QCOMPARE(back.key.colour, qRgb(0x12, 0xab, 0x34));
        QCOMPARE(back.grid.period, original.grid.period);
        QCOMPARE(back.grid.longest, original.grid.longest);
        QCOMPARE(back.grid.columns, original.grid.columns);
        QCOMPARE(back.grid.rows, original.grid.rows);
        QCOMPARE(back.method, GridFit::Method::Dominant);
        QCOMPARE(back.alphaThreshold, 0.25);
        QCOMPARE(back.palette, original.palette);
        QCOMPARE(back.colors, 7);
        QCOMPARE(back.map.dither, Palette::Dither::Bayer4);
        QCOMPARE(back.hold, 0.125f);
        QCOMPARE(recipeToJson(back), json);
    }

    void recipeGridFormsAreStoredAsTheirOwnKey() {
        FinishRecipe recipe;
        QCOMPARE(recipeToJson(recipe)["grid"].toObject(), QJsonObject());
        recipe.grid.period = 4.5;
        QCOMPARE(recipeToJson(recipe)["grid"].toObject(), (QJsonObject{{"cell", 4.5}}));
        recipe.grid.longest = 48; // a size wins over a cell, as GridFit does
        QCOMPARE(recipeToJson(recipe)["grid"].toObject(), (QJsonObject{{"longest", 48}}));
        recipe.grid.columns = 20;
        recipe.grid.rows = 30;
        QCOMPARE(recipeToJson(recipe)["grid"].toObject(), (QJsonObject{{"size", QJsonArray{20, 30}}}));
    }

    void recipeKeyModesRoundTrip() {
        for (const auto mode : {Key::Options::Mode::Auto, Key::Options::Mode::None}) {
            FinishRecipe recipe;
            recipe.key.mode = mode;
            FinishRecipe back = changedRecipe(); // starts as colour, must end as the mode stored
            QVERIFY(recipeFromJson(recipeToJson(recipe), &back));
            QCOMPARE(back.key.mode, mode);
        }
    }

    void partialRecipeKeepsTheRest() {
        FinishRecipe recipe = changedRecipe();
        recipe.grid.longest = 48;
        const QJsonObject before = recipeToJson(recipe);
        QVERIFY(recipeFromJson(QJsonObject{{"method", "mean"}}, &recipe));
        QCOMPARE(recipe.method, GridFit::Method::Mean);
        QJsonObject expected = before;
        expected["method"] = "mean";
        QCOMPARE(recipeToJson(recipe), expected);

        QVERIFY(recipeFromJson(QJsonObject(), &recipe)); // nothing to change
        QCOMPARE(recipeToJson(recipe), expected);

        // An empty grid object means "detect", and a null palette "extract".
        QVERIFY(recipeFromJson(QJsonObject{{"grid", QJsonObject()}, {"palette", QJsonValue()}}, &recipe));
        QCOMPARE(recipe.grid.longest, 0);
        QCOMPARE(recipe.grid.period, 0.0);
        QVERIFY(recipe.palette.isEmpty());
        QCOMPARE(recipe.method, GridFit::Method::Mean);
        QCOMPARE(recipe.colors, 7);
    }

    void badRecipeValuesAreRefusedNamingTheField_data() {
        QTest::addColumn<QString>("json");
        QTest::addColumn<QString>("field");
        auto row = [](const char *name, const char *json, const char *field) { QTest::newRow(name) << json << field; };
        row("key mode", "{\"key\":{\"mode\":\"rainbow\"}}", "key");
        row("key colour", "{\"key\":{\"mode\":\"colour\",\"colour\":\"nope\"}}", "key colour");
        row("key colour missing", "{\"key\":{\"mode\":\"colour\"}}", "key colour");
        row("grid not an object", "{\"grid\":\"big\"}", "grid");
        row("size zero", "{\"grid\":{\"size\":[0,5]}}", "grid size");
        row("size one number", "{\"grid\":{\"size\":[5]}}", "grid size");
        row("size too large", "{\"grid\":{\"size\":[2000,2]}}", "grid size");
        row("longest zero", "{\"grid\":{\"longest\":0}}", "grid size");
        row("longest too large", "{\"grid\":{\"longest\":2000}}", "grid size");
        row("cell too small", "{\"grid\":{\"cell\":0.5}}", "grid cell");
        row("cell too large", "{\"grid\":{\"cell\":300}}", "grid cell");
        row("method", "{\"method\":\"magic\"}", "method");
        row("alpha zero", "{\"alpha\":0}", "alpha");
        row("alpha above one", "{\"alpha\":1.5}", "alpha");
        row("alpha text", "{\"alpha\":\"half\"}", "alpha");
        row("palette colour", "{\"palette\":[\"#102030\",\"zz\"]}", "palette");
        row("palette empty", "{\"palette\":[]}", "palette");
        row("colours zero", "{\"colors\":0}", "colour count");
        row("colours too many", "{\"colors\":300}", "colour count");
        row("dither", "{\"dither\":\"floyd\"}", "dither");
        row("hold negative", "{\"hold\":-0.5}", "hold");
        row("hold above one", "{\"hold\":2}", "hold");
    }
    void badRecipeValuesAreRefusedNamingTheField() {
        QFETCH(QString, json);
        QFETCH(QString, field);
        FinishRecipe recipe = changedRecipe();
        const QString before = recipeText(recipe);
        QString error;
        QVERIFY(!recipeFromJson(QJsonDocument::fromJson(json.toUtf8()).object(), &recipe, &error));
        QVERIFY2(error.contains(field), qPrintable(error));
        QCOMPARE(recipeText(recipe), before); // a refused recipe changes nothing
    }

    void recipeRefusalLeavesEarlierFieldsOfTheSameJsonUnapplied() {
        FinishRecipe recipe = changedRecipe();
        const QString before = recipeText(recipe);
        QVERIFY(!recipeFromJson(QJsonObject{{"method", "mean"}, {"alpha", 9}}, &recipe));
        QCOMPARE(recipeText(recipe), before);
    }

    void methodAndDitherIds() {
        for (const QString &id : {"kcentroid", "dominant", "mean", "centre"}) {
            GridFit::Method method;
            QVERIFY(methodFromId(id, &method));
            QCOMPARE(methodId(method), id);
        }
        GridFit::Method method = GridFit::Method::Mean;
        QVERIFY(methodFromId("center", &method));
        QCOMPARE(methodId(method), QStringLiteral("centre"));
        method = GridFit::Method::Mean;
        QVERIFY(!methodFromId("magic", &method));
        QCOMPARE(method, GridFit::Method::Mean);
        for (const QString &id : {"none", "bayer2", "bayer4"}) {
            Palette::Dither dither;
            QVERIFY(ditherFromId(id, &dither));
            QCOMPARE(ditherId(dither), id);
        }
        Palette::Dither dither = Palette::Dither::Bayer2;
        QVERIFY(!ditherFromId("floyd", &dither));
        QCOMPARE(dither, Palette::Dither::Bayer2);
    }

    void gridAndKeyAsSidecarsReportThem() {
        Grid grid;
        grid.period = 8.004;
        grid.periodY = 8.004;
        grid.offsetX = 0.126;
        grid.offsetY = -1.5;
        grid.columns = 16;
        grid.rows = 12;
        grid.detected = true;
        grid.confidence = 0.8765;
        QJsonObject json = gridToJson(grid);
        QCOMPARE(json["cell"].toDouble(), 8.0);
        QCOMPARE(json["offset"].toArray(), (QJsonArray{0.13, -1.5}));
        QCOMPARE(json["size"].toArray(), (QJsonArray{16, 12}));
        QVERIFY(json["detected"].toBool());
        QCOMPARE(json["confidence"].toDouble(), 0.88);
        grid.periodY = 6;
        grid.detected = false;
        json = gridToJson(grid);
        QCOMPARE(json["cell"].toArray(), (QJsonArray{8.0, 6.0}));
        QVERIFY(!json.contains("confidence"));

        Key::Result key;
        key.keyed = true;
        key.colour = qRgb(255, 0, 255);
        key.hueTolerance = 12.34f;
        key.backgroundShare = 0.7512;
        json = keyToJson(key);
        QCOMPARE(json["mode"].toString(), QStringLiteral("colour"));
        QCOMPARE(json["colour"].toString(), QStringLiteral("#ff00ff"));
        QCOMPARE(json["removed"].toDouble(), 0.75);
        QCOMPARE(json["hueTolerance"].toDouble(), 12.3);
        key.keyed = false;
        QCOMPARE(keyToJson(key)["mode"].toString(), QStringLiteral("none"));
        key.usedAlpha = true;
        QCOMPARE(keyToJson(key)["mode"].toString(), QStringLiteral("alpha"));
    }

    // --- The library --------------------------------------------------------

    void libraryAddFileKeepsTheBytes() {
        QTemporaryDir dir;
        const QString png = dir.filePath("raw.png");
        QVERIFY(blockSprite().save(png));
        const QByteArray original = readFile(png);
        QVERIFY(!original.isEmpty());

        Library library(dir.filePath("library"));
        const QDateTime created(QDate(2026, 3, 5), QTime(12, 30, 15), QTimeZone::UTC);
        QString error;
        const LibraryEntry entry = library.addFile("raw", png, QJsonObject{{"description", "a knight"}}, created, &error);
        QVERIFY2(entry.isValid(), qPrintable(error));
        QVERIFY2(entry.id.startsWith("2026-03-05-") && Library::isValidId(entry.id), qPrintable(entry.id));
        QCOMPARE(entry.image, dir.filePath("library/2026-03/" + entry.id + ".png"));
        QCOMPARE(readFile(entry.image), original);
        QCOMPARE(readFile(png), original); // the source is copied, not moved
        const QJsonObject sidecar = readJson(entry.sidecar);
        QCOMPARE(sidecar["id"].toString(), entry.id);
        QCOMPARE(sidecar["kind"].toString(), QStringLiteral("raw"));
        QCOMPARE(sidecar["created"].toString(), QStringLiteral("2026-03-05T12:30:15Z"));
        QCOMPARE(sidecar["description"].toString(), QStringLiteral("a knight"));
        QCOMPARE(entry.kind(), QStringLiteral("raw"));
        QVERIFY(QDir(dir.filePath("library/2026-03")).entryList({"*.part"}, QDir::Files).isEmpty());
    }

    void libraryAddImageSavesAPngAndFillsTheSidecar() {
        QTemporaryDir dir;
        Library library(dir.filePath("library"));
        const QImage image = blockSprite();
        // Fields the library fills in are overwritten even when the caller sends them.
        const LibraryEntry entry = library.addImage("sprite", image, QJsonObject{{"id", "forged"}, {"kind", "raw"}, {"source", "x"}});
        QVERIFY(entry.isValid());
        QCOMPARE(entry.kind(), QStringLiteral("sprite"));
        QVERIFY(entry.id != "forged");
        QCOMPARE(QImage(entry.image), image);
        const QJsonObject sidecar = readJson(entry.sidecar);
        QCOMPARE(sidecar["id"].toString(), entry.id);
        QCOMPARE(sidecar["kind"].toString(), QStringLiteral("sprite"));
        QCOMPARE(sidecar["source"].toString(), QStringLiteral("x"));
    }

    void libraryListsNewestFirstAndFindReadsEntriesBack() {
        QTemporaryDir dir;
        Library library(dir.filePath("library"));
        QStringList added; // oldest first
        for (const QDateTime &when : {QDateTime(QDate(2026, 1, 31), QTime(23, 0), QTimeZone::UTC),
                                      QDateTime(QDate(2026, 2, 1), QTime(1, 0), QTimeZone::UTC),
                                      QDateTime(QDate(2026, 2, 1), QTime(9, 0), QTimeZone::UTC),
                                      QDateTime(QDate(2026, 11, 29), QTime(8, 0), QTimeZone::UTC)}) {
            const LibraryEntry entry = library.addImage("sprite", plainImage(4, qRgb(1, 2, 3)), QJsonObject{{"n", added.size()}}, when);
            QVERIFY(entry.isValid());
            added.prepend(entry.id);
        }
        QCOMPARE(idsOf(library.list()), added);
        for (const QString &id : added) {
            const LibraryEntry found = library.find(id);
            QVERIFY(found.isValid());
            QCOMPARE(found.metadata["id"].toString(), id);
            QCOMPARE(found.image, library.directory() + "/" + id.left(7) + "/" + id + ".png");
        }
        QCOMPARE(library.find(added.last()).metadata["n"].toInt(), 0);
        QVERIFY(!library.find("2026-05-05-aaaaaa").isValid());
        QVERIFY(!library.find("../escape").isValid());
        QVERIFY(!library.find("").isValid());
    }

    void libraryRefusesAnUnknownKindAndWritesNothing() {
        QTemporaryDir dir;
        Library library(dir.filePath("library"));
        QString error;
        const LibraryEntry entry = library.addImage("bogus", plainImage(4, Qt::red), QJsonObject(), QDateTime::currentDateTimeUtc(), &error);
        QVERIFY(!entry.isValid());
        QVERIFY2(error.contains("bogus"), qPrintable(error));
        QVERIFY(Library::kinds.contains("raw") && Library::kinds.contains("sprite") && !Library::kinds.contains("bogus"));
        QDirIterator files(dir.path(), QDir::Files, QDirIterator::Subdirectories);
        QVERIFY2(!files.hasNext(), "a refused entry must leave no file behind");
        QVERIFY(library.list().isEmpty());
    }

    void libraryKeepsManyEntriesMadeAtTheSameInstantApart() {
        // This checks that ids made at one instant stay distinct and that
        // each entry keeps its own image and sidecar. It cannot show that a
        // taken id is skipped: ids are random, so a collision cannot be
        // forced without a seam in Library, which is deliberately absent.
        QTemporaryDir dir;
        Library library(dir.filePath("library"));
        const QDateTime when(QDate(2026, 6, 1), QTime(0, 0), QTimeZone::UTC);
        QMap<QString, int> payload;
        for (int i = 0; i < 60; ++i) {
            const LibraryEntry entry = library.addImage("sprite", plainImage(2, qRgb(i, 0, 0)), QJsonObject{{"n", i}}, when);
            QVERIFY(entry.isValid());
            QVERIFY2(!payload.contains(entry.id), qPrintable("id reused: " + entry.id));
            payload.insert(entry.id, i);
        }
        QCOMPARE(library.list().size(), 60);
        for (auto it = payload.begin(); it != payload.end(); ++it) {
            const LibraryEntry found = library.find(it.key());
            QCOMPARE(found.metadata["n"].toInt(), it.value());
            QCOMPARE(qRed(QImage(found.image).pixel(0, 0)), it.value());
        }
    }

    void libraryLeavesOutHalfWrittenEntries() {
        QTemporaryDir dir;
        Library library(dir.filePath("library"));
        const LibraryEntry good = library.addImage("sprite", plainImage(4, Qt::red), QJsonObject());
        QVERIFY(good.isValid());
        const QString month = dir.filePath("library/" + good.id.left(7));

        // A PNG whose sidecar was never written.
        const QString lone = good.id.left(11) + "aaaaaa";
        QVERIFY(plainImage(4, Qt::blue).save(month + "/" + lone + ".png"));
        // A sidecar that names another entry.
        const QString liar = good.id.left(11) + "bbbbbb";
        QVERIFY(plainImage(4, Qt::green).save(month + "/" + liar + ".png"));
        QVERIFY(writeFile(month + "/" + liar + ".json", QJsonDocument(QJsonObject{{"id", good.id}, {"kind", "sprite"}}).toJson()));
        // A sidecar whose PNG is gone.
        const QString orphan = good.id.left(11) + "cccccc";
        QVERIFY(writeFile(month + "/" + orphan + ".json", QJsonDocument(QJsonObject{{"id", orphan}, {"kind", "sprite"}}).toJson()));
        // A leftover of an interrupted write.
        QVERIFY(writeFile(month + "/" + good.id.left(11) + "dddddd.png.part", "half"));

        QCOMPARE(idsOf(library.list()), QStringList{good.id});
        for (const QString &id : {lone, liar, orphan})
            QVERIFY2(!library.find(id).isValid(), qPrintable(id));
        QVERIFY(library.find(good.id).isValid());
    }

    // --- The built-in catalogue --------------------------------------------

    void kleinStartsWithTheSmallestLevelAndSharesItsFiles() {
        QString error;
        const Catalogue catalogue = Catalogue::builtIn(&error);
        QVERIFY2(catalogue.isValid(), qPrintable(error));
        const CatalogueModel *klein = catalogue.model("flux2-klein-4b");
        QVERIFY(klein);
        QVERIFY(klein->levels.size() >= 2);
        const ModelLevel &first = klein->levels.at(0);
        QCOMPARE(first.id, QStringLiteral("q4_0"));
        QCOMPARE(klein->levels.at(1).id, QStringLiteral("q8_0"));
        QCOMPARE(first.minFreeMiB, 5000);
        QCOMPARE(first.minFreeRamMiB, 4000);
        QCOMPARE(catalogue.file(first.files.value("diffusion-model"))->name, QStringLiteral("flux-2-klein-4b-Q4_0.gguf"));
        QCOMPARE(catalogue.file(first.files.value("llm"))->name, QStringLiteral("Qwen3-4B-Q4_K_M.gguf"));
        for (const QString &role : {"diffusion-model", "llm"})
            QVERIFY2(catalogue.file(first.files.value(role))->shared, qPrintable(role));
        // The first level is not the dearest one.
        QVERIFY(first.minFreeRamMiB < klein->levels.at(1).minFreeRamMiB);
    }

    // --- pixgen sprite, end to end -----------------------------------------

    void spriteMakesSpritesAndWritesTheirRecords() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = pixgen({"sprite", "a knight with a lantern.", "--size", "16", "--count", "3", "--seed", "100", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        QCOMPARE(json["model"].toString(), QStringLiteral("img"));
        QCOMPARE(json["level"].toString(), QStringLiteral("q8")); // the first level, q4, is not installed
        QCOMPARE(json["seed"].toInt(), 100);
        QCOMPARE(json["loras"].toArray().size(), 1);
        QCOMPARE(json["loras"].toArray().at(0).toObject()["id"].toString(), QStringLiteral("pix"));
        QCOMPARE(json["loras"].toArray().at(0).toObject()["strength"].toDouble(), 0.8);
        const QString prompt = "PXART. A pixel art sprite of a knight with a lantern, game asset, full body, centered, "
                               "on a flat solid magenta background";
        QCOMPARE(json["prompt"].toString(), prompt);
        const QJsonArray sprites = json["sprites"].toArray();
        QCOMPARE(sprites.size(), 3);

        Library library(sb.library());
        QCOMPARE(library.list().size(), 6); // three raw images and three sprites
        QStringList spriteIds;
        for (int i = 0; i < 3; ++i) {
            const QJsonObject made = sprites.at(i).toObject();
            QVERIFY2(!made.contains("error"), qPrintable(made["error"].toString()));
            QCOMPARE(made["seed"].toInt(), 100 + i);
            QCOMPARE(made["size"].toArray(), (QJsonArray{16, 16}));
            spriteIds << made["id"].toString();

            const LibraryEntry sprite = library.find(made["id"].toString());
            const LibraryEntry raw = library.find(made["raw"].toObject()["id"].toString());
            QVERIFY(sprite.isValid() && raw.isValid());
            QCOMPARE(sprite.image, made["path"].toString());
            QCOMPARE(raw.image, made["raw"].toObject()["path"].toString());
            QCOMPARE(raw.kind(), QStringLiteral("raw"));
            QCOMPARE(sprite.kind(), QStringLiteral("sprite"));
            QCOMPARE(sprite.metadata["source"].toString(), raw.id);
            QVERIFY(raw.metadata["source"].isNull());
            QVERIFY(raw.metadata["finish"].isNull());

            // The sprite is a real 16x16 image with the background keyed out.
            const QImage image(sprite.image);
            QCOMPARE(image.size(), QSize(16, 16));
            QCOMPARE(qAlpha(image.pixel(0, 0)), 0);
            QCOMPARE(qAlpha(image.pixel(8, 8)), 255);
            QCOMPARE(QImage(raw.image).size(), QSize(128, 128));

            for (const LibraryEntry &entry : {raw, sprite}) {
                const QJsonObject &m = entry.metadata;
                QCOMPARE(m["seed"].toInt(), 100 + i);
                QCOMPARE(m["prompt"].toString(), prompt);
                QCOMPARE(m["description"].toString(), QStringLiteral("a knight with a lantern"));
                QCOMPARE(m["background"].toString(), QStringLiteral("magenta"));
                QCOMPARE(m["model"].toObject()["id"].toString(), QStringLiteral("img"));
                QCOMPARE(m["model"].toObject()["level"].toString(), QStringLiteral("q8"));
                QMap<QString, QString> shas;
                for (const QJsonValue &file : m["model"].toObject()["files"].toArray())
                    shas.insert(file.toObject()["role"].toString(), file.toObject()["sha256"].toString());
                QCOMPARE(shas.keys(), (QStringList{"diffusion-model", "llm", "vae"})); // no preview decoder
                QCOMPARE(shas["diffusion-model"], sha256Hex(sb.blobs["dm"].data));
                QCOMPARE(shas["llm"], sha256Hex(sb.blobs["llm"].data));
                QCOMPARE(shas["vae"], sha256Hex(sb.blobs["vae"].data));
                QCOMPARE(m["loras"].toArray().size(), 1);
                const QJsonObject lora = m["loras"].toArray().at(0).toObject();
                QCOMPARE(lora["id"].toString(), QStringLiteral("pix"));
                QCOMPARE(lora["strength"].toDouble(), 0.8);
                QCOMPARE(lora["sha256"].toString(), sha256Hex(sb.blobs["pix"].data));
                QCOMPARE(lora["licence"].toObject()["class"].toString(), QStringLiteral("non-commercial"));
                QCOMPARE(lora["licence"].toObject()["id"].toString(), QStringLiteral("Test-NC"));
                // The licences name the model and the LoRA that made the image.
                const QJsonArray licences = m["licences"].toArray();
                QCOMPARE(licences.size(), 2);
                QCOMPARE(licences.at(0).toObject()["for"].toString(), QStringLiteral("model"));
                QCOMPARE(licences.at(0).toObject()["id"].toString(), QStringLiteral("img"));
                QCOMPARE(licences.at(0).toObject()["licence"].toObject()["class"].toString(), QStringLiteral("sellable"));
                QCOMPARE(licences.at(1).toObject()["for"].toString(), QStringLiteral("lora"));
                QCOMPARE(licences.at(1).toObject()["id"].toString(), QStringLiteral("pix"));
                QCOMPARE(licences.at(1).toObject()["licence"].toObject()["class"].toString(), QStringLiteral("non-commercial"));
                QCOMPARE(m["engine"].toObject()["name"].toString(), QStringLiteral("sd-cli"));
            }
            // The finish: the recipe, the palette, the grid, the key.
            const QJsonObject &m = sprite.metadata;
            QCOMPARE(m["size"].toArray(), (QJsonArray{16, 16}));
            QCOMPARE(m["finish"].toObject()["grid"].toObject(), (QJsonObject{{"longest", 16}}));
            QCOMPARE(m["finish"].toObject()["method"].toString(), QStringLiteral("kcentroid"));
            QVERIFY(m["finish"].toObject()["palette"].isNull());
            QCOMPARE(m["palette"].toObject()["source"].toString(), QStringLiteral("extracted"));
            QVERIFY(m["palette"].toObject()["file"].isNull());
            QVERIFY(m["palette"].toObject()["colors"].toArray().size() >= 2);
            QCOMPARE(m["grid"].toObject()["size"].toArray(), (QJsonArray{16, 16}));
            QCOMPARE(m["key"].toObject()["mode"].toString(), QStringLiteral("colour"));
            QCOMPARE(m["key"].toObject()["colour"].toString(), QStringLiteral("#ff00ff"));
            QCOMPARE(made["palette"].toObject(), m["palette"].toObject()); // --json reports what the sidecar says
        }
        QCOMPARE(QSet<QString>(spriteIds.begin(), spriteIds.end()).size(), 3);

        // The engine call: seeds count up from --seed, one batch, the LoRA
        // in the prompt, no previews in a command.
        const QList<QStringList> calls = sb.imageCalls();
        QCOMPARE(calls.size(), 1);
        const QStringList &call = calls.first();
        QCOMPARE(Sandbox::after(call, "--seed"), QStringLiteral("100"));
        QCOMPARE(Sandbox::after(call, "--batch-count"), QStringLiteral("3"));
        QVERIFY2(Sandbox::after(call, "--prompt").contains("<lora:pix:0.8>"), qPrintable(Sandbox::after(call, "--prompt")));
        QVERIFY(Sandbox::after(call, "--prompt").startsWith("PXART. A pixel art sprite of a knight"));
        QCOMPARE(Sandbox::after(call, "--width"), QStringLiteral("128"));
        QCOMPARE(Sandbox::after(call, "--lora-model-dir"), sb.dir.filePath("models/loras"));
        QVERIFY(!call.contains("--preview"));
        QVERIFY(!call.contains("--tae"));

        QCOMPARE(sb.jobFolders(), QStringList()); // the job's temporary folder is gone
    }

    void spriteWithoutLoraSendsNoLoraAndNoTrigger() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = makeSprites(sb, {"--lora", "none", "--count", "1", "--size", "16", "--seed", "5"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["loras"].toArray().size(), 0);
        QCOMPARE(run.json()["prompt"].toString(),
                 QStringLiteral("A pixel art sprite of a knight, game asset, full body, centered, on a flat solid magenta background"));
        const QList<QStringList> calls = sb.imageCalls();
        QCOMPARE(calls.size(), 1);
        QVERIFY2(!Sandbox::after(calls.first(), "--prompt").contains("<lora:"), qPrintable(Sandbox::after(calls.first(), "--prompt")));
        QVERIFY(!calls.first().contains("--lora-model-dir"));
        const LibraryEntry sprite = Library(sb.library()).find(run.json()["sprites"].toArray().at(0).toObject()["id"].toString());
        QCOMPARE(sprite.metadata["loras"].toArray().size(), 0);
        QCOMPARE(sprite.metadata["licences"].toArray().size(), 1); // only the model's
    }

    void spriteUsesTheAskedLoraStrengthAndTheGreenBackground() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = makeSprites(sb, {"--lora", "pix:0.5", "--background", "green", "--count", "1", "--size", "16"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["loras"].toArray().at(0).toObject()["strength"].toDouble(), 0.5);
        const QString prompt = Sandbox::after(sb.imageCalls().first(), "--prompt");
        QVERIFY2(prompt.contains("<lora:pix:0.5>"), qPrintable(prompt));
        QVERIFY(prompt.contains("on a flat solid green background"));
        const QJsonObject sprite = run.json()["sprites"].toArray().at(0).toObject();
        const LibraryEntry entry = Library(sb.library()).find(sprite["id"].toString());
        QCOMPARE(entry.metadata["background"].toString(), QStringLiteral("green"));
        QCOMPARE(entry.metadata["key"].toObject()["colour"].toString(), QStringLiteral("#00ff00"));
        QCOMPARE(entry.metadata["loras"].toArray().at(0).toObject()["strength"].toDouble(), 0.5);
    }

    void spriteWithoutJsonPrintsIdsAndWarnsAboutLicences() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = pixgen({"sprite", "a knight", "--count", "2", "--size", "16"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QStringList lines = QString::fromUtf8(run.out).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), 2);
        Library library(sb.library());
        for (const QString &line : lines) {
            const LibraryEntry entry = library.find(line.section(' ', 0, 0));
            QVERIFY2(entry.isValid() && entry.kind() == "sprite", qPrintable(line));
            QVERIFY(line.endsWith(entry.image));
        }
        // The LoRA is not sellable and the user is told.
        QVERIFY2(run.errText().contains("Pixel") && run.errText().contains("non-commercial"), qPrintable(run.errText()));
    }

    void secondRunHasAnEstimateAndTheFirstDoesNot() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QVERIFY(!QFile::exists(sb.benchFile()));
        const Cli first = makeSprites(sb, {"--count", "2", "--size", "16"});
        QVERIFY2(first.exit == 0, first.err.constData());
        QVERIFY(!first.json().contains("estimate"));
        QVERIFY2(QFile::exists(sb.benchFile()), "the first run must record its timing in the sandbox's state folder");
        const Cli second = makeSprites(sb, {"--count", "2", "--size", "16"});
        QVERIFY2(second.exit == 0, second.err.constData());
        QVERIFY2(second.json().contains("estimate"), second.out.constData());
        QVERIFY(second.json()["estimate"].toDouble() > 0);
    }

    void spriteIdsAreRandomWithoutASeedButTheJsonSaysWhichWasUsed() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = makeSprites(sb, {"--count", "2", "--size", "16"});
        QVERIFY2(run.exit == 0, run.err.constData());
        const quint32 seed = quint32(run.json()["seed"].toDouble());
        const QJsonArray sprites = run.json()["sprites"].toArray();
        QCOMPARE(quint32(sprites.at(0).toObject()["seed"].toDouble()), seed);
        QCOMPARE(quint32(sprites.at(1).toObject()["seed"].toDouble()), seed + 1);
        QCOMPARE(Sandbox::after(sb.imageCalls().first(), "--seed"), QString::number(seed));
    }

    // --- Refusals ------------------------------------------------------------

    void spriteRefusals_data() {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<int>("exit");
        QTest::addColumn<QStringList>("mentions");
        auto row = [](const char *name, const QStringList &arguments, int exit, const QStringList &mentions) {
            QTest::newRow(name) << arguments << exit << mentions;
        };
        row("unknown model", {"sprite", "a knight", "--model", "nope"}, 2, {"nope", "img"});
        row("unknown lora", {"sprite", "a knight", "--lora", "nope"}, 2, {"nope", "pix"});
        row("lora of another base", {"sprite", "a knight", "--lora", "otherlora"}, 2, {"otherlora", "pix"});
        row("model without that lora", {"sprite", "a knight", "--model", "other", "--lora", "pix"}, 2, {"pix", "other"});
        row("none with another", {"sprite", "a knight", "--lora", "none", "--lora", "pix"}, 2, {"none"});
        row("the same lora twice", {"sprite", "a knight", "--lora", "pix", "--lora", "pix:0.5"}, 2, {"pix", "twice"});
        row("lora strength zero", {"sprite", "a knight", "--lora", "pix:0"}, 2, {"--lora"});
        row("lora strength too high", {"sprite", "a knight", "--lora", "pix:3"}, 2, {"--lora"});
        row("lora strength text", {"sprite", "a knight", "--lora", "pix:strong"}, 2, {"--lora"});
        row("missing model files", {"sprite", "a knight", "--model", "absent"}, 3, {"pixgen models pull absent", "ghost.gguf"});
        row("too little RAM", {"sprite", "a knight", "--model", "hungry"}, 3, {"100000", "20000"});
        row("too little video memory", {"sprite", "a knight", "--model", "vram"}, 3, {"20000", "7168", "8192"});
        row("count zero", {"sprite", "a knight", "--count", "0"}, 2, {"--count"});
        row("count nine", {"sprite", "a knight", "--count", "9"}, 2, {"--count"});
        row("count text", {"sprite", "a knight", "--count", "many"}, 2, {"--count"});
        row("seed negative", {"sprite", "a knight", "--seed", "-1"}, 2, {"--seed"});
        row("seed text", {"sprite", "a knight", "--seed", "abc"}, 2, {"--seed"});
        row("seed too high for the batch", {"sprite", "a knight", "--seed", "4294967295"}, 2, {"--seed"});
        row("background", {"sprite", "a knight", "--background", "blue"}, 2, {"--background", "magenta", "green"});
        row("size zero", {"sprite", "a knight", "--size", "0"}, 2, {"--size"});
        row("size text", {"sprite", "a knight", "--size", "big"}, 2, {"--size"});
        row("size too large", {"sprite", "a knight", "--size", "2000"}, 2, {"--size"});
        row("size half given", {"sprite", "a knight", "--size", "16x"}, 2, {"--size"});
        row("size and cell", {"sprite", "a knight", "--size", "16", "--cell", "8"}, 2, {"--size", "--cell"});
        row("palette and colours", {"sprite", "a knight", "--palette", "#000000,#ffffff", "--colors", "4"}, 2, {"--palette", "--colors"});
        row("empty description", {"sprite", ""}, 2, {"Describe"});
        row("blank description", {"sprite", "  . "}, 2, {"Describe"});
        row("no description", {"sprite"}, 2, {});
    }
    void spriteRefusals() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QStringList, arguments);
        QFETCH(int, exit);
        QFETCH(QStringList, mentions);
        Sandbox sb;
        const Cli run = pixgen(arguments, sb.env);
        QCOMPARE(run.exit, exit);
        for (const QString &fragment : mentions)
            QVERIFY2(run.errText().contains(fragment), qPrintable(fragment + " is missing from: " + run.errText()));
        QVERIFY2(run.out.isEmpty(), run.out.constData());
        verifyNothingHappened(sb);
    }

    void spriteWithAMissingLoraFileTellsWhatToPull() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb({"dm", "llm", "vae"}); // the default LoRA is not installed
        const Cli run = pixgen({"sprite", "a knight"}, sb.env);
        QCOMPARE(run.exit, 3);
        QVERIFY2(run.errText().contains("pixgen models pull pix"), qPrintable(run.errText()));
        verifyNothingHappened(sb);
        // Without the LoRA it runs.
        const Cli without = makeSprites(sb, {"--lora", "none", "--count", "1", "--size", "16"});
        QVERIFY2(without.exit == 0, without.err.constData());
    }

    void spriteWithTheSharedEncoderMissingIsNotRunnable() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb({"dm", "vae", "pix"}); // limgen's copy of the encoder is not there
        const Cli run = pixgen({"sprite", "a knight"}, sb.env);
        QCOMPARE(run.exit, 3);
        QVERIFY2(run.errText().contains("llm.gguf") && run.errText().contains("pixgen models pull"), qPrintable(run.errText()));
        verifyNothingHappened(sb);
    }

    // --- Sprites that cannot be made ---------------------------------------

    void aSpriteThatCannotBeFinishedKeepsItsRawImage() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        // Plain solid images are all background to the finish.
        const Cli run = pixgen({"sprite", "a knight", "--count", "2", "--seed", "7", "--size", "16", "--json"}, withMode(sb.env, "blank"));
        QCOMPARE(run.exit, 1);
        const QJsonArray sprites = run.json()["sprites"].toArray();
        QCOMPARE(sprites.size(), 2);
        Library library(sb.library());
        const QList<LibraryEntry> entries = library.list();
        QCOMPARE(entries.size(), 2);
        QStringList rawIds;
        for (const LibraryEntry &entry : entries) {
            QCOMPARE(entry.kind(), QStringLiteral("raw"));
            rawIds << entry.id;
        }
        for (int i = 0; i < 2; ++i) {
            const QJsonObject made = sprites.at(i).toObject();
            QVERIFY(!made["error"].toString().isEmpty());
            QVERIFY(!made.contains("id"));
            QVERIFY(rawIds.contains(made["raw"].toObject()["id"].toString()));
            QCOMPARE(made["seed"].toInt(), 7 + i);
            QVERIFY(QFile::exists(made["raw"].toObject()["path"].toString()));
        }
        QCOMPARE(sb.jobFolders(), QStringList());
        // The raw image can be finished again with settings that cope.
        const Cli again = pixgen({"refinish", rawIds.first(), "--key", "none", "--size", "8", "--json"}, sb.env);
        QVERIFY2(again.exit == 0, again.err.constData());
        QCOMPARE(again.json()["sprites"].toArray().at(0).toObject()["size"].toArray(), (QJsonArray{8, 8}));
    }

    void aFailingEngineAddsNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = pixgen({"sprite", "a knight", "--count", "2", "--json"}, withMode(sb.env, "fail"));
        QCOMPARE(run.exit, 1);
        QVERIFY2(run.errText().contains("fake engine failure"), qPrintable(run.errText()));
        QVERIFY(Library(sb.library()).list().isEmpty());
        QCOMPARE(sb.jobFolders(), QStringList());
        QCOMPARE(sb.imageCalls().size(), 1); // it was asked once, and not again
    }

    void anEngineThatRunsOutOfMemoryIsNotRunnableAndAddsNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = pixgen({"sprite", "a knight", "--count", "1"}, withMode(sb.env, "oom"));
        QCOMPARE(run.exit, 3);
        QVERIFY(Library(sb.library()).list().isEmpty());
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void interruptedRunAddsNothingAndExitsWith130_data() {
        QTest::addColumn<int>("signal");
        QTest::newRow("SIGTERM") << int(SIGTERM);
        QTest::newRow("SIGINT") << int(SIGINT);
    }
    void interruptedRunAddsNothingAndExitsWith130() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(int, signal);
        Sandbox sb;
        QProcess process;
        // A failed wait must never leave pixgen, and the engine under it,
        // running: the guard kills the process group member on every exit.
        struct Reaper {
            QProcess &process;
            ~Reaper() {
                if (process.state() != QProcess::NotRunning) {
                    process.kill();
                    process.waitForFinished(5000);
                }
            }
        } reaper{process};
        process.setProcessEnvironment(withMode(sb.env, "hang"));
        process.start(qEnvironmentVariable("PIXGEN_BINARY"), {"sprite", "a knight", "--count", "2", "--size", "16"});
        QVERIFY(process.waitForStarted());
        // Interrupt only once the engine has been called and its job folder exists.
        QVERIFY2(QTest::qWaitFor([&] { return !sb.imageCalls().isEmpty() && !sb.jobFolders().isEmpty(); }, 20000),
                 "the engine was never started");
        QCOMPARE(::kill(pid_t(process.processId()), signal), 0);
        QVERIFY2(process.waitForFinished(20000), "pixgen did not stop on the signal");
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 130);
        QVERIFY(Library(sb.library()).list().isEmpty());
        QCOMPARE(sb.jobFolders(), QStringList());
        QVERIFY2(QString::fromUtf8(process.readAllStandardError()).contains("nothing was added"), "the user must be told");
    }

    // --- pixgen refinish -----------------------------------------------------

    void refinishChangesOnlyWhatIsGivenAndKeepsTheOriginal() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli made = makeSprites(sb, {"--count", "1", "--size", "16", "--seed", "3", "--method", "dominant", "--alpha", "0.4",
                                          "--dither", "bayer2", "--colors", "6"});
        QVERIFY2(made.exit == 0, made.err.constData());
        Library library(sb.library());
        const QString id = made.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const LibraryEntry original = library.find(id);
        QVERIFY(original.isValid());
        const QByteArray png = readFile(original.image), sidecar = readFile(original.sidecar);
        QCOMPARE(original.metadata["finish"].toObject()["method"].toString(), QStringLiteral("dominant"));

        const Cli run = pixgen({"refinish", id, "--size", "8", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["from"].toString(), id);
        const QJsonObject result = run.json()["sprites"].toArray().at(0).toObject();
        QCOMPARE(result["size"].toArray(), (QJsonArray{8, 8}));
        QVERIFY(result["id"].toString() != id);
        QCOMPARE(QImage(result["path"].toString()).size(), QSize(8, 8));

        const LibraryEntry refined = library.find(result["id"].toString());
        QCOMPARE(refined.kind(), QStringLiteral("sprite"));
        QCOMPARE(refined.metadata["source"].toString(), original.metadata["source"].toString()); // the same raw image
        QCOMPARE(result["raw"].toObject()["id"].toString(), original.metadata["source"].toString());
        QCOMPARE(refined.metadata["seed"].toInt(), 3);
        QCOMPARE(refined.metadata["prompt"].toString(), original.metadata["prompt"].toString());
        QCOMPARE(refined.metadata["licences"].toArray(), original.metadata["licences"].toArray());
        QJsonObject expected = original.metadata["finish"].toObject();
        expected["grid"] = QJsonObject{{"longest", 8}};
        QCOMPARE(refined.metadata["finish"].toObject(), expected); // method, alpha, dither and colours kept
        QCOMPARE(refined.metadata["finish"].toObject()["alpha"].toDouble(), 0.4);
        QCOMPARE(refined.metadata["finish"].toObject()["dither"].toString(), QStringLiteral("bayer2"));
        QCOMPARE(refined.metadata["finish"].toObject()["colors"].toInt(), 6);

        // The sprite it started from is as it was, byte for byte.
        QCOMPARE(readFile(original.image), png);
        QCOMPARE(readFile(original.sidecar), sidecar);
        QCOMPARE(library.list().size(), 3); // raw, original, refined
        QCOMPARE(sb.imageCalls().size(), 1); // no model ran again
    }

    void refinishOfARawImageStartsFromTheDefaultSprite() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli made = makeSprites(sb, {"--count", "1", "--size", "16"});
        QVERIFY2(made.exit == 0, made.err.constData());
        const QString rawId = made.json()["sprites"].toArray().at(0).toObject()["raw"].toObject()["id"].toString();
        const Cli run = pixgen({"refinish", rawId, "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QVERIFY(!run.json().contains("from")); // it did not start from a sprite
        const QJsonObject result = run.json()["sprites"].toArray().at(0).toObject();
        QCOMPARE(result["size"].toArray(), (QJsonArray{64, 64})); // the 128 px image at the default size
        QCOMPARE(result["raw"].toObject()["id"].toString(), rawId);
        const LibraryEntry sprite = Library(sb.library()).find(result["id"].toString());
        QCOMPARE(sprite.metadata["source"].toString(), rawId);
        QCOMPARE(sprite.metadata["finish"].toObject()["grid"].toObject(), (QJsonObject{{"longest", 64}}));
        QCOMPARE(sprite.metadata["prompt"].toString(), Library(sb.library()).find(rawId).metadata["prompt"].toString());
    }

    void refinishPaletteIsKeptThenReplacedByColours() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli made = makeSprites(sb, {"--count", "1", "--size", "16"});
        QVERIFY2(made.exit == 0, made.err.constData());
        const QString id = made.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const QString gpl = sb.dir.filePath("mine.gpl");
        QVERIFY(writeFile(gpl, "GIMP Palette\nName: mine\n#\n 20  20  28 dark\n 90 120 160 mid\n150 180 220 light\n"));
        const QJsonArray colours{"#14141c", "#5a78a0", "#96b4dc"};

        Library library(sb.library());
        const Cli given = pixgen({"refinish", id, "--palette", gpl, "--json"}, sb.env);
        QVERIFY2(given.exit == 0, given.err.constData());
        const QString givenId = given.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const LibraryEntry withPalette = library.find(givenId);
        QCOMPARE(withPalette.metadata["palette"].toObject()["source"].toString(), QStringLiteral("given"));
        QCOMPARE(withPalette.metadata["palette"].toObject()["file"].toString(), QStringLiteral("mine.gpl"));
        QCOMPARE(withPalette.metadata["palette"].toObject()["colors"].toArray(), colours);
        QCOMPARE(withPalette.metadata["finish"].toObject()["palette"].toArray(), colours);
        // Every opaque pixel of the sprite is one of the three colours.
        const QImage image(withPalette.image);
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (qAlpha(image.pixel(x, y)) > 0)
                    QVERIFY2(QList<QRgb>({qRgb(20, 20, 28), qRgb(90, 120, 160), qRgb(150, 180, 220)}).contains(image.pixel(x, y) | 0xff000000),
                             qPrintable(QString::number(image.pixel(x, y), 16)));

        // With no options the stored palette and its file name stay, even
        // when the file itself is gone.
        QVERIFY(QFile::remove(gpl));
        const Cli kept = pixgen({"refinish", givenId, "--size", "8", "--json"}, sb.env);
        QVERIFY2(kept.exit == 0, kept.err.constData());
        QCOMPARE(kept.json()["from"].toString(), givenId);
        const LibraryEntry keptEntry = library.find(kept.json()["sprites"].toArray().at(0).toObject()["id"].toString());
        QCOMPARE(keptEntry.metadata["palette"].toObject()["file"].toString(), QStringLiteral("mine.gpl"));
        QCOMPARE(keptEntry.metadata["palette"].toObject()["source"].toString(), QStringLiteral("given"));
        QCOMPARE(keptEntry.metadata["palette"].toObject()["colors"].toArray(), colours);

        // Asking for a number of colours drops the palette and its file.
        const Cli extracted = pixgen({"refinish", keptEntry.id, "--colors", "2", "--json"}, sb.env);
        QVERIFY2(extracted.exit == 0, extracted.err.constData());
        const LibraryEntry extractedEntry = library.find(extracted.json()["sprites"].toArray().at(0).toObject()["id"].toString());
        QCOMPARE(extractedEntry.metadata["palette"].toObject()["source"].toString(), QStringLiteral("extracted"));
        QVERIFY(extractedEntry.metadata["palette"].toObject()["file"].isNull());
        QVERIFY(extractedEntry.metadata["palette"].toObject()["colors"].toArray().size() <= 2);
        QVERIFY(extractedEntry.metadata["finish"].toObject()["palette"].isNull());
        QCOMPARE(extractedEntry.metadata["finish"].toObject()["colors"].toInt(), 2);
    }

    void refinishRefusals() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli made = makeSprites(sb, {"--count", "1", "--size", "16"});
        QVERIFY2(made.exit == 0, made.err.constData());
        const QJsonObject first = made.json()["sprites"].toArray().at(0).toObject();
        const QString id = first["id"].toString();
        Library library(sb.library());
        const int entries = library.list().size();

        Cli run = pixgen({"refinish", "2026-01-01-abcdef"}, sb.env);
        QCOMPARE(run.exit, 2);
        QVERIFY2(run.errText().contains("2026-01-01-abcdef"), qPrintable(run.errText()));
        QCOMPARE(pixgen({"refinish", "nonsense"}, sb.env).exit, 2);
        QCOMPARE(pixgen({"refinish"}, sb.env).exit, 2);
        for (const QStringList &bad : {QStringList{"--size", "0"}, {"--size", "16", "--cell", "4"}, {"--key", "rainbow"},
                                       {"--method", "magic"}, {"--alpha", "0"}, {"--colors", "0"},
                                       {"--palette", "#000000", "--colors", "4"}}) {
            run = pixgen(QStringList{"refinish", id} + bad, sb.env);
            QVERIFY2(run.exit == 2, qPrintable(bad.join(' ') + ": " + run.errText()));
        }
        // A palette file that cannot be read is an error, not a usage error.
        run = pixgen({"refinish", id, "--palette", sb.dir.filePath("missing.gpl")}, sb.env);
        QCOMPARE(run.exit, 1);
        QCOMPARE(library.list().size(), entries); // nothing was added by any of these

        // A sprite whose raw image has been deleted cannot be finished again.
        const LibraryEntry sprite = library.find(id);
        const LibraryEntry raw = library.find(sprite.metadata["source"].toString());
        QVERIFY(QFile::remove(raw.image) && QFile::remove(raw.sidecar));
        run = pixgen({"refinish", id, "--size", "8"}, sb.env);
        QCOMPARE(run.exit, 1);
        QVERIFY2(run.errText().contains(raw.id), qPrintable(run.errText()));
        QCOMPARE(library.list().size(), entries - 1);
    }

    // --- Level choice, finish options, partial failure, records --------------

    void spriteTakesTheFirstInstalledLevel() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        // q4 needs the file "ghost", which is installed here: it comes first
        // in the catalogue and must win over q8, whose files are installed too.
        Sandbox sb({"dm", "llm", "vae", "pix", "ghost"});
        const Cli run = makeSprites(sb, {"--count", "1", "--size", "16"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["level"].toString(), QStringLiteral("q4"));
        const QJsonObject sprite = spriteRecord(sb, run);
        QCOMPARE(sprite["model"].toObject()["level"].toString(), QStringLiteral("q4"));
        QMap<QString, QString> shas;
        for (const QJsonValue &file : sprite["model"].toObject()["files"].toArray())
            shas.insert(file.toObject()["role"].toString(), file.toObject()["sha256"].toString());
        QCOMPARE(shas["diffusion-model"], sha256Hex(sb.blobs["ghost"].data));
        QVERIFY(Sandbox::after(sb.imageCalls().first(), "--diffusion-model").endsWith("ghost.gguf"));
    }

    void spriteFinishOptionsReachTheStoredRecipe_data() {
        QTest::addColumn<QStringList>("options");
        QTest::addColumn<QString>("grid"); // the stored grid, as JSON
        QTest::addColumn<int>("side");
        QTest::newRow("cell") << QStringList{"--cell", "8"} << R"({"cell":8})" << 16;
        QTest::newRow("longest") << QStringList{"--size", "16"} << R"({"longest":16})" << 16;
        QTest::newRow("width and height") << QStringList{"--size", "16x16"} << R"({"size":[16,16]})" << 16;
        QTest::newRow("native") << QStringList{"--size", "native"} << R"({})" << 16;
    }
    void spriteFinishOptionsReachTheStoredRecipe() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(QStringList, options);
        QFETCH(QString, grid);
        QFETCH(int, side);
        Sandbox sb;
        const Cli run = makeSprites(sb, QStringList{"--count", "1", "--lora", "none"} + options);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject sprite = spriteRecord(sb, run);
        QCOMPARE(sprite["finish"].toObject()["grid"].toObject(), QJsonDocument::fromJson(grid.toUtf8()).object());
        QCOMPARE(sprite["size"].toArray(), (QJsonArray{side, side}));
    }

    void spriteWithAPaletteFileOrColoursStoresItAsGiven() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const QString gpl = sb.dir.filePath("mine.gpl");
        QVERIFY(writeFile(gpl, "GIMP Palette\nName: mine\n#\n 20  20  28 dark\n 90 120 160 mid\n150 180 220 light\n"));
        Cli run = makeSprites(sb, {"--count", "1", "--size", "16", "--palette", gpl});
        QVERIFY2(run.exit == 0, run.err.constData());
        QJsonObject sprite = spriteRecord(sb, run);
        const QJsonArray three{"#14141c", "#5a78a0", "#96b4dc"};
        QCOMPARE(sprite["palette"].toObject()["source"].toString(), QStringLiteral("given"));
        QCOMPARE(sprite["palette"].toObject()["file"].toString(), QStringLiteral("mine.gpl")); // the name, not the path
        QCOMPARE(sprite["palette"].toObject()["colors"].toArray(), three);
        QCOMPARE(sprite["finish"].toObject()["palette"].toArray(), three);

        run = makeSprites(sb, {"--count", "1", "--size", "16", "--palette", "#14141c,#96b4dc"});
        QVERIFY2(run.exit == 0, run.err.constData());
        sprite = spriteRecord(sb, run);
        QCOMPARE(sprite["palette"].toObject()["source"].toString(), QStringLiteral("given"));
        QVERIFY(sprite["palette"].toObject()["file"].isNull());
        QCOMPARE(sprite["finish"].toObject()["palette"].toArray(), (QJsonArray{"#14141c", "#96b4dc"}));
    }

    void refinishReplacesTheStoredGridForm() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli byCell = makeSprites(sb, {"--count", "1", "--lora", "none", "--cell", "8"});
        const Cli byLongest = makeSprites(sb, {"--count", "1", "--lora", "none", "--size", "16"});
        QVERIFY2(byCell.exit == 0 && byLongest.exit == 0, byCell.err.constData());
        const QString cellId = byCell.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const QString longestId = byLongest.json()["sprites"].toArray().at(0).toObject()["id"].toString();

        // A size over a stored cell: the cell is gone and the size is used.
        Cli run = pixgen({"refinish", cellId, "--size", "8", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QJsonObject sprite = spriteRecord(sb, run);
        QCOMPARE(sprite["finish"].toObject()["grid"].toObject(), (QJsonObject{{"longest", 8}}));
        QCOMPARE(sprite["size"].toArray(), (QJsonArray{8, 8}));

        // A cell over a stored size: the size is gone and the cell is used.
        run = pixgen({"refinish", longestId, "--cell", "4", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        sprite = spriteRecord(sb, run);
        QCOMPARE(sprite["finish"].toObject()["grid"].toObject(), (QJsonObject{{"cell", 4}}));
        QCOMPARE(sprite["size"].toArray(), (QJsonArray{32, 32}));

        // WxH over a stored size.
        run = pixgen({"refinish", longestId, "--size", "8x4", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        sprite = spriteRecord(sb, run);
        QCOMPARE(sprite["finish"].toObject()["grid"].toObject(), (QJsonObject{{"size", QJsonArray{8, 4}}}));
        QCOMPARE(sprite["size"].toArray(), (QJsonArray{8, 4}));
    }

    void refinishOptionsEachChangeTheStoredRecipe() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli made = makeSprites(sb, {"--count", "1", "--lora", "none", "--size", "16"});
        QVERIFY2(made.exit == 0, made.err.constData());
        const QString id = made.json()["sprites"].toArray().at(0).toObject()["id"].toString();
        const QJsonObject base = Library(sb.library()).find(id).metadata["finish"].toObject();
        QCOMPARE(base["method"].toString(), QStringLiteral("kcentroid"));
        QCOMPARE(base["dither"].toString(), QStringLiteral("none"));

        struct Case {
            QStringList options;
            QString field;
            QJsonValue value;
        };
        const QList<Case> cases{
            {{"--method", "mean"}, "method", "mean"},
            {{"--alpha", "0.3"}, "alpha", 0.3},
            {{"--dither", "bayer2"}, "dither", "bayer2"},
            {{"--key", "#ff00ff"}, "key", QJsonObject{{"mode", "colour"}, {"colour", "#ff00ff"}}},
            {{"--key", "none"}, "key", QJsonObject{{"mode", "none"}}},
        };
        for (const Case &c : cases) {
            const Cli run = pixgen(QStringList{"refinish", id, "--json"} + c.options, sb.env);
            QVERIFY2(run.exit == 0, qPrintable(c.options.join(' ') + ": " + run.errText()));
            const QJsonObject stored = spriteRecord(sb, run)["finish"].toObject();
            QCOMPARE(stored[c.field], c.value);
            // Only that field changed.
            QJsonObject expected = base;
            expected[c.field] = c.value;
            QCOMPARE(stored, expected);
        }
    }

    void aJobWhereOneImageCannotBeFinishedFilesTheOthers() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        QProcessEnvironment env = sb.env;
        env.insert("FAKE_SD_CLI_BLANK_IMAGES", "1");
        const Cli run = pixgen({"sprite", "a knight", "--count", "3", "--seed", "10", "--size", "16", "--json"}, env);
        QCOMPARE(run.exit, 1);
        const QJsonArray sprites = run.json()["sprites"].toArray();
        QCOMPARE(sprites.size(), 3);
        Library library(sb.library());
        for (int i = 0; i < 3; ++i) {
            const QJsonObject made = sprites.at(i).toObject();
            QCOMPARE(made["seed"].toInt(), 10 + i); // in order
            const LibraryEntry raw = library.find(made["raw"].toObject()["id"].toString());
            QVERIFY(raw.isValid());
            QCOMPARE(raw.metadata["seed"].toInt(), 10 + i);
            if (i == 1) {
                QVERIFY(!made["error"].toString().isEmpty());
                QVERIFY(!made.contains("id") && !made.contains("path"));
            } else {
                QVERIFY2(!made.contains("error"), qPrintable(made["error"].toString()));
                const LibraryEntry sprite = library.find(made["id"].toString());
                QVERIFY(sprite.isValid());
                QCOMPARE(sprite.metadata["source"].toString(), raw.id);
                QCOMPARE(sprite.image, made["path"].toString());
                QCOMPARE(QImage(sprite.image).size(), QSize(16, 16));
            }
        }
        QCOMPARE(library.list().size(), 5); // three raw images, two sprites
        QCOMPARE(sb.jobFolders(), QStringList());
    }

    void refinishOfARawImageThatCannotBeFinishedFilesNothing() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli blank = pixgen({"sprite", "a knight", "--count", "1", "--json"}, withMode(sb.env, "blank"));
        QCOMPARE(blank.exit, 1);
        const QString rawId = blank.json()["sprites"].toArray().at(0).toObject()["raw"].toObject()["id"].toString();
        Library library(sb.library());
        QCOMPARE(library.list().size(), 1);

        Cli run = pixgen({"refinish", rawId, "--json"}, sb.env);
        QCOMPARE(run.exit, 1);
        const QJsonObject made = run.json()["sprites"].toArray().at(0).toObject();
        QVERIFY(!made["error"].toString().isEmpty());
        QVERIFY(!made.contains("id"));
        QCOMPARE(made["raw"].toObject()["id"].toString(), rawId);
        QCOMPARE(library.list().size(), 1);

        run = pixgen({"refinish", rawId}, sb.env);
        QCOMPARE(run.exit, 1);
        QVERIFY2(run.errText().contains(rawId), qPrintable(run.errText()));
        QVERIFY(run.out.isEmpty());
        QCOMPARE(library.list().size(), 1);
    }

    void sidecarsHoldEverythingTheDocsListForAStill() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = makeSprites(sb, {"--count", "1", "--size", "16"});
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject made = run.json()["sprites"].toArray().at(0).toObject();
        Library library(sb.library());
        const LibraryEntry raw = library.find(made["raw"].toObject()["id"].toString());
        const LibraryEntry sprite = library.find(made["id"].toString());
        QVERIFY(raw.isValid() && sprite.isValid());

        for (const LibraryEntry &entry : {raw, sprite}) {
            const QJsonObject &m = entry.metadata;
            QVERIFY(m.contains("character") && m["character"].isNull());
            QCOMPARE(m["steps"].toInt(), 3);
            QCOMPARE(m["cfg"].toDouble(), 1.0);
            QCOMPARE(m["sampler"].toString(), QStringLiteral("euler"));
            QVERIFY(m["references"].isArray() && m["references"].toArray().isEmpty());
            QVERIFY(QDateTime::fromString(m["created"].toString(), Qt::ISODate).isValid());
            QVERIFY(m["engine"].toObject()["version"].toString().contains("master-1106"));
            QCOMPARE(m["engine"].toObject()["backend"].toString(), QStringLiteral("vulkan"));
            const QJsonObject lora = m["loras"].toArray().at(0).toObject();
            QCOMPARE(lora["file"].toString(), QStringLiteral("pix.safetensors"));
            QVERIFY(lora.contains("expert") && lora["expert"].isNull());
            const QJsonArray licences = m["licences"].toArray();
            const QStringList names{"Image", "Pixel"};
            for (int i = 0; i < licences.size(); ++i) {
                const QJsonObject l = licences.at(i).toObject();
                QCOMPARE(l["name"].toString(), names.at(i));
                QCOMPARE(l["publisher"].toString(), QStringLiteral("Test"));
                QCOMPARE(l["licence"].toObject()["summary"].toString(), QStringLiteral("Made up for tests."));
                QCOMPARE(l["licence"].toObject()["url"].toString(), QStringLiteral("https://example.test/licence"));
            }
        }
        // The raw image is the model's size and has not been finished.
        QCOMPARE(raw.metadata["size"].toArray(), (QJsonArray{128, 128}));
        for (const char *key : {"palette", "finish", "source"})
            QVERIFY2(raw.metadata.contains(key) && raw.metadata[key].isNull(), key);
        QCOMPARE(sprite.metadata["size"].toArray(), (QJsonArray{16, 16}));
    }

    void spriteDefaultsAreFourImagesAtSixtyFourPixels() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = pixgen({"sprite", "a knight", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonArray sprites = run.json()["sprites"].toArray();
        QCOMPARE(sprites.size(), 4);
        for (const QJsonValue &made : sprites)
            QCOMPARE(made.toObject()["size"].toArray(), (QJsonArray{64, 64}));
        const QList<QStringList> calls = sb.imageCalls();
        QCOMPARE(calls.size(), 1); // one engine run for the whole batch
        QCOMPARE(Sandbox::after(calls.first(), "--batch-count"), QStringLiteral("4"));
    }

    void aSecondsLineIsPrintedOnlyWhenTheEstimateRoundsToASecond_data() {
        QTest::addColumn<double>("overhead"); // the estimate is overhead + 3 steps * 0.1 + 0.1 decoding
        QTest::addColumn<bool>("printed");
        QTest::newRow("0.7 seconds") << 0.3 << true;
        QTest::newRow("0.4 seconds") << 0.0 << false;
    }
    void aSecondsLineIsPrintedOnlyWhenTheEstimateRoundsToASecond() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QFETCH(double, overhead);
        QFETCH(bool, printed);
        Sandbox sb;
        // A timing written beforehand, so the estimate does not depend on how
        // fast this machine ran an earlier job.
        Timing known;
        known.overheadSeconds = overhead;
        known.secondsPerStep = 0.1;
        known.decodeSecondsPerImage = 0.1;
        QVERIFY(QDir().mkpath(QFileInfo(sb.benchFile()).absolutePath()));
        QVERIFY(Timings(sb.benchFile()).record(Timings::key("img", "q8", "vulkan"), known));
        const Cli run = pixgen({"sprite", "a knight", "--count", "1", "--size", "16"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.errText().contains("About "), printed);
        if (printed)
            QVERIFY2(run.errText().contains("About 1 seconds"), qPrintable(run.errText()));
    }

    void spriteWithOnlySellableLicencesPrintsNoLicenceWarning() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const Cli run = pixgen({"sprite", "a knight", "--model", "other", "--lora", "otherlora", "--count", "1", "--size", "16", "--json"}, sb.env);
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject sprite = spriteRecord(sb, run);
        QCOMPARE(sprite["model"].toObject()["id"].toString(), QStringLiteral("other"));
        QCOMPARE(sprite["loras"].toArray().at(0).toObject()["id"].toString(), QStringLiteral("otherlora"));
        QVERIFY2(Sandbox::after(sb.imageCalls().first(), "--prompt").contains("<lora:otherlora:1>"),
                 qPrintable(Sandbox::after(sb.imageCalls().first(), "--prompt")));
        QCOMPARE(sprite["licences"].toArray().size(), 2);

        const Cli plain = pixgen({"sprite", "a knight", "--model", "other", "--lora", "otherlora", "--count", "1", "--size", "16"}, sb.env);
        QVERIFY2(plain.exit == 0, plain.err.constData());
        QVERIFY2(!plain.errText().contains("sellable") && !plain.errText().contains("Made up for tests") &&
                     !plain.errText().contains("non-commercial"),
                 qPrintable(plain.errText()));
    }

    // --- pixgen pixelate ------------------------------------------------------

    void pixelateNativeSizeIsTheSameAsNoSize() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const QString input = sb.dir.filePath("knight.png");
        QVERIFY(blockSprite().save(input));
        const Cli plain = pixgen({"pixelate", input, "--output", sb.dir.filePath("plain.png"), "--json"}, sb.env);
        const Cli native = pixgen({"pixelate", input, "--size", "native", "--output", sb.dir.filePath("native.png"), "--json"}, sb.env);
        const Cli sized = pixgen({"pixelate", input, "--size", "4", "--output", sb.dir.filePath("sized.png"), "--json"}, sb.env);
        QVERIFY2(plain.exit == 0, plain.err.constData());
        QVERIFY2(native.exit == 0, native.err.constData());
        QVERIFY2(sized.exit == 0, sized.err.constData());
        QCOMPARE(plain.json()["size"].toArray(), (QJsonArray{16, 16})); // the grid of 8 px blocks
        QCOMPARE(native.json()["size"].toArray(), plain.json()["size"].toArray());
        QCOMPARE(native.json()["grid"].toObject(), plain.json()["grid"].toObject());
        QVERIFY(native.json()["grid"].toObject()["detected"].toBool());
        QCOMPARE(QImage(sb.dir.filePath("native.png")), QImage(sb.dir.filePath("plain.png")));
        QCOMPARE(sized.json()["size"].toArray(), (QJsonArray{4, 4})); // a number still sets the size
    }

    void pixelatePaletteWithColoursIsAUsageError() {
        if (!haveBinary())
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        Sandbox sb;
        const QString input = sb.dir.filePath("knight.png");
        QVERIFY(blockSprite().save(input));
        const QString output = sb.dir.filePath("out.png");
        const Cli run = pixgen({"pixelate", input, "--palette", "#000000,#ffffff", "--colors", "4", "--output", output}, sb.env);
        QCOMPARE(run.exit, 2);
        QVERIFY2(run.errText().contains("--palette") && run.errText().contains("--colors"), qPrintable(run.errText()));
        QVERIFY(!QFile::exists(output));
    }
};

QObject *makeSpriteTests() { return new SpriteTests; }

#include "sprite_tests.moc"
