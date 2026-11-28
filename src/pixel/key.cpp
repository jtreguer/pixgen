#include "key.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Key {

namespace {

// Below this chroma a colour is close enough to grey that its hue is noise.
constexpr float greyChroma = 0.04f;
// Anything this close to the key is background, whatever its hue.
constexpr float sameAsKey = 0.06f;
// Enclosed areas must be at least this close to the key to be removed.
constexpr float holeDistance = 0.08f;

std::vector<size_t> borderIndices(int w, int h) {
    std::vector<size_t> out;
    for (int x = 0; x < w; ++x) {
        out.push_back(size_t(x));
        if (h > 1)
            out.push_back(size_t(h - 1) * w + x);
    }
    for (int y = 1; y + 1 < h; ++y) {
        out.push_back(size_t(y) * w);
        if (w > 1)
            out.push_back(size_t(y) * w + w - 1);
    }
    return out;
}

float percentile(std::vector<float> values, double p) {
    if (values.empty())
        return 0;
    const size_t k = std::min(values.size() - 1, size_t(p * (values.size() - 1) + 0.5));
    std::nth_element(values.begin(), values.begin() + k, values.end());
    return values[k];
}

// The distance from c to the segment from p to q, in 8-bit sRGB units, and
// how far along it the nearest point lies (0 at p, 1 at q). Soft edges are
// mixes made in gamma-encoded RGB, by the model's decoder and by any
// resampling, so a blend lies on a straight line there and not in OKLab.
float segmentDistance(QRgb c, QRgb p, QRgb q, float *t) {
    const float pr = qRed(p), pg = qGreen(p), pb = qBlue(p);
    const float dx = qRed(q) - pr, dy = qGreen(q) - pg, dz = qBlue(q) - pb;
    const float len2 = dx * dx + dy * dy + dz * dz;
    float s = len2 > 0 ? ((qRed(c) - pr) * dx + (qGreen(c) - pg) * dy + (qBlue(c) - pb) * dz) / len2 : 0;
    s = std::clamp(s, 0.0f, 1.0f);
    *t = s;
    const float ex = qRed(c) - (pr + s * dx), ey = qGreen(c) - (pg + s * dy), ez = qBlue(c) - (pb + s * dz);
    return std::sqrt(ex * ex + ey * ey + ez * ez);
}

} // namespace

Lab borderColour(const LabImage &image) {
    std::vector<float> L, a, b;
    for (size_t i : borderIndices(image.width, image.height)) {
        L.push_back(image.pixels[i].L);
        a.push_back(image.pixels[i].a);
        b.push_back(image.pixels[i].b);
    }
    return {percentile(L, 0.5), percentile(a, 0.5), percentile(b, 0.5)};
}

