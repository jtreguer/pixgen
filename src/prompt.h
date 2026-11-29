#pragma once

#include <QRgb>
#include <QString>
#include <QStringList>

// Builds the text sent to the image model (docs/technical.md section 3).
// Pure: no I/O, no state.
//
// The wording is the one P0 measured (docs/models.md section 5): the LoRA's
// trigger words first, then "a pixel art sprite of" the description, the
// words that keep the figure whole and centred, and a flat background in
// the key colour, which the finish removes. LoRA tags are not added here:
// SdCppEngine adds them from the request's LoRAs.
namespace Prompt {

// The flat colour the sprite is drawn on. Magenta by default; green for
// characters that are magenta or pink themselves (docs/design.md section 6).
enum class Background { Magenta, Green };

// "magenta", "green": on the command line and in sidecars.
QStringList backgroundIds();
QString backgroundId(Background background);
// Returns false, leaving *background alone, for an unknown identifier.
bool backgroundFromId(const QString &id, Background *background);
// The colour asked for: #ff00ff or #00ff00. A clip's start and end frames
// are drawn on it.
QRgb backgroundColour(Background background);

// The description as the user typed it, cleaned for the prompt: spaces
// collapsed, trailing full stops and commas dropped. Empty when nothing is
// left.
QString cleanDescription(const QString &description);

// "<triggers>. A pixel art sprite of <description>, game asset, full body,
// centered, on a flat solid magenta background". When a trigger already
// says "pixel art sprite" (Limbicnation's), the description follows it
// after a comma instead, as P0 asked that LoRA.
QString sprite(const QString &description, const QStringList &triggers = {},
               Background background = Background::Magenta);

// A pose of a character, whose raw image is reference image 1 and the pose
// template image 2, in the wording P4 measured (docs/models.md section 5):
// "<triggers>. The <description> from image 1, drawn in the pose of the
// figure in image 2, <action>, <view>, full body, same pixel art style,
// same colours, flat solid magenta background". The action must be in
// words, or the model draws the direction but not the pose; the whole
// description keeps the character's props. A leading "a", "an" or "the"
// of the description is dropped.
QString pose(const QString &description, const QString &view, const QString &action,
             const QStringList &triggers = {}, Background background = Background::Magenta);

// A clip of a sprite for the video model, in the wording P0 and P5
// measured: "<description> <motion>, pixel art, flat solid magenta
// background, fixed camera", such as "a knight walking to the right, side
// view, walking in place, ...". The fixed camera keeps the figure where it
// is, so frames line up on the sprite's grid.
QString motion(const QString &description, const QString &words, Background background = Background::Magenta);

} // namespace Prompt
