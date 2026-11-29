// pixgen doctor and pixgen models (docs/technical.md section 9). Taken from
// limgen's cli.cpp (MIT, commit 621d9e4) and extended for video models,
// LoRAs, licence classes, system memory and files shared with limgen.

#include "clisupport.h"

#include "catalogue.h"
#include "hardware.h"
#include "modelstore.h"
#include "sdcppengine.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QSet>
#include <QLocale>
#include <QLockFile>
#include <QTimer>

#include <atomic>
#include <csignal>
#include <unistd.h>

namespace Cli {

using namespace Support;

namespace {

constexpr int Interrupted = 130;

// Set by SIGINT or SIGTERM; a timer in the event loop turns it into a
// cancel, since almost nothing is safe to do inside a signal handler.
std::atomic<bool> interrupted{false};
extern "C" void onInterrupt(int) { interrupted = true; }

struct InterruptHandlers {
    InterruptHandlers() {
        interrupted = false;
        std::signal(SIGINT, onInterrupt);
        std::signal(SIGTERM, onInterrupt);
    }
    ~InterruptHandlers() {
        std::signal(SIGINT, SIG_DFL);
        std::signal(SIGTERM, SIG_DFL);
    }
};

QString sizeText(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat); }

QString memoryText(const Gpu &gpu) {
    if (gpu.totalMiB < 0)
        return tr("%1, memory unknown").arg(gpu.name);
    return tr("%1, %2 of %3 MiB free").arg(gpu.name).arg(gpu.freeMiB).arg(gpu.totalMiB);
}

QJsonObject licenceJson(const Licence &licence) {
    return {{"id", licence.id},
            {"class", Licence::className(licence.type)},
            {"summary", licence.summary},
            {"url", licence.url}};
}

// The engine a command runs: --engine when given, else the one chosen in
// the settings, else the first installed. PIXGEN_SD_CLI wins over all.
void addEngineOption(Command &command) {
    command.parser.addOption({"engine", tr("The engine build to run: vulkan, cuda or rocm, as installed (default: the "
                                           "one chosen in the settings, else the first installed)"),
                              "backend"});
}

QString engineProgram(const Command &command, int *status) {
    if (!command.isSet("engine"))
        return SdCppEngine::defaultProgram();
    const QString backend = command.value("engine");
    QStringList names;
    for (const EngineInstall &install : SdCppEngine::installed()) {
        if (install.backend == backend || install.backend.isEmpty())
            return install.program;
        names << install.backend;
    }
    *status = fail(names.isEmpty() ? tr("No engine is installed, so there is no %1 engine.").arg(backend)
                                   : tr("No %1 engine is installed. Installed: %2.").arg(backend, names.join(", ")),
                   Usage);
    return {};
}

// Whether a level fits what this machine has free now. Unknown memory
// (Intel GPUs) counts as fitting: the engine's own placement decides.
struct Fit {
    bool videoMemory = true, ram = true;
    bool ok() const { return videoMemory && ram; }
};

Fit fit(const ModelLevel &level, const Gpu &gpu, const Hardware::Memory &memory) {
    Fit result;
    result.videoMemory = gpu.freeMiB < 0 || gpu.freeMiB >= level.minFreeMiB;
    result.ram = memory.availableMiB < 0 || level.minFreeRamMiB <= 0 || memory.availableMiB >= level.minFreeRamMiB;
    return result;
}

} // namespace

