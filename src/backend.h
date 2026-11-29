#pragma once

// The window's shared state (docs/technical.md section 3). The engine
// check, status line and download handling follow limgen's Backend
// (src/backend.h, MIT, commit 621d9e4).

#include <QFileSystemWatcher>
#include <QFutureWatcher>
#include <QLockFile>
#include <QObject>
#include <QVariantList>
#include <QVariantMap>
#include <memory>

#include "catalogue.h"
#include "character.h"
#include "config.h"
#include "drafts.h"
#include "hardware.h"
#include "library.h"
#include "modelstore.h"
#include "sdcppengine.h"

// What the three screens share: the engine and the GPU, the models and
// their downloads, the drafts, the library and the characters, the status
// line, and the rule that the GPU runs one job at a time.
class Backend : public QObject {
    Q_OBJECT
    // One line for what went wrong, or what just happened.
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(bool statusIsError READ statusIsError NOTIFY statusChanged)
    // The engine and the GPU, checked off the UI thread at start.
    Q_PROPERTY(bool engineChecking READ engineChecking NOTIFY engineChanged)
    Q_PROPERTY(bool engineReady READ engineReady NOTIFY engineChanged)
    Q_PROPERTY(QString engineProblem READ engineProblem NOTIFY engineChanged)
    Q_PROPERTY(QString gpuText READ gpuText NOTIFY engineChanged)
    Q_PROPERTY(QString memoryText READ memoryText NOTIFY engineChanged)
    // What the image and the video model need before they run here (see
    // setup()).
    Q_PROPERTY(QVariantMap imageSetup READ imageSetup NOTIFY modelsChanged)
    Q_PROPERTY(QVariantMap videoSetup READ videoSetup NOTIFY modelsChanged)
    Q_PROPERTY(bool downloading READ downloading NOTIFY downloadChanged)
    // "image" or "video" while downloading.
    Q_PROPERTY(QString downloadKind READ downloadKind NOTIFY downloadChanged)
    Q_PROPERTY(double downloadFraction READ downloadFraction NOTIFY downloadChanged)
    Q_PROPERTY(QString downloadText READ downloadText NOTIFY downloadChanged)
    // The screen whose job holds the GPU ("sprites", "characters",
    // "animation"), or "".
    Q_PROPERTY(QString gpuJob READ gpuJob NOTIFY gpuJobChanged)
    // A job or a download runs: quitting would stop it.
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // [{id, name, description, sprite (a file URL), width, height, colors}]
    Q_PROPERTY(QVariantList characters READ characters NOTIFY charactersChanged)
    // [{name, file, colors}], the first one empty: extracted from the sprite.
    Q_PROPERTY(QVariantList palettes READ palettes NOTIFY palettesChanged)
    Q_PROPERTY(QString palettesFolder READ palettesFolder CONSTANT)
    Q_PROPERTY(QString draftsProblem READ draftsProblem CONSTANT)

public:
    // With an engine program, that one only (tests); without, the one the
    // settings choose. `draftsRoot` is for tests too.
    explicit Backend(const QString &engineProgram = QString(), const QString &draftsRoot = Drafts::defaultRoot(),
                     QObject *parent = nullptr);
    ~Backend() override;

    QString status() const { return m_status; }
    bool statusIsError() const { return m_statusIsError; }
    void setStatus(const QString &status, bool error = false);

    // Checking until the result is stored, a moment after the worker ends.
    bool engineChecking() const { return !m_probed; }
    bool engineReady() const { return m_probed && m_probe.error.kind == EngineError::None; }
    QString engineProblem() const { return m_probed ? m_probe.error.message : QString(); }
    QString gpuText() const;
    QString memoryText() const;
    const EngineProbe &probe() const { return m_probe; }
    QString engineProgram() const { return m_engineProgram; }
    const Catalogue &catalogue() const { return m_catalogue; }
    const ModelFolders &folders() const { return m_folders; }

