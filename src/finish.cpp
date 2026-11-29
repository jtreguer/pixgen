#include "finish.h"

#include "pixel/temporal.h"

#include <QCoreApplication>
#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Finish", text); }

double rounded(double value, int places = 2) {
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

} // namespace

Finished finish(const QList<QImage> &inputs, const FinishRecipe &recipe) {
    Finished out;
    if (inputs.isEmpty()) {
        out.error = tr("Nothing to finish.");
        return out;
    }
    const QSize size = inputs.first().size();
    for (int i = 0; i < inputs.size(); ++i) {
        if (inputs[i].isNull()) {
            out.error = tr("Input %1 is not an image.").arg(i + 1);
            return out;
        }
        if (inputs[i].size() != size) {
            out.error = tr("Input %1 is %2x%3, but the first is %4x%5; frames must all be the same size.")
                            .arg(i + 1)
                            .arg(inputs[i].width())
                            .arg(inputs[i].height())
                            .arg(size.width())
                            .arg(size.height());
            return out;
        }
    }

    // Key every input with the first one's key colour, so a background that
    // drifts slightly between frames is still treated the same everywhere.
    QList<LabImage> labs;
    for (const QImage &image : inputs)
        labs.append(LabImage::fromImage(image));
    Key::Options keyOptions = recipe.key;
    for (int i = 0; i < labs.size(); ++i) {
        out.keys.append(Key::apply(labs[i], keyOptions));
        if (i == 0 && keyOptions.mode == Key::Options::Mode::Auto && out.keys.first().keyed) {
            keyOptions.mode = Key::Options::Mode::Colour;
            keyOptions.colour = out.keys.first().colour;
        }
    }

    QList<const LabImage *> imagePointers;
    QList<const Mask *> maskPointers;
    for (int i = 0; i < labs.size(); ++i) {
        imagePointers.append(&labs[i]);
        maskPointers.append(&out.keys[i].foreground);
    }
    out.grid = GridFit::detect(imagePointers, maskPointers, recipe.grid);
    if (!out.grid.isValid()) {
        out.error = tr("No pixel grid could be found.");
        return out;
    }
    for (int i = 0; i < labs.size(); ++i)
        out.reduced.append(GridFit::reduce(labs[i], out.keys[i].foreground, out.grid, recipe.method, recipe.alphaThreshold));

    const bool anything = std::any_of(out.reduced.begin(), out.reduced.end(), [](const Reduced &r) {
        return std::any_of(r.opaque.begin(), r.opaque.end(), [](unsigned char o) { return o != 0; });
    });
    if (!anything) {
        out.error = tr("The sprite is empty: everything was taken for background.");
        return out;
    }
    out.palette = recipe.palette;
    if (out.palette.isEmpty()) {
        QList<const Reduced *> sprites;
        for (const Reduced &r : out.reduced)
            sprites.append(&r);
        out.palette = Palette::extract(sprites, recipe.colors);
        out.paletteExtracted = true;
    }
    if (out.palette.isEmpty()) {
        out.error = tr("No palette could be made.");
        return out;
    }
    for (const Reduced &r : out.reduced)
        out.indexed.append(Palette::map(r, out.palette, recipe.map));

    // The hold applies from two frames on; flicker needs three to measure.
    if (out.indexed.size() > 1) {
        out.flickerBefore = Temporal::flicker(out.indexed);
        if (recipe.hold > 0)
            Temporal::hold(out.indexed, out.reduced, out.palette, recipe.hold);
        out.flicker = Temporal::flicker(out.indexed);
    }
    for (const Indexed &indexed : out.indexed)
        out.sprites.append(indexed.toImage(out.palette));
    return out;
}

QString methodId(GridFit::Method method) {
    switch (method) {
    case GridFit::Method::KCentroid: return "kcentroid";
    case GridFit::Method::Dominant: return "dominant";
    case GridFit::Method::Mean: return "mean";
    case GridFit::Method::Centre: return "centre";
    }
    return {};
}

bool methodFromId(const QString &id, GridFit::Method *method) {
    if (id == "kcentroid")
        *method = GridFit::Method::KCentroid;
    else if (id == "dominant")
        *method = GridFit::Method::Dominant;
    else if (id == "mean")
        *method = GridFit::Method::Mean;
    else if (id == "centre" || id == "center")
        *method = GridFit::Method::Centre;
    else
        return false;
    return true;
}

QString ditherId(Palette::Dither dither) {
    switch (dither) {
    case Palette::Dither::None: return "none";
    case Palette::Dither::Bayer2: return "bayer2";
    case Palette::Dither::Bayer4: return "bayer4";
    }
    return {};
}

bool ditherFromId(const QString &id, Palette::Dither *dither) {
    if (id == "none")
        *dither = Palette::Dither::None;
    else if (id == "bayer2")
        *dither = Palette::Dither::Bayer2;
    else if (id == "bayer4")
        *dither = Palette::Dither::Bayer4;
    else
        return false;
    return true;
}

