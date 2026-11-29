// pixgen sprite and pixgen refinish (docs/technical.md section 9), and what
// the commands that run a job share (clijob.h). The run and its interrupt
// handling follow limgen's generate (src/cli.cpp, MIT, commit 621d9e4).

#include "clijob.h"

#include "catalogue.h"
#include "character.h"
#include "job.h"
#include "library.h"
#include "sdcppengine.h"

#include <QEventLoop>
#include <QJsonArray>
#include <QRandomGenerator>
#include <QTimer>

namespace Cli {

namespace Support {

namespace {

QJsonObject entryJson(const LibraryEntry &entry) { return {{"id", entry.id}, {"path", entry.image}}; }

// "adirik-pixel-art", "adirik-pixel-art:0.8", or "none" alone.
bool readLoras(const QStringList &values, std::optional<QList<LoraChoice>> *loras, QString *message) {
    if (values.isEmpty())
        return true;
    if (values.contains("none")) {
        if (values.size() > 1) {
            *message = tr("--lora none cannot go with other LoRAs.");
            return false;
        }
        *loras = QList<LoraChoice>();
        return true;
    }
    QList<LoraChoice> choices;
    for (const QString &value : values) {
        LoraChoice choice;
        choice.id = value.section(':', 0, 0);
        if (value.contains(':')) {
            bool ok = false;
            const double strength = value.section(':', 1).toDouble(&ok);
            if (!ok || !std::isfinite(strength) || strength <= 0 || strength > 2) {
                *message = tr("--lora takes ID or ID:STRENGTH, the strength above 0 and at most 2: %1").arg(value);
                return false;
            }
            choice.strength = strength;
        }
        choices << choice;
    }
    *loras = choices;
    return true;
}

} // namespace

void addJobOptions(Command &command, int defaultCount, int maxCount, const QString &loraDefault, bool video) {
    if (maxCount > 0)
        command.parser.addOption({"count", tr("How many images, 1 to %1 (default: %2)").arg(maxCount).arg(defaultCount),
                                  "n", QString::number(defaultCount)});
    command.parser.addOptions({
        {"seed", video ? tr("The clip's seed (default: random)")
                       : tr("The first image's seed; the others count up from it (default: random)"),
         "n"},
        {"model", video ? tr("A video model from pixgen models (default: the default video model)")
                        : tr("An image model from pixgen models (default: the default image model)"),
         "id"},
        {"lora", tr("A LoRA from pixgen models, as ID or ID:STRENGTH; may be given more than once, or as none "
                    "(default: %1)")
                     .arg(loraDefault),
         "lora"},
    });
    addEngineOption(command);
}

QString readJobOptions(const Command &command, SpriteSettings &settings, int maxCount,
                       const std::function<int(int)> &images) {
    bool ok = false;
    settings.count = maxCount > 0 ? command.value("count").toInt(&ok) : 1;
    if (maxCount > 0 && (!ok || settings.count < 1 || settings.count > maxCount))
        return tr("--count must be from 1 to %1: %2").arg(maxCount).arg(command.value("count"));
    if (command.isSet("seed")) {
        const quint32 seed = command.value("seed").toUInt(&ok);
        // Each next image's seed is one more, and the last must fit too.
        const quint32 used = quint32(images ? images(settings.count) : settings.count);
        const quint32 highest = 4294967295u - (used - 1);
        if (!ok || seed > highest)
            return tr("--seed must be a whole number from 0 to %1 for %2 images: %3")
                .arg(highest)
                .arg(used)
                .arg(command.value("seed"));
        settings.seed = seed;
    } else {
        settings.seed = QRandomGenerator::global()->bounded(1u << 31);
    }
    QString message;
    if (!readLoras(command.parser.values("lora"), &settings.loras, &message))
        return message;
    settings.modelId = command.value("model");
    return {};
}

int preparedStatus(Job::Outcome outcome) {
    return outcome == Job::Outcome::UnknownModel || outcome == Job::Outcome::UnknownLora ||
                   outcome == Job::Outcome::UnknownTemplate
               ? Usage
               : NotRunnable;
}

int runJob(Job &job, int count, bool json, QList<SpriteResult> *results) {
    Job::Outcome outcome = Job::Outcome::Ok;
    QString message;
    QEventLoop loop;
    QObject::connect(&job, &Job::sampled, &loop, [&](int image) {
        if (!json)
            print(stderr, tr("Image %1 of %2 drawn").arg(image + 1).arg(count));
    });
    QObject::connect(&job, &Job::finished, &loop, [&](const QList<SpriteResult> &made) {
        *results = made;
        loop.quit();
    });
    QObject::connect(&job, &Job::failed, &loop, [&](Job::Outcome failure, const QString &text) {
        outcome = failure;
        message = text;
        loop.quit();
    });
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, &job, [&] {
        if (interrupted)
            job.cancel();
    });
    // The handlers stay until the images are filed, so a Ctrl+C while they
    // are copied into the library cannot leave half a file or the job's
    // folder behind.
    const InterruptHandlers handlers;
    watch.start(100);
    job.start();
    loop.exec();
    watch.stop();