Result apply(const LabImage &image, const Options &options) {
    Result result;
    const int w = image.width, h = image.height;
    const size_t n = size_t(w) * h;
    result.foreground.assign(n, 1);
    if (n == 0)
        return result;

    // An image that brings its own transparency is already keyed.
    if (options.mode != Options::Mode::Colour && image.hasTransparency()) {
        result.usedAlpha = true;
        size_t removed = 0;
        for (size_t i = 0; i < n; ++i) {
            result.foreground[i] = image.alpha[i] >= 0.5f;
            removed += !result.foreground[i];
        }
        result.backgroundShare = double(removed) / n;
        return result;
    }
    if (options.mode == Options::Mode::None)
        return result;

    const Lab key = options.mode == Options::Mode::Colour ? Oklab::fromRgb(options.colour) : borderColour(image);
    result.keyed = true;
    result.colour = Oklab::toRgb(key);
    const bool byHue = key.chroma() >= 2 * greyChroma;
    const float keyHue = key.hue();
    const float minChroma = std::max(greyChroma, 0.35f * key.chroma());

    // Tolerances from the border: a background that varies needs more room,
    // within limits that keep it from swallowing the sprite.
    std::vector<float> hueSpread, distSpread;
    for (size_t i : borderIndices(w, h)) {
        const Lab &c = image.pixels[i];
        distSpread.push_back(Oklab::distance(c, key));
        if (c.chroma() >= minChroma)
            hueSpread.push_back(Oklab::hueDifference(c.hue(), keyHue));
    }
    result.hueTolerance = byHue ? std::clamp(percentile(hueSpread, 0.9) + 10.0f, 20.0f, 50.0f) : 0.0f;
    result.distanceTolerance = std::clamp(percentile(distSpread, 0.9) + 0.03f, 0.05f, 0.15f);

    std::vector<unsigned char> candidate(n);
    for (size_t i = 0; i < n; ++i) {
        const Lab &c = image.pixels[i];
        const float d = Oklab::distance(c, key);
        bool bg = d < sameAsKey || (!byHue && d < result.distanceTolerance);
        if (!bg && byHue && c.chroma() >= minChroma)
            bg = Oklab::hueDifference(c.hue(), keyHue) <= result.hueTolerance;
        candidate[i] = bg;
    }

    // Flood fill from the border through candidates (4-connected).
    std::vector<unsigned char> background(n, 0);
    std::vector<size_t> stack;
    for (size_t i : borderIndices(w, h))
        if (candidate[i] && !background[i]) {
            background[i] = 1;
            stack.push_back(i);
        }
    auto push = [&](size_t j) {
        if (candidate[j] && !background[j]) {
            background[j] = 1;
            stack.push_back(j);
        }
    };
    while (!stack.empty()) {
        const size_t i = stack.back();
        stack.pop_back();
        const int x = int(i % w), y = int(i / w);
        if (x > 0) push(i - 1);
        if (x + 1 < w) push(i + 1);
        if (y > 0) push(i - w);
        if (y + 1 < h) push(i + w);
    }

    // Enclosed areas close to the key colour, large enough not to be a
    // detail of the sprite.
    std::vector<unsigned char> seen(n, 0);
    std::vector<size_t> component;
    for (size_t start = 0; start < n; ++start) {
        if (background[start] || seen[start] || Oklab::distance(image.pixels[start], key) >= holeDistance)
            continue;
        component.clear();
        stack.assign(1, start);
        seen[start] = 1;
        while (!stack.empty()) {
            const size_t i = stack.back();
            stack.pop_back();
            component.push_back(i);
            const int x = int(i % w), y = int(i / w);
            const size_t next[4] = {x > 0 ? i - 1 : i, x + 1 < w ? i + 1 : i, y > 0 ? i - w : i, y + 1 < h ? i + w : i};
            for (size_t j : next)
                if (!seen[j] && !background[j] && Oklab::distance(image.pixels[j], key) < holeDistance) {
                    seen[j] = 1;
                    stack.push_back(j);
                }
        }
        if (int(component.size()) >= options.minHole)
            for (size_t i : component)
                background[i] = 1;
    }

    // Anti-aliased edges: a sprite pixel next to the background whose colour
    // lies between the key and a sprite neighbour is a blend of the two, and
    // would otherwise leave a coloured fringe around the sprite.
    const QRgb keyRgb = Oklab::toRgb(key);
    for (int pass = 0; pass < options.fringePasses; ++pass) {
        std::vector<size_t> peel;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const size_t i = size_t(y) * w + x;
                if (background[i])
                    continue;
                bool touches = false;
                for (int dy = -1; dy <= 1 && !touches; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx, ny = y + dy;
                        if ((dx || dy) && nx >= 0 && ny >= 0 && nx < w && ny < h && background[size_t(ny) * w + nx]) {
                            touches = true;
                            break;
                        }
                    }
                if (!touches)
                    continue;
                const QRgb c = Oklab::toRgb(image.pixels[i]);
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = x + dx, ny = y + dy;
                        if (!(dx || dy) || nx < 0 || ny < 0 || nx >= w || ny >= h)
                            continue;
                        const size_t j = size_t(ny) * w + nx;
                        if (background[j] || Oklab::distance(image.pixels[j], key) <= 0.1f)
                            continue;
                        float t = 0;
                        // t is 0 at the key and 1 at the sprite neighbour:
                        // a pixel at least a third of the way to the key,
                        // and within a few levels of the line between
                        // them, is a blend.
                        const float d = segmentDistance(c, keyRgb, Oklab::toRgb(image.pixels[j]), &t);
                        if (d < 12.0f && t < 0.67f) {
                            peel.push_back(i);
                            dy = 2;
                            break;
                        }
                    }
            }
        if (peel.empty())
            break;
        for (size_t i : peel)
            background[i] = 1;
    }

    size_t removed = 0;
    for (size_t i = 0; i < n; ++i) {
        result.foreground[i] = !background[i];
        removed += background[i];
    }
    result.backgroundShare = double(removed) / n;
    return result;
}

} // namespace Key
