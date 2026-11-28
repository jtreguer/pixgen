#include "grid.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace GridFit {

namespace {

// Colour change across each boundary between neighbouring source pixels:
// profile[x] is the change between pixel x-1 and pixel x, summed down the
// column (and the same for rows). Pairs that are both background carry no
// information about the sprite's grid and are left out.
struct Profiles {
    std::vector<double> x, y;
};

void addProfiles(const LabImage &image, const Mask *mask, Profiles &p) {
    const int w = image.width, h = image.height;
    if (int(p.x.size()) < w)
        p.x.resize(w, 0);
    if (int(p.y.size()) < h)
        p.y.resize(h, 0);
    auto fg = [&](size_t i) { return !mask || mask->empty() || (*mask)[i]; };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const size_t i = size_t(y) * w + x;
            if (x > 0 && (fg(i) || fg(i - 1)))
                p.x[x] += Oklab::distance(image.pixels[i], image.pixels[i - 1]);
            if (y > 0 && (fg(i) || fg(i - w)))
                p.y[y] += Oklab::distance(image.pixels[i], image.pixels[i - w]);
        }
}

// The edge index a grid line at `position` falls on: pixels are assigned to
// cells by their centres, so the line between pixel k-1 and pixel k is the
// one at a position in (k - 0.5, k + 0.5].
int edgeIndex(double position) { return int(std::ceil(position - 0.5 - 1e-9)); }

struct Axis {
    const std::vector<double> &profile;
    int lo = 1, hi = 0; // the edge indices where the profile has anything
    double mean = 0;

    explicit Axis(const std::vector<double> &p) : profile(p) {
        lo = int(p.size());
        hi = 0;
        for (int i = 1; i < int(p.size()); ++i)
            if (p[i] > 0) {
                lo = std::min(lo, i);
                hi = std::max(hi, i);
            }
        if (hi >= lo) {
            double sum = 0;
            for (int i = lo; i <= hi; ++i)
                sum += p[i];
            mean = sum / (hi - lo + 1);
        }
    }
    bool empty() const { return hi < lo || mean <= 0; }

    // The mean edge strength on lines period apart starting at phase,
    // divided by the mean everywhere: 1 for lines placed at random, up to
    // `period` when every edge is on a line.
    double comb(double period, double phase) const {
        double sum = 0;
        int count = 0;
        // The first line at or after lo.
        double start = phase + std::ceil((lo - 0.5 - phase) / period) * period;
        for (double b = start; edgeIndex(b) <= hi; b += period) {
            const int k = edgeIndex(b);
            if (k >= lo) {
                sum += profile[k];
                ++count;
            }
        }
        return count ? sum / count / mean : 0;
    }

    // The best phase for a period, in [0, period).
    std::pair<double, double> bestPhase(double period) const {
        const double step = std::min(0.25, period / 16);
        double best = -1, bestPhase = 0;
        for (double phase = 0; phase < period; phase += step) {
            const double s = comb(period, phase);
            if (s > best + 1e-12) {
                best = s;
                bestPhase = phase;
            }
        }
        return {best, bestPhase};
    }
};

struct Detected {
    double period = 1;
    double confidence = 0;
};

