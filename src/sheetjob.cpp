#include "sheetjob.h"

#include "pixel/sheet.h"

#include <QCoreApplication>
#include <QImageReader>
#include <QJsonArray>
#include <QSet>
#include <QTimer>

#include <algorithm>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("SheetJob", text); }

// A walk frame stays on screen about this long in most RPG engines.
constexpr int frameMs = 150;

} // namespace

QList<SheetJob::Run> SheetJob::runs() {
    QList<Run> out;
    for (const Pose::Cell &cell : Pose::walkSheet()) {
        const Pose::Spec spec = Pose::spec(cell.direction, cell.pose);
        // Poses with the same template and words are one run: the side
        // walk's two strides.
        auto same = std::find_if(out.begin(), out.end(), [&](const Run &run) {
            const Pose::Spec other = Pose::spec(run.direction, run.pose);
            return other.templateName == spec.templateName && other.action == spec.action && other.view == spec.view;
        });
        if (same != out.end())
            same->cells << cell.name;
        else
            out << Run{cell.direction, cell.pose, {cell.name}};
    }
    return out;
}

SheetJob::SheetJob(const Catalogue &catalogue, const ModelFolders &folders, const Library &library,
                   const QString &engineProgram, QObject *parent)
    : QObject(parent), m_catalogue(catalogue), m_folders(folders), m_library(library), m_program(engineProgram),
      m_runs(runs()) {}

SheetJob::~SheetJob() {
    if (m_job)
        m_job->disconnect(this);
}

SpriteSettings SheetJob::settingsFor(int run) const {
    SpriteSettings settings = m_base;
    const Run &r = m_runs[run];
    const Pose::Spec spec = Pose::spec(r.direction, r.pose);
    settings.pose->direction = r.direction;
    settings.pose->pose = r.pose;
    settings.pose->templateName = spec.templateName;
    settings.pose->templateImage = Pose::templatePath(spec.templateName);
    settings.pose->ownTemplate = false;
    settings.pose->view = spec.view;
    settings.pose->action = spec.action;
    settings.count = countFor(r, m_base.count);
    // Each run's seeds follow the last one's, so no two images share one.
    quint32 seed = m_base.seed.value_or(0);
    for (int k = 0; k < run; ++k)
        seed += quint32(countFor(m_runs[k], m_base.count));
    settings.seed = seed;
    return settings;
}

int SheetJob::countFor(const Run &run, int count) {
    // A run that fills two cells needs two candidates at least.
    return std::max(count, int(run.cells.size()));
}

int SheetJob::imagesFor(int count) {
    int total = 0;
    for (const Run &run : runs())
        total += countFor(run, count);
    return total;
}

Job::Outcome SheetJob::prepare(const SpriteSettings &base, const EngineProbe &probe, QString *message) {
    m_first.reset();
    if (!base.pose) {
        if (message)
            *message = tr("A sheet is drawn from a character's poses.");
        return Job::Outcome::UnknownTemplate;
    }
    m_base = base;
    m_probe = probe;
    auto first = std::make_unique<Job>(m_catalogue, m_folders, m_library, m_program);
    const Job::Outcome outcome = first->prepare(settingsFor(0), probe, message);
    // Only a job that passed every check may be started.
    if (outcome == Job::Outcome::Ok)
        m_first = std::move(first);
    return outcome;
}

double SheetJob::estimate() const {
    if (!m_first)
        return -1;
    const double one = m_first->estimate();
    if (one <= 0)
        return -1;
    // Runs of two cells draw at least two candidates; the estimate of one
    // run scales with its count closely enough.
    return one * imagesFor(m_base.count) / std::max(1, m_first->request().count);
}

void SheetJob::start() {
    if (m_running || !m_first)
        return;
    m_running = true;
    m_stopping = false;
    m_cells.clear();
    m_run = -1;
    startRun();
}

void SheetJob::cancel() {
    if (!m_running)
        return;
    m_stopping = true;
    if (m_job)
        m_job->cancel();
}

