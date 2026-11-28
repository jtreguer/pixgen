#include "cli.h"

#include "finish.h"
#include "pixel/cycle.h"
#include "pixel/palette.h"
#include "pixel/sheet.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <cmath>
#include <cstdio>

namespace Cli {

namespace {

enum Exit { Ok = 0, Error = 1, Usage = 2, NotRunnable = 3 };

QString tr(const char *text) { return QCoreApplication::translate("Cli", text); }

void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fputs(QJsonDocument(object).toJson().constData(), stdout); }

double rounded(double value, int places = 2) {
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

int fail(const QString &message, int code = Error) {
    print(stderr, message);
    return code;
}

// A parser for one command. QCommandLineParser::process() would exit with
// status 1 on a bad option, but usage errors exit 2, so parse() is used and
// the result handled here.
struct Command {
    QCommandLineParser parser;
    int status = -1; // set when the command should stop: help printed or a usage error

    Command(const QString &name, const QString &description, const QString &arguments) {
        parser.setApplicationDescription(description);
        parser.addHelpOption();
        parser.addPositionalArgument(name, description, arguments);
        parser.addOption({"json", tr("Print the result as JSON")});
    }

    bool parse(const QStringList &arguments, int least, int most) {
        if (!parser.parse(arguments)) {
            status = fail(parser.errorText() + "\n" + parser.helpText().trimmed(), Usage);
            return false;
        }
        if (parser.isSet("help")) {
            print(stdout, parser.helpText().trimmed());
            status = Ok;
            return false;
        }
        const int given = int(parser.positionalArguments().size()) - 1; // the first is the command
        if (most >= 0 && given > most) {
            status = usage(tr("Unexpected argument: %1").arg(parser.positionalArguments().value(most + 1)));
            return false;
        }
        if (given < least) {
            status = usage(tr("Missing argument."));
            return false;
        }
        return true;
    }
    int usage(const QString &message) { return fail(message + "\n" + parser.helpText().trimmed(), Usage); }
    bool json() const { return parser.isSet("json"); }
    QStringList arguments() const { return parser.positionalArguments().mid(1); }
    QString value(const QString &name) const { return parser.value(name); }
    bool isSet(const QString &name) const { return parser.isSet(name); }
};

// Writes beside the target and renames into place, so a failure never
// leaves half a file where the user expects a whole one.
constexpr int maxPreviewSide = 8192;

bool saveImage(const QImage &image, const QString &path, QString *error) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || !image.save(&file, "PNG") || !file.commit()) {
        *error = tr("Cannot write %1: %2").arg(path, file.errorString());
        return false;
    }
    return true;
}

bool saveText(const QByteArray &text, const QString &path, QString *error) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(text) != text.size() || !file.commit()) {
        *error = tr("Cannot write %1: %2").arg(path, file.errorString());
        return false;
    }
    return true;
}

// Whether two paths name the same file: symbolic links and "dir/../file"
// spellings included.
bool samePath(const QString &a, const QString &b) {
    const QFileInfo x(a), y(b);
    const QString cx = x.exists() ? x.canonicalFilePath() : QDir::cleanPath(x.absoluteFilePath());
    const QString cy = y.exists() ? y.canonicalFilePath() : QDir::cleanPath(y.absoluteFilePath());
    return cx == cy;
}

// Creates the folder a file goes into, so a new --output folder works.
bool makeParent(const QString &path, QString *error) {
    const QString parent = QFileInfo(path).absolutePath();
    if (QDir().mkpath(parent))
        return true;
    *error = QCoreApplication::translate("Cli", "Cannot create %1").arg(parent);
    return false;
}

// Image files named on the command line; a folder stands for the images in
// it, in name order (frame numbers sort correctly when zero-padded, as
// sd-cli writes them).
QStringList expandInputs(const QStringList &arguments, QString *error) {
    QStringList files;
    for (const QString &argument : arguments) {
        const QFileInfo info(argument);
        if (info.isDir()) {
            const QStringList names = QDir(argument).entryList({"*.png", "*.PNG", "*.jpg", "*.jpeg", "*.webp"},
                                                               QDir::Files, QDir::Name);
            if (names.isEmpty()) {
                *error = tr("No images in %1").arg(argument);
                return {};
            }
            for (const QString &name : names)
                files << QDir(argument).filePath(name);
        } else if (info.isFile()) {
            files << argument;
        } else {
            *error = tr("No such file: %1").arg(argument);
            return {};
        }
    }
    return files;
}

