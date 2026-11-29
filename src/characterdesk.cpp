#include "characterdesk.h"

#include "backend.h"
#include "jobsettings.h"
#include "pose.h"

#include <QJsonArray>

namespace {

QVariantMap candidateMap(const SpriteResult &result, const QString &direction, const QString &pose) {
    QVariantMap c{{"preview", QString()},
                  {"rawId", result.raw.id},
                  {"raw", Backend::url(result.raw.image)},
                  {"seed", double(result.seed)},
                  {"kept", false},
                  {"distance", result.distance},
                  {"nearCopy", result.nearCopy},
                  {"direction", direction},
                  {"pose", pose}};
    if (result.sprite.isValid()) {
        const QJsonArray size = result.sprite.metadata.value("size").toArray();
        c["state"] = "done";
        c["spriteId"] = result.sprite.id;
        c["sprite"] = Backend::url(result.sprite.image);
        c["width"] = size.at(0).toInt();
        c["height"] = size.at(1).toInt();
        c["error"] = QString();
    } else {
        c["state"] = result.raw.isValid() ? "failed" : "lost";
        c["spriteId"] = QString();
        c["sprite"] = QString();
        c["error"] = result.error;
    }
    return c;
}

} // namespace

CharacterDesk::CharacterDesk(Backend *backend, QObject *parent) : Desk(backend, "characters", parent) {
    connect(backend, &Backend::charactersChanged, this, [this] {
        // The chosen character stays chosen by id when the list changes.
        const QString id = character().value("id").toString();
        const QVariantList list = m_backend->characters();
        int index = list.isEmpty() ? -1 : 0;
        for (int i = 0; i < list.size(); ++i)
            if (list.at(i).toMap().value("id").toString() == id)
                index = i;
        m_characterIndex = index;
        emit characterChanged();
        reloadKept();
        refresh();
    });
    connect(backend, &Backend::libraryChanged, this, &CharacterDesk::reloadKept);
    m_characterIndex = backend->characters().isEmpty() ? -1 : 0;
    reloadKept();
    refresh();
}

CharacterDesk::~CharacterDesk() {
    if (m_job)
        m_job->disconnect(this);
    if (m_sheetJob)
        m_sheetJob->disconnect(this);
}

QStringList CharacterDesk::directions() { return Pose::directions(); }

QStringList CharacterDesk::poses() const {
    QStringList list;
    const QString direction = directions().value(m_direction);
    for (const QString &pose : Pose::poses())
        if (Pose::spec(direction, pose).isValid())
            list << pose;
    return list;
}

QVariantMap CharacterDesk::character() const {
    return m_backend->characters().value(m_characterIndex).toMap();
}

Character CharacterDesk::current() const {
    const QString id = character().value("id").toString();
    return id.isEmpty() ? Character() : m_backend->characterStore().find(id);
}

void CharacterDesk::setCharacterIndex(int index) {
    if (index == m_characterIndex || index < 0 || index >= m_backend->characters().size())
        return;
    if (running()) {
        m_backend->setStatus(tr("Wait for the poses being drawn, or stop them with Esc."), true);
        return;
    }
    m_characterIndex = index;
    emit characterChanged();
    reloadKept();
    refresh();
}

void CharacterDesk::select(const QString &id) {
    const QVariantList list = m_backend->characters();
    for (int i = 0; i < list.size(); ++i)
        if (list.at(i).toMap().value("id").toString() == id)
            setCharacterIndex(i);
}

void CharacterDesk::stepCharacter(int step) {
    const int n = int(m_backend->characters().size());
    if (n > 0)
        setCharacterIndex(qBound(0, m_characterIndex + step, n - 1));
}

void CharacterDesk::stepDirection(int step) {
    const QString pose = poses().value(m_pose);
    const int n = int(directions().size());
    m_direction = ((m_direction + step) % n + n) % n;
    // The same pose when the new direction has it, else standing.
    const QStringList now = poses();
    m_pose = qMax(0, int(now.indexOf(pose)));
    emit settingsChanged();
    refresh();
}