// The cell size, from how edge strength repeats along each row and column.
//
// Model output is pixel art only locally: blocks are even within a patch,
// but their phase drifts across the image, so edges summed down whole
// columns cancel out (P1 found no period at all that way). The
// autocorrelation of each line's edge signal does not depend on phase: it
// peaks at the block size wherever blocks are even. Averaged over every row
// and column, the first clear peak after lag 1 is the cell size (lag 1 is
// always high, from soft block edges). Later peaks are its multiples.
// The share of the sprite's colour variance that 2x2 cells keep, for the
// best of their four phases. An enlarged image keeps nearly all of it (0.9
// and more for P0's model output), since most 2x2 squares fall inside one
// block; art at one pixel per cell keeps far less (0.6 to 0.7 for pixgen's
// own finished sprites), since neighbouring pixels differ.
double explainedByPairs(const LabImage &image, const Mask *mask) {
    const int w = image.width, h = image.height;
    auto fg = [&](size_t i) { return !mask || mask->empty() || (*mask)[i]; };
    double best = 0;
    for (int py = 0; py < 2; ++py)
        for (int px = 0; px < 2; ++px) {
            double within = 0, sum[3] = {0, 0, 0}, squares = 0;
            qint64 n = 0;
            for (int cy = py; cy + 1 < h; cy += 2)
                for (int cx = px; cx + 1 < w; cx += 2) {
                    double s[3] = {0, 0, 0}, sq = 0;
                    int k = 0;
                    for (int dy = 0; dy < 2; ++dy)
                        for (int dx = 0; dx < 2; ++dx) {
                            const size_t i = size_t(cy + dy) * w + cx + dx;
                            if (!fg(i))
                                continue;
                            const Lab &c = image.pixels[i];
                            s[0] += c.L;
                            s[1] += c.a;
                            s[2] += c.b;
                            sq += c.L * c.L + c.a * c.a + c.b * c.b;
                            ++k;
                        }
                    if (!k)
                        continue;
                    within += sq - (s[0] * s[0] + s[1] * s[1] + s[2] * s[2]) / k;
                    for (int j = 0; j < 3; ++j)
                        sum[j] += s[j];
                    squares += sq;
                    n += k;
                }
            if (n < 2)
                continue;
            const double total = squares - (sum[0] * sum[0] + sum[1] * sum[1] + sum[2] * sum[2]) / n;
            best = std::max(best, total > 0 ? 1.0 - within / total : 1.0);
        }
    return best;
}

Detected detectPeriod(const QList<const LabImage *> &images, const QList<const Mask *> &masks, const Hints &hints) {
    Detected out;
    const int w = images.first()->width, h = images.first()->height;
    // Art that is already one pixel per cell has no grid to find, and its
    // autocorrelation only has small bumps that could be taken for one.
    // Judged over the same frames as the autocorrelation below, so one odd
    // frame does not decide for a whole clip.
    const int step = std::max(1, int(images.size()) / 8);
    {
        double explained = 0;
        int counted = 0;
        for (int f = 0; f < images.size(); f += step)
            if (images[f]->width == w && images[f]->height == h) {
                explained += explainedByPairs(*images[f], f < masks.size() ? masks[f] : nullptr);
                ++counted;
            }
        if (!counted || explained / counted < 0.8)
            return out;
    }
    const int maxLag = std::clamp(int(hints.maxPeriod > 0 ? std::ceil(hints.maxPeriod) + 1 : std::min(w, h) / 4), 3, 64);
    std::vector<double> acc(maxLag + 2, 0);
    std::vector<double> g;
    // A clip's frames share a grid; a few spread over the clip are enough.
    for (int f = 0; f < images.size(); f += step) {
        const LabImage &image = *images[f];
        if (image.width != w || image.height != h)
            continue;
        const Mask *mask = f < masks.size() ? masks[f] : nullptr;
        auto fg = [&](size_t i) { return !mask || mask->empty() || (*mask)[i]; };
        auto line = [&](size_t first, size_t stride, int length) {
            g.assign(length, 0);
            bool any = false;
            for (int k = 1; k < length; ++k) {
                const size_t i = first + k * stride, j = i - stride;
                if (fg(i) || fg(j)) {
                    g[k] = Oklab::distance(image.pixels[i], image.pixels[j]);
                    any = true;
                }
            }
            if (!any)
                return;
            double mean = 0;
            for (double v : g)
                mean += v;
            mean /= length;
            for (double &v : g)
                v -= mean;
            for (int lag = 0; lag <= maxLag + 1 && lag < length; ++lag) {
                double s = 0;
                for (int k = 0; k + lag < length; ++k)
                    s += g[k] * g[k + lag];
                acc[lag] += s;
            }
        };
        for (int y = 0; y < h; ++y)
            line(size_t(y) * w, 1, w);
        for (int x = 0; x < w; ++x)
            line(size_t(x), size_t(w), h);
    }
    if (acc[0] <= 0)
        return out;
    std::vector<double> a(acc.size());
    for (size_t lag = 0; lag < acc.size(); ++lag)
        a[lag] = acc[lag] / acc[0];

    const int minLag = std::max(2, int(std::floor(hints.minPeriod)));
    // Noise makes small bumps everywhere; the cell size's peak is among the
    // highest, and its multiples come after it.
    double highest = a[minLag];
    for (int lag = minLag; lag <= maxLag; ++lag)
        highest = std::max(highest, a[lag]);
    double lowest = a[std::max(1, minLag - 1)];
    for (int lag = minLag; lag <= maxLag; ++lag) {
        lowest = std::min(lowest, a[lag - 1]);
        const bool peak = a[lag] > a[lag - 1] && a[lag] >= a[lag + 1];
        // A clear peak rises above the dip before it and reaches most of the
        // way to the highest one.
        if (!peak || a[lag] - lowest < 0.01 || a[lag] - lowest < 0.6 * (highest - lowest))
            continue;
        // Between whole lags, by fitting a parabola through the peak and its
        // neighbours.
        const double left = a[lag - 1], mid = a[lag], right = a[lag + 1];
        const double curve = left - 2 * mid + right;
        const double shift = curve < 0 ? std::clamp(0.5 * (left - right) / curve, -0.5, 0.5) : 0.0;
        out.period = lag + shift;
        out.confidence = std::clamp((mid - lowest) / mid, 0.0, 1.0);
        return out;
    }
    return out; // no grid: the image is already one pixel per cell
}

