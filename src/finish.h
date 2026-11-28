#pragma once

#include "pixel/grid.h"
#include "pixel/key.h"
#include "pixel/palette.h"

#include <QImage>
#include <QList>

// The finish: what turns a model's large raw image (or a clip's frames)
// into sprites on a true pixel grid, in one palette, with binary
// transparency (docs/design.md section 6, docs/technical.md section 5).
// Built from the pixel modules; pure like them.
struct FinishRecipe {
    Key::Options key;
    GridFit::Hints grid;
    GridFit::Method method = GridFit::Method::KCentroid;
    double alphaThreshold = 0.5;
    // A fixed palette; empty extracts one of up to `colors` colours from the
    // sprites themselves (all frames together, so they share it).
    QList<QRgb> palette;
    int colors = 32;
    Palette::MapOptions map;
    // The temporal hold between frames (0 turns it off); unused for one image.
    float hold = 0.02f;
};

struct Finished {
    QList<QImage> sprites;     // one per input, in order
    QList<Reduced> reduced;    // the cell colours before palette mapping
    QList<Indexed> indexed;
    Grid grid;
    QList<Key::Result> keys;   // one per input
    QList<QRgb> palette;
    bool paletteExtracted = false;
    double flickerBefore = 0;  // before the hold, frames only
    double flicker = 0;        // after it
    QString error;             // empty on success

    bool ok() const { return error.isEmpty(); }
};

// Every input must have the same size: frames of one clip, or a single
// raw image.
Finished finish(const QList<QImage> &inputs, const FinishRecipe &recipe);
