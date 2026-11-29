#include "animationdesk.h"

#include "backend.h"
#include "jobsettings.h"
#include "motion.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QLocale>
#include <QtConcurrent/QtConcurrentRun>

namespace {

QString stageName(EngineStage stage) {
    switch (stage) {
    case EngineStage::Loading: return QCoreApplication::translate("AnimationDesk", "Loading the model");
    case EngineStage::Encoding: return QCoreApplication::translate("AnimationDesk", "Encoding the start and end frames");
    case EngineStage::HighNoise: return QCoreApplication::translate("AnimationDesk", "Drawing the motion");
    case EngineStage::Sampling: return QCoreApplication::translate("AnimationDesk", "Drawing the details");
    case EngineStage::Decoding: return QCoreApplication::translate("AnimationDesk", "Decoding the frames");
    case EngineStage::Saving: return QCoreApplication::translate("AnimationDesk", "Saving");
    }
    return {};
}

} // namespace

AnimationDesk::AnimationDesk(Backend *backend, QObject *parent) : Desk(backend, "animation", parent) {
    connect(backend, &Backend::libraryChanged, this, &AnimationDesk::reloadSprites);
    connect(backend, &Backend::charactersChanged, this, &AnimationDesk::reloadSprites);
    connect(&m_remake, &QFutureWatcher<CycleResult>::finished, this, [this] {
        // A new clip replaced the one this cycle was made from.
        const CycleResult result = m_remake.result();
        if (running() || (result.cycle.isValid() && result.cycle.metadata.value("source").toString() != m_clipId)) {
            m_remakeAgain = false;
            emit clipChanged();
            return;
        }
        showCycle(result);
        if (m_remakeAgain) {
            m_remakeAgain = false;
            remake();
        }
    });
    reloadSprites();
    refresh();
}

AnimationDesk::~AnimationDesk() {
    if (m_job)
        m_job->disconnect(this);
    m_remake.waitForFinished();
}

QStringList AnimationDesk::motions() { return Motion::motions(); }

QVariantList AnimationDesk::frameCounts() { return {17, 33, 49, 81}; }

void AnimationDesk::reloadSprites() {
    const QString chosen = sprite().value("id").toString();
    QHash<QString, QString> names;
    for (const QVariant &c : m_backend->characters())
        names.insert(c.toMap().value("id").toString(), c.toMap().value("name").toString());
    QVariantList list;
    for (const LibraryEntry &entry : m_backend->library().list()) {
        if (entry.kind() != "sprite")
            continue;
        const QJsonArray size = entry.metadata.value("size").toArray();
        const int w = size.at(0).toInt(), h = size.at(1).toInt();
        // A clip is drawn at about 384 pixels, so larger sprites cannot move.
        if (w <= 0 || h <= 0 || std::max(w, h) > Motion::maxSpriteSide)
            continue;
        const QString character = entry.metadata.value("character").toString();
        const QJsonObject pose = entry.metadata.value("pose").toObject();
        list << QVariantMap{{"id", entry.id},
                            {"image", Backend::url(entry.image)},
                            {"width", w},
                            {"height", h},
                            {"character", character},
                            {"name", names.value(character)},
                            {"description", entry.metadata.value("description").toString()},
                            {"direction", pose.value("direction").toString()},
                            {"pose", pose.value("pose").toString()}};
    }
    m_sprites = list;
    m_spriteIndex = list.isEmpty() ? -1 : 0;
    for (int i = 0; i < list.size(); ++i)
        if (list.at(i).toMap().value("id").toString() == chosen)
            m_spriteIndex = i;
    emit spritesChanged();
    emit settingsChanged();
    refresh();
}

void AnimationDesk::setSpriteIndex(int index) {
    if (index == m_spriteIndex || index < 0 || index >= m_sprites.size())
        return;
    m_spriteIndex = index;
    emit settingsChanged();
    refresh();
}

