#pragma once

#include <QImage>
#include <QRgb>
#include <QString>
#include <QStringList>

// The motions pixgen animates a sprite in with the video model, and the
// start and end frames it gives the model (docs/technical.md section 4,
// docs/models.md section 5, P5). Pure: no I/O.
namespace Motion {

// What the video model is given as the last frame.
enum class End {
    Same,     // the start frame: the clip loops (walk, attack)
    Lowered,  // the sprite one of its pixels lower: a breathing bob (idle)
    Squashed, // the sprite wider and shorter on the same ground: a bounce
};

struct Spec {
    QString motion;  // "walk", "idle", "bounce", "attack"
    QString words;   // the motion in the prompt, with the direction
    End end = End::Same;
    int pick = 6;    // frames kept for the cycle by default
    // Played forward and back: a clip from the sprite to another end frame
    // returns by playing it backwards.
    bool pingpong = false;
    bool isValid() const { return !motion.isEmpty(); }
};

// "walk", "idle", "bounce", "attack".
QStringList motions();
// A motion for a sprite facing `direction` ("front", "back", "left",
// "right"; anything else as front). Invalid for an unknown motion.
Spec spec(const QString &motion, const QString &direction);

// The video model's frame rate (Wan 2.2), for the cycle's frame times.
constexpr int fps = 16;
// Frame counts the model takes: four per latent frame after the first.
bool isValidFrameCount(int frames);
// The largest sprite a clip is made from: the frames are drawn at about 384
// pixels, the size the memory check was measured at.
constexpr int maxSpriteSide = 384;

// A sprite enlarged for the model: by the largest whole factor that keeps
// its longer side within `target` (at least 1), on the key colour, centred
// in a canvas whose sides are multiples of 16. The factor is the cell size
// of the clip's grid, so its frames reduce exactly onto the sprite's.
struct Frame {
    QImage image;
    int factor = 1;
};
Frame startFrame(const QImage &sprite, QRgb key, int target = 384);
// The end frame for `end`, built from the sprite the same way.
Frame endFrame(const QImage &sprite, QRgb key, End end, int target = 384);
// The sprite moved or squashed for an end frame, at its own size. The
// change stays within the sprite: a figure on its bottom row is raised
// rather than lowered, and a squash widens only as far as the room either
// side of the figure allows.
QImage endSprite(const QImage &sprite, End end);

} // namespace Motion
