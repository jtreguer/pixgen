#pragma once

#include "oklab.h"

#include <QList>

// Finds the pixel grid an AI image was drawn on and reduces the image to one
// colour per cell (docs/technical.md section 5, step 2). Pure: no I/O.
//
// The models draw "pixels" as blocks that are even only locally: 3 to 7
// source pixels at 512x512 depending on model and LoRA, with soft edges and
// a phase that drifts across the image (P1, docs/models.md section 5). The
// cell size is therefore a real number found from how edges repeat along
// rows and columns, and the reduction takes each cell's dominant colour
// rather than its average, so outlines stay dark instead of blurring.
struct Grid {
    double period = 1;               // cell width in source pixels
    double periodY = 1;              // cell height; differs only for a size whose shape is not the image's
    double offsetX = 0, offsetY = 0; // where the first cell starts, within (-cell/2, cell/2]
    int columns = 0, rows = 0;       // cells in the result
    bool detected = false;           // the cell size was found, not given
    // For a detected size, 0 to 1: how far the edges' repeat at this size
    // stands out. Clean upscaled pixel art scores near 1; model output 0.1
    // to 0.8; under about 0.1 the size is a guess.
    double confidence = 0;

    bool isValid() const { return columns > 0 && rows > 0 && period > 0 && periodY > 0; }
};

namespace GridFit {

struct Hints {
    // A known cell size; 0 detects it.
    double period = 0;
    // A known result size (the cell size is then width / columns and
    // height / rows); 0 to leave it to the cell size.
    int columns = 0, rows = 0;
    // A known size for the longer side, with square cells: the other side
    // follows the image's shape. Used when columns and rows are 0.
    int longest = 0;
    // The range searched when detecting.
    double minPeriod = 3, maxPeriod = 0; // 0: a quarter of the shorter side, from 3 to 64
};

// Detects the grid from one image or several frames of one clip, which then
// share it (a grid that moves between frames would make them flicker).
// Masks may be empty (everything counts) or one per image.
Grid detect(const QList<const LabImage *> &images, const QList<const Mask *> &masks, const Hints &hints = {});
Grid detect(const LabImage &image, const Mask &mask, const Hints &hints = {});

enum class Method {
    KCentroid, // the larger of two colour clusters in the cell (Astropulse's K-Centroid)
    Dominant,  // the most common colour in the cell, after merging near-equal ones
    Mean,      // the plain average: soft, for comparison
    Centre,    // the sprite pixel nearest the cell's centre: for clean art
};

// One colour per cell. A cell is opaque when at least `alphaThreshold` of
// its pixels are sprite.
Reduced reduce(const LabImage &image, const Mask &mask, const Grid &grid, Method method = Method::KCentroid,
               double alphaThreshold = 0.5);

// The colour a list of pixels reduces to by `method`, for tests and reuse.
Lab cellColour(const std::vector<Lab> &pixels, Method method);

} // namespace GridFit
