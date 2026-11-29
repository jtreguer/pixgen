#include "spritedesk.h"

#include "backend.h"
#include "jobsettings.h"

#include <QJsonArray>
#include <QtConcurrent/QtConcurrentRun>

SpriteDesk::SpriteDesk(Backend *backend, QObject *parent) : Desk(backend, "sprites", parent) {
    Config &config = backend->config();
    if (sizes().contains(config.size()))
        m_size = config.size();
    Prompt::backgroundFromId(config.background(), &m_background);
    const QVariantList palettes = backend->palettes();
    for (int i = 1; i < palettes.size(); ++i)
        if (palettes.at(i).toMap().value("file").toString() == config.palette())
            m_paletteIndex = i;

    connect(&m_refinish, &QFutureWatcher<QList<SpriteResult>>::finished, this, [this] {
        // A new batch replaced the drafts this finish was for.
        if (running() || m_refinishBatch != m_batch) {
            m_refinishAgain = false;
            emit draftsChanged();
            return;
        }
        const QList<SpriteResult> results = m_refinish.result();
        for (int i = 0; i < results.size() && i < m_drafts.size(); ++i)
            if (results.at(i).raw.isValid())
                showResult(i, results.at(i));
        emit draftsChanged();
        emit unkeptChanged();
        if (m_refinishAgain) {
            m_refinishAgain = false;
            refinishAll();
        }
    });
    // The palette list changes when a file is added; the chosen one stays
    // chosen by name.
    connect(backend, &Backend::palettesChanged, this, [this] {
        const QString file = m_backend->config().palette();
        const QVariantList palettes = m_backend->palettes();
        int index = 0;
        for (int i = 1; i < palettes.size(); ++i)
            if (palettes.at(i).toMap().value("file").toString() == file)
                index = i;
        if (index != m_paletteIndex) {
            m_paletteIndex = index;
            emit settingsChanged();
            refinishAll();
        }
    });
    refresh();
}

SpriteDesk::~SpriteDesk() {
    // A running job reports its end as a failure when destroyed, which must
    // not reach this object while it is being destroyed.
    if (m_job)
        m_job->disconnect(this);
    m_refinish.waitForFinished();
}

QVariantList SpriteDesk::sizes() { return {16, 24, 32, 48, 64, 96, 128}; }

void SpriteDesk::setDescription(const QString &description) {
    if (description == m_description)
        return;
    m_description = description;
    emit settingsChanged();
    refresh();
}

void SpriteDesk::setSize(int size) {
    if (size == m_size || !sizes().contains(size))
        return;
    m_size = size;
    m_backend->config().setSize(size);
    m_backend->saveConfig();
    emit settingsChanged();
    refinishAll();
}

void SpriteDesk::stepSize(int step) {
    const QVariantList all = sizes();
    const int index = qBound(0, int(all.indexOf(m_size)) + step, int(all.size()) - 1);
    setSize(all.at(index).toInt());
}

void SpriteDesk::setPaletteIndex(int index) {
    if (index == m_paletteIndex || index < 0 || index >= m_backend->palettes().size())
        return;
    m_paletteIndex = index;
    m_backend->config().setPalette(m_backend->palettes().at(index).toMap().value("file").toString());
    m_backend->saveConfig();
    emit settingsChanged();
    refinishAll();
}

void SpriteDesk::stepPalette(int step) {
    const int n = int(m_backend->palettes().size());
    if (n > 0)
        setPaletteIndex(((m_paletteIndex + step) % n + n) % n);
}

void SpriteDesk::toggleBackground() {
    m_background =
        m_background == Prompt::Background::Magenta ? Prompt::Background::Green : Prompt::Background::Magenta;
    m_backend->config().setBackground(Prompt::backgroundId(m_background));
    m_backend->saveConfig();
    emit settingsChanged();
}

FinishRecipe SpriteDesk::recipe() const {
    FinishRecipe recipe = JobSettings::spriteRecipe();
    recipe.grid.longest = m_size;
    recipe.palette = m_backend->paletteColors(m_paletteIndex);
    return recipe;
}

QString SpriteDesk::paletteFile() const { return m_backend->paletteFile(m_paletteIndex); }

SpriteSettings SpriteDesk::settings() const {
    SpriteSettings settings;
    settings.description = m_description;
    settings.background = m_background;
    settings.count = count;
    settings.previews = m_backend->previewsInstalled();
    settings.recipe = recipe();
    settings.paletteFile = paletteFile();
    return settings;
}

