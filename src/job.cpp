// Adapted from limgen's Batch (src/batch.cpp, MIT, commit 621d9e4).

#include "job.h"

#include "timings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Job", text); }

QString memoryText(const Gpu &gpu) {
    if (gpu.totalMiB < 0)
        return tr("%1, memory unknown").arg(gpu.name);
    return tr("%1, %2 of %3 MiB free").arg(gpu.name).arg(gpu.freeMiB).arg(gpu.totalMiB);
}

QString fileName(const CatalogueFile &file) { return file.folder + "/" + file.name; }

} // namespace

Job::Job(const Catalogue &catalogue, const ModelFolders &folders, const Library &library,
         const QString &engineProgram, QObject *parent)
    : QObject(parent), m_catalogue(catalogue), m_folders(folders), m_library(library),
      m_engine(std::make_unique<SdCppEngine>(engineProgram)) {
    SdCppEngine *engine = m_engine.get();
    connect(engine, &Engine::progress, this, &Job::engineProgress);
    connect(engine, &Engine::sampled, this, [this](int image) {
        m_lastSampledMs = m_clock.elapsed();
        emit sampled(image);
    });
    connect(engine, &Engine::preview, this, &Job::preview);
    connect(engine, &Engine::finished, this, &Job::engineFinished);
    connect(engine, &Engine::failed, this, &Job::engineFailed);
}

Job::~Job() {
    // Destroying the engine stops a running process, and the engine reports
    // that as a failure. This job is half destroyed by then, so it stops
    // listening first, and the engine goes before the job's folder is
    // removed, so nothing writes into it afterwards.
    m_engine->disconnect(this);
    m_engine.reset();
    if (m_running)
        cleanUp();
}