    // Ctrl+C in a terminal also reaches the engine, which can die of it
    // before pixgen cancels; however the run ended, the user asked to stop.
    if (outcome == Job::Outcome::Cancelled || (outcome != Job::Outcome::Ok && interrupted))
        return fail(tr("Interrupted; nothing was added to the library."), Interrupted);
    if (outcome != Job::Outcome::Ok)
        return fail(message, outcome == Job::Outcome::NotRunnable ? NotRunnable : Error);
    return Ok;
}

QJsonObject jobJson(const Job &job, quint32 seed, double estimate) {
    QJsonArray loras;
    for (const auto &[lora, strength] : job.loras())
        loras << QJsonObject{{"id", lora->id}, {"strength", strength}};
    QJsonObject result{{"model", job.model()->id},
                       {"level", job.level()->id},
                       {"loras", loras},
                       {"prompt", job.request().prompt},
                       {"seed", double(seed)},
                       {"licences", job.record().value("licences")}};
    if (estimate > 0)
        result["estimate"] = rounded(estimate, 1);
    return result;
}

QJsonObject resultJson(const SpriteResult &result) {
    QJsonObject o{{"seed", double(result.seed)}};
    // A raw image the library could not take has no id or path to report.
    if (result.raw.isValid())
        o["raw"] = entryJson(result.raw);
    if (result.distance >= 0) {
        o["distance"] = rounded(result.distance, 3);
        o["nearCopy"] = result.nearCopy;
    }
    if (!result.sprite.isValid()) {
        o["error"] = result.error;
        return o;
    }
    const QJsonObject &m = result.sprite.metadata;
    o["id"] = result.sprite.id;
    o["path"] = result.sprite.image;
    for (const char *key : {"size", "grid", "key", "palette"})
        o[key] = m.value(key);
    return o;
}

void warnLicences(const QJsonArray &licences) {
    for (const QJsonValue &value : licences) {
        const QJsonObject licence = value.toObject().value("licence").toObject();
        if (licence.value("class").toString() != "sellable")
            print(stderr, tr("%1 is %2: %3").arg(value.toObject().value("name").toString(),
                                                 licence.value("class").toString(),
                                                 licence.value("summary").toString()));
    }
}

int report(const QList<SpriteResult> &results, QJsonObject json, bool asJson) {
    int status = Ok;
    QJsonArray sprites;
    for (const SpriteResult &result : results) {
        sprites << resultJson(result);
        if (!result.sprite.isValid())
            status = Error;
    }
    if (asJson) {
        json["sprites"] = sprites;
        print(json);
        return status;
    }
    for (const SpriteResult &result : results) {
        if (result.sprite.isValid())
            print(stdout, result.sprite.id + "  " + result.sprite.image +
                              (result.nearCopy ? "  " + tr("(near-copy of the reference)") : QString()));
        else if (!result.raw.isValid())
            print(stderr, result.error);
        else
            print(stderr,
                  tr("No sprite from the raw image %1 (%2): %3").arg(result.raw.id, result.raw.image, result.error));
    }
    if (!results.isEmpty())
        warnLicences(json.value("licences").toArray());
    return status;
}

} // namespace Support

using namespace Support;

namespace {

// The recipe a sprite starts from: the default size, everything else as
// the finish has it.
FinishRecipe spriteRecipe() {
    FinishRecipe recipe;
    recipe.grid.longest = Job::defaultSpriteSize;
    return recipe;
}

} // namespace