double normalisedOffset(double phase, double period) {
    phase = std::fmod(phase, period);
    if (phase < 0)
        phase += period;
    return phase > period / 2 ? phase - period : phase;
}

} // namespace

Grid detect(const LabImage &image, const Mask &mask, const Hints &hints) {
    return detect(QList<const LabImage *>{&image}, QList<const Mask *>{&mask}, hints);
}

Grid detect(const QList<const LabImage *> &images, const QList<const Mask *> &masks, const Hints &hints) {
    Grid grid;
    if (images.isEmpty() || images.first()->isEmpty())
        return grid;
    const int w = images.first()->width, h = images.first()->height;
    Profiles profiles;
    for (int i = 0; i < images.size(); ++i)
        if (images[i]->width == w && images[i]->height == h)
            addProfiles(*images[i], i < masks.size() ? masks[i] : nullptr, profiles);
    const Axis ax(profiles.x), ay(profiles.y);

    // The cell size: given, from the size asked for, or detected.
    double periodX = 0, periodY = 0;
    if (hints.columns > 0 || hints.rows > 0) {
        periodX = hints.columns > 0 ? double(w) / hints.columns : double(h) / hints.rows;
        periodY = hints.rows > 0 ? double(h) / hints.rows : periodX;
    } else if (hints.longest > 0) {
        periodX = periodY = double(std::max(w, h)) / hints.longest;
    } else if (hints.period > 0) {
        periodX = periodY = hints.period;
    } else {
        const Detected found = detectPeriod(images, masks, hints);
        grid.detected = true;
        grid.confidence = found.confidence;
        periodX = periodY = found.period;
    }

    // Where the cells start. Model output drifts, so no single phase fits
    // everywhere; the one that puts the most edge strength on grid lines
    // fits best on average.
    const double phaseX = ax.empty() || periodX <= 1 ? 0 : ax.bestPhase(periodX).second;
    const double phaseY = ay.empty() || periodY <= 1 ? 0 : ay.bestPhase(periodY).second;
    grid.period = periodX;
    grid.periodY = periodY;
    grid.offsetX = periodX > 1 ? normalisedOffset(phaseX, periodX) : 0;
    grid.offsetY = periodY > 1 ? normalisedOffset(phaseY, periodY) : 0;
    grid.columns = hints.columns > 0 ? hints.columns : std::max(1, int(std::lround(w / periodX)));
    grid.rows = hints.rows > 0 ? hints.rows : std::max(1, int(std::lround(h / periodY)));
    return grid;
}