int doctor(const QStringList &arguments) {
    Command command("doctor", tr("Check the engine, the GPU, memory and the installed models and LoRAs, and say "
                                 "what is missing."),
                    {});
    command.parser.addOption({"verify", tr("Also check each installed file's SHA-256 (reads many gigabytes)")});
    addEngineOption(command);
    if (!command.parse(arguments, 0, 0))
        return command.status;
    const bool verify = command.isSet("verify");
    int status = Ok;
    const QString program = engineProgram(command, &status);
    if (program.isEmpty())
        return status;

    QStringList problems;
    const SdCppEngine engine(program);
    const EngineProbe probe = engine.probe();
    if (probe.error.kind != EngineError::None)
        problems << probe.error.message;
    const QList<Gpu> gpus = Hardware::detect();
    const Gpu gpu = Hardware::matching(gpus, probe.gpu().description);
    const Hardware::Memory memory = Hardware::memory();

    QString catalogueError;
    const Catalogue catalogue = Catalogue::fromEnvironment(&catalogueError);
    if (!catalogue.isValid())
        return fail(catalogueError);
    const ModelFolders folders = ModelFolders::fromEnvironment();

    QJsonArray modelList;
    QStringList modelLines;
    bool imageReady = false;
    // Files of the right size whose contents are wrong: only --verify finds
    // them, and only a pull with --verify replaces them.
    auto corrupt = [&](const QStringList &keys) {
        QStringList names;
        if (!verify)
            return names;
        for (const QString &key : keys) {
            const CatalogueFile *file = catalogue.file(key);
            if (file && Catalogue::state(*file, folders, true) == Catalogue::FileState::Corrupt)
                names << file->folder + "/" + file->name;
        }
        return names;
    };
    QSet<QString> runnableModels;
    for (const CatalogueModel &model : catalogue.models()) {
        QJsonArray levels;
        // The model as a whole is described by its first installed level,
        // or its first level when none is installed.
        QJsonObject chosen;
        bool anyRunnable = false;
        for (const ModelLevel &level : model.levels) {
            QStringList missing;
            for (const QString &key : catalogue.missingFiles(Catalogue::levelFiles(level), folders, verify)) {
                const CatalogueFile *file = catalogue.file(key);
                missing << file->folder + "/" + file->name;
            }
            const Fit fits = fit(level, gpu, memory);
            const bool runnable = missing.isEmpty() && fits.ok() && probe.error.kind == EngineError::None;
            anyRunnable = anyRunnable || runnable;
            const QJsonObject entry{{"level", level.id},
                                    {"installed", missing.isEmpty()},
                                    {"missing", QJsonArray::fromStringList(missing)},
                                    {"minFreeMiB", level.minFreeMiB},
                                    {"minFreeRamMiB", level.minFreeRamMiB},
                                    {"runnable", runnable}};
            levels << entry;
            if (chosen.isEmpty() || (missing.isEmpty() && !chosen["installed"].toBool()))
                chosen = entry;
            const QStringList broken = corrupt(Catalogue::levelFiles(level));
            if (!broken.isEmpty())
                problems << tr("%1 is corrupt. Run pixgen models pull %2 --level %3 --verify.")
                                .arg(broken.join(", "), model.id, level.id);
            const QString state = !missing.isEmpty()   ? tr("not installed; missing %1").arg(missing.join(", "))
                                  : !fits.videoMemory ? tr("installed; needs %1 MiB of free video memory").arg(level.minFreeMiB)
                                  : !fits.ram         ? tr("installed; needs %1 MiB of available memory").arg(level.minFreeRamMiB)
                                  : runnable          ? tr("ready")
                                                      : tr("installed");
            modelLines << QStringLiteral("  %1 %2")
                              .arg(model.id + " " + level.id +
                                       (model.isDefault ? tr(" (default %1)").arg(CatalogueModel::kindName(model.kind)) : QString()),
                                   -40)
                              .arg(state);
        }
        if (anyRunnable)
            runnableModels.insert(model.id);
        const bool installed = chosen["installed"].toBool();
        if (model.isDefault && model.kind == CatalogueModel::Kind::Image)
            imageReady = anyRunnable;
        if (model.isDefault && !installed)
            problems << tr("The default %1 model, %2, is not installed. Run pixgen models pull %3.")
                            .arg(CatalogueModel::kindName(model.kind), model.name, model.id);
        if (model.isDefault && installed && !anyRunnable) {
            const ModelLevel *level = nullptr;
            for (const ModelLevel &l : model.levels)
                if (l.id == chosen["level"].toString())
                    level = &l;
            const Fit fits = fit(*level, gpu, memory);
            if (!fits.videoMemory)
                problems << tr("%1 needs %2 MiB of free video memory; %3.").arg(model.name).arg(level->minFreeMiB).arg(memoryText(gpu));
            if (!fits.ram)
                problems << tr("%1 needs %2 MiB of available memory; %3 MiB is available now. Close programs to free memory.")
                                .arg(model.name)
                                .arg(level->minFreeRamMiB)
                                .arg(memory.availableMiB);
        }
        QJsonObject entry = chosen;
        entry.insert("id", model.id);
        entry.insert("name", model.name);
        entry.insert("kind", CatalogueModel::kindName(model.kind));
        entry.insert("default", model.isDefault);
        entry.insert("runnable", anyRunnable);
        entry.insert("levels", levels);
        modelList << entry;
    }
    QJsonArray loraList;
    QStringList loraLines;
    for (const CatalogueLora &lora : catalogue.loras()) {
        const bool installed = catalogue.missingFiles(lora.fileKeys(), folders, verify).isEmpty();
        bool baseRuns = false;
        for (const QString &base : lora.bases)
            baseRuns = baseRuns || runnableModels.contains(base);
        const QStringList broken = corrupt(lora.fileKeys());
        if (!broken.isEmpty())
            problems << tr("%1 is corrupt. Run pixgen models pull %2 --verify.").arg(broken.join(", "), lora.id);
        loraList << QJsonObject{{"id", lora.id},
                                {"installed", installed},
                                {"default", lora.isDefault},
                                {"runnable", installed && baseRuns}};
        loraLines << QStringLiteral("  %1 %2").arg(lora.id + (lora.isDefault ? tr(" (default)") : QString()), -40)
                         .arg(!installed ? tr("not installed") : baseRuns ? tr("ready") : tr("installed; no base model can run here"));
    }

    if (command.json()) {
        QJsonArray devices, gpuList;
        for (const auto &device : probe.devices)
            devices << QJsonObject{{"name", device.name}, {"description", device.description}};
        for (const auto &g : gpus)
            gpuList << QJsonObject{{"vendor", g.vendor},
                                   {"name", g.name},
                                   {"totalMiB", double(g.totalMiB)},
                                   {"freeMiB", double(g.freeMiB)}};
        print(QJsonObject{{"ok", imageReady},
                          {"engine", QJsonObject{{"path", engine.program()},
                                                 {"version", probe.version},
                                                 {"pinned", SdCppEngine::pinnedVersion},
                                                 {"backend", probe.gpu().backend()},
                                                 {"devices", devices}}},
                          {"gpus", gpuList},
                          {"memory", QJsonObject{{"totalMiB", double(memory.totalMiB)},
                                                 {"availableMiB", double(memory.availableMiB)}}},
                          {"modelsDirectory", folders.own},
                          {"limgenModelsDirectory", folders.limgen},
                          {"models", modelList},
                          {"loras", loraList},
                          {"problems", QJsonArray::fromStringList(problems)}});
        return imageReady ? Ok : NotRunnable;
    }
    print(stdout, tr("Engine:   %1").arg(engine.program()));
    if (!probe.version.isEmpty())
        print(stdout, tr("          %1, %2").arg(probe.version, probe.gpu().name.isEmpty()
                                                                   ? tr("no GPU device")
                                                                   : probe.gpu().name + " (" + probe.gpu().description + ")"));
    print(stdout, tr("GPU:      %1").arg(gpu.name.isEmpty() ? tr("none found") : memoryText(gpu)));
    print(stdout, memory.totalMiB < 0 ? tr("Memory:   unknown")
                                      : tr("Memory:   %1 of %2 MiB available").arg(memory.availableMiB).arg(memory.totalMiB));
    print(stdout, tr("Models:   %1").arg(folders.own));
    print(stdout, tr("          and shared files from %1").arg(folders.limgen));
    for (const QString &line : modelLines)
        print(stdout, line);
    print(stdout, tr("LoRAs:"));
    for (const QString &line : loraLines)
        print(stdout, line);
    print(stdout, problems.isEmpty() ? tr("Problems: none") : tr("Problems:"));
    for (const QString &problem : problems)
        print(stdout, "  " + problem);
    return imageReady ? Ok : NotRunnable;
}