int sprite(const QStringList &arguments) {
    Command command("sprite",
                    tr("Draw sprites from a description. The model draws each image on a flat background; each is "
                       "then finished into a sprite on a true pixel grid. Both go into the library, and each "
                       "sprite's id and path are printed."),
                    tr("<description>"));
    addFinishOptions(command, QString::number(Job::defaultSpriteSize), false);
    addPaletteOptions(command);
    command.parser.addOption({"background", tr("The flat colour the model draws on, removed afterwards: magenta, or "
                                               "green for magenta or pink subjects (default: magenta)"),
                              "colour", "magenta"});
    addJobOptions(command, 4, 8, tr("the model's default LoRAs"));
    if (!command.parse(arguments, 1, 1))
        return command.status;

    SpriteSettings settings;
    settings.description = command.arguments().first();
    if (Prompt::cleanDescription(settings.description).isEmpty())
        return command.usage(tr("Describe the sprite, such as \"knight with a lantern\"."));
    settings.recipe = spriteRecipe();
    if (const QString why = readFinishOptions(command, settings.recipe); !why.isEmpty())
        return command.usage(why);
    QString error;
    if (const QString why = readPaletteOptions(command, settings.recipe, false, &settings.paletteFile, &error);
        !why.isEmpty())
        return command.usage(why);
    if (!error.isEmpty())
        return fail(error);
    if (const QString why = readJobOptions(command, settings, 8); !why.isEmpty())
        return command.usage(why);
    if (!Prompt::backgroundFromId(command.value("background"), &settings.background))
        return command.usage(tr("--background must be %1: %2")
                                 .arg(Prompt::backgroundIds().join(tr(" or ")), command.value("background")));

    int status = Ok;
    const QString program = engineProgram(command, &status);
    if (program.isEmpty())
        return status;
    QString catalogueError;
    const Catalogue catalogue = Catalogue::fromEnvironment(&catalogueError);
    if (!catalogue.isValid())
        return fail(catalogueError);

    Job job(catalogue, ModelFolders::fromEnvironment(), Library(), program);
    QString message;
    const Job::Outcome prepared = job.prepare(settings, SdCppEngine(program).probe(), &message);
    if (prepared != Job::Outcome::Ok)
        return fail(message, preparedStatus(prepared));
    const bool json = command.json();
    const double estimate = job.estimate();
    if (!json && qRound(estimate) > 0)
        print(stderr, tr("About %1 seconds.").arg(qRound(estimate)));
    QList<SpriteResult> results;
    if (const int ran = runJob(job, settings.count, json, &results); ran != Ok)
        return ran;
    return report(results, jobJson(job, *settings.seed, estimate), json);
}

int refinish(const QStringList &arguments) {
    Command command("refinish",
                    tr("Make a new sprite from the raw image of a sprite (or a raw image) in the library, with other "
                       "finish settings: size, palette, method. Settings not given are the sprite's. No model "
                       "runs, and the sprite it starts from is kept."),
                    tr("<id>"));
    addFinishOptions(command, tr("the sprite's"), true);
    addPaletteOptions(command);
    if (!command.parse(arguments, 1, 1))
        return command.status;

    const QString id = command.arguments().first();
    Library library;
    const LibraryEntry entry = library.find(id);
    if (!entry.isValid())
        return command.usage(tr("No sprite or raw image %1 in the library %2.").arg(id, library.directory()));
    LibraryEntry raw = entry;
    FinishRecipe recipe = spriteRecipe();
    QString paletteFile;
    QString error;
    if (entry.kind() == "sprite") {
        const QString source = entry.metadata.value("source").toString();
        raw = library.find(source);
        if (!raw.isValid() || raw.kind() != "raw")
            return fail(tr("The raw image %1 of sprite %2 is no longer in the library.").arg(source, id));
        if (!recipeFromJson(entry.metadata.value("finish").toObject(), &recipe, &error))
            return fail(tr("Sprite %1: %2").arg(id, error));
        paletteFile = entry.metadata.value("palette").toObject().value("file").toString();
    } else if (entry.kind() != "raw") {
        return command.usage(tr("%1 is a %2, not a sprite or a raw image.").arg(id, entry.kind()));
    }
    // One palette per character (docs/design.md section 5): a raw image of
    // a character starts from the character's finish, not the defaults.
    const QString character = raw.metadata.value("character").toString();
    if (!character.isEmpty() && entry.kind() == "raw") {
        const Character owner = Characters().find(character);
        if (!owner.isValid())
            return fail(tr("Raw image %1 is of the character %2, which is no longer there.").arg(id, character));
        recipe = owner.recipe;
    }
    if (!character.isEmpty() && (command.isSet("palette") || command.isSet("colors")))
        return command.usage(tr("%1 is a sprite of the character %2, whose palette is locked.").arg(id, character));
    if (const QString why = readFinishOptions(command, recipe, true); !why.isEmpty())
        return command.usage(why);
    QString given;
    if (const QString why = readPaletteOptions(command, recipe, true, &given, &error); !why.isEmpty())
        return command.usage(why);
    if (!error.isEmpty())
        return fail(error);
    // A palette from the command line replaces the stored one, file and
    // all; asking for an extracted palette drops the file too.
    if (command.isSet("palette"))
        paletteFile = given;
    else if (recipe.palette.isEmpty())
        paletteFile.clear();

    const SpriteResult result = Job::finishRaw(library, raw, recipe, paletteFile);
    QJsonObject json;
    if (entry.kind() == "sprite")
        json["from"] = entry.id;
    json["licences"] = raw.metadata.value("licences");
    return report({result}, json, command.json());
}

} // namespace Cli
