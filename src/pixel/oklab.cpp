#include "oklab.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

// sRGB 8-bit to linear light, computed once: every pixel of every raw image
// goes through it.
const std::array<float, 256> &linearTable() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i) {
            const double c = i / 255.0;
            t[i] = float(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
        }
        return t;
    }();
    return table;
}

int toByte(double linear) {
    const double c = linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
    return std::clamp(int(std::lround(c * 255.0)), 0, 255);
}

} // namespace

float Lab::chroma() const { return std::sqrt(a * a + b * b); }

float Lab::hue() const {
    float h = std::atan2(b, a) * 180.0f / float(M_PI);
    return h < 0 ? h + 360.0f : h;
}

namespace Oklab {

// The matrices are Ottosson's published ones.
Lab fromRgb(QRgb rgb) {
    const auto &lin = linearTable();
    const float r = lin[qRed(rgb)], g = lin[qGreen(rgb)], b = lin[qBlue(rgb)];
    const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
    const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
    const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
    return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
            1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
            0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}

QRgb toRgb(const Lab &lab) {
    const double l = std::pow(lab.L + 0.3963377774 * lab.a + 0.2158037573 * lab.b, 3);
    const double m = std::pow(lab.L - 0.1055613458 * lab.a - 0.0638541728 * lab.b, 3);
    const double s = std::pow(lab.L - 0.0894841775 * lab.a - 1.2914855480 * lab.b, 3);
    const double r = 4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    const double g = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    const double b = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
    return qRgb(toByte(std::max(0.0, r)), toByte(std::max(0.0, g)), toByte(std::max(0.0, b)));
}

float distanceSquared(const Lab &x, const Lab &y) {
    const float dL = x.L - y.L, da = x.a - y.a, db = x.b - y.b;
    return dL * dL + da * da + db * db;
}

float distance(const Lab &x, const Lab &y) { return std::sqrt(distanceSquared(x, y)); }

float hueDifference(float h1, float h2) {
    const float d = std::fmod(std::fabs(h1 - h2), 360.0f);
    return d > 180.0f ? 360.0f - d : d;
}

} // namespace Oklab

LabImage LabImage::fromImage(const QImage &image) {
    LabImage out;
    if (image.isNull())
        return out;
    const QImage argb = image.convertToFormat(QImage::Format_ARGB32);
    out.width = argb.width();
    out.height = argb.height();
    out.pixels.resize(size_t(out.width) * out.height);
    out.alpha.resize(out.pixels.size());
    for (int y = 0; y < out.height; ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(argb.constScanLine(y));
        for (int x = 0; x < out.width; ++x) {
            const size_t i = size_t(y) * out.width + x;
            out.pixels[i] = Oklab::fromRgb(line[x]);
            out.alpha[i] = qAlpha(line[x]) / 255.0f;
        }
    }
    return out;
}

bool LabImage::hasTransparency() const {
    return std::any_of(alpha.begin(), alpha.end(), [](float a) { return a < 1.0f; });
}

QImage Indexed::toImage(const QList<QRgb> &palette) const {
    QImage image(width, height, QImage::Format_ARGB32);
    for (int y = 0; y < height; ++y) {
        auto *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const int i = index[size_t(y) * width + x];
            line[x] = i < 0 || i >= palette.size() ? qRgba(0, 0, 0, 0) : (palette[i] | 0xff000000u);
        }
    }
    return image;
}