void CharacterDesk::stepPose(int step) {
    const int n = int(poses().size());
    if (n == 0)
        return;
    m_pose = ((m_pose + step) % n + n) % n;
    emit settingsChanged();
    refresh();
}

QString CharacterDesk::poseSettings(SpriteSettings &settings, bool sheet) const {
    const Character c = current();
    if (!c.isValid())
        return tr("Make a character first: keep a sprite with C on the Sprites screen.");
    if (const QString why = JobSettings::forPose(c, m_backend->library(), settings); !why.isEmpty())
        return why;
    JobSettings::setPose(*settings.pose, directions().value(m_direction), poses().value(m_pose));
    settings.count = sheet ? sheetCount : count;
    // A sheet's runs report no previews; a run of poses shows them.
    settings.previews = !sheet && m_backend->previewsInstalled();
    return {};
}

QString CharacterDesk::nextJob(SpriteSettings &settings, std::optional<SpriteSettings> &sheet) const {
    if (const QString why = poseSettings(settings, false); !why.isEmpty())
        return why;
    sheet = SpriteSettings();
    return poseSettings(*sheet, true);
}

QString CharacterDesk::estimateText(double seconds) const {
    return seconds > 0 ? tr("About %1 for four poses").arg(Backend::durationText(seconds))
                       : tr("The first run measures how fast this machine is.");
}

void CharacterDesk::checked(const DeskCheck &check) {
    if (!check.ok)
        m_sheetEstimate.clear();
    else
        m_sheetEstimate = check.sheetEstimate > 0
                              ? tr("Walk sheet: about %1").arg(Backend::durationText(check.sheetEstimate))
                              : tr("Walk sheet: about two and a half minutes on an 8 GB card");
}

void CharacterDesk::drawPoses() {
    if (running())
        return;
    SpriteSettings settings;
    if (const QString why = poseSettings(settings, false); !why.isEmpty()) {
        m_backend->setStatus(why, true);
        return;
    }
    startPoses(settings);
}

void CharacterDesk::drawSheet() {
    if (running())
        return;
    SpriteSettings settings;
    if (const QString why = poseSettings(settings, true); !why.isEmpty()) {
        m_backend->setStatus(why, true);
        return;
    }
    startSheet(settings);
}

void CharacterDesk::rerun() {
    if (!m_last || !m_lastWasSheet || running())
        return;
    SpriteSettings again = *m_last;
    again.seed.reset();
    if (*m_lastWasSheet)
        startSheet(again);
    else
        startPoses(again);
}

void CharacterDesk::finishJob() {
    stopClock();
    m_backend->releaseGpu(m_name);
    emit stateChanged();
    refresh();
}