int SpriteDesk::unkept() const {
    int n = 0;
    for (const QVariant &draft : m_drafts) {
        const QVariantMap d = draft.toMap();
        if (!d.value("spriteId").toString().isEmpty() && !d.value("kept").toBool())
            ++n;
    }
    return n;
}

QString SpriteDesk::nextJob(SpriteSettings &next, std::optional<SpriteSettings> &) const {
    if (Prompt::cleanDescription(m_description).isEmpty())
        return tr("Describe the sprite, such as \"knight with a lantern\".");
    next = settings();
    return {};
}

QString SpriteDesk::estimateText(double seconds) const {
    return seconds > 0 ? tr("About %1 for four sprites").arg(Backend::durationText(seconds))
                       : tr("The first batch measures how fast this machine is.");
}

void SpriteDesk::draw() {
    if (running())
        return;
    if (Prompt::cleanDescription(m_description).isEmpty()) {
        m_backend->setStatus(tr("Describe the sprite first, such as \"knight with a lantern\"."), true);
        return;
    }
    start(settings());
}

void SpriteDesk::rerun() {
    if (!m_last || running())
        return;
    SpriteSettings again = *m_last;
    again.seed.reset();
    // The size and palette are the screen's now, which the drafts follow.
    again.recipe = recipe();
    again.paletteFile = paletteFile();
    start(again);
}

void SpriteDesk::start(SpriteSettings settings) {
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
    m_backend->setGpuWhat(tr("a sprite batch on Sprites"));
    m_last = settings;
    ++m_batch;
    m_job = std::move(job);
    Job *running = m_job.get();
    auto release = [this, running] {
        if (m_job.get() == running)
            m_job.release()->deleteLater();
        stopClock();
        m_backend->releaseGpu(m_name);
        emit stateChanged();
        refresh();
    };
    connect(running, &Job::progress, this, [this](int image, int step, int steps, double) {
        setDraft(image, {{"state", "sampling"}, {"step", step}, {"steps", steps}});
    });
    connect(running, &Job::sampled, this, [this](int image) { setDraft(image, {{"state", "sampled"}}); });
    connect(running, &Job::preview, this,
            [this](int image, const QString &path) { setDraft(image, {{"preview", Backend::url(path)}}); });
    connect(running, &Job::finished, this, [this, release](const QList<SpriteResult> &results) {
        for (int i = 0; i < results.size(); ++i)
            showResult(i, results.at(i));
        const QJsonObject made = recipeToJson(m_last->recipe);
        emit draftsChanged();
        emit unkeptChanged();
        const double took = elapsed();
        release();
        setResult(tr("Made in %1").arg(Backend::durationText(took)));
        m_backend->setStatus(QString());
        // The size or palette changed while the batch ran.
        if (recipeToJson(recipe()) != made)
            refinishAll();
    });
    connect(running, &Job::failed, this, [this, release](Job::Outcome outcome, const QString &text) {
        m_drafts.clear();
        emit draftsChanged();
        emit unkeptChanged();
        release();
        m_backend->setStatus(outcome == Job::Outcome::Cancelled ? tr("Stopped; nothing was drawn.") : text,
                             outcome != Job::Outcome::Cancelled);
    });

    m_drafts.clear();
    for (int i = 0; i < settings.count; ++i)
        m_drafts << QVariantMap{{"state", "waiting"}, {"step", 0}, {"steps", running->request().steps},
                                {"preview", QString()}, {"spriteId", QString()}, {"sprite", QString()},
                                {"rawId", QString()}, {"raw", QString()}, {"kept", false},
                                {"seed", double(running->request().seed + quint32(i))}};
    emit draftsChanged();
    emit unkeptChanged();
    m_backend->setStatus(QString());
    startClock(running->estimate());
    running->start();
    emit stateChanged();
}

void SpriteDesk::cancel() {
    if (m_job)
        m_job->cancel();
}

void SpriteDesk::setDraft(int index, const QVariantMap &changes) {
    if (index < 0 || index >= m_drafts.size())
        return;
    QVariantMap draft = m_drafts.at(index).toMap();
    for (auto it = changes.begin(); it != changes.end(); ++it)
        draft.insert(it.key(), it.value());
    m_drafts[index] = draft;
    emit draftsChanged();
}