void AnimationDesk::select(const QString &id) {
    reloadSprites();
    for (int i = 0; i < m_sprites.size(); ++i)
        if (m_sprites.at(i).toMap().value("id").toString() == id)
            setSpriteIndex(i);
}

void AnimationDesk::stepSprite(int step) {
    if (!m_sprites.isEmpty())
        setSpriteIndex(qBound(0, m_spriteIndex + step, int(m_sprites.size()) - 1));
}

void AnimationDesk::stepMotion(int step) {
    const int n = int(motions().size());
    m_motion = ((m_motion + step) % n + n) % n;
    emit settingsChanged();
    refresh();
}

void AnimationDesk::setFrames(int frames) {
    if (frames == m_frames || !Motion::isValidFrameCount(frames))
        return;
    m_frames = frames;
    emit settingsChanged();
    refresh();
}

QString AnimationDesk::clipSettings(SpriteSettings &settings) const {
    const QString id = sprite().value("id").toString();
    if (id.isEmpty())
        return tr("Keep a sprite first: K on the Sprites or Characters screen, or N to keep it and come here.");
    const LibraryEntry entry = m_backend->library().find(id);
    if (!entry.isValid())
        return tr("Sprite %1 is no longer in the library.").arg(id);
    if (const QString why = JobSettings::forClip(entry, m_backend->characterStore(), motions().value(m_motion),
                                                 JobSettings::directionOf(entry), settings);
        !why.isEmpty())
        return why;
    settings.clip->frames = m_frames;
    return {};
}

QString AnimationDesk::nextJob(SpriteSettings &settings, std::optional<SpriteSettings> &) const {
    return clipSettings(settings);
}

QString AnimationDesk::estimateText(double seconds) const {
    return seconds > 0 ? tr("About %1").arg(Backend::durationText(seconds)) : tr("About two minutes on an 8 GB card");
}

void AnimationDesk::checked(const DeskCheck &check) {
    const LibraryEntry entry = m_backend->library().find(sprite().value("id").toString());
    m_note = entry.isValid()
                 ? JobSettings::walkNote(entry, motions().value(m_motion), JobSettings::directionOf(entry), false)
                 : QString();
    // What it costs, before it starts (docs/design.md section 5).
    const QLocale locale;
    if (check.memoryNeeded > 0)
        m_memoryText = check.memoryAvailable >= 0
                           ? tr("Needs %1 GB of available memory; %2 GB available.")
                                 .arg(locale.toString(check.memoryNeeded / 1024.0, 'f', 1),
                                      locale.toString(check.memoryAvailable / 1024.0, 'f', 1))
                           : tr("Needs %1 GB of available memory.")
                                 .arg(locale.toString(check.memoryNeeded / 1024.0, 'f', 1));
    else
        m_memoryText.clear();
    emit readinessChanged();
}

void AnimationDesk::animate() {
    if (running())
        return;
    SpriteSettings settings;
    if (const QString why = clipSettings(settings); !why.isEmpty()) {
        m_backend->setStatus(why, true);
        return;
    }
    start(settings);
}

void AnimationDesk::rerun() {
    if (!m_last || running())
        return;
    SpriteSettings again = *m_last;
    again.seed.reset();
    start(again);
}

