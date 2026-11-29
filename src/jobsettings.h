#pragma once

// What sprite, pose and clip jobs are given, built the same way for the
// commands and the window (docs/technical.md section 3). The commands read
// their options on top of these.

#include "character.h"
#include "job.h"
#include "library.h"

namespace JobSettings {

// The recipe a sprite starts from: the default size, everything else as the
// finish has it.
FinishRecipe spriteRecipe();

// A pose's settings from a character: its description, reference (its raw
// image, found in `library`), recipe, background, and its LoRAs unless
// `settings.loras` is already set. The direction, pose and template are
// left for the caller. Returns a message when the raw image is gone.
QString forPose(const Character &character, const Library &library, SpriteSettings &settings);

// A pose's direction, pose and built-in template; false when the direction
// has no template for the pose.
bool setPose(PoseSettings &pose, const QString &direction, const QString &poseName);

// The direction a sprite faces: its pose's, else front.
QString directionOf(const LibraryEntry &sprite);

// A clip's settings from a sprite of the library: its character's recipe
// and description when it has one (so every clip of a character keeps the
// character's palette), else its own, with its palette locked; the
// background it was drawn on; the motion for its direction. Returns a
// message when the sprite cannot be animated.
QString forClip(const LibraryEntry &sprite, const Characters &characters, const QString &motion,
                const QString &direction, SpriteSettings &settings);

// The note a walk from a standing sprite gets: the model hardly moves from
// one (docs/models.md section 5). Empty when the sprite is mid-stride.
// `command` words it with the pose command that makes a mid-stride one.
QString walkNote(const LibraryEntry &sprite, const QString &motion, const QString &direction, bool command);

// A clip's default cycle: its motion's frames kept and playing order.
CycleChoice cycleChoice(const LibraryEntry &clip);

} // namespace JobSettings
