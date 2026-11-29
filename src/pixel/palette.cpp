#include "palette.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace Palette {

namespace {

QString tr(const char *text) { return QString::fromUtf8(text); }

void add(QList<QRgb> &colors, QRgb c) {
    c = c | 0xff000000u;
    if (!colors.contains(c))
        colors.append(c);
}

} // namespace

QList<QRgb> parse(const QString &text, QString *error) {
    QList<QRgb> colors;
    auto failed = [&](const QString &why) {
        if (error)
            *error = why;
        return QList<QRgb>();
    };
    const QStringList lines = text.split(QRegularExpression("\r?\n"));
    const bool gpl = !lines.isEmpty() && lines.first().trimmed().startsWith("GIMP Palette");
    static const QRegularExpression hexColour("^#?(?:[0-9a-fA-F]{2})?([0-9a-fA-F]{6})$");
    static const QRegularExpression separators("[\\s,]+");
    int number = 0;
    for (const QString &raw : lines) {
        ++number;
        QString line = raw.trimmed();
        if (gpl) {
            // Header lines ("Name: ...", "Columns: ...") start with a word;
            // colour lines start with a number and may have ':' in the name.
            if (number == 1 || line.isEmpty() || line.startsWith('#') || (!line.at(0).isDigit() && line.contains(':')))
                continue;
            const QStringList parts = line.split(separators, Qt::SkipEmptyParts);
            bool okR = false, okG = false, okB = false;
            const int r = parts.value(0).toInt(&okR), g = parts.value(1).toInt(&okG), b = parts.value(2).toInt(&okB);
            if (parts.size() < 3 || !okR || !okG || !okB || r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255)
                return failed(tr("Line %1 is not \"R G B name\": %2").arg(number).arg(raw.trimmed()));
            add(colors, qRgb(r, g, b));
            continue;
        }
        // Comments: ";" and "//" anywhere on a line; "#" at the start of a
        // line when no colour follows it.
        for (const QString &marker : {QStringLiteral(";"), QStringLiteral("//")}) {
            const int at = line.indexOf(marker);
            if (at >= 0)
                line = line.left(at).trimmed();
        }
        if (line.isEmpty())
            continue;
        const QStringList words = line.split(separators, Qt::SkipEmptyParts);
        for (const QString &word : words) {
            const auto match = hexColour.match(word);
            if (!match.hasMatch()) {
                // A line that opens with "#" and no colour is a comment.
                static const QRegularExpression hashHex("^#[0-9a-fA-F]+$");
                if (&word == &words.first() && word.startsWith('#') && !hashHex.match(word).hasMatch())
                    break;
                return failed(tr("Not a colour: %1 (on line %2)").arg(word).arg(number));
            }
            add(colors, QRgb(match.captured(1).toUInt(nullptr, 16)));
        }
    }
    if (colors.isEmpty())
        return failed(tr("No colours found."));
    if (colors.size() > maxColors)
        return failed(tr("%1 colours; a palette has at most %2.").arg(colors.size()).arg(maxColors));
    return colors;
}

QString hexName(QRgb color) { return QStringLiteral("#%1").arg(color & 0xffffffu, 6, 16, QLatin1Char('0')); }

QStringList hexNames(const QList<QRgb> &colors) {
    QStringList names;
    for (QRgb c : colors)
        names << hexName(c);
    return names;
}

QString toGpl(const QList<QRgb> &colors, const QString &name) {
    QString out = QStringLiteral("GIMP Palette\nName: %1\nColumns: 8\n#\n").arg(name);
    for (QRgb c : colors)
        out += QStringLiteral("%1 %2 %3\t%4\n")
                   .arg(qRed(c), 3)
                   .arg(qGreen(c), 3)
                   .arg(qBlue(c), 3)
                   .arg(hexName(c).mid(1));
    return out;
}

QString toHex(const QList<QRgb> &colors) {
    QString out;
    for (QRgb c : colors)
        out += hexName(c).mid(1) + '\n';
    return out;
}

std::vector<Lab> toLab(const QList<QRgb> &palette) {
    std::vector<Lab> out;
    out.reserve(palette.size());
    for (QRgb c : palette)
        out.push_back(Oklab::fromRgb(c));
    return out;
}