void AnimationDesk::start(SpriteSettings settings) {
    if (const QString why = blocked(); !why.isEmpty()) {
        m_backend->setStatus(why, true);
        return;
    }
    auto job = std::make_unique<Job>(m_backend->catalogue(), m_backend->folders(), m_backend->drafts().library(),
                                     m_backend->engineProgram());
    QString message;
    if (job->prepare(settings, m_backend->probe(), &message) != Job::Outcome::Ok) {
        m_backend->setStatus(message, true);
        refresh();
        return;
    }
    if (!m_backend->claimGpu(m_name))
        return;
    m_backend->setGpuWhat(tr("an animation on Animation"));
    m_last = settings;
    m_job = std::move(job);
    Job *running = m_job.get();
    auto release = [this, running] {
        if (m_job.get() == running)
            m_job.release()->deleteLater();
        stopClock();
        m_stageText.clear();
        m_backend->releaseGpu(m_name);
        emit stateChanged();
        refresh();
    };
    connect(running, &Job::stage, this, [this](EngineStage stage) {
        m_stage = stageName(stage);
        m_stageText = m_stage;
        emit stateChanged();
    });
    connect(running, &Job::progress, this, [this](int, int step, int steps, double) {
        const QLocale locale;
        m_stageText = tr("%1, step %2 of %3").arg(m_stage, locale.toString(step), locale.toString(steps));
        emit stateChanged();
    });
    connect(running, &Job::clipFinished, this, [this, release](const ClipResult &result) {
        showClip(result.clip);
        m_choice = JobSettings::cycleChoice(result.clip);
        m_foundPeriod = result.cycle.detection.found ? result.cycle.period : 0;
        if (result.cycle.cycle.isValid()) {
            m_choice.start = result.cycle.frames.value(0);
            m_choice.pick = int(result.cycle.frames.size());
        }
        showCycle(result.cycle);
        const double took = elapsed();
        release();
        // The clip took memory the next one needs too. Read before the
        // result is shown, since new figures start a new check.
        m_backend->refreshMemory();
        setResult(tr("Made in %1").arg(Backend::durationText(took)));
        m_backend->setStatus(result.cycle.cycle.isValid() ? QString()
                                                          : tr("No cycle: %1").arg(result.cycle.error),
                             !result.cycle.cycle.isValid());
    });
    connect(running, &Job::failed, this, [this, release](Job::Outcome outcome, const QString &text) {
        release();
        m_backend->setStatus(outcome == Job::Outcome::Cancelled ? tr("Stopped; no clip was made.") : text,
                             outcome != Job::Outcome::Cancelled);
    });
    m_clipMap.clear();
    m_cycleMap.clear();
    m_clipId.clear();
    emit clipChanged();
    emit unkeptChanged();
    m_backend->setStatus(QString());
    m_stage = m_stageText = tr("Starting the engine");
    startClock(running->estimate());
    running->start();
    emit stateChanged();
}

void AnimationDesk::cancel() {
    if (m_job)
        m_job->cancel();
}

LibraryEntry AnimationDesk::clipEntry() const {
    const LibraryEntry draft = m_backend->drafts().library().find(m_clipId);
    return draft.isValid() ? draft : m_backend->library().find(m_clipId);
}

void AnimationDesk::showClip(const LibraryEntry &clip) {
    m_clipId = clip.id;
    const QJsonObject &m = clip.metadata;
    const QJsonArray frame = m.value("frame").toArray();
    m_clipMap = QVariantMap{{"id", clip.id},
                            {"image", Backend::url(clip.image)},
                            {"frames", m.value("frames").toInt()},
                            {"columns", m.value("columns").toInt(Job::clipColumns)},
                            {"frameWidth", frame.at(0).toInt()},
                            {"frameHeight", frame.at(1).toInt()},
                            {"kept", !m_backend->drafts().contains(clip.id)}};
    emit clipChanged();
}

void AnimationDesk::showCycle(const CycleResult &cycle) {
    if (!cycle.cycle.isValid()) {
        m_cycleMap = QVariantMap{{"error", cycle.error}};
        emit clipChanged();
        emit unkeptChanged();
        return;
    }
    const QJsonObject &m = cycle.cycle.metadata;
    const QJsonArray frame = m.value("frame").toArray();
    const QJsonArray atlasFrames = m.value("atlas").toObject().value("frames").toArray();
    QVariantList frames;
    for (int i : cycle.frames)
        frames << i;
    m_cycleMap = QVariantMap{{"id", cycle.cycle.id},
                             {"image", Backend::url(cycle.cycle.image)},
                             {"frames", frames},
                             {"count", frames.size()},
                             {"frameWidth", frame.at(0).toInt()},
                             {"frameHeight", frame.at(1).toInt()},
                             {"duration", atlasFrames.at(0).toObject().value("duration").toInt(100)},
                             {"pingpong", m.value("cycle").toObject().value("pingpong").toBool()},
                             {"start", cycle.frames.value(0)},
                             {"period", cycle.period},
                             {"found", cycle.detection.found},
                             {"flickerBefore", cycle.flickerBefore},
                             {"flicker", cycle.flicker},
                             {"kept", false}};
    emit clipChanged();
    emit unkeptChanged();
}

