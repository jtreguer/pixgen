#include "temporal.h"

#include "palette.h"

namespace Temporal {

void hold(QList<Indexed> &frames, const QList<Reduced> &measured, const QList<QRgb> &palette, float threshold) {
    const std::vector<Lab> lab = Palette::toLab(palette);
    for (int f = 1; f < frames.size() && f < measured.size(); ++f) {
        const Indexed &previous = frames[f - 1];
        Indexed &current = frames[f];
        const Reduced &colours = measured[f];
        if (previous.width != current.width || previous.height != current.height ||
            colours.width != current.width || colours.height != current.height)
            continue;
        for (size_t i = 0; i < current.index.size(); ++i) {
            const int was = previous.index[i], now = current.index[i];
            if (was < 0 || now < 0 || was == now || was >= int(lab.size()) || now >= int(lab.size()))
                continue;
            const Lab &c = colours.colors[i];
            if (Oklab::distance(c, lab[was]) <= Oklab::distance(c, lab[now]) + threshold)
                current.index[i] = was;
        }
    }
}

double flicker(const QList<Indexed> &frames) {
    qint64 counted = 0, flickering = 0;
    for (int f = 1; f + 1 < frames.size(); ++f) {
        const Indexed &a = frames[f - 1], &b = frames[f], &c = frames[f + 1];
        if (a.index.size() != b.index.size() || b.index.size() != c.index.size())
            continue;
        for (size_t i = 0; i < b.index.size(); ++i) {
            if (a.index[i] < 0 || b.index[i] < 0 || c.index[i] < 0)
                continue;
            ++counted;
            flickering += a.index[i] == c.index[i] && a.index[i] != b.index[i];
        }
    }
    return counted ? double(flickering) / counted : 0.0;
}

} // namespace Temporal
