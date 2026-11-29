// Tests for pixgen's pixel modules, the finish and the headless commands.
// Every image is made up here: random sprites drawn from a small palette,
// enlarged onto a drifting magenta background with blur and noise, the way
// a model's output looks, so the expected answer is always known.

#include "finish.h"
#include "pixel/cycle.h"
#include "pixel/grid.h"
#include "pixel/key.h"
#include "pixel/oklab.h"
#include "pixel/palette.h"
#include "pixel/sheet.h"
#include "pixel/temporal.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

namespace {

const QRgb magenta = qRgb(255, 0, 255);

// Six colours far apart in OKLab and far from magenta's hue.
const QList<QRgb> spriteColours = {qRgb(0x1b, 0x1b, 0x2f), qRgb(0xe0, 0xe0, 0xe0), qRgb(0x3a, 0x7d, 0x44),
                                   qRgb(0xf2, 0xc1, 0x4e), qRgb(0x8c, 0x4a, 0x2f), qRgb(0x4f, 0x7c, 0xac)};

// A w x h sprite of random colours from `colours`, with a transparent margin.
QImage randomSprite(int w, int h, quint32 seed, int margin = 2, const QList<QRgb> &colours = spriteColours) {
    QRandomGenerator random(seed);
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    for (int y = margin; y < h - margin; ++y)
        for (int x = margin; x < w - margin; ++x)
            image.setPixel(x, y, colours[random.bounded(int(colours.size()))]);
    return image;
}

QRgb scaled(QRgb c, double f) {
    auto ch = [f](int v) { return std::clamp(int(std::lround(v * f)), 0, 255); };
    return qRgb(ch(qRed(c)), ch(qGreen(c)), ch(qBlue(c)));
}

// The sprite enlarged `scale` times with nearest neighbour, its top left at
// (ox, oy), on a key background that darkens towards the top and brightens
// towards the bottom, as model backgrounds drift.
QImage render(const QImage &sprite, int scale, int ox, int oy, int extra, QRgb key = magenta) {
    const int w = sprite.width() * scale + ox + extra, h = sprite.height() * scale + oy + extra;
    QImage out(w, h, QImage::Format_RGB32);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const QRgb bg = scaled(key, 0.85 + 0.25 * y / double(h - 1));
            const int sx = x - ox, sy = y - oy;
            QRgb c = bg;
            if (sx >= 0 && sy >= 0 && sx / scale < sprite.width() && sy / scale < sprite.height()) {
                const QRgb s = sprite.pixel(sx / scale, sy / scale);
                if (qAlpha(s) > 127)
                    c = s;
            }
            out.setPixel(x, y, c);
        }
    return out;
}

QImage boxBlur(const QImage &in) {
    QImage out = in;
    for (int y = 1; y + 1 < in.height(); ++y)
        for (int x = 1; x + 1 < in.width(); ++x) {
            int r = 0, g = 0, b = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const QRgb c = in.pixel(x + dx, y + dy);
                    r += qRed(c);
                    g += qGreen(c);
                    b += qBlue(c);
                }
            out.setPixel(x, y, qRgb(r / 9, g / 9, b / 9));
        }
    return out;
}

QImage noisy(const QImage &in, int amplitude, quint32 seed) {
    QRandomGenerator random(seed);
    QImage out = in.convertToFormat(QImage::Format_RGB32);
    for (int y = 0; y < out.height(); ++y)
        for (int x = 0; x < out.width(); ++x) {
            const QRgb c = out.pixel(x, y);
            auto ch = [&](int v) { return std::clamp(v + random.bounded(2 * amplitude + 1) - amplitude, 0, 255); };
            out.setPixel(x, y, qRgb(ch(qRed(c)), ch(qGreen(c)), ch(qBlue(c))));
        }
    return out;
}

QImage plain(int w, int h, QRgb colour = qRgb(40, 40, 40)) {
    QImage image(w, h, QImage::Format_RGB32);
    image.fill(colour);
    return image;
}

Reduced flat(int w, int h, const Lab &colour) {
    Reduced r;
    r.width = w;
    r.height = h;
    r.colors.assign(r.size(), colour);
    r.opaque.assign(r.size(), 1);
    return r;
}

Lab midpoint(const Lab &a, const Lab &b) { return {(a.L + b.L) / 2, (a.a + b.a) / 2, (a.b + b.b) / 2}; }


QByteArray readAll(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("<unreadable>");
}

// A clip of `count` 8x8 sprites (a bar that moves two pixels per frame and is
// back at the start every 4 frames) enlarged 6 times on magenta, written as
// <folder>/<prefix>000.png and so on. Returns the file names in order.
QStringList writeBarClip(const QString &folder, int count, const QString &prefix = QStringLiteral("f_")) {
    QStringList files;
    QDir().mkpath(folder);
    for (int t = 0; t < count; ++t) {
        QImage s(8, 8, QImage::Format_ARGB32);
        s.fill(Qt::transparent);
        for (int y = 1; y < 7; ++y)
            s.setPixel(1 + 2 * (t % 4), y, spriteColours[0]);
        const QString path = QDir(folder).filePath(QStringLiteral("%1%2.png").arg(prefix).arg(t, 3, 10, QChar('0')));
        if (!render(s, 6, 0, 0, 0).save(path))
            return {};
        files << path;
    }
    return files;
}

// A 1x1-cell grid of `columns` x `rows` cells of the given size, for calling
// reduce() without detecting anything.
Grid fixedGrid(double period, int columns, int rows, double offsetX = 0, double offsetY = 0) {
    Grid grid;
    grid.period = grid.periodY = period;
    grid.columns = columns;
    grid.rows = rows;
    grid.offsetX = offsetX;
    grid.offsetY = offsetY;
    return grid;
}

struct Run {
    int exit = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};

} // namespace

class PixgenTests : public QObject {
    Q_OBJECT

    Run pixgen(const QStringList &arguments) {
        Run run;
        const QString binary = qEnvironmentVariable("PIXGEN_BINARY");
        if (binary.isEmpty())
            return run;
        QProcess process;
        process.start(binary, arguments);
        process.waitForFinished(60000);
        run.exit = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
        run.out = process.readAllStandardOutput();
        run.err = process.readAllStandardError();
        return run;
    }

private slots:
    // --- OKLab -------------------------------------------------------------

    void oklabKnownValues() {
        const Lab white = Oklab::fromRgb(qRgb(255, 255, 255));
        QVERIFY(std::fabs(white.L - 1.0f) < 1e-3 && std::fabs(white.a) < 1e-3 && std::fabs(white.b) < 1e-3);
        const Lab black = Oklab::fromRgb(qRgb(0, 0, 0));
        QVERIFY(std::fabs(black.L) < 1e-6);
        // Ottosson's published value for sRGB red.
        const Lab red = Oklab::fromRgb(qRgb(255, 0, 0));
        QVERIFY(std::fabs(red.L - 0.6280f) < 2e-3);
        QVERIFY(std::fabs(red.a - 0.2249f) < 2e-3);
        QVERIFY(std::fabs(red.b - 0.1258f) < 2e-3);
    }

    void oklabRoundTrips() {
        for (int v = 0; v < 256; ++v)
            QCOMPARE(Oklab::toRgb(Oklab::fromRgb(qRgb(v, v, v))), qRgb(v, v, v));
        QRandomGenerator random(1);
        for (int i = 0; i < 2000; ++i) {
            const QRgb c = qRgb(random.bounded(256), random.bounded(256), random.bounded(256));
            QCOMPARE(Oklab::toRgb(Oklab::fromRgb(c)), c);
        }
    }

    void hueDifferenceWrapsAround() {
        QCOMPARE(Oklab::hueDifference(350, 10), 20.0f);
        QCOMPARE(Oklab::hueDifference(10, 350), 20.0f);
        QCOMPARE(Oklab::hueDifference(0, 180), 180.0f);
    }

    // --- Key ---------------------------------------------------------------

    void keyRemovesDriftingBackgroundAndShadow() {
        // A grey figure with a black outline on magenta that drifts in
        // brightness, a darker magenta shadow under it, a white patch, a pink
        // patch, a large enclosed hole of the key colour and a small one.
        QImage image(64, 64, QImage::Format_RGB32);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                image.setPixel(x, y, scaled(magenta, 0.85 + 0.25 * y / 63.0));
        for (int y = 50; y < 56; ++y)
            for (int x = 18; x < 46; ++x)
                image.setPixel(x, y, scaled(magenta, 0.55));
        auto rect = [&](int x0, int y0, int x1, int y1, QRgb c) {
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x)
                    image.setPixel(x, y, c);
        };
        rect(20, 10, 43, 49, qRgb(0x10, 0x10, 0x10));
        rect(21, 11, 42, 48, qRgb(0x80, 0x80, 0x80));
        rect(26, 20, 31, 25, qRgb(0xf0, 0xf0, 0xf0)); // white
        rect(36, 14, 41, 19, qRgb(0xff, 0x80, 0xc0)); // pink, hue near the key
        rect(34, 30, 39, 35, magenta);                // enclosed hole, 36 pixels
        rect(24, 40, 25, 41, magenta);                // enclosed, 4 pixels: a detail