QList<QImage> loadImages(const QStringList &files, QString *error) {
    QList<QImage> images;
    for (const QString &file : files) {
        QImageReader reader(file);
        QImage image = reader.read();
        if (image.isNull()) {
            *error = tr("Cannot read %1: %2").arg(file, reader.errorString());
            return {};
        }
        images << image;
    }
    return images;
}

// --palette takes a file (.gpl, .hex, .txt) or colours typed out.
QList<QRgb> readPalette(const QString &value, QString *error) {
    // A value that looks like a path is a file; a missing one is reported as
    // missing rather than as a list of colours that does not parse.
    static const QRegularExpression fileLike("\\.(gpl|hex|txt)$", QRegularExpression::CaseInsensitiveOption);
    if (!QFileInfo(value).isFile() && (value.contains('/') || fileLike.match(value).hasMatch())) {
        *error = tr("No such file: %1").arg(value);
        return {};
    }
    QString text = value;
    if (QFileInfo(value).isFile()) {
        QFile file(value);
        if (!file.open(QIODevice::ReadOnly)) {
            *error = tr("Cannot read %1: %2").arg(value, file.errorString());
            return {};
        }
        text = QString::fromUtf8(file.readAll());
    }
    QString why;
    const QList<QRgb> colors = Palette::parse(text, &why);
    if (colors.isEmpty())
        *error = QFileInfo(value).isFile() ? tr("%1: %2").arg(value, why) : tr("--palette: %1").arg(why);
    return colors;
}

QJsonArray hexList(const QList<QRgb> &colors) {
    QJsonArray out;
    for (QRgb c : colors)
        out.append(Palette::hexName(c));
    return out;
}

QString methodName(GridFit::Method method) {
    switch (method) {
    case GridFit::Method::KCentroid: return "kcentroid";
    case GridFit::Method::Dominant: return "dominant";
    case GridFit::Method::Mean: return "mean";
    case GridFit::Method::Centre: return "centre";
    }
    return {};
}

// The finish options shared by pixelate and palette.
void addFinishOptions(Command &command) {
    command.parser.addOptions({
        {"size", tr("Sprite size in pixels: N for the longer side (the other follows the image's shape), or WxH. "
                    "Default: as many pixels as the image's grid has"),
         "size"},
        {"cell", tr("Size of one sprite pixel in the input, in input pixels (default: detected)"), "pixels"},
        {"key", tr("Background to remove: auto (the image's own transparency, or the border colour), none, or a "
                   "colour such as #ff00ff (default: auto)"),
         "key", "auto"},
        {"method", tr("How a cell becomes one pixel: kcentroid, dominant, mean or centre (default: kcentroid)"),
         "method", "kcentroid"},
        {"alpha", tr("Share of a cell that must be sprite for its pixel to be opaque, 0 to 1 (default: 0.5)"), "share",
         "0.5"},
    });
}

// Reads the finish options into a recipe; returns a usage message or "".
QString readFinishOptions(const Command &command, FinishRecipe &recipe) {
    if (command.isSet("size")) {
        static const QRegularExpression pattern("^(\\d+)(?:x(\\d+))?$");
        const auto m = pattern.match(command.value("size"));
        const int w = m.captured(1).toInt(), h = m.captured(2).isEmpty() ? w : m.captured(2).toInt();
        if (!m.hasMatch() || w < 1 || h < 1 || w > 1024 || h > 1024)
            return tr("--size must be N or WxH, from 1 to 1024: %1").arg(command.value("size"));
        // N sets the longer side and the other follows the image's shape, so
        // cells stay square; WxH is taken as given.
        if (m.captured(2).isEmpty())
            recipe.grid.longest = w;
        else {
            recipe.grid.columns = w;
            recipe.grid.rows = h;
        }
    }
    if (command.isSet("cell")) {
        bool ok = false;
        const double cell = command.value("cell").toDouble(&ok);
        if (!ok || !std::isfinite(cell) || cell < 1 || cell > 256)
            return tr("--cell must be a number from 1 to 256: %1").arg(command.value("cell"));
        if (command.isSet("size"))
            return tr("Give --size or --cell, not both.");
        recipe.grid.period = cell;
    }
    const QString key = command.value("key");
    if (key == "auto")
        recipe.key.mode = Key::Options::Mode::Auto;
    else if (key == "none")
        recipe.key.mode = Key::Options::Mode::None;
    else {
        const QList<QRgb> colors = Palette::parse(key);
        if (colors.size() != 1)
            return tr("--key must be auto, none or one colour such as #ff00ff: %1").arg(key);
        recipe.key.mode = Key::Options::Mode::Colour;
        recipe.key.colour = colors.first();
    }
    const QString method = command.value("method");
    if (method == "kcentroid")
        recipe.method = GridFit::Method::KCentroid;
    else if (method == "dominant")
        recipe.method = GridFit::Method::Dominant;
    else if (method == "mean")
        recipe.method = GridFit::Method::Mean;
    else if (method == "centre" || method == "center")
        recipe.method = GridFit::Method::Centre;
    else
        return tr("--method must be kcentroid, dominant, mean or centre: %1").arg(method);
    bool ok = false;
    recipe.alphaThreshold = command.value("alpha").toDouble(&ok);
    if (!ok || !std::isfinite(recipe.alphaThreshold) || recipe.alphaThreshold <= 0 || recipe.alphaThreshold > 1)
        return tr("--alpha must be a number above 0 and at most 1: %1").arg(command.value("alpha"));
    return {};
}