void CharacterDesk::startPoses(SpriteSettings settings) {
    if (const QString why = blocked(); !why.isEmpty()) {
        m_backend->setStatus(why, true);
        return;
    }
    auto job = std::make_unique<Job>(m_backend->catalogue(), m_backend->folders(), m_backend->drafts().library(),
                                     m_backend->engineProgram());
    QString message;
    if (job->prepare(settings, m_backend->probe(), &message) != Job::Outcome::Ok) {
        m_backend->setStatus(message, true);
        return;
    }
    if (!m_backend->claimGpu(m_name))
        return;
    m_backend->setGpuWhat(tr("poses being drawn on Characters"));
    m_last = settings;
    m_lastWasSheet = false;
    m_draftsOf = settings.pose->character;
    m_job = std::move(job);
    Job *running = m_job.get();
    const QString direction = settings.pose->direction, pose = settings.pose->pose;
    auto release = [this, running] {
        if (m_job.get() == running)
            m_job.release()->deleteLater();
        finishJob();
    };
    auto setCandidate = [this](int index, const QVariantMap &changes) {
        if (index < 0 || index >= m_candidates.size())
            return;
        QVariantMap c = m_candidates.at(index).toMap();
        for (auto it = changes.begin(); it != changes.end(); ++it)
            c.insert(it.key(), it.value());
        m_candidates[index] = c;
        emit draftsChanged();
    };
    connect(running, &Job::progress, this, [setCandidate](int image, int step, int steps, double) {
        setCandidate(image, {{"state", "sampling"}, {"step", step}, {"steps", steps}});
    });
    connect(running, &Job::sampled, this, [setCandidate](int image) { setCandidate(image, {{"state", "sampled"}}); });
    connect(running, &Job::preview, this, [setCandidate](int image, const QString &path) {
        setCandidate(image, {{"preview", Backend::url(path)}});
    });
    connect(running, &Job::finished, this, [this, release, direction, pose](const QList<SpriteResult> &results) {
        m_candidates.clear();
        // The job lists them best first: furthest from the reference.
        for (const SpriteResult &result : results)
            m_candidates << candidateMap(result, direction, pose);
        emit draftsChanged();
        emit unkeptChanged();
        const double took = elapsed();
        release();
        setResult(tr("Made in %1").arg(Backend::durationText(took)));
        m_backend->setStatus(QString());
    });
    connect(running, &Job::failed, this, [this, release](Job::Outcome outcome, const QString &text) {
        m_candidates.clear();
        m_mode.clear();
        emit draftsChanged();
        emit unkeptChanged();
        release();
        m_backend->setStatus(outcome == Job::Outcome::Cancelled ? tr("Stopped; nothing was drawn.") : text,
                             outcome != Job::Outcome::Cancelled);
    });

    m_mode = "poses";
    m_candidates.clear();
    for (int i = 0; i < settings.count; ++i)
        m_candidates << QVariantMap{{"state", "waiting"}, {"step", 0}, {"steps", running->request().steps},
                                    {"preview", QString()}, {"spriteId", QString()}, {"sprite", QString()},
                                    {"rawId", QString()}, {"raw", QString()}, {"kept", false},
                                    {"direction", direction}, {"pose", pose}};
    emit draftsChanged();
    emit unkeptChanged();
    m_backend->setStatus(QString());
    startClock(running->estimate());
    running->start();
    emit stateChanged();
}

void CharacterDesk::startSheet(SpriteSettings settings) {
    if (const QString why = blocked(); !why.isEmpty()) {
        m_backend->setStatus(why, true);
        return;
    }
    auto job = std::make_unique<SheetJob>(m_backend->catalogue(), m_backend->folders(), m_backend->drafts().library(),
                                          m_backend->engineProgram());
    QString message;
    if (job->prepare(settings, m_backend->probe(), &message) != Job::Outcome::Ok) {
        m_backend->setStatus(message, true);
        return;
    }
    if (!m_backend->claimGpu(m_name))
        return;
    m_backend->setGpuWhat(tr("a walk sheet being drawn on Characters"));
    m_last = settings;
    m_lastWasSheet = true;
    m_draftsOf = settings.pose->character;
    const double estimate = job->estimate();
    m_sheetJob = std::move(job);
    SheetJob *running = m_sheetJob.get();
    auto release = [this, running] {
        if (m_sheetJob.get() == running)
            m_sheetJob.release()->deleteLater();
        finishJob();
    };
    connect(running, &SheetJob::runStarted, this, [this](int run, int runs, const QString &what) {
        m_sheet["run"] = run;
        m_sheet["runs"] = runs;
        m_sheet["what"] = what;
        emit draftsChanged();
    });
    connect(running, &SheetJob::finished, this, [this, release, running](const LibraryEntry &sheet) {
        m_cells = running->cells();
        m_choices.clear();
        for (const SheetCell &cell : std::as_const(m_cells)) {
            int choice = 0;
            for (int i = 0; i < cell.candidates.size(); ++i)
                if (cell.candidates.at(i).sprite.id == cell.sprite.id)
                    choice = i;
            m_choices << choice;
        }
        const double took = elapsed();
        showSheet(sheet);
        release();
        setResult(tr("Made in %1").arg(Backend::durationText(took)));
        m_backend->setStatus(QString());
    });
    connect(running, &SheetJob::failed, this, [this, release](Job::Outcome outcome, const QString &text) {
        m_sheet["state"] = "failed";
        emit draftsChanged();
        release();
        // The poses drawn so far are drafts; without a sheet they are not
        // shown, and go when the window closes.
        m_backend->setStatus(outcome == Job::Outcome::Cancelled ? tr("Stopped; no sheet was made.") : text,
                             outcome != Job::Outcome::Cancelled);
    });

    m_mode = "sheet";
    m_cells.clear();
    m_choices.clear();
    m_sheet = QVariantMap{{"state", "drawing"}, {"run", 0}, {"runs", SheetJob::runs().size()}, {"what", QString()},
                          {"id", QString()}, {"image", QString()}, {"kept", false}};
    emit draftsChanged();
    emit unkeptChanged();
    m_backend->setStatus(QString());
    startClock(estimate);
    running->start();
    emit stateChanged();
}

