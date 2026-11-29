#pragma once

#include <QList>
#include <QObject>
#include <memory>

#include "job.h"
#include "pose.h"

// A cell of a sheet: the sprite that fills it and, when drawn by a sheet
// job, every candidate of its run, best first.
struct SheetCell {
    QString name;
    LibraryEntry sprite;
    QList<SpriteResult> candidates;
};

// A walk sheet of a character, drawn cell by cell (docs/technical.md
// section 3): one pose job per pose of the layout, one after the other.
// The two side strides of a row come from one job. Every candidate is filed
// like any pose; the best of each run fills its cells, and the sheet is
// filed with its atlas.
class SheetJob : public QObject {
    Q_OBJECT

public:
    // One engine run of the sheet: what it draws and the cells it fills.
    struct Run {
        QString direction, pose;
        QStringList cells;
    };
    // The runs of the walk sheet, in the order they are drawn.
    static QList<Run> runs();
    // How many images a run draws for a count per pose, and the whole sheet:
    // a run of two cells draws two at least. Seeds count up across the
    // runs from the first, one per image.
    static int countFor(const Run &run, int count);
    static int imagesFor(int count);

    SheetJob(const Catalogue &catalogue, const ModelFolders &folders, const Library &library = Library(),
             const QString &engineProgram = SdCppEngine::defaultProgram(), QObject *parent = nullptr);
    ~SheetJob() override;

    // `base` is a pose's settings: model, LoRAs, character, its recipe and
    // reference, count and first seed; each run sets its own pose. Checks
    // everything the first run needs, which every run shares.
    Job::Outcome prepare(const SpriteSettings &base, const EngineProbe &probe, QString *message);
    void start();
    void cancel();
    bool isRunning() const { return m_running; }
    // The whole sheet, in seconds, from earlier pose jobs; -1 when unknown.
    double estimate() const;
    // The cells filled so far, in layout order (all of them once finished;
    // on failure, those of the failed run too, without a sprite).
    QList<SheetCell> cells() const { return m_cells; }
    // The prepared first run, for its model, LoRAs and prompt; only until
    // start(), which hands it to the engine.
    const Job *firstJob() const { return m_first.get(); }

    // Packs 16 sprites (or any rows x columns) into a sheet and files it,
    // with the atlas: frames named after the cells, and a ping-pong tag for
    // each row's three walk frames. The sprites must have one size. The
    // sheet's character is `character` when given (the sprite a character
    // was made from has none of its own), else theirs when they share one.
    static LibraryEntry assemble(Library &library, const QList<LibraryEntry> &sprites, const QStringList &names,
                                 QString *error, const QString &character = QString());

signals:
    void runStarted(int run, int runs, const QString &what);
    void sampled(int run, int image);
    void finished(const LibraryEntry &sheet);
    // Poses already drawn stay in the library and in cells().
    void failed(Job::Outcome outcome, const QString &message);

private:
    void startRun();
    void runFinished(const QList<SpriteResult> &results);
    SpriteSettings settingsFor(int run) const;
    void sortCells();

    Catalogue m_catalogue;
    ModelFolders m_folders;
    Library m_library;
    QString m_program;
    SpriteSettings m_base;
    EngineProbe m_probe;
    QList<Run> m_runs;
    std::unique_ptr<Job> m_first; // the prepared first run, kept for its model and record
    std::unique_ptr<Job> m_job;
    int m_run = -1;
    bool m_running = false;
    bool m_stopping = false;
    QList<SheetCell> m_cells;
};