Job::Outcome Job::prepare(const SpriteSettings &settings, const EngineProbe &probe, QString *message) {
    auto refuse = [message](Outcome outcome, const QString &text) {
        if (message)
            *message = text;
        return outcome;
    };
    m_model = settings.modelId.isEmpty() ? m_catalogue.defaultModel(CatalogueModel::Kind::Image)
                                         : m_catalogue.model(settings.modelId);
    if (!m_model || m_model->kind != CatalogueModel::Kind::Image || m_model->levels.isEmpty()) {
        QStringList ids;
        for (const CatalogueModel &model : m_catalogue.models())
            if (model.kind == CatalogueModel::Kind::Image)
                ids << model.id;
        return refuse(Outcome::UnknownModel,
                      tr("Unknown image model %1. Image models: %2.").arg(settings.modelId, ids.join(", ")));
    }

    // The LoRAs: as asked, or the model's defaults. Each must have been
    // checked on this model (docs/models.md section 5): a LoRA belongs to
    // the base it was measured on.
    m_loras.clear();
    QList<LoraChoice> choices;
    if (settings.loras) {
        choices = *settings.loras;
    } else {
        for (const CatalogueLora *lora : m_catalogue.lorasFor(m_model->id))
            if (lora->isDefault)
                choices << LoraChoice{lora->id, {}};
    }
    for (const LoraChoice &choice : choices) {
        const CatalogueLora *lora = m_catalogue.lora(choice.id);
        if (!lora || !lora->bases.contains(m_model->id) || !lora->files.contains("lora")) {
            QStringList ids;
            for (const CatalogueLora *l : m_catalogue.lorasFor(m_model->id))
                if (l->files.contains("lora"))
                    ids << l->id;
            return refuse(Outcome::UnknownLora,
                          ids.isEmpty() ? tr("%1 is not a LoRA for %2, which has none.").arg(choice.id, m_model->name)
                                        : tr("%1 is not a LoRA for %2. Its LoRAs: %3.")
                                              .arg(choice.id, m_model->name, ids.join(", ")));
        }
        if (std::any_of(m_loras.begin(), m_loras.end(), [&](const auto &used) { return used.first == lora; }))
            return refuse(Outcome::UnknownLora, tr("%1 is asked for twice.").arg(lora->id));
        m_loras.append({lora, choice.strength.value_or(lora->strength)});
    }

    // The first level whose files are all installed; the first level when
    // none is, so the message names what to download.
    const QStringList skip = settings.previews ? QStringList() : QStringList{"tae"};
    m_level = nullptr;
    for (const ModelLevel &level : m_model->levels)
        if (m_catalogue.missingFiles(Catalogue::levelFiles(level, skip), m_folders).isEmpty()) {
            m_level = &level;
            break;
        }
    if (!m_level) {
        QStringList names;
        for (const QString &key : m_catalogue.missingFiles(Catalogue::levelFiles(m_model->levels.first(), skip), m_folders))
            names << fileName(*m_catalogue.file(key));
        return refuse(Outcome::NotRunnable, tr("%1 is not installed. Missing in %2: %3. Run pixgen models pull %4.")
                                                .arg(m_model->name, m_folders.own, names.join(", "), m_model->id));
    }
    QString loraDirectory;
    for (const auto &[lora, strength] : std::as_const(m_loras)) {
        const CatalogueFile *file = m_catalogue.file(lora->files.value("lora"));
        if (!m_catalogue.missingFiles({file->key}, m_folders).isEmpty())
            return refuse(Outcome::NotRunnable, tr("The LoRA %1 is not installed. Run pixgen models pull %2.")
                                                    .arg(lora->name, lora->id));
        // The engine takes one LoRA folder and finds each LoRA in it by name.
        const QString directory = QFileInfo(Catalogue::path(*file, m_folders)).absolutePath();
        if (!loraDirectory.isEmpty() && directory != loraDirectory)
            return refuse(Outcome::NotRunnable, tr("The LoRAs are in two folders, %1 and %2; the engine reads one.")
                                                    .arg(loraDirectory, directory));
        loraDirectory = directory;
    }

    if (probe.error.kind != EngineError::None)
        return refuse(Outcome::NotRunnable, probe.error.message);
    m_gpu = Hardware::matching(Hardware::detect(), probe.gpu().description);
    if (m_gpu.freeMiB >= 0 && m_gpu.freeMiB < m_level->minFreeMiB)
        return refuse(Outcome::NotRunnable,
                      tr("%1 needs %2 MiB of free video memory; %3. Close programs that use the GPU and try again.")
                          .arg(m_model->name)
                          .arg(m_level->minFreeMiB)
                          .arg(memoryText(m_gpu)));
    const Hardware::Memory memory = Hardware::memory();
    if (m_level->minFreeRamMiB > 0 && memory.availableMiB >= 0 && memory.availableMiB < m_level->minFreeRamMiB)
        return refuse(Outcome::NotRunnable,
                      tr("%1 needs %2 MiB of available memory; %3 MiB is available. Close programs and try again.")
                          .arg(m_model->name)
                          .arg(m_level->minFreeRamMiB)
                          .arg(memory.availableMiB));
    m_backend = probe.gpu().backend();

    QStringList triggers;
    for (const auto &[lora, strength] : std::as_const(m_loras))
        triggers << lora->trigger;
    m_seed = settings.seed ? *settings.seed : QRandomGenerator::global()->bounded(1u << 31);
    m_recipe = settings.recipe;
    m_paletteFile = settings.paletteFile;

    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/pixgen";
    m_request = EngineRequest{};
    for (auto it = m_level->files.begin(); it != m_level->files.end(); ++it)
        if (!skip.contains(it.key()))
            m_request.files.insert(it.key(), Catalogue::path(*m_catalogue.file(it.value()), m_folders));
    m_request.prompt = Prompt::sprite(settings.description, triggers, settings.background);
    m_request.width = m_model->width;
    m_request.height = m_model->height;
    m_request.steps = m_model->steps;
    m_request.cfg = m_model->cfg;
    m_request.sampler = m_model->sampler;
    m_request.seed = m_seed;
    m_request.count = settings.count;
    m_request.previews = settings.previews;
    m_request.loraDirectory = loraDirectory;
    for (const auto &[lora, strength] : std::as_const(m_loras))
        m_request.loras << LoraUse{QFileInfo(m_catalogue.file(lora->files.value("lora"))->name).completeBaseName(),
                                   strength};
    m_request.outputDirectory =
        QString("%1/job-%2").arg(cache).arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));

    // What every sidecar of the job shares (docs/technical.md section 8).
    QJsonArray files;
    for (auto it = m_level->files.begin(); it != m_level->files.end(); ++it) {
        if (it.key() == "tae") // the preview decoder does not change the image
            continue;
        const CatalogueFile *file = m_catalogue.file(it.value());
        files << QJsonObject{{"role", it.key()}, {"name", file->name}, {"sha256", file->sha256}};
    }
    QJsonArray loras, licences;
    licences << QJsonObject{{"for", "model"}, {"id", m_model->id}, {"name", m_model->name},
                            {"publisher", m_model->publisher}, {"licence", m_model->licence.toJson()}};
    for (const auto &[lora, strength] : std::as_const(m_loras)) {
        const CatalogueFile *file = m_catalogue.file(lora->files.value("lora"));
        loras << QJsonObject{{"id", lora->id}, {"name", lora->name}, {"file", file->name}, {"sha256", file->sha256},
                             {"strength", strength}, {"expert", QJsonValue()},
                             {"licence", QJsonObject{{"id", lora->licence.id},
                                                     {"class", Licence::className(lora->licence.type)}}}};
        licences << QJsonObject{{"for", "lora"}, {"id", lora->id}, {"name", lora->name},
                                {"publisher", lora->publisher}, {"licence", lora->licence.toJson()}};
    }
    m_record = QJsonObject{
        {"character", QJsonValue()},
        {"description", Prompt::cleanDescription(settings.description)},
        {"prompt", m_request.prompt},
        {"background", Prompt::backgroundId(settings.background)},
        {"model", QJsonObject{{"id", m_model->id}, {"name", m_model->name}, {"level", m_level->id}, {"files", files}}},
        {"loras", loras},
        {"references", QJsonArray()},
        {"steps", m_request.steps},
        {"cfg", m_request.cfg},
        {"sampler", m_request.sampler},
        {"size", QJsonArray{m_request.width, m_request.height}},
        {"engine", QJsonObject{{"name", "sd-cli"}, {"version", probe.version}, {"backend", m_backend}}},
        {"licences", licences},
        {"source", QJsonValue()},
        {"finish", QJsonValue()},
        {"palette", QJsonValue()},
    };
    return Outcome::Ok;
}

