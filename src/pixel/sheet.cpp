#include "sheet.h"

#include <QJsonArray>
#include <QPainter>

namespace Sheet {

namespace {

QJsonObject rect(int x, int y, int w, int h) { return {{"x", x}, {"y", y}, {"w", w}, {"h", h}}; }

} // namespace

QImage pack(const QList<QImage> &frames, int columns) {
    if (frames.isEmpty() || frames.first().isNull())
        return {};
    const QSize size = frames.first().size();
    const int n = int(frames.size());
    if (columns <= 0 || columns > n)
        columns = n;
    const int rows = (n + columns - 1) / columns;
    QImage sheet(size.width() * columns, size.height() * rows, QImage::Format_ARGB32);
    sheet.fill(Qt::transparent);
    QPainter painter(&sheet);
    // Source copies the pixels as they are, transparency included.
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    for (int i = 0; i < n; ++i)
        painter.drawImage(QPoint((i % columns) * size.width(), (i / columns) * size.height()),
                          frames[i].convertToFormat(QImage::Format_ARGB32));
    painter.end();
    return sheet;
}

QJsonObject atlas(int frameCount, const QSize &frameSize, int columns, const QString &imageName, int durationMs,
                  const QString &frameName) {
    if (columns <= 0 || columns > frameCount)
        columns = std::max(1, frameCount);
    const int rows = (frameCount + columns - 1) / columns;
    const int w = frameSize.width(), h = frameSize.height();
    QJsonArray frames;
    for (int i = 0; i < frameCount; ++i)
        frames.append(QJsonObject{
            {"filename", QStringLiteral("%1 %2").arg(frameName).arg(i)},
            {"frame", rect((i % columns) * w, (i / columns) * h, w, h)},
            {"rotated", false},
            {"trimmed", false},
            {"spriteSourceSize", rect(0, 0, w, h)},
            {"sourceSize", QJsonObject{{"w", w}, {"h", h}}},
            {"duration", durationMs},
        });
    return {
        {"frames", frames},
        {"meta", QJsonObject{
                     {"app", "pixgen"},
                     {"image", imageName},
                     {"format", "RGBA8888"},
                     {"size", QJsonObject{{"w", w * columns}, {"h", h * rows}}},
                     {"scale", "1"},
                     {"frameTags", QJsonArray()},
                 }},
    };
}

QList<QImage> slice(const QImage &sheet, int columns, int rows) {
    QList<QImage> out;
    if (sheet.isNull() || columns <= 0 || rows <= 0 || sheet.width() % columns || sheet.height() % rows)
        return out;
    const int w = sheet.width() / columns, h = sheet.height() / rows;
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < columns; ++c)
            out.append(sheet.copy(c * w, r * h, w, h));
    return out;
}

} // namespace Sheet
