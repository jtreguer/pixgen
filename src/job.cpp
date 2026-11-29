// Adapted from limgen's Batch (src/batch.cpp, MIT, commit 621d9e4).

#include "job.h"

#include "pixel/sheet.h"
#include "pose.h"
#include "timings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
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
    connect(engine, &Engine::stage, this, &Job::stage);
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
    // A clip is drawn by a video model, everything else by an image model.
    const CatalogueModel::Kind kind = settings.clip ? CatalogueModel::Kind::Video : CatalogueModel::Kind::Image;
    m_model = settings.modelId.isEmpty() ? m_catalogue.defaultModel(kind) : m_catalogue.model(settings.modelId);
    if (!m_model || m_model->kind != kind || m_model->levels.isEmpty()) {
        QStringList ids;
        for (const CatalogueModel &model : m_catalogue.models())
            if (model.kind == kind)
                ids << model.id;
        return refuse(Outcome::UnknownModel, settings.clip ? tr("Unknown video model %1. Video models: %2.")
                                                                 .arg(settings.modelId, ids.join(", "))
                                                           : tr("Unknown image model %1. Image models: %2.")
                                                                 .arg(settings.modelId, ids.join(", ")));
    }
    QImage clipSprite;
    if (settings.clip) {
        clipSprite = QImageReader(settings.clip->sourceImage).read();
        if (clipSprite.isNull())
            return refuse(Outcome::UnknownTemplate, tr("Cannot read the image %1.").arg(settings.clip->sourceImage));
        if (std::max(clipSprite.width(), clipSprite.height()) > Motion::maxSpriteSide)
            return refuse(Outcome::UnknownTemplate,
                          tr("The sprite is %1x%2; a clip is drawn at about 384 pixels, so its sprite must be at most "
                             "%3 pixels a side. Make a smaller one with pixgen refinish --size.")
                              .arg(clipSprite.width())
                              .arg(clipSprite.height())
                              .arg(Motion::maxSpriteSide));
        if (!Motion::isValidFrameCount(settings.clip->frames))
            return refuse(Outcome::UnknownTemplate,
                          tr("A clip has 5 to 81 frames, four more each time: 17, 33, 49 or 81, not %1.")
                              .arg(settings.clip->frames));
    }

    if (settings.pose && !m_model->references) {
        QStringList ids;
        for (const CatalogueModel &model : m_catalogue.models())
            if (model.kind == CatalogueModel::Kind::Image && model.references)
                ids << model.id;
        return refuse(Outcome::UnknownModel, tr("%1 does not draw from reference images, which a pose needs. Models "
                                                "that do: %2.")
                                                 .arg(m_model->name, ids.join(", ")));
    }
    if (settings.pose) {
        for (const QString &image : {settings.pose->referenceImage, settings.pose->templateImage})
            if (QImageReader(image).read().isNull())
                return refuse(Outcome::UnknownTemplate, tr("Cannot read the image %1.").arg(image));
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
        // An image model takes one-file LoRAs; Wan 2.2 A14B takes pairs, one
        // file for each expert.
        auto fits = [&](const CatalogueLora *l) {
            return kind == CatalogueModel::Kind::Image ? l->files.contains("lora")
                                                       : l->files.contains("low") || l->files.contains("high");
        };
        const CatalogueLora *lora = m_catalogue.lora(choice.id);
        if (!lora || !lora->bases.contains(m_model->id) || !fits(lora)) {
            QStringList ids;
            for (const CatalogueLora *l : m_catalogue.lorasFor(m_model->id))
                if (fits(l))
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
        if (!m_catalogue.missingFiles(lora->fileKeys(), m_folders).isEmpty())
            return refuse(Outcome::NotRunnable, tr("The LoRA %1 is not installed. Run pixgen models pull %2.")
                                                    .arg(lora->name, lora->id));
        for (const QString &key : lora->fileKeys()) {
            // The engine takes one LoRA folder and finds each LoRA in it by name.
            const QString directory = QFileInfo(Catalogue::path(*m_catalogue.file(key), m_folders)).absolutePath();
            if (!loraDirectory.isEmpty() && directory != loraDirectory)
                return refuse(Outcome::NotRunnable, tr("The LoRAs are in two folders, %1 and %2; the engine reads one.")
                                                        .arg(loraDirectory, directory));
            loraDirectory = directory;
        }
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
    m_memoryAvailable = memory.availableMiB;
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
    m_pose = settings.pose;
    m_clip = settings.clip;

    const QString cache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/pixgen";
    m_request = EngineRequest{};
    for (auto it = m_level->files.begin(); it != m_level->files.end(); ++it)
        if (!skip.contains(it.key()))
            m_request.files.insert(it.key(), Catalogue::path(*m_catalogue.file(it.value()), m_folders));
    m_request.prompt = settings.clip ? Prompt::motion(settings.description, settings.clip->motion.words,
                                                      settings.background)
                       : settings.pose ? Prompt::pose(settings.description, settings.pose->view,
                                                      settings.pose->action, triggers, settings.background)
                                       : Prompt::sprite(settings.description, triggers, settings.background);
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
        for (auto it = lora->files.begin(); it != lora->files.end(); ++it)
            m_request.loras << LoraUse{QFileInfo(m_catalogue.file(it.value())->name).completeBaseName(), strength,
                                       it.key() == "high"};
    m_request.outputDirectory =
        QString("%1/job-%2").arg(cache).arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
    if (settings.pose) {
        // The engine reads files, and a built-in template is a resource, so
        // the template is written into the job's folder at start().
        m_request.references = {settings.pose->referenceImage, m_request.outputDirectory + "/template.png"};
        m_request.increaseRefIndex = true;
    }
    if (settings.clip) {
        // The settings P0 chose (docs/technical.md section 4): the model's
        // steps on both experts, tiling always, start and end frames made
        // from the sprite at start().
        const Motion::Frame start = Motion::startFrame(clipSprite, Prompt::backgroundColour(settings.background));
        m_request.mode = EngineRequest::Mode::Video;
        m_request.count = 1;
        m_request.width = start.image.width();
        m_request.height = start.image.height();
        m_request.frames = settings.clip->frames;
        m_request.highNoiseSteps = m_model->highNoiseSteps;
        m_request.highNoiseCfg = m_model->highNoiseCfg;
        m_request.highNoiseSampler = m_model->sampler;
        m_request.flowShift = m_model->flowShift;
        m_request.vaeTiling = m_request.temporalTiling = true;
        m_request.previews = false;
        m_request.initImage = m_request.outputDirectory + "/start.png";
        m_request.endImage = m_request.outputDirectory + "/end.png";
        // The clip's cells are the sprite's pixels.
        m_recipe.grid.period = start.factor;
        m_recipe.grid.columns = m_recipe.grid.rows = m_recipe.grid.longest = 0;
        m_clipSprite = clipSprite;
        m_factor = start.factor;
    }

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
        for (auto it = lora->files.begin(); it != lora->files.end(); ++it) {
            const CatalogueFile *file = m_catalogue.file(it.value());
            loras << QJsonObject{{"id", lora->id}, {"name", lora->name}, {"file", file->name},
                                 {"sha256", file->sha256}, {"strength", strength},
                                 {"expert", it.key() == "lora" ? QJsonValue() : QJsonValue(it.key())},
                                 {"licence", QJsonObject{{"id", lora->licence.id},
                                                         {"class", Licence::className(lora->licence.type)}}}};
        }
        licences << QJsonObject{{"for", "lora"}, {"id", lora->id}, {"name", lora->name},
                                {"publisher", lora->publisher}, {"licence", lora->licence.toJson()}};
    }
    if (settings.pose) {
        const PoseSettings &pose = *settings.pose;
        const QJsonObject licence =
            pose.ownTemplate
                ? QJsonObject{{"id", "unknown"},
                              {"class", Licence::className(LicenceClass::Restricted)},
                              {"summary", tr("A template you supplied; check that you may use it.")},
                              {"url", ""}}
                : QJsonObject{{"id", "CC0-1.0"},
                              {"class", Licence::className(LicenceClass::Sellable)},
                              {"summary", tr("No rights reserved: drawn for pixgen and given to the public domain.")},
                              {"url", "https://creativecommons.org/publicdomain/zero/1.0/"}};
        licences << QJsonObject{{"for", "template"}, {"id", pose.templateName}, {"name", pose.templateName},
                                {"publisher", pose.ownTemplate ? QJsonValue() : QJsonValue("pixgen")},
                                {"licence", licence}};
    }
    m_record = QJsonObject{
        {"character", settings.pose ? QJsonValue(settings.pose->character) : QJsonValue()},
        {"description", Prompt::cleanDescription(settings.description)},
        {"prompt", m_request.prompt},
        {"background", Prompt::backgroundId(settings.background)},
        {"model", QJsonObject{{"id", m_model->id}, {"name", m_model->name}, {"level", m_level->id}, {"files", files}}},
        {"loras", loras},
        {"references", settings.pose ? QJsonArray{QJsonObject{{"library", settings.pose->referenceId}},
                                                   QJsonObject{{settings.pose->ownTemplate ? "file" : "template",
                                                                settings.pose->templateName}}}
                                     : QJsonArray()},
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
    if (settings.pose)
        m_record.insert("pose", QJsonObject{{"direction", settings.pose->direction},
                                            {"pose", settings.pose->pose},
                                            {"template", settings.pose->templateName}});
    if (settings.clip) {
        const ClipSettings &clip = *settings.clip;
        static const char *const ends[] = {"same", "lowered", "squashed"};
        m_record.insert("references", QJsonArray{QJsonObject{{"library", clip.sourceId}}});
        m_record.insert("motion", QJsonObject{{"motion", clip.motion.motion},
                                              {"direction", clip.direction},
                                              {"words", clip.motion.words},
                                              {"end", ends[int(clip.motion.end)]},
                                              {"pingpong", clip.motion.pingpong},
                                              {"pick", clip.pick > 0 ? clip.pick : clip.motion.pick}});
        m_record.insert("frames", m_request.frames);
        m_record.insert("fps", Motion::fps);
        m_record.insert("factor", m_factor);
        // The recipe its cycle is finished with, so pixgen cycle can make
        // another from the same clip.
        m_record.insert("finish", recipeToJson(m_recipe));
        m_record.insert("steps", QJsonArray{m_request.highNoiseSteps, m_request.steps});
    }
    return Outcome::Ok;
}

QString Job::timingKey() const {
    // References cost about a second an image each (P0), so poses are timed
    // apart from plain sprites.
    // A clip's time grows with its frames, so each frame count is timed
    // apart too.
    QString level = m_level ? m_level->id + (m_request.references.isEmpty() ? "" : "+references") : QString();
    if (m_level && m_request.mode == EngineRequest::Mode::Video)
        level += QStringLiteral("+%1f").arg(m_request.frames);
    return m_model && m_level ? Timings::key(m_model->id, level, m_backend) : QString();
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
    if (m_clip && !writeFrames()) {
        QTimer::singleShot(0, this, [this] {
            if (!m_running)
                return;
            cleanUp();
            m_running = false;
            emit failed(Outcome::Failed, tr("Cannot write the start and end frames for the engine."));
        });
        return;
    }
    if (m_pose) {
        // Saved again as a PNG, which the engine reads whatever the user's
        // file was, and which leaves a resource's read-only mode behind.
        const QString target = m_request.references.value(1);
        const QImage figure(m_pose->templateImage);
        if (!QDir().mkpath(m_request.outputDirectory) || figure.isNull() || !figure.save(target, "PNG")) {
            // Reported from the event loop, as an engine failure would be.
            QTimer::singleShot(0, this, [this] {
                if (!m_running)
                    return;
                cleanUp();
                m_running = false;
                emit failed(Outcome::Failed, tr("Cannot copy the template %1 for the engine.").arg(m_pose->templateName));
            });
            return;
        }
    }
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

bool Job::writeFrames() {
    Prompt::Background background = Prompt::Background::Magenta;
    Prompt::backgroundFromId(m_record.value("background").toString(), &background);
    const QRgb colour = Prompt::backgroundColour(background);
    const Motion::Frame start = Motion::startFrame(m_clipSprite, colour);
    const Motion::Frame end = Motion::endFrame(m_clipSprite, colour, m_clip->motion.end);
    return QDir().mkpath(m_request.outputDirectory) && start.image.save(m_request.initImage, "PNG") &&
           end.image.save(m_request.endImage, "PNG");
}

void Job::engineFinished(const QStringList &images) {
    recordTiming();
    if (m_clip) {
        fileClip(images);
        return;
    }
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
    if (m_pose) {
        // Best first: furthest from the reference, so near-copies come last
        // (docs/models.md section 5, P4).
        const QImage reference(m_pose->referenceImage);
        QList<double> distances;
        for (SpriteResult &result : results) {
            // A raw image the library could not take has no distance: it is
            // left out of the median and ranked last.
            result.distance = result.raw.isValid() ? Pose::distance(reference, QImage(result.raw.image)) : -1;
            distances << result.distance;
        }
        const QList<bool> copies = Pose::nearCopies(distances);
        QList<SpriteResult> ordered;
        for (int i : Pose::ranked(distances)) {
            results[i].nearCopy = copies[i];
            ordered << results[i];
        }
        results = ordered;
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

void Job::fileClip(const QStringList &paths) {
    auto fail = [this](const QString &message) {
        cleanUp();
        m_running = false;
        emit failed(Outcome::Failed, message);
    };
    QList<QImage> frames;
    for (const QString &path : paths) {
        const QImage frame(path);
        if (frame.isNull())
            return fail(tr("Cannot read the frame %1.").arg(path));
        frames << frame;
    }
    // The frames go into the library unchanged, packed in rows, so the clip
    // is one entry like any other and can be finished again later.
    const QImage packed = Sheet::pack(frames, clipColumns);
    QJsonObject record = m_record;
    record.insert("seed", double(m_seed));
    record.insert("columns", clipColumns);
    record.insert("frame", QJsonArray{frames.first().width(), frames.first().height()});
    record.insert("size", QJsonArray{packed.width(), packed.height()});
    QString error;
    const LibraryEntry clip = m_library.addImage("clip", packed, record, QDateTime::currentDateTimeUtc(), &error);
    if (!clip.isValid())
        return fail(error);
    CycleChoice choice;
    choice.pick = m_clip->pick > 0 ? m_clip->pick : m_clip->motion.pick;
    choice.pingpong = m_clip->motion.pingpong;
    choice.motion = m_clip->motion.motion;
    ClipResult result{clip, makeCycle(m_library, clip, m_recipe, choice)};
    cleanUp();
    m_running = false;
    emit clipFinished(result);
}

QList<QImage> Job::clipFrames(const LibraryEntry &clip, QString *error) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return QList<QImage>{};
    };
    const QJsonObject &m = clip.metadata;
    const int count = m.value("frames").toInt(), columns = m.value("columns").toInt();
    if (count < 1 || columns < 1)
        return fail(tr("Clip %1 does not say how its frames are laid out.").arg(clip.id));
    QImageReader reader(clip.image);
    const QImage sheet = reader.read();
    if (sheet.isNull())
        return fail(tr("Cannot read %1: %2").arg(clip.image, reader.errorString()));
    const int rows = (count + columns - 1) / columns;
    QList<QImage> frames = Sheet::slice(sheet, std::min(columns, count), rows);
    if (frames.size() < count)
        return fail(tr("Clip %1 is not %2 frames in rows of %3.").arg(clip.id).arg(count).arg(columns));
    return frames.mid(0, count);
}

CycleResult Job::makeCycle(Library &library, const LibraryEntry &clip, const FinishRecipe &recipe,
                           const CycleChoice &choice) {
    CycleResult out;
    QString error;
    const QList<QImage> frames = clipFrames(clip, &error);
    if (frames.isEmpty()) {
        out.error = error;
        return out;
    }
    const int n = int(frames.size());
    if (choice.start < 0 || choice.start >= n) {
        out.error = tr("The cycle's first frame must be from 0 to %1.").arg(n - 1);
        return out;
    }
    const Finished done = finish(frames, recipe);
    if (!done.ok()) {
        out.error = done.error;
        return out;
    }
    out.flickerBefore = done.flickerBefore;
    out.flicker = done.flicker;
    out.detection = Cycle::detect(done.reduced);
    // A loop given wins; else the one found; else the whole clip, which is
    // what a clip played forward and back is.
    out.period = choice.period > 0 ? std::min(choice.period, n) : out.detection.found ? out.detection.period : n;
    const int pick = std::clamp(choice.pick, 1, out.period);
    out.frames = Cycle::pick(n, out.period, pick, choice.start);
    // A loop given by hand was not found; the record says which it was.
    out.detection.found = choice.period <= 0 && out.detection.found;
    QList<QImage> sprites;
    for (int i : std::as_const(out.frames))
        sprites << done.sprites[i];

    const QImage packed = Sheet::pack(sprites, 0);
    const QSize size = sprites.first().size();
    const QString name = choice.motion.isEmpty() ? QStringLiteral("cycle") : choice.motion;
    // Each kept frame stands for the stretch of the loop up to the next.
    const int durationMs = int(std::lround(1000.0 * out.period / Motion::fps / pick));
    QJsonObject atlas = Sheet::atlas(pick, size, 0, QString(), durationMs, name);
    QJsonObject meta = atlas["meta"].toObject();
    meta["frameTags"] = QJsonArray{QJsonObject{{"name", name},
                                               {"from", 0},
                                               {"to", pick - 1},
                                               {"direction", choice.pingpong ? "pingpong" : "forward"}}};
    atlas["meta"] = meta;
    QJsonArray kept;
    for (int i : std::as_const(out.frames))
        kept << i;
    QJsonObject record = clip.metadata;
    for (const char *key : {"id", "kind", "created", "columns", "frames"})
        record.remove(key);
    record.insert("source", clip.id);
    record.insert("size", QJsonArray{packed.width(), packed.height()});
    record.insert("frame", QJsonArray{size.width(), size.height()});
    // The first frame used: pick() moves a start too late for the loop back.
    record.insert("cycle", QJsonObject{{"start", out.frames.first()},
                                       {"period", out.period},
                                       {"found", out.detection.found},
                                       {"score", std::round(out.detection.score * 100) / 100},
                                       {"frames", kept},
                                       {"pingpong", choice.pingpong}});
    record.insert("finish", recipeToJson(recipe));
    record.insert("palette", QJsonObject{{"source", done.paletteExtracted ? "extracted" : "given"},
                                         {"colors", QJsonArray::fromStringList(Palette::hexNames(done.palette))}});
    record.insert("flicker", QJsonObject{{"before", std::round(out.flickerBefore * 10000) / 10000},
                                         {"after", std::round(out.flicker * 10000) / 10000}});
    record.insert("grid", gridToJson(done.grid));
    record.insert("key", keyToJson(done.keys.first()));
    record.insert("atlas", atlas);
    out.cycle = library.addImage("cycle", packed, record, QDateTime::currentDateTimeUtc(), &error);
    if (!out.cycle.isValid())
        out.error = error;
    return out;
}