QString Job::timingKey() const {
    return m_model && m_level ? Timings::key(m_model->id, m_level->id, m_backend) : QString();
}

double Job::estimate() const {
    if (!m_model || !m_level)
        return -1;
    return Timings().get(timingKey()).estimate(m_request.count, m_request.samplingSteps());
}

void Job::start() {
    if (m_running || !m_model)
        return;
    m_running = true;
    m_stepSeconds.clear();
    m_lastSampledMs = -1;
    m_clock.start();
    m_engine->start(m_request);
}

void Job::cancel() {
    if (m_running && m_engine->isRunning())
        m_engine->cancel();
}

void Job::engineProgress(int image, int step, int steps, double secondsPerStep) {
    // The first step of each image also pays for copying weights to the GPU;
    // it counts as overhead, not as the speed of a step.
    if (step > 1 && secondsPerStep > 0)
        m_stepSeconds << secondsPerStep;
    emit progress(image, step, steps, secondsPerStep);
}

void Job::engineFinished(const QStringList &images) {
    recordTiming();
    QList<SpriteResult> results;
    for (int i = 0; i < images.size(); ++i) {
        QJsonObject record = m_record;
        const quint32 seed = m_seed + quint32(i);
        record.insert("seed", double(seed));
        QString error;
        SpriteResult result;
        result.seed = seed;
        result.raw = m_library.addFile("raw", images.at(i), record, QDateTime::currentDateTimeUtc(), &error);
        if (!result.raw.isValid()) {
            // The images already filed are reported with this one's error, so
            // the user learns of them; the rest are not filed either, since
            // the library could not take this one.
            result.error = error;
            results << result;
            break;
        }
        const SpriteResult finished = finishRaw(m_library, result.raw, m_recipe, m_paletteFile);
        result.sprite = finished.sprite;
        result.error = finished.error;
        results << result;
    }
    cleanUp();
    m_running = false;
    emit finished(results);
}

