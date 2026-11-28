#pragma once

#include "oklab.h"

// Separates a sprite from the flat background colour it was drawn on
// (docs/technical.md section 5, step 1). Pure: no I/O.
//
// Models drift from the key colour asked for: gradients, vignettes, a soft
// shadow under the figure, magenta turning crimson. A fixed colour match
// fails on all of these, so background is found by hue, from the border
// inwards, with the tolerance taken from how much the border itself varies.
// Only what is connected to the border is removed by hue; an enclosed area
// is removed only when it is very close to the key colour itself, so pink
// clothing survives a magenta key.
namespace Key {

struct Options {
    enum class Mode {
        Auto,   // the image's own alpha when it has any, otherwise the border's colour
        Colour, // the given colour
        None,   // everything is sprite (or the image's own alpha)
    };
    Mode mode = Mode::Auto;
    QRgb colour = 0;
    // Enclosed areas of the key colour at least this large (in source
    // pixels) are background too: the gap between an arm and the body.
    int minHole = 16;
    // How many times anti-aliased edge pixels (a blend of the key and the
    // sprite) are peeled off. Video frames have wider blends than stills.
    int fringePasses = 2;
};

struct Result {
    Mask foreground;      // 1 for sprite, 0 for background, per source pixel
    bool usedAlpha = false;
    bool keyed = false;   // a key colour was removed
    QRgb colour = 0;      // the key colour used
    float hueTolerance = 0; // degrees; 0 when the key has too little colour for hue to mean anything
    float distanceTolerance = 0;
    double backgroundShare = 0; // share of pixels removed
};

Result apply(const LabImage &image, const Options &options = {});

// The key colour an image was most likely drawn on: the median of its
// border pixels, channel by channel, in OKLab.
Lab borderColour(const LabImage &image);

} // namespace Key
