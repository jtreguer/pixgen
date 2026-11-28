#pragma once

#include "oklab.h"

#include <QList>

// Finding one loop of motion in a clip and picking frames from it
// (docs/technical.md section 5, step 6). Pure: no I/O.
//
// A video model makes 33 frames; a game wants 4 to 8 that loop. In P0's walk
// the pose came back every 16 frames (one full stride, two steps), with a
// weaker return at 8 (the other leg forward). Taking the clearest return
// keeps both steps in the cycle.
namespace Cycle {

// How different two sprites of the same size look: the mean OKLab distance
// over pixels opaque in either; a pixel opaque in only one counts as 0.5.
double difference(const Reduced &a, const Reduced &b);

struct Result {
    int period = 0;      // frames in one loop; the whole clip when no loop was found
    bool found = false;  // whether a clear return was found
    double score = 0;    // 0 to 1: how much more alike frames one period apart are than the least alike
    QList<double> byLag; // the mean difference at each lag, from lag 1
};

// The clearest return in a clip: the lag (at least minPeriod) at which
// frames are most alike, among the lags where the difference reaches a
// local low well below the largest difference before it. Lags are only
// considered while a quarter of the clip or more can be compared.
Result detect(const QList<Reduced> &frames, int minPeriod = 2);

// `count` frame numbers spread evenly over one period from `start`, which
// is moved back if the period would run past the end of the clip.
QList<int> pick(int frameCount, int period, int count, int start = 0);

} // namespace Cycle
