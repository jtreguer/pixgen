#pragma once

#include "pixel/grid.h"
#include "pixel/key.h"
#include "pixel/palette.h"

#include <QImage>
#include <QJsonObject>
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

// The recipe as a sprite's sidecar stores it, so the same finish can be
// applied again (pixgen refinish) or changed one setting at a time:
//   {"key": {"mode": "auto"|"none"|"colour", "colour": "#rrggbb"},
//    "grid": {} (detected) | {"cell": 4.5} | {"longest": 64} | {"size": [w, h]},
//    "method": "kcentroid", "alpha": 0.5, "palette": ["#rrggbb", ...] or null,
//    "colors": 32, "dither": "none", "hold": 0.02}
// The key's hole size and fringe passes are not stored: they are fixed.
QJsonObject recipeToJson(const FinishRecipe &recipe);
// Fields left out keep the recipe's current values. Returns false, with
// *error saying which field is wrong, for a value it cannot take.
bool recipeFromJson(const QJsonObject &json, FinishRecipe *recipe, QString *error = nullptr);

// "kcentroid", "dominant", "mean", "centre"; "center" is read as "centre".
QString methodId(GridFit::Method method);
bool methodFromId(const QString &id, GridFit::Method *method);
// "none", "bayer2", "bayer4".
QString ditherId(Palette::Dither dither);
bool ditherFromId(const QString &id, Palette::Dither *dither);

// The grid and the key as sidecars and --json report them: the cell size
// (one number, or two when cells are not square), the offset, the size in
// cells, whether it was detected and how surely; the key's mode, colour,
// hue tolerance and the share of pixels removed. Rounded to two places.
QJsonObject gridToJson(const Grid &grid);
QJsonObject keyToJson(const Key::Result &key);
