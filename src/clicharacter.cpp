// pixgen character, pixgen pose and pixgen sheet (docs/technical.md
// section 9).

#include "clijob.h"

#include "catalogue.h"
#include "character.h"
#include "job.h"
#include "library.h"
#include "pose.h"
#include "sdcppengine.h"
#include "sheetjob.h"

#include <QEventLoop>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QTimer>

namespace Cli {

using namespace Support;

namespace {

// Finds a character by id, or prints why not and sets *status.
Character findCharacter(const QString &id, int *status) {
    QString error;
    const Character c = Characters().find(id, &error);
    if (!c.isValid())
        *status = fail(error.isEmpty() ? tr("No character %1 in %2. pixgen character list shows them.")
                                             .arg(id, Characters().directory())
                                       : error,
                       error.isEmpty() ? Usage : Error);
    return c;
}

// A pose's settings from a character: its description, reference, finish,
// background and, unless --lora says otherwise, its LoRAs. Returns a
// message when the character's raw image is gone.
QString poseSettings(const Character &character, SpriteSettings &settings) {
    const LibraryEntry raw = Library().find(character.rawId);
    if (!raw.isValid())
        return tr("The raw image %1 of character %2 is no longer in the library.").arg(character.rawId, character.id);
    settings.description = character.description;
    settings.recipe = character.recipe;
    if (!Prompt::backgroundFromId(character.background, &settings.background))
        settings.background = Prompt::Background::Magenta;
    if (!settings.loras) {
        QList<LoraChoice> loras;
        for (const auto &lora : character.loras)
            loras << LoraChoice{lora.first, lora.second};
        settings.loras = loras;
    }
    PoseSettings pose;
    pose.character = character.id;
    pose.referenceId = raw.id;
    pose.referenceImage = raw.image;
    settings.pose = pose;
    return {};
}

int characterNew(const QStringList &arguments) {
    Command command("character new",
                    tr("Make a character from a sprite of the library: its raw image becomes the reference for new "
                       "poses, and its palette and finish are locked for them."),
                    tr("<sprite-id>"));
    command.parser.addOptions({
        {"name", tr("The character's name"), "name"},
        {"id", tr("The character's id: lower case letters, digits and dashes (default: from the name)"), "id"},
        {"description", tr("What the character looks like, used in every pose's prompt (default: the sprite's)"),
         "text"},
    });
    if (!command.parse(arguments, 1, 1))
        return command.status;
    const QString name = command.value("name").simplified();
    if (name.isEmpty())
        return command.usage(tr("Give the character a name with --name."));
    const QString id = command.isSet("id") ? command.value("id") : Characters::idFor(name);
    if (!Characters::isValidId(id))
        return command.usage(command.isSet("id")
                                 ? tr("--id must be lower case letters, digits and single dashes, at most 40: %1").arg(id)
                                 : tr("No id can be made from the name %1; give one with --id.").arg(name));
    Library library;
    const LibraryEntry sprite = library.find(command.arguments().first());
    if (!sprite.isValid() || sprite.kind() != "sprite")
        return command.usage(tr("No sprite %1 in the library %2.").arg(command.arguments().first(), library.directory()));
    const LibraryEntry raw = library.find(sprite.metadata.value("source").toString());
    if (!raw.isValid())
        return fail(tr("The raw image of sprite %1 is no longer in the library.").arg(sprite.id));
    if (command.value("description").trimmed().isEmpty() && sprite.metadata.value("description").toString().isEmpty())
        return command.usage(tr("Sprite %1 has no description; give one with --description.").arg(sprite.id));
    QString error;
    const Character character = Character::fromSprite(sprite, raw, id, name, command.value("description"), &error);
    if (!character.isValid())
        return fail(error);
    Characters characters;
    if (!characters.add(character, &error))
        return fail(error, characters.find(id).isValid() ? Usage : Error);
    if (command.json())
        print(character.toJson());
    else
        print(stdout, tr("Character %1 (%2), from sprite %3, %4 colours.")
                          .arg(character.id, character.name, character.spriteId)
                          .arg(character.palette.size()));
    return Ok;
}

} // namespace

int character(const QStringList &arguments) {
    // arguments: the program, "character", the action, then its own. Each
    // action parses from "character" on, so its words count from there.
    const QString action = arguments.value(2);
    const QStringList rest = arguments.mid(1);
    if (action == "new")
        return characterNew(rest);
    if (action == "list" || action == "show") {
        Command command("character " + action,
                        action == "list" ? tr("List the characters.") : tr("Show a character."),
                        action == "show" ? tr("<id>") : QString());
        if (!command.parse(rest, action == "show" ? 1 : 0, action == "show" ? 1 : 0))
            return command.status;
        if (action == "show") {
            int status = Ok;
            const Character c = findCharacter(command.arguments().first(), &status);
            if (!c.isValid())
                return status;
            if (command.json()) {
                print(c.toJson());
            } else {
                print(stdout, tr("%1 (%2)").arg(c.id, c.name));
                print(stdout, tr("  %1").arg(c.description));
                print(stdout, tr("  sprite %1, raw image %2, %3x%4, %5 colours")
                                  .arg(c.spriteId, c.rawId)
                                  .arg(c.size.width())
                                  .arg(c.size.height())
                                  .arg(c.palette.size()));
            }
            return Ok;
        }
        const QList<Character> all = Characters().list();
        if (command.json()) {
            QJsonArray list;
            for (const Character &c : all)
                list << c.toJson();
            print(QJsonObject{{"characters", list}});
        } else {
            for (const Character &c : all)
                print(stdout, QStringLiteral("%1  %2").arg(c.id, -24).arg(c.name));
        }
        return Ok;
    }
    return fail(tr("Usage: pixgen character new <sprite-id> --name NAME | list | show <id>"), Usage);
}

int pose(const QStringList &arguments) {
    Command command("pose",
                    tr("Draw a character in another direction or pose, from its reference and a pose template, "
                       "finished with its palette. Candidates are listed best first; near-copies of the reference "
                       "come last and are marked."),
                    tr("<character>"));
    command.parser.addOptions({
        {"direction", tr("front, back, left or right (default: front)"), "direction", "front"},
        {"pose", tr("stand, walk, walk-b, arms-raised, jump or lying (default: stand)"), "pose", "stand"},
        {"template", tr("A figure of your own in the pose, instead of pixgen's (a PNG or JPEG)"), "file"},
    });
    addJobOptions(command, 4, 8, tr("the character's"));
    if (!command.parse(arguments, 1, 1))
        return command.status;
    const QString direction = command.value("direction"), poseName = command.value("pose");
    if (!Pose::directions().contains(direction))
        return command.usage(tr("--direction must be %1: %2").arg(Pose::directions().join(", "), direction));
    if (!Pose::poses().contains(poseName))
        return command.usage(tr("--pose must be %1: %2").arg(Pose::poses().join(", "), poseName));
    const Pose::Spec spec = Pose::spec(direction, poseName);
    if (!spec.isValid())
        return command.usage(tr("There is no %1 pose from the %2; it has: %3.")
                                 .arg(poseName, direction, Pose::directionsFor(poseName).join(", ")));
    SpriteSettings settings;
    if (const QString why = readJobOptions(command, settings, 8); !why.isEmpty())
        return command.usage(why);

    int status = Ok;
    const Character character = findCharacter(command.arguments().first(), &status);
    if (!character.isValid())
        return status;
    if (const QString why = poseSettings(character, settings); !why.isEmpty())
        return fail(why);
    PoseSettings &pose = *settings.pose;
    pose.direction = direction;
    pose.pose = poseName;
    pose.view = spec.view;
    pose.action = spec.action;
    if (command.isSet("template")) {
        const QString file = command.value("template");
        if (!QFileInfo(file).isFile())
            return command.usage(tr("No such file: %1").arg(file));
        pose.templateImage = QFileInfo(file).absoluteFilePath();
        pose.templateName = QFileInfo(file).fileName();
        pose.ownTemplate = true;
    } else {
        pose.templateName = spec.templateName;
        pose.templateImage = Pose::templatePath(spec.templateName);
    }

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
    QJsonObject result = jobJson(job, *settings.seed, estimate);
    result["character"] = character.id;
    result["pose"] = QJsonObject{{"direction", direction}, {"pose", poseName}, {"template", pose.templateName}};
    return report(results, result, json);
}

namespace {

// pixgen sheet <character> --cells: a sheet of the character's sprites
// chosen by hand.
int sheetFromCells(Command &command, const Character &character) {
    const QStringList ids = command.value("cells").split(',', Qt::SkipEmptyParts);
    const QList<Pose::Cell> layout = Pose::walkSheet();
    if (ids.size() != layout.size())
        return command.usage(tr("--cells takes %1 sprite ids, row by row; %2 given.").arg(layout.size()).arg(ids.size()));
    Library library;
    QList<LibraryEntry> sprites;
    QStringList names;
    for (int i = 0; i < ids.size(); ++i) {
        const LibraryEntry sprite = library.find(ids[i].trimmed());
        if (!sprite.isValid() || sprite.kind() != "sprite")
            return command.usage(tr("No sprite %1 in the library %2.").arg(ids[i].trimmed(), library.directory()));
        // The character's own sprite, which made it, belongs too.
        if (sprite.metadata.value("character").toString() != character.id && sprite.id != character.spriteId)
            return command.usage(tr("Sprite %1 is not a sprite of %2.").arg(sprite.id, character.id));
        // Checked here, before the images are read, since a sprite of
        // another size is a wrong argument.
        if (sprite.metadata.value("size") != sprites.value(0, sprite).metadata.value("size"))
            return command.usage(tr("Sprite %1 is not the size of %2; a sheet's sprites must have one size.")
                                     .arg(sprite.id, sprites.first().id));
        sprites << sprite;
        names << layout[i].name;
    }
    QString error;
    const LibraryEntry sheet = SheetJob::assemble(library, sprites, names, &error, character.id);
    if (!sheet.isValid())
        return fail(error);
    if (command.json())
        print(QJsonObject{{"id", sheet.id}, {"path", sheet.image}, {"cells", sheet.metadata.value("cells")},
                          {"character", sheet.metadata.value("character")},
                          {"licences", sheet.metadata.value("licences")}});
    else {
        print(stdout, sheet.id + "  " + sheet.image);
        warnLicences(sheet.metadata.value("licences").toArray());
    }
    return Ok;
}

} // namespace

int sheet(const QStringList &arguments) {
    Command command("sheet",
                    tr("Draw a 4x4 walk sheet of a character, pose by pose: rows front, left, right, back; in each "
                       "a walk frame, standing, the other walk frame, and arms raised, a jump or lying. Every "
                       "candidate goes into the library; the best fills each cell. With --cells, build a sheet "
                       "from sprites you chose instead."),
                    tr("<character>"));
    command.parser.addOption({"cells", tr("16 sprite ids, row by row, comma-separated: build the sheet from them "
                                          "without drawing"),
                              "ids"});
    addJobOptions(command, 2, 4, tr("the character's"));
    if (!command.parse(arguments, 1, 1))
        return command.status;
    int status = Ok;
    const Character character = findCharacter(command.arguments().first(), &status);
    if (!character.isValid())
        return status;
    if (command.isSet("cells")) {
        for (const char *option : {"count", "seed", "model", "lora", "engine"})
            if (command.isSet(option))
                return command.usage(tr("--cells builds a sheet without drawing; --%1 does not go with it.")
                                         .arg(QString::fromLatin1(option)));
        return sheetFromCells(command, character);
    }

    SpriteSettings settings;
    if (const QString why = readJobOptions(command, settings, 4, &SheetJob::imagesFor); !why.isEmpty())
        return command.usage(why);
    if (const QString why = poseSettings(character, settings); !why.isEmpty())
        return fail(why);
    const QString program = engineProgram(command, &status);
    if (program.isEmpty())
        return status;
    QString catalogueError;
    const Catalogue catalogue = Catalogue::fromEnvironment(&catalogueError);
    if (!catalogue.isValid())
        return fail(catalogueError);

    SheetJob job(catalogue, ModelFolders::fromEnvironment(), Library(), program);
    QString message;
    const Job::Outcome prepared = job.prepare(settings, SdCppEngine(program).probe(), &message);
    if (prepared != Job::Outcome::Ok)
        return fail(message, preparedStatus(prepared));
    const bool json = command.json();
    const double estimate = job.estimate();
    QJsonObject result = jobJson(*job.firstJob(), *settings.seed, estimate);
    result.remove("prompt");
    result["character"] = character.id;
    if (!json && qRound(estimate) > 0)
        print(stderr, tr("About %1 seconds.").arg(qRound(estimate)));

    LibraryEntry made;
    Job::Outcome outcome = Job::Outcome::Ok;
    QEventLoop loop;
    QObject::connect(&job, &SheetJob::runStarted, &loop, [&](int run, int total, const QString &what) {
        if (!json)
            print(stderr, tr("%1 of %2: %3").arg(run + 1).arg(total).arg(what));
    });
    QObject::connect(&job, &SheetJob::finished, &loop, [&](const LibraryEntry &sheet) {
        made = sheet;
        loop.quit();
    });
    QObject::connect(&job, &SheetJob::failed, &loop, [&](Job::Outcome failure, const QString &text) {
        outcome = failure;
        message = text;
        loop.quit();
    });
    QTimer watch;
    QObject::connect(&watch, &QTimer::timeout, &job, [&] {
        if (interrupted)
            job.cancel();
    });
    const InterruptHandlers handlers;
    watch.start(100);
    job.start();
    loop.exec();
    watch.stop();

    QJsonArray cells;
    for (const SheetCell &cell : job.cells()) {
        QJsonArray candidates;
        for (const SpriteResult &candidate : cell.candidates)
            candidates << resultJson(candidate);
        cells << QJsonObject{{"name", cell.name},
                             {"sprite", cell.sprite.isValid() ? QJsonValue(cell.sprite.id) : QJsonValue()},
                             {"candidates", candidates}};
    }
    result["cells"] = cells;
    if (outcome == Job::Outcome::Cancelled || (outcome != Job::Outcome::Ok && interrupted))
        return fail(tr("Interrupted; the poses already drawn are in the library, and no sheet was made."), Interrupted);
    if (outcome != Job::Outcome::Ok) {
        // The poses drawn so far are in the library; --json says which, so a
        // sheet can still be put together from them with --cells.
        if (json)
            print(result);
        return fail(message, outcome == Job::Outcome::NotRunnable ? NotRunnable : Error);
    }
    result["id"] = made.id;
    result["path"] = made.image;
    result["licences"] = made.metadata.value("licences");
    if (json) {
        print(result);
    } else {
        print(stdout, made.id + "  " + made.image);
        warnLicences(made.metadata.value("licences").toArray());
    }
    return Ok;
}

} // namespace Cli