    // For the image or the video model: {installed, model, publisher,
    // items: [{title, licence, cls, summary, url}], size, disk, fits,
    // ramNeeded, ramAvailable (MiB, -1 unknown), ramText, ramEnough}.
    // `installed` when one of its levels and its default LoRAs are.
    QVariantMap setup(CatalogueModel::Kind kind) const;
    QVariantMap imageSetup() const { return setup(CatalogueModel::Kind::Image); }
    QVariantMap videoSetup() const { return setup(CatalogueModel::Kind::Video); }
    bool downloading() const { return m_store.isRunning(); }
    QString downloadKind() const { return downloading() ? m_downloadKind : QString(); }
    double downloadFraction() const { return m_downloadTotal > 0 ? double(m_downloadDone) / m_downloadTotal : 0; }
    QString downloadText() const;
    // Whether the image model's previews can be drawn: its preview decoder
    // is installed.
    bool previewsInstalled() const;

    QString gpuJob() const { return m_gpuJob; }
    bool busy() const { return !m_gpuJob.isEmpty() || downloading(); }
    // Takes the GPU for `who`; false, with the status line saying what it
    // waits for, while another screen's job holds it.
    bool claimGpu(const QString &who);
    void releaseGpu(const QString &who);
    // "A walk sheet is being drawn on Characters": what holds the GPU, for
    // a screen that cannot start.
    QString gpuWaitText() const;
    void setGpuWhat(const QString &what) { m_gpuWhat = what; }

    Drafts &drafts() { return *m_drafts; }
    QString draftsProblem() const { return m_drafts->isValid() ? QString() : m_drafts->error(); }
    Library &library() { return m_library; }
    const Characters &characterStore() const { return m_characters; }
    Config &config() { return m_config; }
    void saveConfig();

    // Keeps a draft: moves it and what it rests on into the library. Says
    // why not in the status line and returns an invalid entry.
    LibraryEntry keep(const QString &id);
    // Makes a character of a kept sprite, named `name`, its id made from the
    // name (with -2, -3... when taken). Returns its id, or "" with the
    // status line saying why.
    QString makeCharacter(const LibraryEntry &sprite, const QString &name);

    QVariantList characters() const { return m_characterList; }
    QVariantList palettes() const { return m_paletteList; }
    QString palettesFolder() const;
    // The colours of palette `index` of palettes(), empty for the first.
    QList<QRgb> paletteColors(int index) const;
    QString paletteFile(int index) const;

    // A duration for people: "45 s", "2 min 5 s", through the locale.
    static QString durationText(double seconds);
    // "6.1 GB", through the locale.
    static QString sizeText(qint64 bytes);
    static QString url(const QString &path);

public slots:
    void recheckEngine();
    // The user saw the licences, the size and the disk space, and agreed.
    void startDownload(const QString &kind);
    // Keeps the .part files; startDownload resumes.
    void pauseDownload();
    // Lists the characters and palettes again.
    void reloadCharacters();
    void reloadPalettes();
    void refreshMemory();
    // Before quitting: stops every screen's job and pauses a download.
    void stopAll();

signals:
    void statusChanged();
    void engineChanged();
    void modelsChanged();
    void downloadChanged();
    void gpuJobChanged();
    void busyChanged();
    void charactersChanged();
    void palettesChanged();
    // An entry was kept, or a character made: lists of kept things change.
    void libraryChanged();
    // Before quitting: every screen stops its job.
    void stopRequested();

private:
    struct Probe {
        EngineProbe engine;
        QList<Gpu> gpus;
    };
    QStringList setupKeys(const CatalogueModel &model) const;

    QString m_engineProgram;
    Catalogue m_catalogue;
    QString m_catalogueError;
    Config m_config;
    ModelFolders m_folders;
    ModelStore m_store;
    std::unique_ptr<QLockFile> m_downloadLock;
    QString m_downloadKind;
    qint64 m_downloadDone = 0, m_downloadTotal = 0;
    std::unique_ptr<Drafts> m_drafts;
    Library m_library;
    Characters m_characters;

    QString m_status;
    bool m_statusIsError = false;

    QFutureWatcher<Probe> m_probing;
    bool m_probed = false;
    EngineProbe m_probe;
    Gpu m_gpu;
    Hardware::Memory m_memory;

    QString m_gpuJob, m_gpuWhat;
    QVariantList m_characterList, m_paletteList;
    QFileSystemWatcher m_paletteWatcher;
};