void CharacterDesk::cancel() {
    if (m_job)
        m_job->cancel();
    if (m_sheetJob)
        m_sheetJob->cancel();
}

void CharacterDesk::showSheet(const LibraryEntry &sheet) {
    const QJsonObject &m = sheet.metadata;
    const QJsonArray frame = m.value("frame").toArray();
    QVariantList cells;
    for (int i = 0; i < m_cells.size(); ++i) {
        int choices = 0;
        for (const SpriteResult &c : m_cells.at(i).candidates)
            choices += c.sprite.isValid() ? 1 : 0;
        const SpriteResult chosen = m_cells.at(i).candidates.value(m_choices.value(i));
        cells << QVariantMap{{"name", m_cells.at(i).name},
                             {"spriteId", chosen.sprite.isValid() ? chosen.sprite.id : m_cells.at(i).sprite.id},
                             {"choice", m_choices.value(i)},
                             {"choices", choices}};
    }
    m_sheet = QVariantMap{{"state", "done"},
                          {"id", sheet.id},
                          {"image", Backend::url(sheet.image)},
                          {"kept", false},
                          {"frameWidth", frame.at(0).toInt()},
                          {"frameHeight", frame.at(1).toInt()},
                          {"columns", m.value("columns").toInt(Pose::sheetColumns)},
                          {"rows", m.value("rows").toInt(Pose::sheetRows)},
                          {"cells", cells}};
    emit draftsChanged();
    emit unkeptChanged();
}

void CharacterDesk::swapCell(int cell, int step) {
    if (m_mode != "sheet" || m_sheet.value("state") != "done" || cell < 0 || cell >= m_cells.size())
        return;
    const QList<SpriteResult> &candidates = m_cells.at(cell).candidates;
    const int n = int(candidates.size());
    int choice = m_choices.value(cell);
    // Only candidates that became sprites can fill a cell.
    for (int tries = 0; tries < n; ++tries) {
        choice = ((choice + step) % n + n) % n;
        if (candidates.at(choice).sprite.isValid())
            break;
    }
    if (choice == m_choices.value(cell))
        return;
    m_choices[cell] = choice;
    reassemble();
}