void SpriteDesk::showResult(int index, const SpriteResult &result) {
    if (index < 0 || index >= m_drafts.size())
        return;
    QVariantMap draft = m_drafts.at(index).toMap();
    draft["preview"] = QString();
    draft["rawId"] = result.raw.id;
    draft["raw"] = Backend::url(result.raw.image);
    draft["seed"] = double(result.seed);
    draft["kept"] = false;
    if (result.sprite.isValid()) {
        const QJsonArray size = result.sprite.metadata.value("size").toArray();
        draft["state"] = "done";
        draft["spriteId"] = result.sprite.id;
        draft["sprite"] = Backend::url(result.sprite.image);
        draft["width"] = size.at(0).toInt();
        draft["height"] = size.at(1).toInt();
        draft["colors"] = result.sprite.metadata.value("palette").toObject().value("colors").toArray().size();
        draft["error"] = QString();
    } else {
        draft["state"] = result.raw.isValid() ? "failed" : "lost";
        draft["spriteId"] = QString();
        draft["sprite"] = QString();
        draft["error"] = result.error;
    }
    m_drafts[index] = draft;
}

LibraryEntry SpriteDesk::rawOf(int index) const {
    const QString id = m_drafts.value(index).toMap().value("rawId").toString();
    if (id.isEmpty())
        return {};
    // Kept sprites took their raw image into the library with them.
    const LibraryEntry draft = m_backend->drafts().library().find(id);
    return draft.isValid() ? draft : m_backend->library().find(id);
}

void SpriteDesk::refinishAll() {
    if (running() || m_drafts.isEmpty())
        return;
    if (m_refinish.isRunning()) {
        // The latest settings win; the one running is followed by them.
        m_refinishAgain = true;
        return;
    }
    // A kept sprite stays as it was kept; the others take the new settings.
    QList<LibraryEntry> raws;
    for (int i = 0; i < m_drafts.size(); ++i)
        raws << (m_drafts.at(i).toMap().value("kept").toBool() ? LibraryEntry() : rawOf(i));
    const FinishRecipe made = recipe();
    const QString file = paletteFile();
    m_refinishBatch = m_batch;
    Library drafts = m_backend->drafts().library();
    m_refinish.setFuture(QtConcurrent::run([raws, made, file, drafts]() mutable {
        QList<SpriteResult> results;
        for (const LibraryEntry &raw : raws)
            results << (raw.isValid() ? Job::finishRaw(drafts, raw, made, file) : SpriteResult{});
        return results;
    }));
    emit draftsChanged();
}

bool SpriteDesk::canKeep() const {
    if (!m_refinish.isRunning())
        return true;
    m_backend->setStatus(tr("A moment: the drafts are being finished again."), true);
    return false;
}

bool SpriteDesk::keep(int index) {
    const QVariantMap draft = m_drafts.value(index).toMap();
    const QString id = draft.value("spriteId").toString();
    if (id.isEmpty())
        return false;
    if (draft.value("kept").toBool())
        return true;
    if (!canKeep())
        return false;
    const LibraryEntry kept = m_backend->keep(id);
    if (!kept.isValid())
        return false;
    // The files are in the library now.
    setDraft(index, {{"kept", true},
                     {"sprite", Backend::url(kept.image)},
                     {"raw", Backend::url(m_backend->library().find(draft.value("rawId").toString()).image)}});
    emit unkeptChanged();
    m_backend->setStatus(tr("Kept %1 in the library.").arg(id));
    return true;
}

QString SpriteDesk::makeCharacter(int index, const QString &name) {
    // Checked before keeping, so a name that cannot be used keeps nothing.
    if (Characters::idFor(name.simplified()).isEmpty()) {
        m_backend->setStatus(tr("No id can be made from the name %1; use letters or digits.").arg(name.simplified()),
                             true);
        return {};
    }
    if (!keep(index))
        return {};
    const LibraryEntry sprite = m_backend->library().find(m_drafts.value(index).toMap().value("spriteId").toString());
    return m_backend->makeCharacter(sprite, name);
}

QString SpriteDesk::keepForAnimation(int index) {
    return keep(index) ? m_drafts.value(index).toMap().value("spriteId").toString() : QString();
}

QString SpriteDesk::suggestedName(int index) const {
    Q_UNUSED(index)
    // "a knight with a lantern" -> "Knight with a lantern".
    QString name = Prompt::cleanDescription(m_last ? m_last->description : m_description);
    for (const QString &article : {QStringLiteral("a "), QStringLiteral("an "), QStringLiteral("the ")})
        if (name.startsWith(article, Qt::CaseInsensitive)) {
            name = name.mid(article.size());
            break;
        }
    if (!name.isEmpty())
        name[0] = name[0].toUpper();
    return name.left(40);
}