SpriteResult Job::finishRaw(Library &library, const LibraryEntry &raw, const FinishRecipe &recipe,
                            const QString &paletteFile) {
    SpriteResult result;
    result.raw = raw;
    result.seed = quint32(raw.metadata.value("seed").toDouble());
    QImageReader reader(raw.image);
    const QImage image = reader.read();
    if (image.isNull()) {
        result.error = tr("Cannot read %1: %2").arg(raw.image, reader.errorString());
        return result;
    }
    const Finished done = finish({image}, recipe);
    if (!done.ok()) {
        result.error = done.error;
        return result;
    }
    // The sprite's sidecar says everything the raw image's does, so a
    // sprite alone names the models, LoRAs and licences that made it.
    QJsonObject record = raw.metadata;
    for (const char *key : {"id", "kind", "created"})
        record.remove(key);
    const QImage &sprite = done.sprites.first();
    record.insert("source", raw.id);
    record.insert("size", QJsonArray{sprite.width(), sprite.height()});
    record.insert("finish", recipeToJson(recipe));
    record.insert("palette",
                  QJsonObject{{"source", done.paletteExtracted ? "extracted" : "given"},
                              {"file", paletteFile.isEmpty() ? QJsonValue() : QJsonValue(QFileInfo(paletteFile).fileName())},
                              {"colors", QJsonArray::fromStringList(Palette::hexNames(done.palette))}});
    record.insert("grid", gridToJson(done.grid));
    record.insert("key", keyToJson(done.keys.first()));
    QString error;
    result.sprite = library.addImage("sprite", sprite, record, QDateTime::currentDateTimeUtc(), &error);
    if (!result.sprite.isValid())
        result.error = error;
    return result;
}

void Job::engineFailed(const EngineError &error) {
    cleanUp();
    m_running = false;
    if (error.kind == EngineError::Cancelled) {
        emit failed(Outcome::Cancelled, error.message);
        return;
    }
    QString message = error.message;
    if (error.kind == EngineError::OutOfMemory && !m_gpu.name.isEmpty())
        message += " " + tr("(%1, also after retrying with tiled decoding.)").arg(memoryText(m_gpu));
    if (!error.detail.isEmpty())
        message += "\n" + error.detail;
    const bool machine = error.kind == EngineError::OutOfMemory || error.kind == EngineError::EngineMissing ||
                         error.kind == EngineError::NoGpu || error.kind == EngineError::WrongVersion;
    emit failed(machine ? Outcome::NotRunnable : Outcome::Failed, message);
}

void Job::recordTiming() {
    // After an out-of-memory retry the clock covers both attempts, which says
    // nothing about how fast a job runs here.
    if (m_stepSeconds.isEmpty() || m_lastSampledMs < 0 || m_engine->retried())
        return;
    QList<double> sorted = m_stepSeconds;
    std::sort(sorted.begin(), sorted.end());
    const double perStep = sorted.at(sorted.size() / 2); // the median, so one slow step does not skew it
    const double total = m_clock.elapsed() / 1000.0;
    const double sampledAt = m_lastSampledMs / 1000.0;
    const int count = m_request.count;
    Timing measured;
    measured.secondsPerStep = perStep;
    measured.overheadSeconds = qMax(0.0, sampledAt - count * m_request.steps * perStep);
    measured.decodeSecondsPerImage = qMax(0.0, (total - sampledAt) / count);
    Timings().record(timingKey(), measured);
}

void Job::cleanUp() { QDir(m_request.outputDirectory).removeRecursively(); }
