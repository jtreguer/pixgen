#include "motion.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace Motion {

QStringList motions() { return {"walk", "idle", "bounce", "attack"}; }

Spec spec(const QString &motion, const QString &direction) {
    const bool side = direction == "left" || direction == "right";
    const QString view = side ? "side view" : direction == "back" ? "back view" : "front view";
    // The words P5 measured (docs/models.md section 5).
    if (motion == "walk") {
        const QString where = side ? "walking to the " + direction
                              : direction == "back" ? "walking away from the viewer"
                                                    : "walking towards the viewer";
        return {motion, where + ", " + view + ", walking in place", End::Same, 8, false};
    }
    if (motion == "idle")
        return {motion, "standing, idle animation, breathing, bobbing gently up and down, " + view, End::Lowered, 4,
                true};
    if (motion == "bounce")
        return {motion, "squashing down and bouncing, idle animation, squash and stretch, " + view, End::Squashed, 6,
                true};
    if (motion == "attack")
        return {motion, "attacking, striking forward and returning to the stance, " + view, End::Same, 6, false};
    return {};
}

bool isValidFrameCount(int frames) { return frames >= 5 && frames <= 81 && (frames - 1) % 4 == 0; }

namespace {

// The smallest rectangle holding every pixel that is not fully transparent.
QRect opaqueBounds(const QImage &image) {
    int left = image.width(), top = image.height(), right = -1, bottom = -1;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x)
            if (qAlpha(line[x]) > 0) {
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
    }
    return right < 0 ? QRect() : QRect(QPoint(left, top), QPoint(right, bottom));
}

} // namespace

QImage endSprite(const QImage &sprite, End end) {
    const QImage src = sprite.convertToFormat(QImage::Format_ARGB32);
    QImage out(src.size(), QImage::Format_ARGB32);
    out.fill(Qt::transparent);
    const QRect box = opaqueBounds(src);
    QPainter painter(&out);
    if (box.isEmpty() || end == End::Same) {
        painter.drawImage(0, 0, src);
    } else if (end == End::Lowered) {
        // One sprite pixel down, or up when the figure stands on the bottom
        // row: played forward and back, either is the same bob.
        painter.drawImage(0, box.bottom() + 1 < src.height() ? 1 : -1, src);
    } else {
        // Wider by an eighth (as far as the room either side allows) and
        // shorter by an eighth, feet on the same ground, scaled by nearest
        // neighbour so it stays pixel art.
        const int room = std::min(box.left(), src.width() - 1 - box.right());
        const int w = std::min(int(std::lround(box.width() * 1.125)), box.width() + 2 * room);
        const int h = std::max(1, int(std::lround(box.height() * 0.875)));
        const QImage squashed = src.copy(box).scaled(w, h, Qt::IgnoreAspectRatio, Qt::FastTransformation);
        painter.drawImage(box.left() - (w - box.width()) / 2, box.bottom() + 1 - h, squashed);
    }
    painter.end();
    return out;
}

Frame startFrame(const QImage &sprite, QRgb key, int target) {
    Frame frame;
    if (sprite.isNull())
        return frame;
    const int longest = std::max(sprite.width(), sprite.height());
    frame.factor = std::max(1, target / longest);
    const int w = sprite.width() * frame.factor, h = sprite.height() * frame.factor;
    auto up16 = [](int n) { return (n + 15) / 16 * 16; };
    frame.image = QImage(up16(w), up16(h), QImage::Format_RGB32);
    frame.image.fill(key);
    QPainter painter(&frame.image);
    // Whole cells from the canvas's corner, so the grid of the clip starts
    // at 0 and every cell is one sprite pixel.
    const int x = (frame.image.width() - w) / 2 / frame.factor * frame.factor;
    const int y = (frame.image.height() - h) / 2 / frame.factor * frame.factor;
    painter.drawImage(x, y, sprite.convertToFormat(QImage::Format_ARGB32)
                                .scaled(w, h, Qt::IgnoreAspectRatio, Qt::FastTransformation));
    painter.end();
    return frame;
}

Frame endFrame(const QImage &sprite, QRgb key, End end, int target) {
    return startFrame(endSprite(sprite, end), key, target);
}

} // namespace Motion
