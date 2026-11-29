#include "jobsettings.h"

#include "motion.h"
#include "pose.h"

#include <QCoreApplication>
#include <QJsonArray>

namespace JobSettings {

namespace {

QString tr(const char *text) { return QCoreApplication::translate("JobSettings", text); }

} // namespace

FinishRecipe spriteRecipe() {
    FinishRecipe recipe;
    recipe.grid.longest = Job::defaultSpriteSize;
    return recipe;
}

QString forPose(const Character &character, const Library &library, SpriteSettings &settings) {
    const LibraryEntry raw = library.find(character.rawId);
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

bool setPose(PoseSettings &pose, const QString &direction, const QString &poseName) {
    const Pose::Spec spec = Pose::spec(direction, poseName);
    if (!spec.isValid())
        return false;
    pose.direction = direction;
    pose.pose = poseName;
    pose.view = spec.view;
    pose.action = spec.action;
    pose.templateName = spec.templateName;
    pose.templateImage = Pose::templatePath(spec.templateName);
    pose.ownTemplate = false;
    return true;
}

QString directionOf(const LibraryEntry &sprite) {
    return sprite.metadata.value("pose").toObject().value("direction").toString("front");
}

QString forClip(const LibraryEntry &sprite, const Characters &characters, const QString &motion,
                const QString &direction, SpriteSettings &settings) {
    const QJsonObject &m = sprite.metadata;
    FinishRecipe recipe;
    QString error;
    const QString characterId = m.value("character").toString();
    if (!characterId.isEmpty()) {
        const Character character = characters.find(characterId, &error);
        if (!character.isValid())
            return tr("Sprite %1 is of the character %2, which is no longer there.").arg(sprite.id, characterId);
        recipe = character.recipe;
        settings.description = character.description;
    } else {
        if (!recipeFromJson(m.value("finish").toObject(), &recipe, &error))
            return tr("Sprite %1: %2").arg(sprite.id, error);
        const QList<QRgb> palette =
            Palette::parse(m.value("palette").toObject().value("colors").toVariant().toStringList().join(','));
        if (palette.isEmpty())
            return tr("Sprite %1 has no palette to keep.").arg(sprite.id);
        recipe.palette = palette;
        settings.description = m.value("description").toString();
    }
    if (settings.description.trimmed().isEmpty())
        return tr("Sprite %1 has no description for the video model.").arg(sprite.id);
    settings.recipe = recipe;
    Prompt::backgroundFromId(m.value("background").toString("magenta"), &settings.background);
    ClipSettings clip;
    clip.sourceId = sprite.id;
    clip.sourceImage = sprite.image;
    clip.direction = direction;
    clip.motion = Motion::spec(motion, direction);
    settings.clip = clip;
    return {};
}

QString walkNote(const LibraryEntry &sprite, const QString &motion, const QString &direction, bool command) {
    const QString pose = sprite.metadata.value("pose").toObject().value("pose").toString();
    if (motion != "walk" || pose == "walk" || pose == "walk-b")
        return {};
    const QString characterId = sprite.metadata.value("character").toString();
    if (characterId.isEmpty())
        return tr("A walk moves best from a mid-stride sprite; this one is not.");
    if (!command)
        return tr("A walk moves best from a mid-stride sprite: draw a walk pose of %1 on the Characters screen.")
            .arg(characterId);
    return tr("A walk moves best from a mid-stride sprite: pixgen pose %1 --direction %2 --pose walk makes one.")
        .arg(characterId, direction);
}

CycleChoice cycleChoice(const LibraryEntry &clip) {
    const QJsonObject motion = clip.metadata.value("motion").toObject();
    CycleChoice choice;
    choice.motion = motion.value("motion").toString();
    choice.pick = motion.value("pick").toInt(6);
    choice.pingpong = motion.value("pingpong").toBool();
    return choice;
}

} // namespace JobSettings
