#include "cycle.h"

#include <algorithm>
#include <cmath>

namespace Cycle {

double difference(const Reduced &a, const Reduced &b) {
    if (a.width != b.width || a.height != b.height)
        return 1.0;
    double sum = 0;
    qint64 counted = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (!a.opaque[i] && !b.opaque[i])
            continue;
        ++counted;
        sum += a.opaque[i] && b.opaque[i] ? Oklab::distance(a.colors[i], b.colors[i]) : 0.5;
    }
    return counted ? sum / counted : 0.0;
}

Result detect(const QList<Reduced> &frames, int minPeriod) {
    Result result;
    const int n = int(frames.size());
    result.period = n;
    if (n < 3)
        return result;
    const int minPairs = std::max(2, (n + 3) / 4);
    for (int lag = 1; lag < n && n - lag >= minPairs; ++lag) {
        double sum = 0;
        for (int t = 0; t + lag < n; ++t)
            sum += difference(frames[t], frames[t + lag]);
        result.byLag.append(sum / (n - lag));
    }
    const QList<double> &d = result.byLag; // d[lag - 1]
    double highest = 0, bestValue = 0;
    int best = 0;
    double highestBefore = 0;
    for (int lag = 1; lag <= d.size(); ++lag) {
        const double value = d[lag - 1];
        highest = std::max(highest, value);
        if (lag >= std::max(2, minPeriod)) {
            const bool lowerThanBefore = value < d[lag - 2];
            const bool notHigherAfter = lag == d.size() || value <= d[lag];
            // A real return: clearly below the largest difference seen at
            // shorter lags, not a ripple of noise.
            if (lowerThanBefore && notHigherAfter && value <= 0.75 * highestBefore &&
                (best == 0 || value < bestValue - 1e-12)) {
                best = lag;
                bestValue = value;
            }
        }
        highestBefore = std::max(highestBefore, value);
    }
    if (best > 0) {
        result.period = best;
        result.found = true;
        result.score = highest > 0 ? 1.0 - bestValue / highest : 0.0;
    }
    return result;
}

QList<int> pick(int frameCount, int period, int count, int start) {
    QList<int> out;
    if (frameCount <= 0 || count <= 0)
        return out;
    period = std::clamp(period, 1, frameCount);
    start = std::clamp(start, 0, frameCount - period);
    count = std::min(count, period);
    for (int i = 0; i < count; ++i) {
        const int frame = start + int(std::floor(double(i) * period / count + 1e-9));
        if (out.isEmpty() || out.last() != frame)
            out.append(frame);
    }
    return out;
}

} // namespace Cycle
