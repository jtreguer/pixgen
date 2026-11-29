// pixgen animate and pixgen cycle (docs/technical.md section 9).

#include "clijob.h"

#include "catalogue.h"
#include "character.h"
#include "job.h"
#include "library.h"
#include "motion.h"
#include "sdcppengine.h"

#include <QEventLoop>
#include <QJsonArray>
#include <QTimer>

namespace Cli {

using namespace Support;

namespace {

QJsonObject cycleJson(const CycleResult &cycle) {
    if (!cycle.cycle.isValid())
        return {{"error", cycle.error}};
    QJsonArray frames;
    for (int i : cycle.frames)
        frames << i;
    return {{"id", cycle.cycle.id},
            {"path", cycle.cycle.image},
            {"frame", cycle.cycle.metadata.value("frame")},
            {"frames", frames},
            {"loop", QJsonObject{{"period", cycle.period},
                                 {"found", cycle.detection.found},
                                 {"score", rounded(cycle.detection.score)}}},
            {"flicker", QJsonObject{{"before", rounded(cycle.flickerBefore, 4)}, {"after", rounded(cycle.flicker, 4)}}},
            {"palette", cycle.cycle.metadata.value("palette")}};
}

void printCycle(const CycleResult &cycle) {
    if (!cycle.cycle.isValid()) {
        print(stderr, tr("No cycle: %1").arg(cycle.error));
        return;
    }
    print(stdout, cycle.cycle.id + "  " + cycle.cycle.image);
    print(stderr, cycle.detection.found
                      ? tr("%1 frames from a loop of %2; flicker %3% before the hold, %4% after")
                            .arg(cycle.frames.size())
                            .arg(cycle.period)
                            .arg(rounded(cycle.flickerBefore * 100, 1))
                            .arg(rounded(cycle.flicker * 100, 1))
                      : tr("%1 frames from the whole clip (no shorter loop found); flicker %2% before the hold, %3% "
                           "after")
                            .arg(cycle.frames.size())
                            .arg(rounded(cycle.flickerBefore * 100, 1))
                            .arg(rounded(cycle.flicker * 100, 1)));
}

QString stageName(EngineStage stage) {
    switch (stage) {
    case EngineStage::Loading: return tr("Loading the model");
    case EngineStage::Encoding: return tr("Encoding the start and end frames");
    case EngineStage::HighNoise: return tr("Drawing the motion");
    case EngineStage::Sampling: return tr("Drawing the details");
    case EngineStage::Decoding: return tr("Decoding the frames");
    case EngineStage::Saving: return tr("Saving");
    }
    return {};
}

} // namespace

int animate(const QStringList &arguments) {
    Command command("animate",
                    tr("Animate a sprite with the video model: a clip of frames from the sprite, then a cycle of a few "
                       "frames finished with the sprite's palette. Both go into the library. Needs about 18 GB of "
                       "available memory."),
                    tr("<sprite-id>"));
    command.parser.addOptions({
        {"motion", tr("walk, idle, bounce or attack (default: walk)"), "motion", "walk"},
        {"direction", tr("The way the sprite faces: front, back, left or right (default: the sprite's pose, else "
                         "front)"),
         "direction"},
        {"words", tr("Describe the motion in your own words instead, such as \"waving the left hand\"; the end "
                     "frame and the frames kept are still --motion's"),
         "text"},
        {"frames", tr("Frames in the clip: 17, 33, 49 or 81 (default: 33)"), "n", "33"},
        {"pick", tr("Frames kept for the cycle, 1 to 32 (default: 8 for walk, 4 for idle, 6 otherwise)"), "n"},
    });
    addJobOptions(command, 0, 0, tr("the video model's default LoRAs"), true);
    if (!command.parse(arguments, 1, 1))
        return command.status;

    SpriteSettings settings;
    if (const QString why = readJobOptions(command, settings, 0); !why.isEmpty())
        return command.usage(why);
    const QString motionName = command.value("motion");
    if (!Motion::motions().contains(motionName))
        return command.usage(tr("--motion must be %1: %2").arg(Motion::motions().join(", "), motionName));
    bool ok = false;
    const int frames = command.value("frames").toInt(&ok);
    if (!ok || !Motion::isValidFrameCount(frames))
        return command.usage(tr("--frames must be 17, 33, 49 or 81 (5 to 81, four more each time): %1")
                                 .arg(command.value("frames")));
    int pick = 0;
    if (command.isSet("pick")) {
        pick = command.value("pick").toInt(&ok);
        if (!ok || pick < 1 || pick > 32 || pick > frames)
            return command.usage(tr("--pick must be from 1 to 32, and no more than the frames: %1")
                                     .arg(command.value("pick")));
    }

    Library library;
    const LibraryEntry sprite = library.find(command.arguments().first());
    if (!sprite.isValid() || sprite.kind() != "sprite")
        return command.usage(tr("No sprite %1 in the library %2.").arg(command.arguments().first(), library.directory()));
    const QJsonObject &m = sprite.metadata;
    QString direction = command.isSet("direction") ? command.value("direction")
                                                   : m.value("pose").toObject().value("direction").toString("front");
    if (!QStringList{"front", "back", "left", "right"}.contains(direction))
        return command.usage(tr("--direction must be front, back, left or right: %1").arg(direction));

    // The sprite's look: its character's, when it has one, so every clip of
    // a character keeps the character's palette; else the sprite's own.
    FinishRecipe recipe;
    QString error;
    const QString characterId = m.value("character").toString();
    if (!characterId.isEmpty()) {
        const Character character = Characters().find(characterId, &error);
        if (!character.isValid())
            return fail(tr("Sprite %1 is of the character %2, which is no longer there.").arg(sprite.id, characterId));
        recipe = character.recipe;
        settings.description = character.description;
    } else {
        if (!recipeFromJson(m.value("finish").toObject(), &recipe, &error))
            return fail(tr("Sprite %1: %2").arg(sprite.id, error));
        const QList<QRgb> palette = Palette::parse(m.value("palette").toObject().value("colors").toVariant().toStringList().join(','));
        if (palette.isEmpty())
            return fail(tr("Sprite %1 has no palette to keep.").arg(sprite.id));
        recipe.palette = palette;
        settings.description = m.value("description").toString();
    }
    if (settings.description.trimmed().isEmpty())
        return fail(tr("Sprite %1 has no description for the video model.").arg(sprite.id));
    settings.recipe = recipe;
    Prompt::backgroundFromId(m.value("background").toString("magenta"), &settings.background);
    ClipSettings clip;
    clip.sourceId = sprite.id;
    clip.sourceImage = sprite.image;
    clip.direction = direction;
    clip.motion = Motion::spec(motionName, direction);
    if (command.isSet("words")) {
        if (command.value("words").trimmed().isEmpty())
            return command.usage(tr("--words needs some words."));
        clip.motion.words = command.value("words").simplified();
    }
    clip.frames = frames;
    clip.pick = pick;
    settings.clip = clip;

    int status = Ok;
    const QString program = engineProgram(command, &status);
    if (program.isEmpty())
        return status;
    QString catalogueError;
    const Catalogue catalogue = Catalogue::fromEnvironment(&catalogueError);
    if (!catalogue.isValid())
        return fail(catalogueError);
    Job job(catalogue, ModelFolders::fromEnvironment(), library, program);
    QString message;
    const Job::Outcome prepared = job.prepare(settings, SdCppEngine(program).probe(), &message);
    if (prepared != Job::Outcome::Ok)
        return fail(message, preparedStatus(prepared));
    const bool json = command.json();
    // A walk moves from a mid-stride sprite; from a standing one the model
    // hardly moves (docs/models.md section 5).
    const QString pose = m.value("pose").toObject().value("pose").toString();
    QString note;
    if (motionName == "walk" && !command.isSet("words") && pose != "walk" && pose != "walk-b")
        note = characterId.isEmpty()
                   ? tr("A walk moves best from a mid-stride sprite; this one is not.")
                   : tr("A walk moves best from a mid-stride sprite: pixgen pose %1 --direction %2 --pose walk makes "
                        "one.")
                         .arg(characterId, direction);
    if (!json && !note.isEmpty())
        print(stderr, note);
    const double estimate = job.estimate();
    if (!json) {
        // What it costs, before it starts (docs/design.md section 5).
        const QString memory = job.memoryAvailable() >= 0
                                   ? tr("needs %1 MiB of available memory, %2 MiB available")
                                         .arg(job.memoryNeeded())
                                         .arg(job.memoryAvailable())
                                   : tr("needs %1 MiB of available memory").arg(job.memoryNeeded());
        print(stderr, qRound(estimate) > 0 ? tr("About %1 seconds; %2.").arg(qRound(estimate)).arg(memory)
                                           : tr("About two minutes on an 8 GB card; %1.").arg(memory));
    }

    ClipResult made;
    Job::Outcome outcome = Job::Outcome::Ok;
    QEventLoop loop;
    QObject::connect(&job, &Job::stage, &loop, [&](EngineStage stage) {
        if (!json)
            print(stderr, stageName(stage));
    });
    QObject::connect(&job, &Job::clipFinished, &loop, [&](const ClipResult &result) {
        made = result;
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
    const InterruptHandlers handlers;
    watch.start(100);
    job.start();
    loop.exec();
    watch.stop();
    if (outcome == Job::Outcome::Cancelled || (outcome != Job::Outcome::Ok && interrupted))
        return fail(tr("Interrupted; nothing was added to the library."), Interrupted);
    if (outcome != Job::Outcome::Ok)
        return fail(message, outcome == Job::Outcome::NotRunnable ? NotRunnable : Error);

    QJsonObject result = jobJson(job, *settings.seed, estimate);
    result["clip"] = QJsonObject{{"id", made.clip.id}, {"path", made.clip.image}, {"frames", frames}};
    result["motion"] = made.clip.metadata.value("motion");
    result["cycle"] = cycleJson(made.cycle);
    if (!note.isEmpty())
        result["note"] = note;
    if (json)
        print(result);
    else {
        print(stdout, made.clip.id + "  " + made.clip.image);
        printCycle(made.cycle);
        warnLicences(result.value("licences").toArray());
    }
    return made.cycle.cycle.isValid() ? Ok : Error;
}

int cycle(const QStringList &arguments) {
    Command command("cycle",
                    tr("Make another cycle from a clip in the library: other frames, another loop, another hold. No "
                       "model runs."),
                    tr("<clip-id>"));
    command.parser.addOptions({
        {"start", tr("The loop's first frame (default: 0)"), "frame", "0"},
        {"period", tr("Frames in one loop (default: found in the clip, else the whole clip)"), "frames"},
        {"pick", tr("Frames kept, 1 to 32 (default: the clip's)"), "n"},
        {"hold", tr("Keep a pixel's colour while the new one is at most this much closer (OKLab), 0 to turn off "
                    "(default: the clip's)"),
         "distance"},
        {"pingpong", tr("Play the cycle forward and back")},
        {"forward", tr("Play the cycle forward only")},
    });
    if (!command.parse(arguments, 1, 1))
        return command.status;
    Library library;
    const LibraryEntry clip = library.find(command.arguments().first());
    if (!clip.isValid() || clip.kind() != "clip")
        return command.usage(tr("No clip %1 in the library %2.").arg(command.arguments().first(), library.directory()));
    if (command.isSet("pingpong") && command.isSet("forward"))
        return command.usage(tr("Give --pingpong or --forward, not both."));
    const QJsonObject motion = clip.metadata.value("motion").toObject();
    const int frameCount = clip.metadata.value("frames").toInt();
    CycleChoice choice;
    choice.motion = motion.value("motion").toString();
    choice.pick = motion.value("pick").toInt(6);
    choice.pingpong = command.isSet("pingpong") || (!command.isSet("forward") && motion.value("pingpong").toBool());
    bool ok = false;
    choice.start = command.value("start").toInt(&ok);
    if (!ok || choice.start < 0 || choice.start >= frameCount)
        return command.usage(tr("--start must be a frame from 0 to %1: %2").arg(frameCount - 1).arg(command.value("start")));
    if (command.isSet("period")) {
        choice.period = command.value("period").toInt(&ok);
        if (!ok || choice.period < 2 || choice.period > frameCount)
            return command.usage(tr("--period must be from 2 to %1: %2").arg(frameCount).arg(command.value("period")));
    }
    if (command.isSet("pick")) {
        choice.pick = command.value("pick").toInt(&ok);
        if (!ok || choice.pick < 1 || choice.pick > 32)
            return command.usage(tr("--pick must be from 1 to 32: %1").arg(command.value("pick")));
    }
    FinishRecipe recipe;
    QString error;
    if (!recipeFromJson(clip.metadata.value("finish").toObject(), &recipe, &error))
        return fail(tr("Clip %1: %2").arg(clip.id, error));
    if (command.isSet("hold")) {
        const double hold = command.value("hold").toDouble(&ok);
        if (!ok || !std::isfinite(hold) || hold < 0 || hold > 1)
            return command.usage(tr("--hold must be a number from 0 to 1: %1").arg(command.value("hold")));
        recipe.hold = float(hold);
    }
    const CycleResult made = Job::makeCycle(library, clip, recipe, choice);
    if (command.json()) {
        QJsonObject result = cycleJson(made);
        result["clip"] = clip.id;
        result["licences"] = clip.metadata.value("licences");
        print(result);
    } else {
        printCycle(made);
    }
    return made.cycle.isValid() ? Ok : Error;
}

} // namespace Cli
