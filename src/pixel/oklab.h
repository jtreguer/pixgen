#pragma once

#include <QImage>
#include <QRgb>
#include <vector>

// OKLab colours and the image types the pixel modules share. Pure: no I/O.
//
// OKLab (Björn Ottosson, 2020) is a perceptual colour space in which a
// Euclidean distance follows how different two colours look much better than
// RGB does, so every comparison in the finish (keying, k-centroid, palette
// mapping, the temporal hold) is made in it. Its L runs from 0 (black) to 1
// (white); a and b are roughly within ±0.4. A distance of 0.02 is about the
// smallest difference people notice between flat colour patches.

struct Lab {
    float L = 0, a = 0, b = 0;

    float chroma() const;
    // Hue angle in degrees, 0 to 360.
    float hue() const;
};

namespace Oklab {

Lab fromRgb(QRgb rgb);
// Clamped to the sRGB gamut and rounded to 8 bits; alpha is 255.
QRgb toRgb(const Lab &lab);

float distance(const Lab &x, const Lab &y);
float distanceSquared(const Lab &x, const Lab &y);
// The smaller angle between two hues, 0 to 180 degrees.
float hueDifference(float h1, float h2);

} // namespace Oklab

// An image converted to OKLab once, so the steps after it do not convert
// every pixel again. `alpha` keeps the source's alpha, 0 to 1.
struct LabImage {
    int width = 0, height = 0;
    std::vector<Lab> pixels;
    std::vector<float> alpha;

    static LabImage fromImage(const QImage &image);
    bool isEmpty() const { return width <= 0 || height <= 0; }
    const Lab &at(int x, int y) const { return pixels[size_t(y) * width + x]; }
    // Whether any pixel is less than fully opaque: such an image brings its
    // own transparency and needs no keying.
    bool hasTransparency() const;
};

// A mask over an image: 1 where the sprite is, 0 for background.
using Mask = std::vector<unsigned char>;

// A sprite at its final size, before or after palette mapping: one colour
// per pixel and whether the pixel is opaque. Alpha is binary on purpose:
// game sprites have no half-transparent pixels.
struct Reduced {
    int width = 0, height = 0;
    std::vector<Lab> colors;
    std::vector<unsigned char> opaque;

    size_t size() const { return size_t(width) * height; }
};

// A sprite mapped to a palette: an index per pixel, -1 for transparent.
struct Indexed {
    int width = 0, height = 0;
    std::vector<int> index;

    QImage toImage(const QList<QRgb> &palette) const;
};