QJsonObject recipeToJson(const FinishRecipe &recipe) {
    QJsonObject key;
    switch (recipe.key.mode) {
    case Key::Options::Mode::Auto: key["mode"] = "auto"; break;
    case Key::Options::Mode::None: key["mode"] = "none"; break;
    case Key::Options::Mode::Colour:
        key["mode"] = "colour";
        key["colour"] = Palette::hexName(recipe.key.colour);
        break;
    }
    // The same precedence as GridFit: a size wins over a cell, columns and
    // rows over the longer side.
    QJsonObject grid;
    if (recipe.grid.columns > 0 && recipe.grid.rows > 0)
        grid["size"] = QJsonArray{recipe.grid.columns, recipe.grid.rows};
    else if (recipe.grid.longest > 0)
        grid["longest"] = recipe.grid.longest;
    else if (recipe.grid.period > 0)
        grid["cell"] = recipe.grid.period;
    QJsonValue palette;
    if (!recipe.palette.isEmpty())
        palette = QJsonArray::fromStringList(Palette::hexNames(recipe.palette));
    return {{"key", key},
            {"grid", grid},
            {"method", methodId(recipe.method)},
            {"alpha", recipe.alphaThreshold},
            {"palette", palette},
            {"colors", recipe.colors},
            {"dither", ditherId(recipe.map.dither)},
            // Single precision in the recipe; rounded so 0.02 reads as 0.02.
            {"hold", std::round(double(recipe.hold) * 1e6) / 1e6}};
}

bool recipeFromJson(const QJsonObject &json, FinishRecipe *recipe, QString *error) {
    auto refuse = [error](const QString &field) {
        if (error)
            *error = tr("The finish recipe has a bad %1.").arg(field);
        return false;
    };
    FinishRecipe out = *recipe;
    if (json.contains("key")) {
        const QJsonObject key = json["key"].toObject();
        const QString mode = key["mode"].toString();
        if (mode == "auto")
            out.key.mode = Key::Options::Mode::Auto;
        else if (mode == "none")
            out.key.mode = Key::Options::Mode::None;
        else if (mode == "colour") {
            const QList<QRgb> colour = Palette::parse(key["colour"].toString());
            if (colour.size() != 1)
                return refuse("key colour");
            out.key.mode = Key::Options::Mode::Colour;
            out.key.colour = colour.first();
        } else
            return refuse("key");
    }
    if (json.contains("grid")) {
        if (!json["grid"].isObject())
            return refuse("grid");
        const QJsonObject grid = json["grid"].toObject();
        out.grid.period = 0;
        out.grid.columns = out.grid.rows = out.grid.longest = 0;
        if (grid.contains("size")) {
            const QJsonArray size = grid["size"].toArray();
            const int w = size.at(0).toInt(), h = size.at(1).toInt();
            if (size.size() != 2 || w < 1 || h < 1 || w > 1024 || h > 1024)
                return refuse("grid size");
            out.grid.columns = w;
            out.grid.rows = h;
        } else if (grid.contains("longest")) {
            const int n = grid["longest"].toInt();
            if (n < 1 || n > 1024)
                return refuse("grid size");
            out.grid.longest = n;
        } else if (grid.contains("cell")) {
            const double cell = grid["cell"].toDouble();
            if (!std::isfinite(cell) || cell < 1 || cell > 256)
                return refuse("grid cell");
            out.grid.period = cell;
        }
    }
    if (json.contains("method") && !methodFromId(json["method"].toString(), &out.method))
        return refuse("method");
    if (json.contains("alpha")) {
        const double alpha = json["alpha"].toDouble(-1);
        if (!(alpha > 0 && alpha <= 1))
            return refuse("alpha");
        out.alphaThreshold = alpha;
    }
    if (json.contains("palette")) {
        out.palette.clear();
        if (!json["palette"].isNull()) {
            const QJsonArray colors = json["palette"].toArray();
            for (const QJsonValue &c : colors) {
                const QList<QRgb> one = Palette::parse(c.toString());
                if (one.size() != 1)
                    return refuse("palette");
                out.palette.append(one.first());
            }
            if (out.palette.isEmpty() || out.palette.size() > Palette::maxColors)
                return refuse("palette");
        }
    }
    if (json.contains("colors")) {
        const int colors = json["colors"].toInt();
        if (colors < 1 || colors > Palette::maxColors)
            return refuse("colour count");
        out.colors = colors;
    }
    if (json.contains("dither") && !ditherFromId(json["dither"].toString(), &out.map.dither))
        return refuse("dither");
    if (json.contains("hold")) {
        const double hold = json["hold"].toDouble(-1);
        if (!(hold >= 0 && hold <= 1))
            return refuse("hold");
        out.hold = float(hold);
    }
    *recipe = out;
    return true;
}

QJsonObject gridToJson(const Grid &grid) {
    QJsonObject o{{"cell", grid.period == grid.periodY ? QJsonValue(rounded(grid.period))
                                                       : QJsonValue(QJsonArray{rounded(grid.period), rounded(grid.periodY)})},
                  {"offset", QJsonArray{rounded(grid.offsetX), rounded(grid.offsetY)}},
                  {"size", QJsonArray{grid.columns, grid.rows}},
                  {"detected", grid.detected}};
    if (grid.detected)
        o["confidence"] = rounded(grid.confidence);
    return o;
}

QJsonObject keyToJson(const Key::Result &key) {
    QJsonObject o{{"removed", rounded(key.backgroundShare)}};
    if (key.usedAlpha)
        o["mode"] = "alpha";
    else if (key.keyed) {
        o["mode"] = "colour";
        o["colour"] = Palette::hexName(key.colour);
        if (key.hueTolerance > 0)
            o["hueTolerance"] = rounded(key.hueTolerance, 1);
    } else
        o["mode"] = "none";
    return o;
}
