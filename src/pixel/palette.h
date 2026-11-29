#pragma once

#include "oklab.h"

#include <QList>
#include <QString>
#include <QStringList>

// Palettes for sprites (docs/technical.md section 5, steps 3 and 4): reading
// and writing palette files, extracting a palette from sprites, and mapping
// every pixel to it. Pure: parsing takes text and writing returns text.
namespace Palette {

constexpr int maxColors = 256;

// Reads a palette from the text of a file or from a list typed on the
// command line. Accepted:
//   - GIMP .gpl: "GIMP Palette", then "R G B name" lines;
//   - .hex (Lospec) and paint.net .txt: one "rrggbb" or "aarrggbb" per line,
//     with or without "#"; comments after ";" or "//", and lines that start
//     with "#" and no colour;
//   - a list: "#1a1b26,#ff9e64 #c0caf5".
// Duplicates are dropped, order is kept. On failure returns an empty list
// and says why in *error.
QList<QRgb> parse(const QString &text, QString *error = nullptr);

QString toGpl(const QList<QRgb> &colors, const QString &name);
QString toHex(const QList<QRgb> &colors);
QString hexName(QRgb color); // "#rrggbb"
QStringList hexNames(const QList<QRgb> &colors);

// Up to `count` colours that best represent `colors` (each with a weight,
// usually how many pixels have it), by k-means in OKLab. Every colour
// returned is one of the inputs: the member nearest to its cluster's centre,
// so a palette keeps the image's own colours instead of averages of them.
// Deterministic. Sorted from dark to light.
QList<QRgb> extract(const std::vector<Lab> &colors, const std::vector<double> &weights, int count);
// The opaque pixels of sprites, each counted once per pixel.
QList<QRgb> extract(const QList<const Reduced *> &sprites, int count);

enum class Dither {
    None,
    Bayer2, // 2x2 ordered
    Bayer4, // 4x4 ordered
};

struct MapOptions {
    Dither dither = Dither::None;
    // Only colours this close (OKLab) are mixed by dithering; further apart
    // the pattern reads as noise rather than as an in-between shade.
    float ditherSpread = 0.15f;
};

int nearest(const Lab &color, const std::vector<Lab> &palette);
Indexed map(const Reduced &sprite, const QList<QRgb> &palette, const MapOptions &options = {});

std::vector<Lab> toLab(const QList<QRgb> &palette);

} // namespace Palette
