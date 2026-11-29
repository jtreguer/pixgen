#pragma once

// One generation from the checks to the library, shared by the window and
// the commands (docs/technical.md section 3). Adapted from limgen's Batch
// (src/batch.h, MIT, commit 621d9e4). P3 makes still sprites; references
// (P4) and clips (P5) extend it.

#include <QElapsedTimer>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <memory>
#include <optional>

#include "catalogue.h"
#include "finish.h"
#include "hardware.h"
#include "library.h"
#include "motion.h"
#include "pixel/cycle.h"
#include "prompt.h"
#include "sdcppengine.h"

// A LoRA asked for by id, at its catalogue strength unless one is given.
struct LoraChoice {
    QString id;
    std::optional<double> strength;
};

// A pose of a character (P4): its raw image and a template as the two
// references, and the words for the pose.
struct PoseSettings {
    QString character;      // its id, for the sidecar
    QString referenceId;    // the character's raw image in the library
    QString referenceImage; // its file
    // A built-in template by name, or the user's own file: then
    // `templateName` is the file's name and `ownTemplate` is set.
    QString templateName;
    QString templateImage; // a file or a resource path
    bool ownTemplate = false;
    QString direction, pose; // as Pose::spec names them
    QString view, action;    // the words
};

// A clip of a sprite (P5): the video model moves it from a start frame to
// an end frame, both made from the sprite (Motion::startFrame, endFrame).
struct ClipSettings {
    QString sourceId;    // the sprite in the library
    QString sourceImage; // its PNG
    QString direction;   // the way the sprite faces
    Motion::Spec motion; // its words may be the user's own
    int frames = 33;     // 4k + 1
    int pick = 0;        // frames kept for the cycle; 0 for the motion's default
};

struct SpriteSettings {
    QString modelId; // empty: the catalogue's default image model
    QString description;
    // Unset: the LoRAs the catalogue uses by default with the model. Empty:
    // none.
    std::optional<QList<LoraChoice>> loras;
    Prompt::Background background = Prompt::Background::Magenta;
    int count = 4;
    std::optional<quint32> seed; // random when unset; each next image gets one more
    bool previews = false;       // the window shows them; commands do not
    // How the raw images become sprites: size, palette and the rest.
    FinishRecipe recipe;
    // The file a given palette was read from, for the sidecar; empty for
    // colours typed out or an extracted palette.
    QString paletteFile;
    // Set for a pose of a character; then `description` is the character's.
    std::optional<PoseSettings> pose;
    // Set for a clip; then the model is a video model, `recipe` finishes the
    // cycle (its grid is set to the clip's cell), and `count` is 1.
    std::optional<ClipSettings> clip;
};

// Which frames of a clip make its cycle.
struct CycleChoice {
    int start = 0;
    int period = 0; // frames in one loop; 0 detects it, or takes the whole clip when none is found
    int pick = 6;
    bool pingpong = false;
    QString motion; // the atlas tag's name
};

// A cycle made from a clip: the library entry, or the error that kept it
// from being made, and what was found.
struct CycleResult {
    LibraryEntry cycle;
    QString error;
    // What the loop finder found; `found` only when the loop used is its
    // own, not one given by hand.
    Cycle::Result detection;
    int period = 0;
    QList<int> frames;
    double flickerBefore = 0, flicker = 0;
};

struct ClipResult {
    LibraryEntry clip;
    CycleResult cycle;
};

// One image of a job: its raw image, always filed, and the sprite made from
// it, unless the finish failed (then `error` says why, and the raw image can
// be finished again with other settings).
struct SpriteResult {
    LibraryEntry raw;
    LibraryEntry sprite;
    quint32 seed = 0;
    QString error;
    // For a pose: how far the raw image is from the reference (Pose::distance)
    // and whether it is a near-copy of it. -1 and false otherwise.
    double distance = -1;
    bool nearCopy = false;
};

class Job : public QObject {
    Q_OBJECT

public:
    enum class Outcome { Ok, UnknownModel, UnknownLora, UnknownTemplate, NotRunnable, Failed, Cancelled };
    Q_ENUM(Outcome)

    // The sprite size when none is asked for. The models draw 65 to 170
    // pixels at 512x512 (docs/models.md section 5), so 64 keeps most of
    // what they drew while being a size games use.
    static constexpr int defaultSpriteSize = 64;
    // A clip's frames are filed in rows of this many.
    static constexpr int clipColumns = 11;