Lab cellColour(const std::vector<Lab> &pixels, Method method) {
    if (pixels.empty())
        return {};
    auto mean = [](const std::vector<Lab> &px) {
        double L = 0, a = 0, b = 0;
        for (const Lab &c : px) {
            L += c.L;
            a += c.a;
            b += c.b;
        }
        const double n = px.size();
        return Lab{float(L / n), float(a / n), float(b / n)};
    };
    switch (method) {
    case Method::Mean:
        return mean(pixels);
    case Method::Centre:
        return pixels[pixels.size() / 2];
    case Method::Dominant: {
        // Near-equal colours are merged into bins about 0.04 wide, then the
        // fullest bin's average is the cell's colour.
        std::map<std::tuple<int, int, int>, std::vector<Lab>> bins;
        for (const Lab &c : pixels)
            bins[{int(std::lround(c.L * 25)), int(std::lround(c.a * 25)), int(std::lround(c.b * 25))}].push_back(c);
        const std::vector<Lab> *fullest = nullptr;
        for (const auto &[key, members] : bins)
            if (!fullest || members.size() > fullest->size())
                fullest = &members;
        return mean(*fullest);
    }
    case Method::KCentroid:
        break;
    }
    if (pixels.size() < 3)
        return mean(pixels);
    // Two clusters, started from the darkest and the lightest pixel so the
    // result does not depend on pixel order.
    Lab c[2] = {pixels.front(), pixels.front()};
    for (const Lab &p : pixels) {
        if (p.L < c[0].L)
            c[0] = p;
        if (p.L > c[1].L)
            c[1] = p;
    }
    if (Oklab::distanceSquared(c[0], c[1]) < 1e-8)
        return mean(pixels);
    std::vector<int> assign(pixels.size());
    size_t count[2] = {0, 0};
    for (int iteration = 0; iteration < 8; ++iteration) {
        double sum[2][3] = {{0, 0, 0}, {0, 0, 0}};
        count[0] = count[1] = 0;
        for (size_t i = 0; i < pixels.size(); ++i) {
            const int k = Oklab::distanceSquared(pixels[i], c[0]) <= Oklab::distanceSquared(pixels[i], c[1]) ? 0 : 1;
            assign[i] = k;
            ++count[k];
            sum[k][0] += pixels[i].L;
            sum[k][1] += pixels[i].a;
            sum[k][2] += pixels[i].b;
        }
        for (int k = 0; k < 2; ++k)
            if (count[k])
                c[k] = {float(sum[k][0] / count[k]), float(sum[k][1] / count[k]), float(sum[k][2] / count[k])};
    }
    // A tie goes to the darker cluster: outlines are dark, and losing them
    // costs a sprite more than losing a highlight.
    return count[1] > count[0] ? c[1] : c[0];
}

Reduced reduce(const LabImage &image, const Mask &mask, const Grid &grid, Method method, double alphaThreshold) {
    Reduced out;
    if (!grid.isValid() || image.isEmpty())
        return out;
    out.width = grid.columns;
    out.height = grid.rows;
    out.colors.assign(out.size(), Lab{});
    out.opaque.assign(out.size(), 0);
    const int w = image.width, h = image.height;
    std::vector<Lab> cell;
    for (int cy = 0; cy < grid.rows; ++cy) {
        // Pixels whose centres fall inside the cell.
        const int y0 = std::max(0, int(std::ceil(grid.offsetY + cy * grid.periodY - 0.5 - 1e-9)));
        const int y1 = std::min(h, int(std::ceil(grid.offsetY + (cy + 1) * grid.periodY - 0.5 - 1e-9)));
        for (int cx = 0; cx < grid.columns; ++cx) {
            const int x0 = std::max(0, int(std::ceil(grid.offsetX + cx * grid.period - 0.5 - 1e-9)));
            const int x1 = std::min(w, int(std::ceil(grid.offsetX + (cx + 1) * grid.period - 0.5 - 1e-9)));
            if (x1 <= x0 || y1 <= y0)
                continue;
            cell.clear();
            // For Centre: the sprite pixel nearest the cell's middle, which
            // in a partly keyed cell is not the middle of the list.
            const double mx = (x0 + x1 - 1) / 2.0, my = (y0 + y1 - 1) / 2.0;
            double nearestD = 1e300;
            Lab centre;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) {
                    const size_t i = size_t(y) * w + x;
                    if (!mask.empty() && !mask[i])
                        continue;
                    cell.push_back(image.pixels[i]);
                    const double d = (x - mx) * (x - mx) + (y - my) * (y - my);
                    if (d < nearestD) {
                        nearestD = d;
                        centre = image.pixels[i];
                    }
                }
            const int total = (x1 - x0) * (y1 - y0);
            if (cell.empty() || double(cell.size()) / total < alphaThreshold)
                continue;
            const size_t o = size_t(cy) * out.width + cx;
            out.opaque[o] = 1;
            out.colors[o] = method == Method::Centre ? centre : cellColour(cell, method);
        }
    }
    return out;
}

} // namespace GridFit