namespace {

int modelsList(bool json) {
    QString catalogueError;
    const Catalogue catalogue = Catalogue::fromEnvironment(&catalogueError);
    if (!catalogue.isValid())
        return fail(catalogueError);
    const ModelFolders folders = ModelFolders::fromEnvironment();
    const ModelStore store(folders);
    const Gpu gpu = Hardware::matching(Hardware::detect(), SdCppEngine().probe().gpu().description);
    const Hardware::Memory memory = Hardware::memory();

    QJsonArray list;
    QStringList lines{tr("Models in %1 (and shared files from %2):").arg(folders.own, folders.limgen)};
    for (const CatalogueModel &model : catalogue.models()) {
        QJsonArray levels;
        lines << QStringLiteral("  %1 %2").arg(model.id + (model.isDefault ? tr(" (default)") : QString()), -26)
                     .arg(tr("%1, %2, %3, %4 (%5)")
                              .arg(model.name, model.publisher, CatalogueModel::kindName(model.kind), model.licence.id,
                                   Licence::className(model.licence.type)));
        for (const ModelLevel &level : model.levels) {
            const ModelStore::Plan plan = store.plan(catalogue, Catalogue::levelFiles(level));
            const bool installed = plan.isEmpty();
            const Fit fits = fit(level, gpu, memory);
            levels << QJsonObject{{"id", level.id},
                                  {"installed", installed},
                                  {"downloadBytes", double(plan.downloadBytes())},
                                  {"minFreeMiB", level.minFreeMiB},
                                  {"minFreeRamMiB", level.minFreeRamMiB},
                                  {"runsHere", fits.ok()}};
            const QString state = installed ? tr("installed") : tr("not installed (%1)").arg(sizeText(plan.downloadBytes()));
            const QString where = fits.ok()            ? tr("runs here")
                                  : !fits.videoMemory ? tr("needs %1 MiB of free video memory").arg(level.minFreeMiB)
                                                      : tr("needs %1 MiB of available memory").arg(level.minFreeRamMiB);
            lines << QStringLiteral("  %1 %2").arg(QString(), -26).arg(tr("%1 %2; %3").arg(level.id, state, where));
        }
        list << QJsonObject{{"id", model.id},
                            {"name", model.name},
                            {"publisher", model.publisher},
                            {"kind", CatalogueModel::kindName(model.kind)},
                            {"default", model.isDefault},
                            {"licence", licenceJson(model.licence)},
                            {"levels", levels}};
    }
    QJsonArray loraList;
    lines << tr("LoRAs:");
    for (const CatalogueLora &lora : catalogue.loras()) {
        const ModelStore::Plan plan = store.plan(catalogue, lora.fileKeys());
        loraList << QJsonObject{{"id", lora.id},
                                {"name", lora.name},
                                {"publisher", lora.publisher},
                                {"bases", QJsonArray::fromStringList(lora.bases)},
                                {"default", lora.isDefault},
                                {"strength", lora.strength},
                                {"trigger", lora.trigger},
                                {"licence", licenceJson(lora.licence)},
                                {"installed", plan.isEmpty()},
                                {"downloadBytes", double(plan.downloadBytes())},
                                {"note", lora.note}};
        lines << QStringLiteral("  %1 %2").arg(lora.id + (lora.isDefault ? tr(" (default)") : QString()), -26)
                     .arg(tr("%1 for %2; %3 (%4); %5")
                              .arg(lora.name, lora.bases.join(", "), lora.licence.id, Licence::className(lora.licence.type),
                                   plan.isEmpty()             ? tr("installed")
                                   : plan.downloads.isEmpty() ? tr("not installed (made from a file already here)")
                                                              : tr("not installed (%1)").arg(sizeText(plan.downloadBytes()))));
    }
    if (json) {
        print(QJsonObject{{"modelsDirectory", folders.own},
                          {"limgenModelsDirectory", folders.limgen},
                          {"models", list},
                          {"loras", loraList}});
        return Ok;
    }
    for (const QString &line : lines)
        print(stdout, line);
    return Ok;
}

int modelsPull(const QString &id, const QString &levelId, bool yes, bool verify, bool json) {
    QString catalogueError;
    const Catalogue catalogue = Catalogue::fromEnvironment(&catalogueError);
    if (!catalogue.isValid())
        return fail(catalogueError);

    // What to fetch: a model's level and the LoRAs used by default with it,
    // or one LoRA. Each comes with its licence, shown before anything is
    // downloaded (docs/design.md section 9).
    QStringList keys;
    struct Item {
        QString title;
        Licence licence;
    };
    QList<Item> items;
    QString label;
    if (const CatalogueModel *model = catalogue.model(id)) {
        const ModelLevel *level = &model->levels.first();
        if (!levelId.isEmpty()) {
            level = nullptr;
            QStringList levels;
            for (const auto &l : model->levels) {
                levels << l.id;
                if (l.id == levelId)
                    level = &l;
            }
            if (!level)
                return fail(tr("%1 has no level %2. Levels: %3.").arg(model->id, levelId, levels.join(", ")), Usage);
        }
        keys << Catalogue::levelFiles(*level);
        items << Item{tr("%1 by %2").arg(model->name, model->publisher), model->licence};
        for (const CatalogueLora *lora : catalogue.lorasFor(model->id))
            if (lora->isDefault) {
                keys << lora->fileKeys();
                items << Item{tr("%1 by %2 (LoRA, used by default)").arg(lora->name, lora->publisher), lora->licence};
            }
        label = QStringLiteral("%1 (%2)").arg(model->id, level->id);
    } else if (const CatalogueLora *lora = catalogue.lora(id)) {
        if (!levelId.isEmpty())
            return fail(tr("A LoRA has no levels; leave out --level."), Usage);
        keys << lora->fileKeys();
        items << Item{tr("%1 by %2 (LoRA for %3)").arg(lora->name, lora->publisher, lora->bases.join(", ")), lora->licence};
        label = lora->id;
    } else {
        QStringList ids;
        for (const auto &m : catalogue.models())
            ids << m.id;
        for (const auto &l : catalogue.loras())
            ids << l.id;
        return fail(tr("Unknown model or LoRA %1. Known: %2.").arg(id, ids.join(", ")), Usage);
    }
    keys.removeDuplicates();

    const ModelFolders folders = ModelFolders::fromEnvironment();
    ModelStore store(folders);
    if (verify && !json)
        print(stderr, tr("Checking the installed files (this reads every one)..."));
    const ModelStore::Plan plan = store.plan(catalogue, keys, verify);
    auto report = [&](const QStringList &installed) {
        if (json)
            print(QJsonObject{{"id", id}, {"installed", QJsonArray::fromStringList(installed)}});
        else
            for (const QString &path : installed)
                print(stdout, path);
    };
    if (plan.isEmpty()) {
        if (!json)
            print(stderr, tr("%1 is already installed.").arg(label));
        report({});
        return Ok;
    }

    // What the user agrees to: each licence, every file and its size, and
    // the disk space it takes. It goes to stderr, so stdout stays clean for
    // scripts.
    bool restricted = false;
    for (const Item &item : items) {
        print(stderr, item.title);
        print(stderr, tr("  Licence: %1 (%2). %3").arg(item.licence.id, Licence::className(item.licence.type), item.licence.summary));
        if (!item.licence.url.isEmpty())
            print(stderr, "  " + item.licence.url);
        restricted = restricted || item.licence.type != LicenceClass::Sellable;
    }
    print(stderr, tr("Files, into %1:").arg(folders.own));
    for (const CatalogueFile &file : plan.downloads)
        print(stderr, QStringLiteral("  %1 %2  %3").arg(file.folder + "/" + file.name, -48).arg(sizeText(file.bytes), 9).arg(file.licence));
    for (const CatalogueFile &file : plan.derived)
        print(stderr, QStringLiteral("  %1 %2  %3").arg(file.folder + "/" + file.name, -48)
                          .arg(tr("made here"), 9)
                          .arg(tr("from %1").arg(catalogue.file(file.deriveFrom)->name)));
    QString total = plan.downloads.isEmpty() ? tr("Nothing to download") : tr("Download %1").arg(sizeText(plan.downloadBytes()));
    if (plan.partBytes > 0)
        total += tr(" (%1 already downloaded)").arg(sizeText(plan.partBytes));
    if (plan.availableBytes >= 0)
        total += tr("; %1 free.").arg(sizeText(plan.availableBytes));
    print(stderr, total);
    if (!plan.fitsOnDisk())
        return fail(tr("Not enough disk space: %1 needs %2 plus %3 to spare.")
                        .arg(folders.own, sizeText(plan.downloadBytes() + plan.derivedBytes), sizeText(ModelStore::headroomBytes)),
                    NotRunnable);
    if (restricted)
        print(stderr, tr("Note: not everything here may go into a game that is sold; read the licences above."));

    if (!yes) {
        if (!isatty(STDIN_FILENO))
            return fail(tr("Nothing downloaded. Add --yes to download without a prompt."), Usage);
        fprintf(stderr, "%s", qPrintable(tr("Download? [y/N] ")));
        fflush(stderr);
        char answer[16] = {};
        const QString reply = fgets(answer, sizeof answer, stdin) ? QString::fromLocal8Bit(answer).trimmed().toLower() : QString();
        if (reply != "y" && reply != "yes")
            return fail(tr("Nothing downloaded."));
    }

    // Two downloads into the same .part file would corrupt it.
    QDir().mkpath(folders.own);
    QLockFile lock(folders.own + "/.download.lock");
    if (!lock.tryLock(0))
        return fail(tr("Another pixgen is downloading into %1; try again when it is done.").arg(folders.own));
    // Another pixgen may have installed files while this one waited at the
    // prompt; only what is still missing is fetched.
    const ModelStore::Plan current = store.plan(catalogue, keys, verify);
    if (current.isEmpty()) {
        if (!json)
            print(stderr, tr("%1 is already installed.").arg(label));
        report({});
        return Ok;
    }

    QStringList installed;
    QString error;
    bool cancelled = false;
    const bool live = isatty(STDERR_FILENO);
    QElapsedTimer shown;
    QEventLoop loop;
    QObject::connect(&store, &ModelStore::progress, &loop, [&](qint64 done, qint64 totalBytes, const QString &file) {
        if (json || !live || (shown.isValid() && shown.elapsed() < 500))
            return;
        shown.start();
        fprintf(stderr, "\r%s\033[K", qPrintable(tr("%1: %2 of %3").arg(file, sizeText(done), sizeText(totalBytes))));
        fflush(stderr);
    });
    QObject::connect(&store, &ModelStore::fileInstalled, &loop, [&](const QString &key) {
        const QString path = Catalogue::ownPath(*catalogue.file(key), folders.own);
        installed << path;
        if (!json)
            fprintf(stderr, "%s%s\n", live ? "\r\033[K" : "", qPrintable(tr("Checked and installed %1").arg(path)));
    });
    QObject::connect(&store, &ModelStore::finished, &loop, &QEventLoop::quit);
    QObject::connect(&store, &ModelStore::failed, &loop, [&](const QString &message) {
        error = message;
        loop.quit();
    });
    QObject::connect(&store, &ModelStore::cancelled, &loop, [&] {
        cancelled = true;
        loop.quit();
    });
    const InterruptHandlers handlers;
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, &store, [&] {
        if (interrupted)
            store.cancel();
    });
    watch.start(100);
    store.start(current, catalogue);
    loop.exec();
    watch.stop();
    if (live && !json)
        fprintf(stderr, "\r\033[K");