QList<QRgb> extract(const std::vector<Lab> &colors, const std::vector<double> &weights, int count) {
    // Merge inputs that are the same 8-bit colour.
    QHash<QRgb, double> unique;
    for (size_t i = 0; i < colors.size(); ++i)
        unique[Oklab::toRgb(colors[i])] += i < weights.size() ? weights[i] : 1.0;
    std::vector<QRgb> rgb;
    for (auto it = unique.cbegin(); it != unique.cend(); ++it)
        rgb.push_back(it.key());
    // QHash order is not stable between runs; sorting makes the result so.
    std::sort(rgb.begin(), rgb.end());
    std::vector<Lab> lab;
    std::vector<double> weight;
    for (QRgb c : rgb) {
        lab.push_back(Oklab::fromRgb(c));
        weight.push_back(unique.value(c));
    }
    auto byLightness = [](QList<QRgb> list) {
        std::sort(list.begin(), list.end(), [](QRgb x, QRgb y) {
            const float lx = Oklab::fromRgb(x).L, ly = Oklab::fromRgb(y).L;
            return lx != ly ? lx < ly : x < y;
        });
        return list;
    };
    count = std::clamp(count, 1, maxColors);
    if (int(rgb.size()) <= count) {
        QList<QRgb> all(rgb.begin(), rgb.end());
        return byLightness(all);
    }

    // k-means++ seeding with a fixed seed, then Lloyd iterations.
    std::mt19937 random(7);
    std::vector<Lab> centres;
    std::vector<double> nearestD2(lab.size(), std::numeric_limits<double>::max());
    {
        size_t first = std::max_element(weight.begin(), weight.end()) - weight.begin();
        centres.push_back(lab[first]);
    }
    while (int(centres.size()) < count) {
        double total = 0;
        for (size_t i = 0; i < lab.size(); ++i) {
            nearestD2[i] = std::min(nearestD2[i], double(Oklab::distanceSquared(lab[i], centres.back())));
            total += nearestD2[i] * weight[i];
        }
        if (total <= 0)
            break;
        double pick = std::uniform_real_distribution<double>(0, total)(random);
        size_t chosen = lab.size() - 1;
        for (size_t i = 0; i < lab.size(); ++i) {
            pick -= nearestD2[i] * weight[i];
            if (pick <= 0) {
                chosen = i;
                break;
            }
        }
        centres.push_back(lab[chosen]);
    }
    std::vector<int> assign(lab.size(), 0);
    for (int iteration = 0; iteration < 30; ++iteration) {
        bool changed = false;
        for (size_t i = 0; i < lab.size(); ++i) {
            const int k = nearest(lab[i], centres);
            changed |= k != assign[i];
            assign[i] = k;
        }
        std::vector<double> sum(centres.size() * 3, 0), w(centres.size(), 0);
        for (size_t i = 0; i < lab.size(); ++i) {
            const int k = assign[i];
            sum[k * 3] += lab[i].L * weight[i];
            sum[k * 3 + 1] += lab[i].a * weight[i];
            sum[k * 3 + 2] += lab[i].b * weight[i];
            w[k] += weight[i];
        }
        for (size_t k = 0; k < centres.size(); ++k)
            if (w[k] > 0)
                centres[k] = {float(sum[k * 3] / w[k]), float(sum[k * 3 + 1] / w[k]), float(sum[k * 3 + 2] / w[k])};
        if (!changed && iteration > 0)
            break;
    }
    // Each centre becomes the member colour nearest to it.
    QList<QRgb> out;
    for (size_t k = 0; k < centres.size(); ++k) {
        float best = std::numeric_limits<float>::max();
        int member = -1;
        for (size_t i = 0; i < lab.size(); ++i)
            if (assign[i] == int(k)) {
                const float d = Oklab::distanceSquared(lab[i], centres[k]);
                if (d < best) {
                    best = d;
                    member = int(i);
                }
            }
        if (member >= 0)
            add(out, rgb[member]);
    }
    return byLightness(out);
}

QList<QRgb> extract(const QList<const Reduced *> &sprites, int count) {
    std::vector<Lab> colors;
    for (const Reduced *s : sprites)
        for (size_t i = 0; i < s->size(); ++i)
            if (s->opaque[i])
                colors.push_back(s->colors[i]);
    return extract(colors, std::vector<double>(colors.size(), 1.0), count);
}

int nearest(const Lab &color, const std::vector<Lab> &palette) {
    int best = -1;
    float bestD = std::numeric_limits<float>::max();
    for (size_t i = 0; i < palette.size(); ++i) {
        const float d = Oklab::distanceSquared(color, palette[i]);
        if (d < bestD) {
            bestD = d;
            best = int(i);
        }
    }
    return best;
}

Indexed map(const Reduced &sprite, const QList<QRgb> &palette, const MapOptions &options) {
    Indexed out;
    out.width = sprite.width;
    out.height = sprite.height;
    out.index.assign(sprite.size(), -1);
    const std::vector<Lab> lab = toLab(palette);
    if (lab.empty())
        return out;
    static const int bayer2[2][2] = {{0, 2}, {3, 1}};
    static const int bayer4[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
    for (int y = 0; y < sprite.height; ++y)
        for (int x = 0; x < sprite.width; ++x) {
            const size_t i = size_t(y) * sprite.width + x;
            if (!sprite.opaque[i])
                continue;
            const Lab &c = sprite.colors[i];
            int first = nearest(c, lab);
            if (options.dither != Dither::None && lab.size() > 1) {
                // The second nearest colour, and how far c lies from the
                // first towards it (0 at the first, 1 at the second).
                int second = -1;
                float secondD = std::numeric_limits<float>::max();
                for (size_t k = 0; k < lab.size(); ++k)
                    if (int(k) != first) {
                        const float d = Oklab::distanceSquared(c, lab[k]);
                        if (d < secondD) {
                            secondD = d;
                            second = int(k);
                        }
                    }
                const Lab &p = lab[first], &q = lab[second];
                const float dx = q.L - p.L, dy = q.a - p.a, dz = q.b - p.b;
                const float len2 = dx * dx + dy * dy + dz * dz;
                if (len2 > 0 && std::sqrt(len2) <= options.ditherSpread) {
                    const float t = std::clamp(((c.L - p.L) * dx + (c.a - p.a) * dy + (c.b - p.b) * dz) / len2, 0.0f, 1.0f);
                    const float threshold = options.dither == Dither::Bayer2 ? (bayer2[y % 2][x % 2] + 0.5f) / 4.0f
                                                                             : (bayer4[y % 4][x % 4] + 0.5f) / 16.0f;
                    if (t > threshold)
                        first = second;
                }
            }
            out.index[i] = first;
        }
    return out;
}

} // namespace Palette
