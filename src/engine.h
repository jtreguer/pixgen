#pragma once

// Taken from limgen (src/engine.h, MIT, commit 621d9e4) and extended for
// pixgen: reference images, LoRAs, and video (docs/technical.md section 4).

#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

// A LoRA for one run: a file in the request's LoRA folder, named without
// its .safetensors extension, at a strength.
struct LoraUse {
    QString name;
    double strength = 1.0;
    // Wan 2.2 A14B: the LoRA goes to the high-noise expert instead of the
    // low-noise one. A LoRA for both experts is two uses, one each.
    bool highNoise = false;
};

// One run of the engine, everything already decided.
struct EngineRequest {
    enum class Mode {
        Image, // a batch of images: text to image, or editing from reference images
        Video, // one clip of frames from a start image
    };
    Mode mode = Mode::Image;
    // sd-cli role to path: "diffusion-model", "high-noise-diffusion-model",
    // "llm", "t5xxl", "vae", "tae", "model". Each maps to the option of the
    // same name (SdCppEngine::arguments).
    QMap<QString, QString> files;
    QString prompt;
    QString negative; // passed only to models that use guidance (cfg above 1)
    int width = 0, height = 0;
    int steps = 0;
    double cfg = 1.0;
    QString sampler;
    quint32 seed = 0; // the first image's; each next one gets seed + 1
    int count = 1;    // images in a batch; a clip is one
    QString outputDirectory; // images land here as image-0.png ...; frames as frame-000.png ...
    bool previews = false;   // needs files["tae"]; previews land in outputDirectory/preview/
    int previewInterval = 2;
    bool vaeTiling = false;      // decode (and encode) in tiles, for less video memory
    bool temporalTiling = false; // video: decode the frames in groups too

    // Reference images for an edit (klein): the character, a pose
    // template. With increaseRefIndex the model can tell them apart
    // ("image 1", "image 2").
    QStringList references;
    bool increaseRefIndex = false;

    // LoRAs, from loraDirectory, added to the prompt as tags.
    QString loraDirectory;
    QList<LoraUse> loras;

    // Image to image (a re-draw), or a video's start frame.
    QString initImage;
    double strength = 0.5; // image to image only

    // Video only.
    int frames = 33;     // 4k + 1: Wan works on groups of four frames after the first
    QString endImage;    // the last frame; the start image again for a loop
    int highNoiseSteps = 0;
    double highNoiseCfg = 1.0;
    QString highNoiseSampler;
    double flowShift = 0; // 0: the engine's default

    // How many sampling steps the engine runs. Image to image skips the
    // first ones: the pinned release runs (int)(steps x strength) + 1, with
    // that product in single precision (limgen's L0).
    int samplingSteps() const {
        return mode == Mode::Image && !initImage.isEmpty() ? int(float(steps) * float(strength)) + 1 : steps;
    }
};

struct EngineError {
    enum Kind {
        None,
        EngineMissing,    // no engine program where it should be
        WrongVersion,     // not the engine release pixgen was built for
        NoGpu,            // the engine sees no GPU
        OutOfMemory,      // ran out of video memory, also after a retry
        MissingFile,      // a model, LoRA or reference file could not be opened
        UnsupportedModel, // a file is not a model the engine knows
        LoraIncomplete,   // a LoRA loaded, but only some of its tensors were applied
        Failed,           // anything else the engine reported
        Cancelled,
    };
    Kind kind = None;
    QString message; // for the user, one sentence
    QString detail;  // the engine's own words, for the curious and for bug reports
};
Q_DECLARE_METATYPE(EngineError)

// The stages of a run, as the engine's output announces them. A video run
// goes through all of them; an image run only through Sampling and Saving.
enum class EngineStage {
    Loading,
    Encoding,  // the start and end frames into the video model's latent space
    HighNoise, // sampling with the high-noise expert (Wan 2.2 A14B)
    Sampling,  // sampling (with the low-noise expert, for a video)
    Decoding,  // latents back to pixels
    Saving,
};

// The program that runs a model. The first engine is stable-diffusion.cpp's
// sd-cli; this interface leaves room for a second.
class Engine : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    virtual void start(const EngineRequest &request) = 0;
    virtual void cancel() = 0;
    virtual bool isRunning() const = 0;

signals:
    void stage(EngineStage stage);
    // A step of the current stage: a sampling step, or a tile while encoding
    // or decoding. `image` is the image of a batch (0 for a video).
    void progress(int image, int step, int steps, double secondsPerStep);
    void sampled(int image);
    // A preview of `image` that is complete on disk.
    void preview(int image, const QString &path);
    // The images in batch order, or the frames in clip order, all checked to
    // exist at the requested size.
    void finished(const QStringList &outputs);
    void failed(const EngineError &error);
};
