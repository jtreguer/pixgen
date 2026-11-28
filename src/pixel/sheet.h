#pragma once

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QString>

// Sprite sheets: frames side by side in one image, with a JSON atlas saying
// where each frame is, and the other way round. Pure: no I/O.
namespace Sheet {

// Frames in rows of `columns` (0: all in one row), left to right, top to
// bottom. Every frame takes the size of the first; a frame of another size
// is drawn at the top left of its cell.
QImage pack(const QList<QImage> &frames, int columns = 0);

// The atlas of a packed sheet in the JSON layout Aseprite exports ("frames"
// as an array, "meta" with the image name and size), which Godot, Unity and
// Phaser importers read. `durationMs` is each frame's time on screen.
QJsonObject atlas(int frameCount, const QSize &frameSize, int columns, const QString &imageName, int durationMs,
                  const QString &frameName = QStringLiteral("frame"));

// Cuts a sheet into `columns` x `rows` equal frames, row by row. The sheet
// must divide evenly; otherwise the list is empty.
QList<QImage> slice(const QImage &sheet, int columns, int rows);

} // namespace Sheet