void SheetJob::startRun() {
    if (!m_running)
        return;
    if (m_stopping) {
        m_running = false;
        emit failed(Job::Outcome::Cancelled, tr("Cancelled."));
        return;
    }
    ++m_run;
    if (m_run >= m_runs.size()) {
        QList<LibraryEntry> sprites;
        QStringList names;
        for (const Pose::Cell &cell : Pose::walkSheet()) {
            auto it = std::find_if(m_cells.begin(), m_cells.end(), [&](const SheetCell &c) { return c.name == cell.name; });
            sprites << it->sprite;
            names << cell.name;
        }
        QString error;
        const LibraryEntry sheet = assemble(m_library, sprites, names, &error, m_base.pose->character);
        m_running = false;
        if (sheet.isValid())
            emit finished(sheet);
        else
            emit failed(Job::Outcome::Failed, error);
        return;
    }
    const Run &run = m_runs[m_run];
    emit runStarted(m_run, int(m_runs.size()), run.cells.join(", "));
    if (m_job)
        m_job->disconnect(this);
    // The first run was prepared already; the others are prepared now with
    // the same probe, since the engine and the machine have not changed.
    std::unique_ptr<Job> job = m_run == 0 ? std::move(m_first) : nullptr;
    if (!job) {
        job = std::make_unique<Job>(m_catalogue, m_folders, m_library, m_program);
        QString message;
        const Job::Outcome outcome = job->prepare(settingsFor(m_run), m_probe, &message);
        if (outcome != Job::Outcome::Ok) {
            m_running = false;
            emit failed(outcome, message);
            return;
        }
    }
    m_job = std::move(job);
    connect(m_job.get(), &Job::sampled, this, [this](int image) { emit sampled(m_run, image); });
    connect(m_job.get(), &Job::finished, this, &SheetJob::runFinished);
    connect(m_job.get(), &Job::failed, this, [this](Job::Outcome outcome, const QString &message) {
        m_running = false;
        emit failed(outcome, message);
    });
    m_job->start();
}

void SheetJob::runFinished(const QList<SpriteResult> &results) {
    const Run &run = m_runs[m_run];
    // The best-ranked candidates that are not near-copies, then the others
    // that have a sprite; a run of two cells takes two different ones when
    // it can.
    QList<LibraryEntry> picks;
    for (bool allowCopies : {false, true})
        for (const SpriteResult &result : results)
            if (result.sprite.isValid() && (allowCopies || !result.nearCopy) &&
                std::none_of(picks.begin(), picks.end(), [&](const LibraryEntry &e) { return e.id == result.sprite.id; }))
                picks << result.sprite;
    if (picks.isEmpty()) {
        m_running = false;
        QString why;
        for (const SpriteResult &result : results)
            if (!result.error.isEmpty())
                why = result.error;
        for (const QString &cell : run.cells)
            m_cells << SheetCell{cell, {}, results};
        sortCells();
        emit failed(Job::Outcome::Failed,
                    tr("No sprite for %1: %2").arg(run.cells.join(", "), why.isEmpty() ? tr("nothing was drawn") : why));
        return;
    }
    for (int i = 0; i < run.cells.size(); ++i)
        m_cells << SheetCell{run.cells[i], picks.value(i, picks.first()), results};
    sortCells();
    // From the event loop: the job is still inside its own signal.
    QTimer::singleShot(0, this, &SheetJob::startRun);
}

void SheetJob::sortCells() {
    QList<SheetCell> ordered;
    for (const Pose::Cell &cell : Pose::walkSheet())
        for (const SheetCell &c : std::as_const(m_cells))
            if (c.name == cell.name)
                ordered << c;
    m_cells = ordered;
}

