#include "finish.h"

#include "pixel/temporal.h"

#include <QCoreApplication>

#include <algorithm>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Finish", text); }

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