    Job(const Catalogue &catalogue, const ModelFolders &folders, const Library &library = Library(),
        const QString &engineProgram = SdCppEngine::defaultProgram(), QObject *parent = nullptr);
    ~Job() override;

    // Checks, in this order: the model is a known image model, every LoRA is
    // known and was checked on it, the model's files and the LoRAs' are
    // installed, the engine probe found a usable engine, the GPU has enough
    // free video memory, and the machine enough available RAM. Then builds
    // the engine request and the sidecar. Returns Ok, or the outcome with
    // *message saying what is wrong and what to do.
    // A pose also needs a model that draws from references, and readable
    // reference and template images (else UnknownTemplate).
    Outcome prepare(const SpriteSettings &settings, const EngineProbe &probe, QString *message);
    void start();
    void cancel();
    bool isRunning() const { return m_running; }

    const CatalogueModel *model() const { return m_model; }
    const ModelLevel *level() const { return m_level; }
    const EngineRequest &request() const { return m_request; }
    // The LoRAs of the run, with the strengths used.
    QList<std::pair<const CatalogueLora *, double>> loras() const { return m_loras; }
    // What every sidecar of the job shares: the description, prompt, model,
    // LoRAs, engine and licences (docs/technical.md section 8).
    QJsonObject record() const { return m_record; }
    // How long the job will take on this machine, in seconds, from earlier
    // jobs of the same model and backend; -1 when not known yet.
    double estimate() const;
    // The system memory the level needs and what was available when the job
    // was prepared, in MiB; -1 when unknown.
    int memoryNeeded() const { return m_level ? m_level->minFreeRamMiB : -1; }
    qint64 memoryAvailable() const { return m_memoryAvailable; }

    // Finishes a clip's frames with `recipe` and the temporal hold, finds or
    // takes its loop, keeps `choice.pick` frames of it, and files them as a
    // cycle: one row of sprites with its atlas. pixgen cycle uses it too.
    static CycleResult makeCycle(Library &library, const LibraryEntry &clip, const FinishRecipe &recipe,
                                 const CycleChoice &choice);
    // The frames of a clip entry, in order.
    static QList<QImage> clipFrames(const LibraryEntry &clip, QString *error = nullptr);

    // Finishes a raw image of the library with `recipe` and files the
    // sprite, its sidecar made from the raw image's with the finish, the
    // palette and the grid added. pixgen refinish uses it too. On a failed
    // finish nothing is filed and the result's error says why.
    static SpriteResult finishRaw(Library &library, const LibraryEntry &raw, const FinishRecipe &recipe,
                                  const QString &paletteFile = QString());

signals:
    void stage(EngineStage stage);
    void progress(int image, int step, int steps, double secondsPerStep);
    void sampled(int image);
    void preview(int image, const QString &path);
    void finished(const QList<SpriteResult> &results);
    // A clip job ends with this instead of finished().
    void clipFinished(const ClipResult &result);
    void failed(Job::Outcome outcome, const QString &message);

private:
    void engineProgress(int image, int step, int steps, double secondsPerStep);
    void engineFinished(const QStringList &images);
    void fileClip(const QStringList &frames);
    bool writeFrames();
    void engineFailed(const EngineError &error);
    void recordTiming();
    QString timingKey() const;
    void cleanUp();

    Catalogue m_catalogue;
    ModelFolders m_folders;
    Library m_library;
    std::unique_ptr<SdCppEngine> m_engine;
    const CatalogueModel *m_model = nullptr;
    const ModelLevel *m_level = nullptr;
    QList<std::pair<const CatalogueLora *, double>> m_loras;
    FinishRecipe m_recipe;
    QString m_paletteFile;
    std::optional<PoseSettings> m_pose;
    std::optional<ClipSettings> m_clip;
    QImage m_clipSprite;
    int m_factor = 1;
    qint64 m_memoryAvailable = -1;
    EngineRequest m_request;
    QJsonObject m_record;
    quint32 m_seed = 0;
    QString m_backend;
    Gpu m_gpu;
    bool m_running = false;

    QElapsedTimer m_clock;
    qint64 m_lastSampledMs = -1;
    QList<double> m_stepSeconds;
};