LibraryEntry SheetJob::assemble(Library &library, const QList<LibraryEntry> &sprites, const QStringList &names,
                                QString *error, const QString &owner) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return LibraryEntry{};
    };
    if (sprites.isEmpty() || sprites.size() != names.size())
        return fail(tr("A sheet needs one sprite for each cell."));
    QList<QImage> frames;
    QSize size;
    QString character;
    bool shared = true;
    QStringList colors;
    QJsonArray licences, cells;
    QSet<QString> seen;
    for (int i = 0; i < sprites.size(); ++i) {
        const LibraryEntry &sprite = sprites[i];
        if (!sprite.isValid() || sprite.kind() != "sprite")
            return fail(tr("Cell %1 is not a sprite.").arg(names[i]));
        QImageReader reader(sprite.image);
        const QImage image = reader.read();
        if (image.isNull())
            return fail(tr("Cannot read %1: %2").arg(sprite.image, reader.errorString()));
        if (i == 0)
            size = image.size();
        else if (image.size() != size)
            return fail(tr("Sprite %1 is %2x%3 and the first is %4x%5; a sheet's sprites must have one size.")
                            .arg(sprite.id)
                            .arg(image.width())
                            .arg(image.height())
                            .arg(size.width())
                            .arg(size.height()));
        frames << image;
        const QString theirs = sprite.metadata.value("character").toString();
        if (i == 0)
            character = theirs;
        else if (theirs != character)
            shared = false;
        for (const QJsonValue &c : sprite.metadata.value("palette").toObject().value("colors").toArray())
            if (!colors.contains(c.toString()))
                colors << c.toString();
        for (const QJsonValue &l : sprite.metadata.value("licences").toArray()) {
            const QString key = l.toObject().value("for").toString() + "/" + l.toObject().value("id").toString();
            if (!seen.contains(key)) {
                seen.insert(key);
                licences << l;
            }
        }
        cells << QJsonObject{{"name", names[i]}, {"sprite", sprite.id}};
    }
    const int columns = Pose::sheetColumns;
    const int rows = (int(sprites.size()) + columns - 1) / columns;
    // The atlas's image name is left for the export to fill in (P7): the
    // sheet's own file is named by an id the library gives it.
    QJsonObject atlas = Sheet::atlas(int(frames.size()), size, columns, QString(), frameMs);
    QJsonArray named = atlas["frames"].toArray();
    for (int i = 0; i < named.size(); ++i) {
        QJsonObject frame = named[i].toObject();
        frame["filename"] = names[i];
        named[i] = frame;
    }
    atlas["frames"] = named;
    // The walk sheet's rows: walk, stand, walk again, played back and forth.
    QStringList layout;
    for (const Pose::Cell &cell : Pose::walkSheet())
        layout << cell.name;
    if (names == layout) {
        QJsonObject meta = atlas["meta"].toObject();
        QJsonArray tags;
        for (int r = 0; r < rows; ++r)
            tags << QJsonObject{{"name", "walk-" + Pose::walkSheet()[r * columns].direction},
                                {"from", r * columns},
                                {"to", r * columns + 2},
                                {"direction", "pingpong"}};
        meta["frameTags"] = tags;
        atlas["meta"] = meta;
    }
    const QImage packed = Sheet::pack(frames, columns);
    const QJsonValue sheetCharacter = !owner.isEmpty()                    ? QJsonValue(owner)
                                      : shared && !character.isEmpty() ? QJsonValue(character)
                                                                       : QJsonValue();
    const QJsonObject record{{"character", sheetCharacter},
                             {"size", QJsonArray{packed.width(), packed.height()}},
                             {"frame", QJsonArray{size.width(), size.height()}},
                             {"columns", columns},
                             {"rows", rows},
                             {"cells", cells},
                             {"palette", QJsonObject{{"colors", QJsonArray::fromStringList(colors)}}},
                             {"atlas", atlas},
                             {"licences", licences}};
    QString why;
    const LibraryEntry sheet = library.addImage("sheet", packed, record, QDateTime::currentDateTimeUtc(), &why);
    if (!sheet.isValid())
        return fail(why);
    return sheet;
}