void AnimationDesk::remake() {
    const LibraryEntry clip = clipEntry();
    if (!clip.isValid() || running())
        return;
    if (m_remake.isRunning()) {
        m_remakeAgain = true;
        return;
    }
    FinishRecipe recipe;
    QString error;
    if (!recipeFromJson(clip.metadata.value("finish").toObject(), &recipe, &error)) {
        m_backend->setStatus(tr("Clip %1: %2").arg(clip.id, error), true);
        return;
    }
    Library drafts = m_backend->drafts().library();
    const CycleChoice choice = m_choice;
    m_remake.setFuture(QtConcurrent::run(
        [drafts, clip, recipe, choice]() mutable { return Job::makeCycle(drafts, clip, recipe, choice); }));
    emit clipChanged();
}

void AnimationDesk::moveStart(int step) {
    const int frames = m_clipMap.value("frames").toInt();
    if (frames <= 0)
        return;
    m_choice.start = ((m_choice.start + step) % frames + frames) % frames;
    remake();
}

void AnimationDesk::stepPeriod(int step) {
    const int frames = m_clipMap.value("frames").toInt();
    if (frames <= 0)
        return;
    // From the loop in use, found or whole, to one given by hand.
    const int current = m_choice.period > 0 ? m_choice.period : m_cycleMap.value("period").toInt();
    const int period = qBound(2, (current > 0 ? current : frames) + step, frames);
    if (period == m_choice.period)
        return;
    m_choice.period = period;
    m_choice.pick = qMin(m_choice.pick, period);
    remake();
}

void AnimationDesk::stepPick(int step) {
    if (m_clipMap.isEmpty())
        return;
    const int period = m_choice.period > 0 ? m_choice.period : m_cycleMap.value("period").toInt();
    const int pick = qBound(1, m_choice.pick + step, qMin(32, period > 0 ? period : 32));
    if (pick == m_choice.pick)
        return;
    m_choice.pick = pick;
    remake();
}

void AnimationDesk::togglePingpong() {
    if (m_clipMap.isEmpty())
        return;
    m_choice.pingpong = !m_choice.pingpong;
    remake();
}

bool AnimationDesk::keep() {
    const QString id = m_cycleMap.value("id").toString();
    if (id.isEmpty())
        return false;
    if (m_cycleMap.value("kept").toBool())
        return true;
    // Keeping moves the clip the remake reads.
    if (m_remake.isRunning()) {
        m_backend->setStatus(tr("A moment: the cycle is being made again."), true);
        return false;
    }
    const LibraryEntry kept = m_backend->keep(id);
    if (!kept.isValid())
        return false;
    // The files are in the library now.
    m_cycleMap["kept"] = true;
    m_cycleMap["image"] = Backend::url(kept.image);
    m_clipMap["kept"] = true;
    m_clipMap["image"] = Backend::url(m_backend->library().find(m_clipId).image);
    emit clipChanged();
    emit unkeptChanged();
    m_backend->setStatus(tr("Kept the cycle %1 and its clip in the library.").arg(id));
    return true;
}

int AnimationDesk::unkept() const {
    return !m_cycleMap.value("id").toString().isEmpty() && !m_cycleMap.value("kept").toBool() ? 1 : 0;
}
