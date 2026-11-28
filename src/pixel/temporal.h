#pragma once

#include "oklab.h"

#include <QList>

// Keeping an animation's colours steady from frame to frame
// (docs/technical.md section 5, step 5). Pure: no I/O.
//
// A pixel whose measured colour sits near the boundary between two palette
// colours flips between them as the video model's noise moves it a little,
// and the sprite shimmers. The hold keeps the colour the pixel had in the
// previous frame for as long as that colour is nearly as good a match as the
// nearest one.
namespace Temporal {

// `frames` are mapped to `palette`; `measured` holds the colours they were
// mapped from, frame for frame. A pixel keeps its previous palette colour
// while that colour is at most `threshold` (OKLab) further from the measured
// colour than the nearest palette colour is. Changes frames in place.
void hold(QList<Indexed> &frames, const QList<Reduced> &measured, const QList<QRgb> &palette, float threshold = 0.02f);

// The share of pixels that go A -> B -> A over three neighbouring frames,
// among pixels opaque in all three: 0 for a steady animation.
double flicker(const QList<Indexed> &frames);

} // namespace Temporal