QJsonObject gridJson(const Grid &grid) {
    QJsonObject o{{"cell", grid.period == grid.periodY ? QJsonValue(rounded(grid.period))
                                                       : QJsonValue(QJsonArray{rounded(grid.period), rounded(grid.periodY)})},
                  {"offset", QJsonArray{rounded(grid.offsetX), rounded(grid.offsetY)}},
                  {"size", QJsonArray{grid.columns, grid.rows}},
                  {"detected", grid.detected}};
    if (grid.detected)
        o["confidence"] = rounded(grid.confidence);
    return o;
}

QJsonObject keyJson(const Key::Result &key) {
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

QString describeGrid(const Grid &grid) {
    if (grid.periodY != grid.period)
        return tr("cell %1x%2 px").arg(rounded(grid.period)).arg(rounded(grid.periodY));
    if (!grid.detected)
        return tr("cell %1 px").arg(rounded(grid.period));
    return tr("cell %1 px, detected (confidence %2)").arg(rounded(grid.period)).arg(rounded(grid.confidence));
}

QString defaultOutput(const QStringList &inputs, const QStringList &arguments, bool frames) {
    if (!frames) {
        const QFileInfo info(inputs.first());
        return info.dir().filePath(info.completeBaseName() + "-pixel.png");
    }
    // A folder of frames gets its sheet beside the folder.
    const QFileInfo first(arguments.first());
    if (first.isDir())
        return QFileInfo(QDir::cleanPath(first.absoluteFilePath())).absoluteFilePath() + "-sheet.png";
    const QFileInfo info(inputs.first());
    return info.dir().filePath(info.completeBaseName() + "-sheet.png");
}

int pixelate(const QStringList &arguments) {
    Command command("pixelate",
                    tr("Turn an AI image, or the frames of a clip, into true pixel art: remove the background, find "
                       "the pixel grid, keep one colour per pixel, map to a palette."),
                    tr("<image or folder>..."));
    addFinishOptions(command);
    command.parser.addOptions({
        {"palette", tr("Palette: a .gpl, .hex or .txt file, or colours such as \"#1a1b26,#ff9e64\" (default: "
                       "extracted from the sprite)"),
         "palette"},
        {"colors", tr("Colours in an extracted palette, 1 to 256 (default: 32)"), "count", "32"},
        {"dither", tr("Ordered dithering between near colours: none, bayer2 or bayer4 (default: none)"), "dither",
         "none"},
        {"hold", tr("Frames: keep a pixel's colour while the new one is at most this much closer (OKLab), 0 to turn "
                    "off (default: 0.02)"),
         "distance", "0.02"},
        {"pick", tr("Frames: find one loop of motion and keep this many frames from it"), "count"},
        {"start", tr("Frames, with --pick: the first frame of the loop (default: 0)"), "frame", "0"},
        {"period", tr("Frames, with --pick: frames in one loop (default: detected)"), "frames"},
        {"columns", tr("Frames: frames per row in the sheet (default: all in one row)"), "count", "0"},
        {"fps", tr("Frames: frames per second, for the atlas's durations (default: 12)"), "fps", "12"},
        {"frames", tr("Frames: write one PNG per frame into this folder instead of a sheet"), "folder"},
        {"preview", tr("Also write a copy enlarged this many times, for looking at (2 to 32; at most 8192 pixels a "
                       "side)"),
         "scale"},
        {"output", tr("Where to write the sprite, or the sheet for frames (default: beside the input, ending in "
                      "-pixel.png or -sheet.png)"),
         "file"},
    });
    if (!command.parse(arguments, 1, -1))
        return command.status;

    FinishRecipe recipe;
    if (const QString why = readFinishOptions(command, recipe); !why.isEmpty())
        return command.usage(why);
    bool ok = false;
    recipe.colors = command.value("colors").toInt(&ok);
    if (!ok || recipe.colors < 1 || recipe.colors > Palette::maxColors)
        return command.usage(tr("--colors must be from 1 to 256: %1").arg(command.value("colors")));
    const QString dither = command.value("dither");
    if (dither == "none")
        recipe.map.dither = Palette::Dither::None;
    else if (dither == "bayer2")
        recipe.map.dither = Palette::Dither::Bayer2;
    else if (dither == "bayer4")
        recipe.map.dither = Palette::Dither::Bayer4;
    else
        return command.usage(tr("--dither must be none, bayer2 or bayer4: %1").arg(dither));
    recipe.hold = command.value("hold").toFloat(&ok);
    if (!ok || !std::isfinite(recipe.hold) || recipe.hold < 0 || recipe.hold > 1)
        return command.usage(tr("--hold must be a number from 0 to 1: %1").arg(command.value("hold")));
    int pick = 0, start = 0, period = 0, columns = 0, fps = 12, preview = 0;
    auto intOption = [&](const QString &name, int least, int most, int *target) {
        if (!command.isSet(name) && name != "start" && name != "columns" && name != "fps")
            return true;
        bool good = false;
        const int v = command.value(name).toInt(&good);
        if (!good || v < least || v > most)
            return false;
        *target = v;
        return true;
    };
    if (!intOption("pick", 1, 256, &pick))
        return command.usage(tr("--pick must be from 1 to 256: %1").arg(command.value("pick")));
    if (!intOption("start", 0, 100000, &start))
        return command.usage(tr("--start must be a frame number: %1").arg(command.value("start")));
    if (!intOption("period", 2, 100000, &period))
        return command.usage(tr("--period must be at least 2: %1").arg(command.value("period")));
    if (!intOption("columns", 0, 1024, &columns))
        return command.usage(tr("--columns must be from 0 to 1024: %1").arg(command.value("columns")));
    if (!intOption("fps", 1, 120, &fps))
        return command.usage(tr("--fps must be from 1 to 120: %1").arg(command.value("fps")));
    if (!intOption("preview", 2, 32, &preview))
        return command.usage(tr("--preview must be from 2 to 32: %1").arg(command.value("preview")));
    if ((command.isSet("start") || command.isSet("period")) && !command.isSet("pick"))
        return command.usage(tr("--start and --period go with --pick."));
    if (command.isSet("frames") && command.isSet("output"))
        return command.usage(tr("Give --frames or --output, not both."));

    QString error;
    if (command.isSet("palette")) {
        recipe.palette = readPalette(command.value("palette"), &error);
        if (recipe.palette.isEmpty())
            return fail(error);
    }
    const QStringList files = expandInputs(command.arguments(), &error);
    if (files.isEmpty())
        return fail(error);
    const bool frames = files.size() > 1;
    if (!frames && (command.isSet("pick") || command.isSet("frames")))
        return command.usage(tr("--pick and --frames need several frames (a folder or several images)."));
    const QString output = command.isSet("frames") ? QString()
                           : command.isSet("output") ? command.value("output")
                                                     : defaultOutput(files, command.arguments(), frames);
    const QList<QImage> images = loadImages(files, &error);
    if (images.isEmpty())
        return fail(error);
    const Finished done = finish(images, recipe);
    if (!done.ok())
        return fail(done.error);

    // The frames to keep: all of them, or one loop.
    QList<int> kept;
    Cycle::Result cycle;
    if (pick > 0) {
        cycle = Cycle::detect(done.reduced);
        const int loop = period > 0 ? std::min(period, int(done.sprites.size())) : cycle.period;
        kept = Cycle::pick(int(done.sprites.size()), loop, pick, start);
        cycle.period = loop;
    } else {
        for (int i = 0; i < done.sprites.size(); ++i)
            kept << i;
    }
    QList<QImage> sprites;
    for (int i : kept)
        sprites << done.sprites[i];

    // Everything to write is planned first, so a path that would replace an
    // input is refused before anything is written: the user's originals are
    // never touched, whichever option names the clashing path.
    struct Planned {
        QString path;
        QImage image;
        QByteArray text; // the atlas
    };
    QList<Planned> plan;
    auto addImage = [&](const QImage &image, const QString &path) {
        plan << Planned{path, image, {}};
        if (preview > 1) {
            // A preview is for looking at: a long sheet enlarged 32 times
            // would be gigabytes, so the scale stops at 8192 pixels a side.
            const int longest = std::max(image.width(), image.height());
            const int scale = std::max(1, std::min(preview, maxPreviewSide / std::max(1, longest)));
            if (scale > 1) {
                const QFileInfo info(path);
                plan << Planned{info.dir().filePath(info.completeBaseName() + QStringLiteral("-x%1.png").arg(scale)),
                                image.scaled(image.size() * scale, Qt::IgnoreAspectRatio, Qt::FastTransformation),
                                {}};
            }
        }
    };
    const QString folder = command.value("frames");
    if (!frames) {
        addImage(sprites.first(), output);
    } else if (command.isSet("frames")) {
        for (int i = 0; i < sprites.size(); ++i)
            addImage(sprites[i], QDir(folder).filePath(QStringLiteral("frame-%1.png").arg(i, 3, 10, QLatin1Char('0'))));
    } else {
        addImage(Sheet::pack(sprites, columns), output);
        const QFileInfo info(output);
        const QJsonObject atlas = Sheet::atlas(int(sprites.size()), sprites.first().size(), columns, info.fileName(),
                                               int(std::lround(1000.0 / fps)), info.completeBaseName());
        plan << Planned{info.dir().filePath(info.completeBaseName() + ".json"), {}, QJsonDocument(atlas).toJson()};
    }
    for (const Planned &p : plan)
        for (const QString &file : files)
            if (samePath(p.path, file))
                return fail(tr("%1 would be written over one of the inputs; choose another --output or --frames.")
                                .arg(p.path));
    QStringList written;
    for (const Planned &p : plan) {
        if (!makeParent(p.path, &error))
            return fail(error);
        const bool ok = p.image.isNull() ? saveText(p.text, p.path, &error) : saveImage(p.image, p.path, &error);
        if (!ok)
            return fail(error);
        written << p.path;
    }

    const QSize size = sprites.first().size();
    if (command.json()) {
        QJsonObject result{
            {"inputs", int(files.size())},
            {"size", QJsonArray{size.width(), size.height()}},
            {"grid", gridJson(done.grid)},
            {"key", keyJson(done.keys.first())},
            {"method", methodName(recipe.method)},
            {"palette", QJsonObject{{"source", done.paletteExtracted ? "extracted" : "given"},
                                    {"colors", hexList(done.palette)}}},
            {"written", QJsonArray::fromStringList(written)},
        };
        if (frames) {
            QJsonArray keptJson;
            for (int i : kept)
                keptJson.append(i);
            result["frames"] = keptJson;
            result["flicker"] = QJsonObject{{"before", rounded(done.flickerBefore, 4)}, {"after", rounded(done.flicker, 4)}};
            if (pick > 0)
                result["loop"] = QJsonObject{{"period", cycle.period},
                                             {"found", cycle.found || period > 0},
                                             {"score", rounded(cycle.score)}};
        }
        print(result);
    } else {
        print(stdout, tr("%1x%2, %3 colours, %4").arg(size.width()).arg(size.height()).arg(done.palette.size())
                          .arg(describeGrid(done.grid)));
        if (frames) {
            print(stdout, tr("%1 of %2 frames kept; flicker %3% before the hold, %4% after")
                              .arg(kept.size())
                              .arg(done.sprites.size())
                              .arg(rounded(done.flickerBefore * 100, 1))
                              .arg(rounded(done.flicker * 100, 1)));
            if (pick > 0 && period == 0 && !cycle.found)
                print(stdout, tr("No clear loop found; the whole clip was taken as one."));
        }
        if (done.grid.detected && done.grid.confidence < 0.2)
            print(stdout, tr("The grid is uncertain; --size or --cell may give a cleaner result."));
        for (const QString &path : written)
            print(stdout, tr("Wrote %1").arg(path));
    }
    return Ok;
}

int palette(const QStringList &arguments) {
    Command command("palette",
                    tr("Print a palette, convert it, or extract one from images (finished first, as pixelate "
                       "does, so the palette is the sprite's)."),
                    tr("<palette file, colours or image>..."));
    addFinishOptions(command);
    command.parser.addOptions({
        {"colors", tr("Colours to extract from images, 1 to 256 (default: 32)"), "count", "32"},
        {"output", tr("Write the palette to a .gpl or .hex file"), "file"},
    });
    if (!command.parse(arguments, 1, -1))
        return command.status;
    bool ok = false;
    const int count = command.value("colors").toInt(&ok);
    if (!ok || count < 1 || count > Palette::maxColors)
        return command.usage(tr("--colors must be from 1 to 256: %1").arg(command.value("colors")));
    const QString output = command.value("output");
    const QString suffix = QFileInfo(output).suffix().toLower();
    if (!output.isEmpty() && suffix != "gpl" && suffix != "hex")
        return command.usage(tr("--output must end in .gpl or .hex: %1").arg(output));

    QString error;
    QList<QRgb> colors;
    QString source;
    const QStringList given = command.arguments();
    const bool images = std::all_of(given.begin(), given.end(), [](const QString &a) {
        const QFileInfo info(a);
        return info.isDir() || (info.isFile() && !QImageReader::imageFormat(a).isEmpty());
    });
    if (images) {
        FinishRecipe recipe;
        if (const QString why = readFinishOptions(command, recipe); !why.isEmpty())
            return command.usage(why);
        recipe.colors = count;
        const QStringList files = expandInputs(given, &error);
        if (files.isEmpty())
            return fail(error);
        const QList<QImage> loaded = loadImages(files, &error);
        if (loaded.isEmpty())
            return fail(error);
        const Finished done = finish(loaded, recipe);
        if (!done.ok())
            return fail(done.error);
        colors = done.palette;
        source = "extracted";
    } else {
        if (given.size() != 1)
            return command.usage(tr("Give one palette file or list, or images."));
        colors = readPalette(given.first(), &error);
        if (colors.isEmpty())
            return fail(error);
        source = "read";
    }

    if (!output.isEmpty()) {
        for (const QString &file : given)
            if (samePath(file, output))
                return fail(tr("%1 would be written over one of the inputs; choose another --output.").arg(output));
        const QString text = suffix == "gpl" ? Palette::toGpl(colors, QFileInfo(output).completeBaseName())
                                             : Palette::toHex(colors);
        if (!makeParent(output, &error) || !saveText(text.toUtf8(), output, &error))
            return fail(error);
    }
    if (command.json()) {
        QJsonObject result{{"source", source}, {"colors", hexList(colors)}};
        if (!output.isEmpty())
            result["written"] = output;
        print(result);
    } else {
        for (QRgb c : colors)
            print(stdout, Palette::hexName(c));
        if (!output.isEmpty())
            print(stderr, tr("Wrote %1").arg(output));
    }
    return Ok;
}

const QStringList commands = {"pixelate", "palette"};

} // namespace

bool isCommand(const QString &word) { return commands.contains(word); }

QString summary() {
    return tr("Usage: pixgen <command> [options]\n\n"
              "Commands:\n"
              "  pixelate   Turn an AI image or a clip's frames into pixel-art sprites\n"
              "  palette    Print, convert or extract a palette\n\n"
              "pixgen <command> --help describes a command.");
}

int run(const QStringList &arguments) {
    const QString command = arguments.value(1);

    if (command == "pixelate")
        return pixelate(arguments);
    if (command == "palette")
        return palette(arguments);
    if (command == "--version" || command == "version") {
        print(stdout, QStringLiteral("pixgen %1").arg(QCoreApplication::applicationVersion()));
        return Ok;
    }
    if (command == "--help" || command == "-h" || command == "help") {
        print(stdout, summary());
        return Ok;
    }
    if (command.isEmpty())
        return fail(summary(), Usage);
    return fail(tr("Unknown command: %1").arg(command) + "\n\n" + summary(), Usage);
}

} // namespace Cli