void CharacterDesk::reassemble() {
    QList<LibraryEntry> sprites;
    QStringList names;
    for (int i = 0; i < m_cells.size(); ++i) {
        const SpriteResult chosen = m_cells.at(i).candidates.value(m_choices.value(i));
        const QString id = chosen.sprite.isValid() ? chosen.sprite.id : m_cells.at(i).sprite.id;
        // A kept sheet took its sprites into the library with it.
        LibraryEntry sprite = m_backend->drafts().library().find(id);
        if (!sprite.isValid())
            sprite = m_backend->library().find(id);
        sprites << sprite;
        names << m_cells.at(i).name;
    }
    QString error;
    const LibraryEntry sheet =
        SheetJob::assemble(m_backend->drafts().library(), sprites, names, &error, m_draftsOf);
    if (!sheet.isValid()) {
        m_backend->setStatus(error, true);
        return;
    }
    showSheet(sheet);
}

bool CharacterDesk::keep(int index) {
    const QVariantMap c = m_candidates.value(index).toMap();
    const QString id = c.value("spriteId").toString();
    if (m_mode != "poses" || id.isEmpty())
        return false;
    if (c.value("kept").toBool())
        return true;
    const LibraryEntry kept = m_backend->keep(id);
    if (!kept.isValid())
        return false;
    // The files are in the library now.
    QVariantMap changed = c;
    changed["kept"] = true;
    changed["sprite"] = Backend::url(kept.image);
    changed["raw"] = Backend::url(m_backend->library().find(c.value("rawId").toString()).image);
    m_candidates[index] = changed;
    emit draftsChanged();
    emit unkeptChanged();
    m_backend->setStatus(tr("Kept %1 in the library.").arg(id));
    return true;
}

bool CharacterDesk::keepSheet() {
    const QString id = m_sheet.value("id").toString();
    if (m_mode != "sheet" || id.isEmpty())
        return false;
    if (m_sheet.value("kept").toBool())
        return true;
    const LibraryEntry kept = m_backend->keep(id);
    if (!kept.isValid())
        return false;
    m_sheet["kept"] = true;
    m_sheet["image"] = Backend::url(kept.image);
    emit draftsChanged();
    emit unkeptChanged();
    m_backend->setStatus(tr("Kept the sheet %1 and its sprites in the library.").arg(id));
    return true;
}

QString CharacterDesk::keepForAnimation(int index) {
    return keep(index) ? m_candidates.value(index).toMap().value("spriteId").toString() : QString();
}

int CharacterDesk::unkept() const {
    int n = 0;
    if (m_mode == "poses")
        for (const QVariant &c : m_candidates) {
            const QVariantMap m = c.toMap();
            if (!m.value("spriteId").toString().isEmpty() && !m.value("kept").toBool())
                ++n;
        }
    if (m_mode == "sheet" && !m_sheet.value("id").toString().isEmpty() && !m_sheet.value("kept").toBool())
        ++n;
    return n;
}

void CharacterDesk::reloadKept() {
    QVariantList list;
    const QVariantMap c = character();
    const QString id = c.value("id").toString(), spriteId = c.value("spriteId").toString();
    if (!id.isEmpty()) {
        QVariantMap base;
        for (const LibraryEntry &entry : m_backend->library().list()) {
            const QJsonObject &m = entry.metadata;
            const bool own = entry.id == spriteId;
            if (!own && m.value("character").toString() != id)
                continue;
            if (entry.kind() != "sprite" && entry.kind() != "sheet" && entry.kind() != "cycle")
                continue;
            const QJsonArray size = (entry.kind() == "cycle" ? m.value("frame") : m.value("size")).toArray();
            QVariantMap item{{"id", entry.id},
                             {"kind", entry.kind()},
                             {"image", Backend::url(entry.image)},
                             {"width", size.at(0).toInt()},
                             {"height", size.at(1).toInt()},
                             {"pose", m.value("pose").toObject().value("pose").toString()},
                             {"direction", m.value("pose").toObject().value("direction").toString()},
                             {"frames", m.value("cycle").toObject().value("frames").toArray().size()}};
            if (own)
                base = item;
            else
                list << item;
        }
        // The sprite it was made from comes last, as the oldest.
        if (!base.isEmpty())
            list << base;
    }
    m_kept = list;
    emit keptChanged();
}
