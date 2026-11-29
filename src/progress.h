#pragma once

// Taken from limgen (src/progress.h, MIT, commit 621d9e4) and extended for
// pixgen's video runs and LoRA checks.

#include "engine.h"

#include <QByteArray>
#include <QList>
#include <QString>

// What sd-cli's output says about a run, one event per fact.
struct ProgressEvent {
    enum Kind {
        Stage,       // a new stage began: `stage`
        Step,        // a step of `stage` finished: a sampling step, or a VAE tile
        Sampled,     // `image` finished sampling
        Decoded,     // `image` was decoded to pixels
        Saved,       // `image` (or frame) was written to `text`
        LoraApplied, // `step` of `steps` tensors of the LoRA file `text` were applied
        Error,       // an "[E]" line; `text` holds it
    };
    Kind kind = Step;
    EngineStage stage = EngineStage::Loading;
    int image = 0; // 0-based index in the batch, or the frame for Saved
    int step = 0, steps = 0;
    double secondsPerStep = 0;
    QString text;
};

// Turns sd-cli's output into events, fed in whatever chunks the process
// delivers. Pure: it keeps only the unfinished last line between calls.
//
// Progress is redrawn on one terminal line with carriage returns and an
// erase-line sequence, and the same printer counts VAE tiles and file
// loading. An image batch samples every image before it decodes any. A
// video run's encode tiles, high-noise steps, low-noise steps and decode
// tiles all print in the same format, often with the same total, so the
// parser follows the stage lines the engine prints at [I] level, which
// appear without -v: "IMG2VID", "generate_video", "sampling(high noise)
// completed", "sampling completed", "decode_first_stage completed".
class ProgressParser {
public:
    // Images: `images` in the batch, `steps` sampling steps each (0 counts
    // whatever a line's total says). Video: one clip, with `highNoiseSteps`
    // on the high-noise expert first (0 when there is no such expert).
    static ProgressParser forImages(int images, int steps) { return ProgressParser(images, steps, false, 0); }
    static ProgressParser forVideo(int steps, int highNoiseSteps) { return ProgressParser(1, steps, true, highNoiseSteps); }

    QList<ProgressEvent> feed(const QByteArray &chunk);
    // Parses whatever is left once the process has ended.
    QList<ProgressEvent> finish();

    int sampled() const { return m_sampled; }
    // The sampling steps per image: as constructed, or as an image-to-image
    // run announced them.
    int steps() const { return m_steps; }
    EngineStage stage() const { return m_stage; }

private:
    ProgressParser(int images, int steps, bool video, int highNoiseSteps)
        : m_images(images), m_steps(steps), m_video(video), m_highNoiseSteps(highNoiseSteps) {}
    void parseLine(const QString &line, QList<ProgressEvent> &events);
    void enter(EngineStage stage, QList<ProgressEvent> &events);

    int m_images, m_steps;
    bool m_video;
    int m_highNoiseSteps;
    int m_sampled = 0;
    EngineStage m_stage = EngineStage::Loading;
    // Image to image encodes its source between the t_enc line and
    // "encode_first_stage completed"; with tiling, that prints tile lines
    // in the same format as steps, which are not steps.
    bool m_encoding = false;
    // Image runs count steps only between "generating image: k/N" and its
    // "sampling completed": an edit encodes its reference images before
    // that, and with tiling a 512x512 reference is 4 tiles, the same total
    // as klein's 4 steps.
    bool m_generating = false;
    QByteArray m_pending;
};