        const Key::Result key = Key::apply(LabImage::fromImage(image));
        QVERIFY(key.keyed);
        QVERIFY(!key.usedAlpha);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                const bool inFigure = x >= 20 && x <= 43 && y >= 10 && y <= 49;
                const bool inHole = x >= 34 && x <= 39 && y >= 30 && y <= 35;
                const bool expected = inFigure && !inHole;
                if (bool(key.foreground[size_t(y) * 64 + x]) != expected)
                    QFAIL(qPrintable(QStringLiteral("pixel (%1, %2) is %3").arg(x).arg(y).arg(expected ? "background" : "sprite")));
            }
    }

    void keyPeelsAntiAliasedFringe() {
        // A green square whose edge pixels are half magenta, as a model's
        // soft edges are: the blend has too little colour to be keyed by
        // hue, so only the fringe pass can remove it.
        QImage image(32, 32, QImage::Format_RGB32);
        image.fill(magenta);
        const QRgb green = qRgb(0x20, 0xc0, 0x20);
        const QRgb blend = qRgb((qRed(green) + 255) / 2, qGreen(green) / 2, (qBlue(green) + 255) / 2);
        for (int y = 8; y < 24; ++y)
            for (int x = 8; x < 24; ++x)
                image.setPixel(x, y, (x == 8 || y == 8 || x == 23 || y == 23) ? blend : green);
        Key::Options noFringe;
        noFringe.fringePasses = 0;
        const Key::Result without = Key::apply(LabImage::fromImage(image), noFringe);
        QVERIFY2(without.foreground[size_t(8) * 32 + 15], "the blend should not be keyed by hue alone");
        const Key::Result with = Key::apply(LabImage::fromImage(image));
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
                QCOMPARE(bool(with.foreground[size_t(y) * 32 + x]), x >= 9 && x <= 22 && y >= 9 && y <= 22);
    }

    void keyUsesTheImagesOwnAlpha() {
        QImage image(8, 8, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        image.setPixel(3, 3, qRgba(10, 20, 30, 255));
        image.setPixel(4, 3, qRgba(10, 20, 30, 100)); // under half: background
        const Key::Result key = Key::apply(LabImage::fromImage(image));
        QVERIFY(key.usedAlpha);
        QVERIFY(key.foreground[3 * 8 + 3]);
        QVERIFY(!key.foreground[3 * 8 + 4]);
        QCOMPARE(key.backgroundShare, 63.0 / 64.0);
    }

    void keyNoneKeepsEverything() {
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(magenta);
        Key::Options options;
        options.mode = Key::Options::Mode::None;
        const Key::Result key = Key::apply(LabImage::fromImage(image), options);
        QVERIFY(!key.keyed);
        QVERIFY(std::all_of(key.foreground.begin(), key.foreground.end(), [](unsigned char f) { return f == 1; }));
    }

    void keyGivenColour() {
        QImage image(16, 16, QImage::Format_RGB32);
        image.fill(qRgb(0, 200, 0));
        image.setPixel(8, 8, qRgb(255, 0, 255));
        Key::Options options;
        options.mode = Key::Options::Mode::Colour;
        options.colour = qRgb(0, 200, 0);
        const Key::Result key = Key::apply(LabImage::fromImage(image), options);
        QCOMPARE(key.colour, qRgb(0, 200, 0));
        QCOMPARE(int(std::count(key.foreground.begin(), key.foreground.end(), 1)), 1);
        QVERIFY(key.foreground[8 * 16 + 8]);
    }

    // --- Grid --------------------------------------------------------------

    void gridDetectsWholeCellsAndPhase() {
        const QImage sprite = randomSprite(16, 16, 11, 0);
        const QImage raw = noisy(render(sprite, 8, 3, 5, 5), 3, 2);
        const LabImage lab = LabImage::fromImage(raw);
        const Key::Result key = Key::apply(lab);
        const Grid grid = GridFit::detect(lab, key.foreground);
        QVERIFY(grid.detected);
        QVERIFY2(std::fabs(grid.period - 8) < 0.15, qPrintable(QString::number(grid.period)));
        // Offsets are reported within half a cell either way: 5 on an
        // 8-pixel grid is -3, the same lines.
        QVERIFY2(std::fabs(std::remainder(grid.offsetX - 3, grid.period)) < 0.6 &&
                     std::fabs(std::remainder(grid.offsetY - 5, grid.period)) < 0.6,
                 qPrintable(QStringLiteral("%1, %2").arg(grid.offsetX).arg(grid.offsetY)));
        QVERIFY(grid.confidence > 0.5);
        const Reduced reduced = GridFit::reduce(lab, key.foreground, grid);
        const int kx = int(std::lround((3 - grid.offsetX) / grid.period)),
                  ky = int(std::lround((5 - grid.offsetY) / grid.period));
        QVERIFY(reduced.width >= 16 + kx && reduced.height >= 16 + ky);
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x) {
                const size_t i = size_t(y + ky) * reduced.width + x + kx;
                QVERIFY(reduced.opaque[i]);
                QVERIFY(Oklab::distance(reduced.colors[i], Oklab::fromRgb(sprite.pixel(x, y))) < 0.02);
            }
    }

    void gridDetectsFractionalCells() {
        // 20 sprite pixels over 125 image pixels: 6.25 each, as models draw.
        const QImage sprite = randomSprite(20, 20, 5, 0);
        const QImage raw = sprite.scaled(125, 125, Qt::IgnoreAspectRatio, Qt::FastTransformation)
                               .convertToFormat(QImage::Format_RGB32);
        const LabImage lab = LabImage::fromImage(raw);
        const Grid grid = GridFit::detect(lab, Mask());
        QVERIFY2(std::fabs(grid.period - 6.25) < 0.3, qPrintable(QString::number(grid.period)));
        GridFit::Hints hints;
        hints.columns = hints.rows = 20;
        const Grid sized = GridFit::detect(lab, Mask(), hints);
        const Reduced reduced = GridFit::reduce(lab, Mask(), sized);
        int same = 0;
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 20; ++x)
                same += Oklab::toRgb(reduced.colors[size_t(y) * 20 + x]) == sprite.pixel(x, y);
        QVERIFY2(same >= 390, qPrintable(QStringLiteral("%1 of 400 pixels right").arg(same)));
    }

    void gridSurvivesDriftingPhase() {
        // The bottom half's blocks are shifted half a cell against the top
        // half's, as in model output. Edges summed down columns then repeat
        // every 4 pixels; the cell size is still 8.
        const QImage top = randomSprite(16, 8, 21, 0), bottom = randomSprite(16, 8, 22, 0);
        QImage raw(136, 128, QImage::Format_RGB32);
        raw.fill(Qt::black);
        for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 136; ++x) {
                const bool upper = y < 64;
                const int sx = upper ? x / 8 : (x - 4) / 8;
                if (x - (upper ? 0 : 4) < 0 || sx >= 16)
                    continue;
                raw.setPixel(x, y, (upper ? top : bottom).pixel(sx, (y % 64) / 8));
            }
        const Grid grid = GridFit::detect(LabImage::fromImage(raw), Mask());
        QVERIFY2(std::fabs(grid.period - 8) < 0.3, qPrintable(QString::number(grid.period)));
    }

    void gridOfCleanArtIsOnePixel() {
        const QImage sprite = randomSprite(32, 32, 3, 0).convertToFormat(QImage::Format_RGB32);
        const LabImage lab = LabImage::fromImage(sprite);
        const Grid grid = GridFit::detect(lab, Mask());
        QCOMPARE(grid.period, 1.0);
        QCOMPARE(grid.columns, 32);
        const Reduced reduced = GridFit::reduce(lab, Mask(), grid);
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
                QCOMPARE(Oklab::toRgb(reduced.colors[size_t(y) * 32 + x]), sprite.pixel(x, y) | 0xff000000u);
    }

    void gridSizeHints() {
        const LabImage lab = LabImage::fromImage(plain(256, 256));
        GridFit::Hints square;
        square.columns = square.rows = 32;
        Grid grid = GridFit::detect(lab, Mask(), square);
        QVERIFY(!grid.detected);
        QCOMPARE(grid.period, 8.0);
        QCOMPARE(grid.columns, 32);
        QCOMPARE(grid.rows, 32);
        GridFit::Hints wide;
        wide.columns = 32;
        wide.rows = 16;
        grid = GridFit::detect(lab, Mask(), wide);
        QCOMPARE(grid.period, 8.0);
        QCOMPARE(grid.periodY, 16.0);
        QCOMPARE(grid.rows, 16);
        GridFit::Hints cell;
        cell.period = 4;
        grid = GridFit::detect(lab, Mask(), cell);
        QCOMPARE(grid.columns, 64);
    }

    void kCentroidKeepsTheMajorityColour() {
        const Lab dark = Oklab::fromRgb(qRgb(20, 20, 40)), light = Oklab::fromRgb(qRgb(230, 230, 230));
        std::vector<Lab> cell(70, dark);
        cell.insert(cell.end(), 30, light);
        QVERIFY(Oklab::distance(GridFit::cellColour(cell, GridFit::Method::KCentroid), dark) < 1e-4);
        QVERIFY(Oklab::distance(GridFit::cellColour(cell, GridFit::Method::Dominant), dark) < 1e-4);
        const Lab mean = GridFit::cellColour(cell, GridFit::Method::Mean);
        QVERIFY(Oklab::distance(mean, dark) > 0.1 && Oklab::distance(mean, light) > 0.1);
        std::vector<Lab> lightMostly(30, dark);
        lightMostly.insert(lightMostly.end(), 70, light);
        QVERIFY(Oklab::distance(GridFit::cellColour(lightMostly, GridFit::Method::KCentroid), light) < 1e-4);
    }

    void kCentroidTieGoesToTheDarkerColour() {
        const Lab dark = Oklab::fromRgb(qRgb(10, 10, 10)), light = Oklab::fromRgb(qRgb(240, 240, 240));
        std::vector<Lab> cell(8, light);
        cell.insert(cell.end(), 8, dark);
        QVERIFY(Oklab::distance(GridFit::cellColour(cell, GridFit::Method::KCentroid), dark) < 1e-4);
    }

    void reduceAlphaThreshold() {
        const LabImage lab = LabImage::fromImage(plain(4, 4));
        Mask mask(16, 0);
        for (int i = 0; i < 6; ++i) // 6 of 16: 37.5% sprite
            mask[i] = 1;
        Grid grid;
        grid.period = grid.periodY = 4;
        grid.columns = grid.rows = 1;
        QVERIFY(!GridFit::reduce(lab, mask, grid, GridFit::Method::KCentroid, 0.5).opaque[0]);
        QVERIFY(GridFit::reduce(lab, mask, grid, GridFit::Method::KCentroid, 0.3).opaque[0]);
    }

    // --- Palette -----------------------------------------------------------

    void paletteParsesFormats() {
        QString error;
        QCOMPARE(Palette::parse("GIMP Palette\nName: test\nColumns: 4\n#\n255 0 0\tred\n  0 255   0 green\n", &error),
                 (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0)}));
        QCOMPARE(Palette::parse("ff0000\n#00ff00\n\n0000ff ; blue\n"),
                 (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0), qRgb(0, 0, 255)}));
        QCOMPARE(Palette::parse("; paint.net Palette File\n; Colors: 2\nFFFF0000\nFF00FF00\n"),
                 (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0)}));
        QCOMPARE(Palette::parse("#ff0000,#00ff00 #0000FF"),
                 (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0), qRgb(0, 0, 255)}));
        QCOMPARE(Palette::parse("# my palette\nff0000 // red\n"), (QList<QRgb>{qRgb(255, 0, 0)}));
        QCOMPARE(Palette::parse("#ff0000,#ff0000"), (QList<QRgb>{qRgb(255, 0, 0)}));
    }

    void paletteRejectsBadInput() {
        QString error;
        QVERIFY(Palette::parse("GIMP Palette\nfoo bar baz\n", &error).isEmpty());
        QVERIFY(error.contains("Line 2"));
        QVERIFY(Palette::parse("GIMP Palette\n300 0 0\n", &error).isEmpty());
        QVERIFY(Palette::parse("#12345", &error).isEmpty());
        QVERIFY(error.contains("#12345"));
        QVERIFY(Palette::parse("", &error).isEmpty());
        QVERIFY(Palette::parse("ff0000 banana", &error).isEmpty());
        QString many;
        for (int i = 0; i < 257; ++i)
            many += Palette::hexName(qRgb(i % 256, i / 256, 7)) + "\n";
        QVERIFY(Palette::parse(many, &error).isEmpty());
        QVERIFY(error.contains("257"));
    }

    void paletteWritesWhatItReads() {
        const QList<QRgb> colours = spriteColours;
        QCOMPARE(Palette::parse(Palette::toGpl(colours, "test")), colours);
        QCOMPARE(Palette::parse(Palette::toHex(colours)), colours);
        QCOMPARE(Palette::hexName(qRgb(1, 2, 255)), QStringLiteral("#0102ff"));
    }

    void paletteExtractKeepsFewColoursAsTheyAre() {
        std::vector<Lab> colours;
        for (QRgb c : spriteColours.mid(0, 5))
            colours.push_back(Oklab::fromRgb(c));
        const QList<QRgb> palette = Palette::extract(colours, std::vector<double>(colours.size(), 1), 8);
        QCOMPARE(palette.size(), 5);
        for (QRgb c : spriteColours.mid(0, 5))
            QVERIFY(palette.contains(c));
        for (int i = 1; i < palette.size(); ++i)
            QVERIFY(Oklab::fromRgb(palette[i - 1]).L <= Oklab::fromRgb(palette[i]).L);
    }

    void paletteExtractFindsClustersFromInputColours() {
        const QList<QRgb> centres = {qRgb(200, 30, 30), qRgb(30, 160, 40), qRgb(40, 60, 200), qRgb(240, 240, 240)};
        QRandomGenerator random(9);
        std::vector<Lab> colours;
        QList<QRgb> inputs;
        for (QRgb c : centres)
            for (int i = 0; i < 25; ++i) {
                const QRgb v = qRgb(std::clamp(qRed(c) + random.bounded(13) - 6, 0, 255),
                                    std::clamp(qGreen(c) + random.bounded(13) - 6, 0, 255),
                                    std::clamp(qBlue(c) + random.bounded(13) - 6, 0, 255));
                inputs << v;
                colours.push_back(Oklab::fromRgb(v));
            }
        const std::vector<double> weights(colours.size(), 1);
        const QList<QRgb> palette = Palette::extract(colours, weights, 4);
        QCOMPARE(palette.size(), 4);
        QSet<int> matched;
        for (QRgb p : palette) {
            QVERIFY(inputs.contains(p));
            matched.insert(Palette::nearest(Oklab::fromRgb(p), Palette::toLab(centres)));
        }
        QCOMPARE(matched.size(), 4);
        QCOMPARE(Palette::extract(colours, weights, 4), palette); // deterministic
    }

    void paletteMapsToNearest() {
        const QList<QRgb> palette = {qRgb(0, 0, 0), qRgb(255, 255, 255), qRgb(255, 0, 0)};
        Reduced r;
        r.width = 4;
        r.height = 1;
        r.colors = {Oklab::fromRgb(qRgb(20, 10, 10)), Oklab::fromRgb(qRgb(230, 240, 235)), Oklab::fromRgb(qRgb(220, 30, 20)),
                    Lab{}};
        r.opaque = {1, 1, 1, 0};
        const Indexed indexed = Palette::map(r, palette);
        QCOMPARE(indexed.index, (std::vector<int>{0, 1, 2, -1}));
        const QImage image = indexed.toImage(palette);
        QCOMPARE(image.pixel(2, 0), qRgb(255, 0, 0));
        QCOMPARE(qAlpha(image.pixel(3, 0)), 0);
    }

    void bayerDitherMixesNearColoursOnly() {
        const QList<QRgb> greys = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        const std::vector<Lab> lab = Palette::toLab(greys);
        const Reduced mid = flat(8, 8, midpoint(lab[0], lab[1]));
        Palette::MapOptions options;
        options.dither = Palette::Dither::Bayer4;
        const Indexed dithered = Palette::map(mid, greys, options);
        const int ones = int(std::count(dithered.index.begin(), dithered.index.end(), 1));
        QVERIFY2(ones >= 24 && ones <= 40, qPrintable(QString::number(ones)));
        const Indexed plain = Palette::map(mid, greys);
        const int plainOnes = int(std::count(plain.index.begin(), plain.index.end(), 1));
        QVERIFY(plainOnes == 0 || plainOnes == 64);
        // Black and white are too far apart to mix.
        const QList<QRgb> far = {qRgb(0, 0, 0), qRgb(255, 255, 255)};
        const std::vector<Lab> farLab = Palette::toLab(far);
        const Indexed noMix = Palette::map(flat(8, 8, midpoint(farLab[0], farLab[1])), far, options);
        QCOMPARE(int(std::count(noMix.index.begin(), noMix.index.end(), noMix.index[0])), 64);
    }

    // --- Temporal ----------------------------------------------------------

    void holdStopsFlickerButFollowsRealChanges() {
        const QList<QRgb> greys = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        const std::vector<Lab> lab = Palette::toLab(greys);
        const Lab mid = midpoint(lab[0], lab[1]);
        const float dL = (lab[1].L - lab[0].L) * 0.05f;
        QList<Reduced> measured;
        for (int f = 0; f < 8; ++f)
            measured << flat(2, 2, Lab{mid.L + (f % 2 ? dL : -dL), mid.a, mid.b});
        measured << flat(2, 2, lab[1]) << flat(2, 2, lab[1]); // a real change, then steady
        QList<Indexed> frames;
        for (const Reduced &r : measured)
            frames << Palette::map(r, greys);
        QCOMPARE(Temporal::flicker(frames.mid(0, 8)), 1.0);
        Temporal::hold(frames, measured, greys, 0.02f);
        QCOMPARE(Temporal::flicker(frames.mid(0, 8)), 0.0);
        QCOMPARE(frames[7].index[0], frames[0].index[0]);
        QCOMPARE(frames[0].index[0], 0);
        QCOMPARE(frames[9].index[0], 1);
    }

    void flickerCountsABA() {
        Indexed a, b;
        a.width = b.width = 2;
        a.height = b.height = 1;
        a.index = {0, 0};
        b.index = {1, 0};
        QCOMPARE(Temporal::flicker({a, b, a}), 0.5);
        QCOMPARE(Temporal::flicker({a, a, a}), 0.0);
        Indexed hidden = b;
        hidden.index = {-1, 0};
        QCOMPARE(Temporal::flicker({a, hidden, a}), 0.0);
    }

    // --- Cycle -------------------------------------------------------------

    // A bar sweeping across an 8x8 sprite, back at the start every `period`
    // frames; `colourEvery` frames it alternates between two near colours.
    static QList<Reduced> sweep(int frames, int period, int colourEvery = 0) {
        const Lab a = Oklab::fromRgb(qRgb(200, 50, 50)), b = Oklab::fromRgb(qRgb(205, 60, 55));
        QList<Reduced> out;
        for (int t = 0; t < frames; ++t) {
            Reduced r = flat(8, 8, a);
            std::fill(r.opaque.begin(), r.opaque.end(), 0);
            const int column = t % period;
            const Lab colour = colourEvery && (t / colourEvery) % 2 ? b : a;
            for (int y = 0; y < 8; ++y) {
                r.opaque[size_t(y) * 8 + column] = 1;
                r.colors[size_t(y) * 8 + column] = colour;
            }
            out << r;
        }
        return out;
    }

    void cycleFindsThePeriod() {
        const Cycle::Result result = Cycle::detect(sweep(33, 8));
        QVERIFY(result.found);
        QCOMPARE(result.period, 8);
        QVERIFY(result.score > 0.9);
    }

    void cyclePrefersTheFullStride() {
        // The pose repeats every 8 frames, but only every 16 is it the same:
        // the other leg is forward in between.
        const Cycle::Result result = Cycle::detect(sweep(33, 8, 8));
        QVERIFY(result.found);
        QCOMPARE(result.period, 16);
    }

    void cycleFindsNothingInAStill() {
        QList<Reduced> still;
        for (int i = 0; i < 20; ++i)
            still << flat(4, 4, Oklab::fromRgb(qRgb(1, 2, 3)));
        const Cycle::Result result = Cycle::detect(still);
        QVERIFY(!result.found);
        QCOMPARE(result.period, 20);
    }

    void cyclePick() {
        QCOMPARE(Cycle::pick(33, 16, 8, 0), (QList<int>{0, 2, 4, 6, 8, 10, 12, 14}));
        QCOMPARE(Cycle::pick(33, 16, 8, 25), (QList<int>{17, 19, 21, 23, 25, 27, 29, 31}));
        QCOMPARE(Cycle::pick(33, 16, 6, 0), (QList<int>{0, 2, 5, 8, 10, 13}));
        QCOMPARE(Cycle::pick(10, 4, 9, 0), (QList<int>{0, 1, 2, 3}));
        QCOMPARE(Cycle::pick(5, 16, 2, 0), (QList<int>{0, 2}));
        QVERIFY(Cycle::pick(0, 4, 2, 0).isEmpty());
    }

    // --- Sheet -------------------------------------------------------------

    void sheetPacksAndSlices() {
        QList<QImage> frames;
        for (int i = 0; i < 3; ++i) {
            QImage f(4, 2, QImage::Format_ARGB32);
            f.fill(qRgba(10 * i, 20, 30, 255));
            f.setPixel(0, 0, qRgba(0, 0, 0, 0));
            frames << f;
        }
        const QImage sheet = Sheet::pack(frames, 2);
        QCOMPARE(sheet.size(), QSize(8, 4));
        QCOMPARE(sheet.pixel(4, 0), qRgba(0, 0, 0, 0)); // transparency copied as it is
        QCOMPARE(sheet.pixel(5, 0), qRgba(10, 20, 30, 255));
        QCOMPARE(sheet.pixel(1, 2), qRgba(20, 20, 30, 255));
        QCOMPARE(qAlpha(sheet.pixel(6, 3)), 0); // the empty cell
        const QJsonObject atlas = Sheet::atlas(3, QSize(4, 2), 2, "walk.png", 83, "walk");
        const QJsonArray list = atlas["frames"].toArray();
        QCOMPARE(list.size(), 3);
        QCOMPARE(list[2].toObject()["frame"].toObject(), (QJsonObject{{"x", 0}, {"y", 2}, {"w", 4}, {"h", 2}}));
        QCOMPARE(list[1].toObject()["duration"].toInt(), 83);
        QCOMPARE(list[1].toObject()["filename"].toString(), QStringLiteral("walk 1"));
        QCOMPARE(atlas["meta"].toObject()["size"].toObject(), (QJsonObject{{"w", 8}, {"h", 4}}));
        QCOMPARE(atlas["meta"].toObject()["image"].toString(), QStringLiteral("walk.png"));
        const QList<QImage> cut = Sheet::slice(sheet, 2, 2);
        QCOMPARE(cut.size(), 4);
        for (int i = 0; i < 3; ++i)
            QCOMPARE(cut[i], frames[i]);
        QVERIFY(Sheet::slice(sheet, 3, 2).isEmpty());
        QCOMPARE(Sheet::pack(frames).size(), QSize(12, 2));
    }

    // --- Finish ------------------------------------------------------------

    void finishRecoversTheSprite() {
        // A model-like raw image: 7x blocks at an offset, on drifting
        // magenta, with soft edges and noise. Given the sprite's palette, the
        // finish must give the sprite back.
        const QImage sprite = randomSprite(24, 24, 42, 3);
        const QImage raw = noisy(boxBlur(render(sprite, 7, 5, 2, 4)), 3, 7);
        FinishRecipe recipe;
        recipe.palette = spriteColours;
        const Finished done = finish({raw}, recipe);
        QVERIFY2(done.ok(), qPrintable(done.error));
        QVERIFY2(std::fabs(done.grid.period - 7) < 0.15, qPrintable(QString::number(done.grid.period)));
        const QImage out = done.sprites.first();
        // Where the sprite's first pixel landed (the grid's offset is
        // reported within half a cell either way).
        const int kx = int(std::lround((5 - done.grid.offsetX) / done.grid.period)),
                  ky = int(std::lround((2 - done.grid.offsetY) / done.grid.period));
        QVERIFY(out.width() >= 24 + kx && out.height() >= 24 + ky);
        int wrong = 0;
        for (int y = 0; y < out.height(); ++y)
            for (int x = 0; x < out.width(); ++x) {
                const int sx = x - kx, sy = y - ky;
                const QRgb expected = sx >= 0 && sy >= 0 && sx < 24 && sy < 24 ? sprite.pixel(sx, sy) : qRgba(0, 0, 0, 0);
                const QRgb got = out.pixel(x, y);
                const bool same = qAlpha(expected) == 0 ? qAlpha(got) == 0 : got == expected;
                wrong += !same;
            }
        QVERIFY2(wrong <= out.width() * out.height() / 100, qPrintable(QStringLiteral("%1 pixels wrong").arg(wrong)));
        QVERIFY(!done.paletteExtracted);
    }

    void finishFramesShareGridAndPalette() {
        QList<QImage> frames;
        for (int i = 0; i < 4; ++i)
            frames << noisy(render(randomSprite(12, 12, 100 + i, 2), 6, 2, 3, 3), 2, i);
        const Finished done = finish(frames, FinishRecipe());
        QVERIFY2(done.ok(), qPrintable(done.error));
        QCOMPARE(done.sprites.size(), 4);
        for (const QImage &s : done.sprites)
            QCOMPARE(s.size(), done.sprites.first().size());
        QVERIFY(done.paletteExtracted);
        QVERIFY(done.palette.size() >= 6 && done.palette.size() <= 32);
        QCOMPARE(done.keys.size(), 4);
        // Every frame was keyed with the first one's colour.
        for (const Key::Result &k : done.keys)
            QCOMPARE(k.colour, done.keys.first().colour);
    }

    void finishRefusesBadInput() {
        QVERIFY(!finish({}, FinishRecipe()).ok());
        QImage a(16, 16, QImage::Format_RGB32), b(16, 8, QImage::Format_RGB32);
        a.fill(Qt::red);
        b.fill(Qt::red);
        const Finished mixed = finish({a, b}, FinishRecipe());
        QVERIFY(!mixed.ok());
        QVERIFY(mixed.error.contains("16x8"));
        QImage empty(16, 16, QImage::Format_RGB32);
        empty.fill(magenta);
        QVERIFY(!finish({empty}, FinishRecipe()).ok()); // all background
    }

    // --- Commands (the built app) -----------------------------------------

    void cliPixelatesAnImage() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("raw.png"), out = dir.filePath("sprite.png");
        QVERIFY(noisy(render(randomSprite(16, 16, 3, 2), 8, 4, 4, 4), 2, 1).save(raw));
        QFile original(raw);
        QVERIFY(original.open(QIODevice::ReadOnly));
        const QByteArray before = original.readAll();
        original.close();
        const Run run = pixgen({"pixelate", raw, "--output", out, "--preview", "3", "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        QCOMPARE(json["size"].toArray(), (QJsonArray{17, 17}));
        QVERIFY(json["grid"].toObject()["detected"].toBool());
        QCOMPARE(json["key"].toObject()["mode"].toString(), QStringLiteral("colour"));
        QCOMPARE(json["written"].toArray().size(), 2);
        QImage sprite(out);
        QCOMPARE(sprite.size(), QSize(17, 17));
        QCOMPARE(qAlpha(sprite.pixel(0, 0)), 0);
        QCOMPARE(QImage(dir.filePath("sprite-x3.png")).size(), QSize(51, 51));
        QFile f(raw);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), before); // the input is untouched
    }

    void cliPixelatesFramesIntoASheet() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("clip"));
        // A bar moving across, back at the start every 4 frames.
        for (int t = 0; t < 13; ++t) {
            QImage s(8, 8, QImage::Format_ARGB32);
            s.fill(Qt::transparent);
            for (int y = 1; y < 7; ++y)
                s.setPixel(1 + 2 * (t % 4), y, spriteColours[0]);
            QVERIFY(render(s, 6, 0, 0, 0).save(dir.filePath(QStringLiteral("clip/f_%1.png").arg(t, 3, 10, QChar('0')))));
        }
        const QString sheet = dir.filePath("walk.png");
        const Run run = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--pick", "4", "--output", sheet,
                                "--fps", "8", "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        const QJsonObject json = run.json();
        QCOMPARE(json["inputs"].toInt(), 13);
        QCOMPARE(json["loop"].toObject()["period"].toInt(), 4);
        QVERIFY(json["loop"].toObject()["found"].toBool());
        QCOMPARE(json["frames"].toArray(), (QJsonArray{0, 1, 2, 3}));
        QCOMPARE(QImage(sheet).size(), QSize(32, 8));
        QFile atlasFile(dir.filePath("walk.json"));
        QVERIFY(atlasFile.open(QIODevice::ReadOnly));
        const QJsonObject atlas = QJsonDocument::fromJson(atlasFile.readAll()).object();
        QCOMPARE(atlas["frames"].toArray().size(), 4);
        QCOMPARE(atlas["frames"].toArray()[0].toObject()["duration"].toInt(), 125);

        const Run frames = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--frames", dir.filePath("out")});
        QVERIFY2(frames.exit == 0, frames.err.constData());
        QCOMPARE(QDir(dir.filePath("out")).entryList({"*.png"}).size(), 13);
    }

    void cliRejectsBadUsage() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("raw.png");
        QVERIFY(render(randomSprite(8, 8, 1), 4, 0, 0, 0).save(raw));
        // pixgen alone opens the window (P6); open with a screen it does not
        // have is a usage error, answered without a display.
        QCOMPARE(pixgen({"open", "nowhere"}).exit, 2);
        QCOMPARE(pixgen({"open", "--help"}).exit, 0);
        QCOMPARE(pixgen({"juggle"}).exit, 2);
        QCOMPARE(pixgen({"pixelate"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--size", "0"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--size", "abc"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--size", "8", "--cell", "4"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--pick", "4"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--method", "magic"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--key", "rainbow"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--start", "3"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", dir.filePath("missing.png")}).exit, 1);
        const Run over = pixgen({"pixelate", raw, "--output", raw});
        QCOMPARE(over.exit, 1);
        QVERIFY(over.err.contains("one of the inputs"));
        QCOMPARE(pixgen({"pixelate", raw, "--palette", "#zzzzzz"}).exit, 1);
        QCOMPARE(pixgen({"pixelate", "--help"}).exit, 0);
        QCOMPARE(pixgen({"--version"}).exit, 0);
    }

    void cliPalette() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString gpl = dir.filePath("game.gpl");
        Run run = pixgen({"palette", "#ff0000,#00ff00", "--output", gpl, "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["colors"].toArray(), (QJsonArray{"#ff0000", "#00ff00"}));
        run = pixgen({"palette", gpl, "--json"});
        QCOMPARE(run.exit, 0);
        QCOMPARE(run.json()["source"].toString(), QStringLiteral("read"));
        QCOMPARE(run.json()["colors"].toArray(), (QJsonArray{"#ff0000", "#00ff00"}));

        const QString raw = dir.filePath("raw.png");
        QVERIFY(noisy(render(randomSprite(16, 16, 8, 2), 6, 0, 0, 0), 2, 3).save(raw));
        run = pixgen({"palette", raw, "--colors", "6", "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["source"].toString(), QStringLiteral("extracted"));
        QCOMPARE(run.json()["colors"].toArray().size(), 6);
        QCOMPARE(pixgen({"palette", raw, "--output", dir.filePath("p.png")}).exit, 2);
    }

    // === Added in the P1 test audit ========================================
    // --- Key: other backgrounds and the hole size limit ---------------------

    void keyGreyBackgroundIsFoundByDistance() {
        // A grey that brightens down the image has no hue to match, so the
        // background is whatever lies near the border's colour. The gradient
        // is wide enough that its ends are further from the median than the
        // "same as the key" distance, so only the tolerance taken from the
        // border keeps them in the background.
        QImage image(40, 40, QImage::Format_RGB32);
        for (int y = 0; y < 40; ++y) {
            const int v = 0x60 + y * 0x40 / 39;
            for (int x = 0; x < 40; ++x)
                image.setPixel(x, y, qRgb(v, v, v));
        }
        for (int y = 10; y < 30; ++y)
            for (int x = 10; x < 30; ++x)
                image.setPixel(x, y, (x < 12 || x > 27 || y < 12 || y > 27) ? qRgb(0x3c, 0x0a, 0x0a) : qRgb(200, 30, 30));
        const Key::Result key = Key::apply(LabImage::fromImage(image));
        QVERIFY(key.keyed);
        QCOMPARE(key.hueTolerance, 0.0f); // too little colour for a hue match
        QVERIFY(key.distanceTolerance >= 0.05f && key.distanceTolerance <= 0.15f);
        int wrong = 0;
        for (int y = 0; y < 40; ++y)
            for (int x = 0; x < 40; ++x)
                wrong += bool(key.foreground[size_t(y) * 40 + x]) != (x >= 10 && x < 30 && y >= 10 && y < 30);
        QVERIFY2(wrong == 0, qPrintable(QStringLiteral("%1 pixels classified wrongly").arg(wrong)));
    }

    void keyFollowsBackgroundDriftingTowardsCrimson() {
        // Models drift magenta toward crimson across the image. The hue
        // tolerance is taken from how far the border itself strays from its
        // median, so both ends of the drift must be background.
        QImage image(48, 48, QImage::Format_RGB32);
        for (int x = 0; x < 48; ++x) {
            const double t = x / 47.0;
            const QRgb c = qRgb(int(255 - 25 * t), int(0 + 10 * t), int(255 - 165 * t)); // magenta to crimson
            for (int y = 0; y < 48; ++y)
                image.setPixel(x, y, c);
        }
        for (int y = 14; y < 34; ++y)
            for (int x = 14; x < 34; ++x)
                image.setPixel(x, y, qRgb(0x20, 0xa0, 0x30));
        const Key::Result key = Key::apply(LabImage::fromImage(image));
        QVERIFY(key.keyed);
        QVERIFY2(key.hueTolerance > 20.0f, qPrintable(QString::number(key.hueTolerance))); // grew past the minimum
        int wrong = 0;
        for (int y = 0; y < 48; ++y)
            for (int x = 0; x < 48; ++x)
                wrong += bool(key.foreground[size_t(y) * 48 + x]) != (x >= 14 && x < 34 && y >= 14 && y < 34);
        QVERIFY2(wrong == 0, qPrintable(QStringLiteral("%1 pixels classified wrongly").arg(wrong)));
    }

    void keyHolesCloseAtExactlyMinHole() {
        // Enclosed areas of the key colour are background from `minHole`
        // pixels up, and a detail of the sprite below that.
        QImage image(40, 40, QImage::Format_RGB32);
        image.fill(magenta);
        auto rect = [&](int x0, int y0, int w, int h, QRgb c) {
            for (int y = y0; y < y0 + h; ++y)
                for (int x = x0; x < x0 + w; ++x)
                    image.setPixel(x, y, c);
        };
        rect(4, 4, 32, 32, qRgb(0x20, 0xa0, 0x30));
        rect(8, 8, 4, 4, magenta);   // 16 pixels
        rect(20, 8, 5, 3, magenta);  // 15 pixels
        rect(8, 24, 2, 2, magenta);  // 4 pixels
        const LabImage lab = LabImage::fromImage(image);
        auto at = [](const Key::Result &k, int x, int y) { return bool(k.foreground[size_t(y) * 40 + x]); };

        const Key::Result byDefault = Key::apply(lab); // minHole 16
        QVERIFY2(!at(byDefault, 9, 9), "a hole of 16 pixels should be closed");
        QVERIFY2(at(byDefault, 21, 9), "a hole of 15 pixels should stay");
        QVERIFY(at(byDefault, 8, 24));
        QVERIFY(at(byDefault, 20, 20)); // the sprite itself

        Key::Options lower;
        lower.minHole = 4;
        const Key::Result small = Key::apply(lab, lower);
        QVERIFY(!at(small, 9, 9));
        QVERIFY(!at(small, 21, 9));
        QVERIFY2(!at(small, 8, 24), "a hole of 4 pixels is closed once minHole is 4");
        QVERIFY(at(small, 20, 20));
    }

    // --- Grid: reduce paths, edges, several frames, masks ---------------------

    void reduceMethodsPickTheirOwnColourFromACell() {
        // One 3x3 cell: eight dark pixels and a red one in the middle. Each
        // method must give its own answer.
        const QRgb darkRgb = qRgb(20, 20, 40), redRgb = qRgb(200, 30, 30);
        QImage cell(3, 3, QImage::Format_RGB32);
        cell.fill(darkRgb);
        cell.setPixel(1, 1, redRgb);
        const LabImage lab = LabImage::fromImage(cell);
        const Grid grid = fixedGrid(3, 1, 1);
        const Lab dark = Oklab::fromRgb(darkRgb), red = Oklab::fromRgb(redRgb);
        auto cellOf = [&](GridFit::Method method) {
            const Reduced r = GridFit::reduce(lab, Mask(), grid, method);
            return r.colors[0];
        };
        QVERIFY2(Oklab::distance(cellOf(GridFit::Method::Centre), red) < 1e-4, "centre takes the middle pixel");
        QVERIFY2(Oklab::distance(cellOf(GridFit::Method::Dominant), dark) < 1e-4, "dominant takes the common colour");
        QVERIFY2(Oklab::distance(cellOf(GridFit::Method::KCentroid), dark) < 1e-4, "k-centroid takes the larger cluster");
        const Lab mean = cellOf(GridFit::Method::Mean);
        const Lab expected{(8 * dark.L + red.L) / 9, (8 * dark.a + red.a) / 9, (8 * dark.b + red.b) / 9};
        QVERIFY2(Oklab::distance(mean, expected) < 1e-4, "mean is the plain average");
    }

    void reduceClipsCellsAtTheImageEdgeForANegativeOffset() {
        // The grid starts two pixels left of and above the image, so the
        // first cell holds only 2x2 pixels, and a fifth column of cells lies
        // wholly outside. Every pixel belongs to the cell its centre is in.
        auto group = [](int v) { return v < 2 ? 0 : 1 + (v - 2) / 4; };
        QImage image(14, 14, QImage::Format_RGB32);
        for (int y = 0; y < 14; ++y)
            for (int x = 0; x < 14; ++x)
                image.setPixel(x, y, qRgb(30 + group(x) * 50, 30 + group(y) * 50, 120));
        const LabImage lab = LabImage::fromImage(image);
        const Reduced r = GridFit::reduce(lab, Mask(), fixedGrid(4, 5, 4, -2, -2), GridFit::Method::Mean);
        QCOMPARE(r.width, 5);
        QCOMPARE(r.height, 4);
        for (int cy = 0; cy < 4; ++cy)
            for (int cx = 0; cx < 5; ++cx) {
                const size_t i = size_t(cy) * 5 + cx;
                if (cx == 4) {
                    QVERIFY2(!r.opaque[i], "a cell beyond the image has no pixels");
                    continue;
                }
                QVERIFY2(r.opaque[i], qPrintable(QStringLiteral("cell %1,%2 should be opaque").arg(cx).arg(cy)));
                const Lab want = Oklab::fromRgb(qRgb(30 + cx * 50, 30 + cy * 50, 120));
                QVERIFY2(Oklab::distance(r.colors[i], want) < 1e-3,
                         qPrintable(QStringLiteral("cell %1,%2 has the wrong colour").arg(cx).arg(cy)));
            }
    }

    void gridOfSeveralFramesIsOneGridEvenWhenTheFirstFrameSaysNothing() {
        // Frame 0 is a flat block with no inner edges, so alone it shows no
        // cell size. The other frames do, and a clip shares one grid.
        QList<QImage> images;
        QImage flatSprite(14, 14, QImage::Format_ARGB32);
        flatSprite.fill(spriteColours[2]);
        images << render(flatSprite, 6, 3, 2, 4);
        for (int i = 1; i < 5; ++i)
            images << noisy(render(randomSprite(14, 14, 200 + i, 0), 6, 3, 2, 4), 2, 60 + i);
        QList<LabImage> labs;
        QList<Mask> masks;
        for (const QImage &image : images) {
            labs << LabImage::fromImage(image);
            masks << Key::apply(labs.last()).foreground;
        }
        QList<const LabImage *> imagePointers;
        QList<const Mask *> maskPointers;
        for (int i = 0; i < labs.size(); ++i) {
            imagePointers << &labs[i];
            maskPointers << &masks[i];
        }
        const Grid shared = GridFit::detect(imagePointers, maskPointers);
        QVERIFY2(std::fabs(shared.period - 6) < 0.15, qPrintable(QString::number(shared.period)));
        QVERIFY(std::fabs(std::remainder(shared.offsetX - 3, shared.period)) < 0.6);
        QVERIFY(std::fabs(std::remainder(shared.offsetY - 2, shared.period)) < 0.6);
        // The first frame on its own does not find it.
        const Grid alone = GridFit::detect(labs[0], masks[0]);
        QVERIFY2(std::fabs(alone.period - 6) > 0.5, "frame 0 alone should not show the cell size; the test is vacuous otherwise");
    }

    void gridDetectionCountsOnlyTheMaskedPixels() {
        // A small sprite on 5-pixel cells over a large background of stripes
        // 7 pixels apart that are not part of the sprite. With the sprite's
        // mask the stripes are ignored; without it they win.
        const QImage sprite = randomSprite(8, 8, 77, 0);
        const int scale = 5, ox = 60, oy = 60;
        QImage image(160, 160, QImage::Format_RGB32);
        Mask mask(160 * 160, 0);
        for (int y = 0; y < 160; ++y)
            for (int x = 0; x < 160; ++x) {
                QRgb c = (x % 7) < 3 ? qRgb(30, 60, 140) : qRgb(120, 170, 230);
                const int sx = x - ox, sy = y - oy;
                if (sx >= 0 && sy >= 0 && sx / scale < 8 && sy / scale < 8) {
                    c = sprite.pixel(sx / scale, sy / scale);
                    mask[size_t(y) * 160 + x] = 1;
                }
                image.setPixel(x, y, c);
            }
        const LabImage lab = LabImage::fromImage(image);
        const Grid masked = GridFit::detect(lab, mask);
        QVERIFY2(std::fabs(masked.period - 5) < 0.15, qPrintable(QString::number(masked.period)));
        QVERIFY2(std::fabs(std::remainder(masked.offsetX - ox, masked.period)) < 0.6,
                 qPrintable(QString::number(masked.offsetX)));
        const Grid unmasked = GridFit::detect(lab, Mask());
        QVERIFY2(std::fabs(unmasked.period - 5) > 0.5, "without the mask the stripes should win; the test is vacuous otherwise");
    }

    // --- Palette -------------------------------------------------------------

    void paletteParsesWindowsLineEndings() {
        // Palette files from Windows editors end lines with CR LF, and a
        // blank line must not be taken for a malformed colour.
        QCOMPARE(Palette::parse("GIMP Palette\r\nName: win\r\nColumns: 2\r\n#\r\n\r\n255 0 0\tred\r\n  0 255   0 green\r\n"),
                 (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0)}));
        QCOMPARE(Palette::parse("ff0000\r\n\r\n00ff00 ; green\r\n// done\r\n"),
                 (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0)}));
    }

    void paletteHashStartsAColourOrAComment() {
        // "#" before six hex digits is a colour; "#" followed by a space is a
        // comment line, as Lospec and many editors write them.
        QString error;
        QCOMPARE(Palette::parse("# Lospec export\n#\n#1a1b26\n", &error),
                 (QList<QRgb>{qRgb(0x1a, 0x1b, 0x26)}));
        // A seven-digit "colour" is neither, and must say so.
        QVERIFY(Palette::parse("#1a1b26f", &error).isEmpty());
        QVERIFY(error.contains("#1a1b26f"));
        // Comment lines may come anywhere, not only before the first colour.
        QCOMPARE(Palette::parse("#1a1b26\n# shadows\nff0000\n", &error),
                 (QList<QRgb>{qRgb(0x1a, 0x1b, 0x26), qRgb(255, 0, 0)}));
    }

    void paletteGplColourNamesMayContainAColon() {
        // A GIMP palette line is "R G B name", and the name is free text.
        QString error;
        const QList<QRgb> colours = Palette::parse("GIMP Palette\nName: x\n255 0 0 Red: bright\n0 255 0 Green\n", &error);
        QCOMPARE(colours, (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0)}));
    }

    void paletteExtractFollowsTheWeights() {
        // Four greys that fall into one cluster, and white. When one of the
        // greys and the white each stand for a thousand pixels, the palette's
        // grey is that grey and not the middle of the four.
        const QList<QRgb> greys = {qRgb(40, 40, 40), qRgb(60, 60, 60), qRgb(80, 80, 80), qRgb(100, 100, 100)};
        std::vector<Lab> colours;
        for (QRgb c : greys)
            colours.push_back(Oklab::fromRgb(c));
        colours.push_back(Oklab::fromRgb(qRgb(250, 250, 250)));
        std::vector<double> even(colours.size(), 1.0), heavy = even;
        heavy[3] = heavy[4] = 1000;
        const QList<QRgb> unweighted = Palette::extract(colours, even, 2);
        const QList<QRgb> weighted = Palette::extract(colours, heavy, 2);
        QCOMPARE(weighted, (QList<QRgb>{greys[3], qRgb(250, 250, 250)}));
        QVERIFY2(!unweighted.contains(greys[3]), "without weights the grey is a middle one; the test is vacuous otherwise");
        // Weights shorter than the colours count the missing ones as 1.
        const QList<QRgb> shortWeights = Palette::extract(colours, std::vector<double>{1, 1}, 2);
        QCOMPARE(shortWeights, unweighted);
    }

    void paletteExtractFromSpritesIgnoresTransparentPixels() {
        // A transparent pixel keeps whatever colour its cell had; it must not
        // reach the palette.
        Reduced r = flat(2, 1, Oklab::fromRgb(qRgb(30, 90, 200)));
        r.colors[1] = Oklab::fromRgb(qRgb(255, 0, 255));
        r.opaque[1] = 0;
        const QList<QRgb> palette = Palette::extract(QList<const Reduced *>{&r}, 8);
        QCOMPARE(palette, (QList<QRgb>{qRgb(30, 90, 200)}));
        QVERIFY(Palette::extract(QList<const Reduced *>{}, 8).isEmpty());
    }

    void paletteExtractAsksForAtLeastOneColour() {
        std::vector<Lab> colours;
        for (QRgb c : spriteColours)
            colours.push_back(Oklab::fromRgb(c));
        const QList<QRgb> palette = Palette::extract(colours, std::vector<double>(colours.size(), 1.0), 0);
        QCOMPARE(palette.size(), 1);
        QVERIFY(spriteColours.contains(palette[0]));
    }

    void ditherPatternsHaveTheirOwnDensity() {
        // A colour 30% of the way from one grey to the next: a 2x2 matrix has
        // four levels and turns on one pixel of four, at the top left; a 4x4
        // matrix has sixteen and turns on five of sixteen.
        const QList<QRgb> greys = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        const std::vector<Lab> lab = Palette::toLab(greys);
        const Lab third{lab[0].L + 0.3f * (lab[1].L - lab[0].L), lab[0].a + 0.3f * (lab[1].a - lab[0].a),
                        lab[0].b + 0.3f * (lab[1].b - lab[0].b)};
        const Reduced sprite = flat(8, 8, third);
        Palette::MapOptions options;
        options.dither = Palette::Dither::Bayer2;
        const Indexed two = Palette::map(sprite, greys, options);
        QCOMPARE(int(std::count(two.index.begin(), two.index.end(), 1)), 16);
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x)
                QCOMPARE(two.index[size_t(y) * 8 + x], (x % 2 == 0 && y % 2 == 0) ? 1 : 0);
        options.dither = Palette::Dither::Bayer4;
        const Indexed four = Palette::map(sprite, greys, options);
        QCOMPARE(int(std::count(four.index.begin(), four.index.end(), 1)), 20);
    }

    void ditherSpreadLimitsWhatIsMixed() {
        // Two greys 0.0x apart mix by default, and not when the spread is
        // smaller than their distance.
        const QList<QRgb> greys = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        const std::vector<Lab> lab = Palette::toLab(greys);
        QVERIFY(Oklab::distance(lab[0], lab[1]) > 0.02f && Oklab::distance(lab[0], lab[1]) < 0.15f);
        const Reduced mid = flat(8, 8, midpoint(lab[0], lab[1]));
        Palette::MapOptions options;
        options.dither = Palette::Dither::Bayer4;
        const Indexed mixed = Palette::map(mid, greys, options);
        QVERIFY(std::count(mixed.index.begin(), mixed.index.end(), 0) > 0 && std::count(mixed.index.begin(), mixed.index.end(), 1) > 0);
        options.ditherSpread = 0.01f;
        const Indexed flatMapped = Palette::map(mid, greys, options);
        const int first = flatMapped.index[0];
        QCOMPARE(int(std::count(flatMapped.index.begin(), flatMapped.index.end(), first)), 64);
    }

    // --- Temporal -------------------------------------------------------------

    void holdThresholdDecidesHowMuchWorseAnOldColourMayBe() {
        // The measured colour lies 55% of the way to the second grey, so the
        // second is the nearest, by a margin smaller than the default
        // threshold. At 0.02 the pixel keeps its old colour; at 0 it moves.
        const QList<QRgb> greys = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        const std::vector<Lab> lab = Palette::toLab(greys);
        const Lab measuredColour{lab[0].L + 0.55f * (lab[1].L - lab[0].L), lab[0].a + 0.55f * (lab[1].a - lab[0].a),
                                 lab[0].b + 0.55f * (lab[1].b - lab[0].b)};
        const QList<Reduced> measured = {flat(1, 1, lab[0]), flat(1, 1, measuredColour)};
        QList<Indexed> held;
        held << Palette::map(measured[0], greys) << Palette::map(measured[1], greys);
        QCOMPARE(held[1].index[0], 1);
        QList<Indexed> strict = held;
        Temporal::hold(held, measured, greys, 0.02f);
        QCOMPARE(held[1].index[0], 0);
        Temporal::hold(strict, measured, greys, 0.0f);
        QCOMPARE(strict[1].index[0], 1);
    }

    void holdLeavesAFrameOfAnotherShapeAlone() {
        const QList<QRgb> greys = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        const std::vector<Lab> lab = Palette::toLab(greys);
        const Lab nearSecond{lab[0].L + 0.55f * (lab[1].L - lab[0].L), lab[0].a + 0.55f * (lab[1].a - lab[0].a),
                             lab[0].b + 0.55f * (lab[1].b - lab[0].b)};
        // Frame 0 is 2x2; frame 1 has as many pixels but is 4x1, so pixel
        // positions do not correspond and the hold must not compare them.
        const Reduced first = flat(2, 2, lab[0]);
        Reduced second = flat(4, 1, nearSecond);
        QList<Indexed> frames = {Palette::map(first, greys), Palette::map(second, greys)};
        const QList<Indexed> before = frames;
        Temporal::hold(frames, {first, second}, greys, 0.02f);
        QCOMPARE(frames[1].index, before[1].index);
        QCOMPARE(frames[1].index[0], 1);
    }

    void flickerSkipsTriplesOfDifferentSizes() {
        Indexed a, b, c;
        a.width = b.width = 2;
        a.height = b.height = 1;
        c.width = 3;
        c.height = 1;
        a.index = {0, 0};
        b.index = {1, 0};
        c.index = {0, 0, 0};
        QCOMPARE(Temporal::flicker({a, b, c}), 0.0);
    }

    // --- Cycle ----------------------------------------------------------------

    void cycleMinPeriodSkipsShorterReturns() {
        // A loop of 4, whose multiples (8, 12) also return. Asking for a
        // period of at least 5 gives the next return, and 0 or 1 is read as
        // the smallest period that can be told from noise, 2.
        const QList<Reduced> clip = sweep(33, 4);
        QCOMPARE(Cycle::detect(clip).period, 4);
        QCOMPARE(Cycle::detect(clip, 1).period, 4);
        QCOMPARE(Cycle::detect(clip, 0).period, 4);
        const Cycle::Result later = Cycle::detect(clip, 5);
        QVERIFY(later.found);
        QCOMPARE(later.period, 8);
    }

    void cycleOfAClipTooShortToCompareIsNotFound() {
        for (int n = 0; n <= 2; ++n) {
            const Cycle::Result r = Cycle::detect(sweep(n, 8));
            QVERIFY(!r.found);
            QCOMPARE(r.period, n); // the whole clip
            QVERIFY(r.byLag.isEmpty());
        }
        // 10 frames of a loop of 8: only 2 pairs exist at lag 8, too few to
        // trust, so no return is claimed.
        const Cycle::Result r = Cycle::detect(sweep(10, 8));
        QVERIFY(!r.found);
        QCOMPARE(r.period, 10);
    }

    // --- Sheet ----------------------------------------------------------------

    void sheetAtlasWithoutColumnsIsOneRow() {
        for (int columns : {0, -1, 5, 9}) { // 0 and below, exactly the count, more than the count
            const QJsonObject atlas = Sheet::atlas(5, QSize(3, 2), columns, "s.png", 100);
            const QJsonArray list = atlas["frames"].toArray();
            QCOMPARE(list.size(), 5);
            for (int i = 0; i < 5; ++i)
                QCOMPARE(list[i].toObject()["frame"].toObject(), (QJsonObject{{"x", 3 * i}, {"y", 0}, {"w", 3}, {"h", 2}}));
            QCOMPARE(atlas["meta"].toObject()["size"].toObject(), (QJsonObject{{"w", 15}, {"h", 2}}));
        }
        // Three columns for five frames: two rows, the last one short.
        const QJsonObject wrapped = Sheet::atlas(5, QSize(3, 2), 3, "s.png", 100);
        QCOMPARE(wrapped["frames"].toArray()[4].toObject()["frame"].toObject(), (QJsonObject{{"x", 3}, {"y", 2}, {"w", 3}, {"h", 2}}));
        QCOMPARE(wrapped["meta"].toObject()["size"].toObject(), (QJsonObject{{"w", 9}, {"h", 4}}));
        // No frames: an empty list, not a division by zero.
        QVERIFY(Sheet::atlas(0, QSize(3, 2), 0, "s.png", 100)["frames"].toArray().isEmpty());
        // The default frame name.
        QCOMPARE(Sheet::atlas(1, QSize(3, 2), 0, "s.png", 100)["frames"].toArray()[0].toObject()["filename"].toString(),
                 QStringLiteral("frame 0"));
    }

    void sheetPackKeepsAFrameOfAnotherSizeInsideItsCell() {
        QImage big(4, 2, QImage::Format_ARGB32), small(2, 1, QImage::Format_ARGB32);
        big.fill(qRgba(1, 2, 3, 255));
        small.fill(qRgba(9, 8, 7, 255));
        const QImage sheet = Sheet::pack({big, small, big}, 0);
        QCOMPARE(sheet.size(), QSize(12, 2));
        QCOMPARE(sheet.pixel(4, 0), qRgba(9, 8, 7, 255));
        QCOMPARE(sheet.pixel(5, 0), qRgba(9, 8, 7, 255));
        QCOMPARE(qAlpha(sheet.pixel(6, 0)), 0); // the rest of the small frame's cell
        QCOMPARE(qAlpha(sheet.pixel(4, 1)), 0);
        QCOMPARE(sheet.pixel(8, 0), qRgba(1, 2, 3, 255));
        QVERIFY(Sheet::pack({}, 2).isNull());
    }

    // --- Finish ---------------------------------------------------------------

    // A clip of a grey square whose measured colour wobbles either side of the
    // boundary between two palette greys, one step of 5% per frame.
    static QList<QImage> wobblingClip(int count) {
        const QList<QRgb> greys = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        const std::vector<Lab> lab = Palette::toLab(greys);
        QList<QImage> frames;
        for (int t = 0; t < count; ++t) {
            const float f = t % 2 ? 0.55f : 0.45f;
            const QRgb c = Oklab::toRgb(Lab{lab[0].L + f * (lab[1].L - lab[0].L), lab[0].a + f * (lab[1].a - lab[0].a),
                                            lab[0].b + f * (lab[1].b - lab[0].b)});
            QImage sprite(6, 6, QImage::Format_ARGB32);
            sprite.fill(c);
            frames << render(sprite, 4, 4, 4, 4);
        }
        return frames;
    }

    void finishHoldKeepsAClipSteadyAndZeroTurnsItOff() {
        FinishRecipe recipe;
        recipe.palette = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        recipe.grid.period = 4;
        const QList<QImage> clip = wobblingClip(6);
        const Finished held = finish(clip, recipe);
        QVERIFY2(held.ok(), qPrintable(held.error));
        QCOMPARE(held.flickerBefore, 1.0);
        QCOMPARE(held.flicker, 0.0);
        for (const QImage &s : held.sprites)
            QCOMPARE(s, held.sprites.first());

        recipe.hold = 0;
        const Finished off = finish(clip, recipe);
        QVERIFY2(off.ok(), qPrintable(off.error));
        QCOMPARE(off.flickerBefore, 1.0);
        QCOMPARE(off.flicker, 1.0); // nothing was held
        QVERIFY(off.sprites[0] != off.sprites[1]);

        // The recipe's value is the threshold: one smaller than the margin by
        // which the wobbling colour wins holds nothing.
        recipe.hold = 0.001f;
        const Finished slight = finish(clip, recipe);
        QVERIFY2(slight.ok(), qPrintable(slight.error));
        QCOMPARE(slight.flicker, 1.0);
    }

    void finishHoldsATwoFrameClip() {
        // The hold works on any two neighbouring frames; only the flicker
        // measure needs three. A two-frame clip must not shimmer either.
        FinishRecipe recipe;
        recipe.palette = {qRgb(0x60, 0x60, 0x60), qRgb(0x70, 0x70, 0x70)};
        recipe.grid.period = 4;
        const Finished done = finish(wobblingClip(2), recipe);
        QVERIFY2(done.ok(), qPrintable(done.error));
        QCOMPARE(done.sprites[1], done.sprites[0]);
    }

    // --- Commands (the built app), added in the P1 test audit -----------------

    void cliWritesBesideTheInputByDefault() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        // One image: <name>-pixel.png in the image's folder.
        const QString raw = dir.filePath("hero.png");
        QVERIFY(render(randomSprite(8, 8, 4), 6, 0, 0, 0).save(raw));
        Run run = pixgen({"pixelate", raw, "--size", "8", "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["written"].toArray(), QJsonArray{dir.filePath("hero-pixel.png")});
        QCOMPARE(QImage(dir.filePath("hero-pixel.png")).size(), QSize(8, 8));

        // A folder of frames: the sheet and its atlas go beside the folder,
        // not inside it, where the next run would read them as frames.
        const QStringList clip = writeBarClip(dir.filePath("clip"), 4);
        QVERIFY(!clip.isEmpty());
        const int before = QDir(dir.filePath("clip")).entryList(QDir::Files).size();
        run = pixgen({"pixelate", dir.filePath("clip") + "/", "--size", "8", "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["written"].toArray(),
                 (QJsonArray{dir.filePath("clip-sheet.png"), dir.filePath("clip-sheet.json")}));
        QCOMPARE(QImage(dir.filePath("clip-sheet.png")).size(), QSize(32, 8));
        QCOMPARE(QDir(dir.filePath("clip")).entryList(QDir::Files).size(), before);

        // Several named files: beside the first, named after it.
        run = pixgen({"pixelate", clip[0], clip[1], "--size", "8", "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["written"].toArray(),
                 (QJsonArray{dir.filePath("clip/f_000-sheet.png"), dir.filePath("clip/f_000-sheet.json")}));
    }

    void cliFramesFolderGetsOneNumberedPngPerKeptFrame() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        QVERIFY(!writeBarClip(dir.filePath("clip"), 13).isEmpty());
        const Run run = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--pick", "4", "--start", "4",
                                "--frames", dir.filePath("out"), "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        // Named by position among the kept frames (not by their number in the clip), three digits, and no sheet
        // or atlas beside them.
        const QStringList names = QDir(dir.filePath("out")).entryList(QDir::Files, QDir::Name);
        QCOMPARE(names, (QStringList{"frame-000.png", "frame-001.png", "frame-002.png", "frame-003.png"}));
        QVERIFY(!QFile::exists(dir.filePath("clip-sheet.png")));
        QCOMPARE(run.json()["written"].toArray().size(), 4);
        QCOMPARE(run.json()["frames"].toArray(), (QJsonArray{4, 5, 6, 7}));
        QCOMPARE(QImage(dir.filePath("out/frame-003.png")).size(), QSize(8, 8));
    }

    void cliSheetColumnsPreviewAndAtlas() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        QVERIFY(!writeBarClip(dir.filePath("clip"), 6).isEmpty());
        const QString sheet = dir.filePath("walk.png");
        const Run run = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--columns", "3", "--preview", "4",
                                "--output", sheet, "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(QImage(sheet).size(), QSize(24, 16)); // 3 columns, 2 rows of 8x8
        QCOMPARE(QImage(dir.filePath("walk-x4.png")).size(), QSize(96, 64));
        const QJsonObject atlas = QJsonDocument::fromJson(readAll(dir.filePath("walk.json"))).object();
        QCOMPARE(atlas["meta"].toObject()["size"].toObject(), (QJsonObject{{"w", 24}, {"h", 16}}));
        QCOMPARE(atlas["meta"].toObject()["image"].toString(), QStringLiteral("walk.png"));
        const QJsonArray frames = atlas["frames"].toArray();
        QCOMPARE(frames.size(), 6);
        QCOMPARE(frames[4].toObject()["frame"].toObject(), (QJsonObject{{"x", 8}, {"y", 8}, {"w", 8}, {"h", 8}}));
        QCOMPARE(frames[0].toObject()["duration"].toInt(), 83); // 12 fps by default
        QCOMPARE(run.json()["written"].toArray().size(), 3);    // sheet, preview, atlas

        QCOMPARE(pixgen({"pixelate", dir.filePath("clip"), "--preview", "33"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", dir.filePath("clip"), "--preview", "0"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", dir.filePath("clip"), "--columns", "1025"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", dir.filePath("clip"), "--fps", "0"}).exit, 2);
    }

    void cliUsesAPaletteFromAFile() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QList<QRgb> palette = {qRgb(0x10, 0x10, 0x20), qRgb(0xe8, 0xe8, 0xd0), qRgb(0x30, 0x90, 0x40)};
        const QString raw = dir.filePath("raw.png");
        QVERIFY(render(randomSprite(12, 12, 6), 6, 0, 0, 0).save(raw));
        const QMap<QString, QString> files = {{"p.gpl", Palette::toGpl(palette, "p")}, {"p.hex", Palette::toHex(palette)}};
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            QFile f(dir.filePath(it.key()));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(it.value().toUtf8());
            f.close();
            const QString out = dir.filePath(it.key() + ".png");
            const Run run = pixgen({"pixelate", raw, "--size", "12", "--palette", dir.filePath(it.key()), "--output", out,
                                    "--json"});
            QVERIFY2(run.exit == 0, run.err.constData());
            QCOMPARE(run.json()["palette"].toObject()["source"].toString(), QStringLiteral("given"));
            QCOMPARE(run.json()["palette"].toObject()["colors"].toArray(),
                     (QJsonArray{"#101020", "#e8e8d0", "#309040"}));
            const QImage sprite(out);
            QSet<QRgb> seen;
            for (int y = 0; y < sprite.height(); ++y)
                for (int x = 0; x < sprite.width(); ++x)
                    if (qAlpha(sprite.pixel(x, y)))
                        seen.insert(sprite.pixel(x, y));
            QVERIFY(!seen.isEmpty());
            for (QRgb c : seen)
                QVERIFY2(palette.contains(c), qPrintable(it.key() + " " + Palette::hexName(c)));
        }
    }

    void cliDitherMixesTwoPaletteColours() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("grey.png");
        // A grey square 44% of the way from the first palette grey to the
        // second, with a transparent margin so there is a background to key.
        // A 2x2 matrix turns half the pixels to the second grey, a 4x4 matrix
        // 7 of 16, so the two patterns can be told apart by their counts.
        QImage sprite(10, 10, QImage::Format_ARGB32);
        sprite.fill(Qt::transparent);
        for (int y = 1; y < 9; ++y)
            for (int x = 1; x < 9; ++x)
                sprite.setPixel(x, y, qRgb(0x66, 0x66, 0x66));
        QVERIFY(render(sprite, 4, 0, 0, 0).save(raw));
        bool allRan = true;
        auto secondGrey = [&](const QString &dither, int *colours) {
            const QString out = dir.filePath(dither + ".png");
            const Run run = pixgen({"pixelate", raw, "--size", "10", "--palette", "#585858,#787878", "--dither", dither,
                                    "--output", out});
            allRan = allRan && run.exit == 0;
            QSet<QRgb> seen;
            int count = 0;
            const QImage image(out);
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if (qAlpha(image.pixel(x, y))) {
                        seen.insert(image.pixel(x, y));
                        count += image.pixel(x, y) == qRgb(0x78, 0x78, 0x78);
                    }
            *colours = int(seen.size());
            return count;
        };
        int colours = 0;
        QCOMPARE(secondGrey("none", &colours), 0); // all 64 pixels take the nearest
        QCOMPARE(colours, 1);
        QCOMPARE(secondGrey("bayer2", &colours), 32);
        QCOMPARE(colours, 2);
        QCOMPARE(secondGrey("bayer4", &colours), 28);
        QCOMPARE(colours, 2);
        QVERIFY(allRan);
        const Run bad = pixgen({"pixelate", raw, "--dither", "floyd"});
        QCOMPARE(bad.exit, 2);
        QVERIFY(bad.err.contains("floyd"));
    }

    void cliJsonSaysWhatItDid() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("raw.png");
        QVERIFY(noisy(render(randomSprite(16, 16, 3, 2), 8, 4, 4, 4), 2, 1).save(raw));
        // Detected grid, extracted palette, one image.
        QJsonObject json = pixgen({"pixelate", raw, "--output", dir.filePath("a.png"), "--json"}).json();
        QCOMPARE(json["inputs"].toInt(), 1);
        QCOMPARE(json["method"].toString(), QStringLiteral("kcentroid"));
        QCOMPARE(json["palette"].toObject()["source"].toString(), QStringLiteral("extracted"));
        QVERIFY(json["grid"].toObject().contains("confidence"));
        QCOMPARE(json["key"].toObject()["colour"].toString().size(), 7);
        QVERIFY(json["key"].toObject()["hueTolerance"].toDouble() >= 20.0);
        QVERIFY(json["key"].toObject()["removed"].toDouble() > 0.0);
        QVERIFY2(!json.contains("frames") && !json.contains("flicker") && !json.contains("loop"),
                 "one image has no clip fields");
        // A cell size given, a method named, no keying: nothing is "detected".
        json = pixgen({"pixelate", raw, "--cell", "8", "--method", "center", "--key", "none", "--output",
                       dir.filePath("b.png"), "--json"}).json();
        QCOMPARE(json["method"].toString(), QStringLiteral("centre"));
        QCOMPARE(json["grid"].toObject()["cell"].toDouble(), 8.0);
        QVERIFY(!json["grid"].toObject()["detected"].toBool());
        QVERIFY(!json["grid"].toObject().contains("confidence"));
        QCOMPARE(json["key"].toObject()["mode"].toString(), QStringLiteral("none"));
        QVERIFY(!json["key"].toObject().contains("colour"));
        // A clip adds its fields, and a loop only when asked for.
        QVERIFY(!writeBarClip(dir.filePath("clip"), 9).isEmpty());
        json = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--output", dir.filePath("c.png"), "--json"}).json();
        QCOMPARE(json["frames"].toArray().size(), 9);
        QVERIFY(json["flicker"].toObject().contains("before") && json["flicker"].toObject().contains("after"));
        QVERIFY(!json.contains("loop"));
        json = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--pick", "4", "--period", "4", "--output",
                       dir.filePath("d.png"), "--json"}).json();
        QCOMPARE(json["loop"].toObject()["period"].toInt(), 4);
        QVERIFY(json["loop"].toObject()["found"].toBool());
        // A clip that never repeats: nothing is found unless the period is given, and
        // a period that is given counts as found.
        QDir().mkpath(dir.filePath("still"));
        const QStringList one = writeBarClip(dir.filePath("one"), 1);
        QVERIFY(!one.isEmpty());
        for (int i = 0; i < 6; ++i)
            QVERIFY(QFile::copy(one[0], dir.filePath(QStringLiteral("still/s%1.png").arg(i))));
        json = pixgen({"pixelate", dir.filePath("still"), "--size", "8", "--pick", "2", "--output", dir.filePath("e.png"),
                       "--json"}).json();
        QVERIFY(!json["loop"].toObject()["found"].toBool());
        QCOMPARE(json["loop"].toObject()["period"].toInt(), 6);
        json = pixgen({"pixelate", dir.filePath("still"), "--size", "8", "--pick", "2", "--period", "3", "--output",
                       dir.filePath("f.png"), "--json"}).json();
        QVERIFY(json["loop"].toObject()["found"].toBool());
        QCOMPARE(json["loop"].toObject()["period"].toInt(), 3);
        QCOMPARE(json["frames"].toArray(), (QJsonArray{0, 1}));
    }

    void cliNeverWritesOverAnInput() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QStringList clip = writeBarClip(dir.filePath("clip"), 4);
        QVERIFY(!clip.isEmpty());
        const QByteArray before = readAll(clip[2]);
        // The output is one of the frames, spelled a different way.
        const Run run = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--output",
                                dir.filePath("clip/../clip/./f_002.png")});
        QCOMPARE(run.exit, 1);
        QVERIFY(run.err.contains("one of the inputs"));
        QCOMPARE(readAll(clip[2]), before);
        QVERIFY(!QFile::exists(dir.filePath("clip/f_002.json")));
    }

    void cliFramesFolderMayNotBeTheInputFolder() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        // Inputs that happen to be named like pixgen's own frame files.
        const QStringList clip = writeBarClip(dir.filePath("clip"), 4, "frame-");
        QVERIFY(!clip.isEmpty());
        QCOMPARE(QFileInfo(clip[1]).fileName(), QStringLiteral("frame-001.png"));
        const QByteArray before = readAll(clip[1]);
        const Run run = pixgen({"pixelate", dir.filePath("clip"), "--size", "8", "--frames", dir.filePath("clip")});
        QCOMPARE(run.exit, 1);
        QVERIFY(readAll(clip[1]) == before);
    }

    void cliPaletteWritesHexAndGplFiles() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        Run run = pixgen({"palette", "#FF0000,#00ff00", "--output", dir.filePath("two.hex"), "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(readAll(dir.filePath("two.hex")), QByteArray("ff0000\n00ff00\n"));
        QCOMPARE(run.json()["written"].toString(), dir.filePath("two.hex"));
        // The suffix is read without regard to case.
        run = pixgen({"palette", "#ff0000", "--output", dir.filePath("up.HEX")});
        QCOMPARE(run.exit, 0);
        QCOMPARE(readAll(dir.filePath("up.HEX")), QByteArray("ff0000\n"));
        run = pixgen({"palette", "#ff0000,#00ff00", "--output", dir.filePath("game.gpl")});
        QCOMPARE(run.exit, 0);
        const QByteArray gpl = readAll(dir.filePath("game.gpl"));
        QVERIFY(gpl.startsWith("GIMP Palette\nName: game\n"));
        QCOMPARE(Palette::parse(QString::fromUtf8(gpl)), (QList<QRgb>{qRgb(255, 0, 0), qRgb(0, 255, 0)}));
        // A wrong suffix is a usage error and writes nothing.
        run = pixgen({"palette", "#ff0000", "--output", dir.filePath("bad.txt")});
        QCOMPARE(run.exit, 2);
        QVERIFY(!QFile::exists(dir.filePath("bad.txt")));
        // An image and a colour list cannot be mixed.
        const QString raw = dir.filePath("raw.png");
        QVERIFY(render(randomSprite(8, 8, 2), 4, 0, 0, 0).save(raw));
        QCOMPARE(pixgen({"palette", raw, "#ff0000"}).exit, 2);
        // The colours extracted from an image are what the file holds.
        run = pixgen({"palette", raw, "--colors", "4", "--output", dir.filePath("x.hex"), "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QStringList fromFile = QString::fromUtf8(readAll(dir.filePath("x.hex"))).split('\n', Qt::SkipEmptyParts);
        QStringList fromJson;
        for (const QJsonValue &v : run.json()["colors"].toArray())
            fromJson << v.toString().mid(1);
        QCOMPARE(fromFile, fromJson);
        QCOMPARE(fromFile.size(), 4);
    }

    // --- Found in review --------------------------------------------------

    void reduceCentreTakesTheSpritePixelNearestTheMiddle() {
        // A 5x5 cell whose middle row is red and the rest blue, with the
        // first two rows keyed out: the masked list's middle is blue, but
        // the sprite pixel nearest the cell's middle is red.
        QImage image(5, 5, QImage::Format_RGB32);
        image.fill(qRgb(0, 0, 255));
        for (int x = 0; x < 5; ++x)
            image.setPixel(x, 2, qRgb(255, 0, 0));
        Mask mask(25, 1);
        for (int i = 0; i < 10; ++i)
            mask[i] = 0;
        Grid grid;
        grid.period = grid.periodY = 5;
        grid.columns = grid.rows = 1;
        const Reduced r = GridFit::reduce(LabImage::fromImage(image), mask, grid, GridFit::Method::Centre, 0.5);
        QVERIFY(r.opaque[0]);
        QCOMPARE(Oklab::toRgb(r.colors[0]), qRgb(255, 0, 0));
    }

    void finishWithAGivenPaletteStillRefusesAnEmptySprite() {
        QImage empty(64, 64, QImage::Format_RGB32);
        empty.fill(magenta);
        FinishRecipe recipe;
        recipe.palette = {qRgb(0, 0, 0), qRgb(255, 255, 255)};
        const Finished done = finish({empty}, recipe);
        QVERIFY(!done.ok());
        QVERIFY(done.error.contains("empty"));
    }

    void gridLongestSideKeepsCellsSquare() {
        const LabImage lab = LabImage::fromImage(plain(256, 128));
        GridFit::Hints hints;
        hints.longest = 16;
        const Grid grid = GridFit::detect(lab, Mask(), hints);
        QCOMPARE(grid.period, 16.0);
        QCOMPARE(grid.periodY, 16.0);
        QCOMPARE(grid.columns, 16);
        QCOMPARE(grid.rows, 8);
    }

    void cliSizeNFollowsTheImagesShape() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("wide.png");
        QVERIFY(render(randomSprite(32, 16, 4, 2), 8, 0, 0, 0).save(raw)); // 256x128
        Run run = pixgen({"pixelate", raw, "--size", "16", "--output", dir.filePath("a.png"), "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["size"].toArray(), (QJsonArray{16, 8}));
        run = pixgen({"pixelate", raw, "--size", "16x16", "--output", dir.filePath("b.png"), "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(run.json()["size"].toArray(), (QJsonArray{16, 16})); // WxH is taken as given
    }

    void cliPaletteNeverWritesOverItsInput() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString hex = dir.filePath("mine.hex");
        QFile file(hex);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("; my colours\n1a1b26\nff9e64\n");
        file.close();
        const QByteArray before = readAll(hex);
        const Run run = pixgen({"palette", hex, "--output", hex});
        QCOMPARE(run.exit, 1);
        QVERIFY(run.err.contains("one of the inputs"));
        QCOMPARE(readAll(hex), before);
    }

    void cliSaysAMissingPaletteFileIsMissing() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("raw.png");
        QVERIFY(render(randomSprite(8, 8, 1), 6, 0, 0, 0).save(raw));
        Run run = pixgen({"pixelate", raw, "--palette", dir.filePath("typo.gpl")});
        QCOMPARE(run.exit, 1);
        QVERIFY2(run.err.contains("No such file"), run.err.constData());
        run = pixgen({"palette", "game.hex"});
        QCOMPARE(run.exit, 1);
        QVERIFY2(run.err.contains("No such file"), run.err.constData());
    }

    void cliOutputMayGoIntoANewFolder() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("raw.png");
        QVERIFY(render(randomSprite(8, 8, 1), 6, 0, 0, 0).save(raw));
        const QString out = dir.filePath("new/deeper/sprite.png");
        const Run run = pixgen({"pixelate", raw, "--output", out});
        QVERIFY2(run.exit == 0, run.err.constData());
        QVERIFY(QFileInfo(out).isFile());
        const QString gpl = dir.filePath("palettes/game.gpl");
        QCOMPARE(pixgen({"palette", "#ff0000", "--output", gpl}).exit, 0);
        QVERIFY(QFileInfo(gpl).isFile());
    }

    void cliRejectsNotANumber() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        const QString raw = dir.filePath("raw.png");
        QVERIFY(render(randomSprite(8, 8, 1), 6, 0, 0, 0).save(raw));
        QCOMPARE(pixgen({"pixelate", raw, "--cell", "nan"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--alpha", "nan"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--hold", "nan"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--cell", "inf"}).exit, 2);
        QCOMPARE(pixgen({"pixelate", raw, "--preview", "1"}).exit, 2);
    }

    void cliPreviewStopsAt8192PixelsASide() {
        if (qEnvironmentVariableIsEmpty("PIXGEN_BINARY"))
            QSKIP("PIXGEN_BINARY is not set; bin/test sets it");
        QTemporaryDir dir;
        // A 1000x10 sprite: 32 times would be 32000 pixels wide; 8 times fits.
        QImage wide(1000, 10, QImage::Format_ARGB32);
        wide.fill(qRgba(0, 0, 0, 255));
        const QString raw = dir.filePath("wide.png");
        QVERIFY(wide.save(raw));
        const Run run = pixgen({"pixelate", raw, "--cell", "1", "--key", "none", "--preview", "32", "--output",
                                dir.filePath("w.png"), "--json"});
        QVERIFY2(run.exit == 0, run.err.constData());
        QCOMPARE(QImage(dir.filePath("w-x8.png")).size(), QSize(8000, 80));
        QVERIFY(!QFileInfo::exists(dir.filePath("w-x32.png")));
    }
};

QObject *makePixgenTests() { return new PixgenTests; }
#include "pixgen_tests.moc"