    // A failure or a finished download is reported as it is, even when a
    // Ctrl+C arrived too late to stop it.
    if (!error.isEmpty())
        return fail(error);
    if (cancelled)
        return fail(tr("Paused. Run the same command to resume the download."), Interrupted);
    report(installed);
    return Ok;
}

} // namespace

int models(const QStringList &arguments) {
    Command command("models", tr("List the models and LoRAs pixgen can run, or download one with pixgen models pull <id>."),
                    tr("[list|pull] [id]"));
    command.parser.addOption({"level", tr("For pull: the quantisation level (default: the model's first)"), "id"});
    command.parser.addOption({"yes", tr("For pull: download without asking; the licences are still printed")});
    command.parser.addOption({"verify", tr("For pull: also check installed files' SHA-256 and download again any that "
                                           "fail (reads every file)")});
    if (!command.parse(arguments, 0, 2))
        return command.status;
    const QStringList given = command.arguments();
    const QString action = given.value(0, QStringLiteral("list"));
    if (action == "list") {
        if (given.size() > 1 || command.isSet("level") || command.isSet("yes") || command.isSet("verify"))
            return command.usage(tr("pixgen models list takes no id and no --level, --yes or --verify."));
        return modelsList(command.json());
    }
    if (action == "pull") {
        if (given.size() < 2)
            return command.usage(tr("Name the model or LoRA to download: pixgen models pull <id>."));
        return modelsPull(given.at(1), command.value("level"), command.isSet("yes"), command.isSet("verify"), command.json());
    }
    return command.usage(tr("Unknown action %1: use list or pull.").arg(action));
}

} // namespace Cli
