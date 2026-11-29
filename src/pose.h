#pragma once

#include <QImage>
#include <QList>
#include <QString>
#include <QStringList>

// The poses pixgen draws a character in (docs/technical.md section 3):
// directions, poses, the template and the words for each, the walk sheet's
// layout, and how candidates are ranked against the reference. Pure: the
// templates are named here and read by the caller.
namespace Pose {

// "front", "back", "left", "right".
QStringList directions();
// "stand", "walk", "walk-b", "arms-raised", "jump", "lying".
QStringList poses();

// What a direction and a pose come to: the built-in template and the words
// P4 measured (docs/models.md section 5).
struct Spec {
    QString direction, pose;
    QString templateName; // "back-walk-a": src/templates/<name>.png
    QString view;         // "back view, facing away from the viewer"
    QString action;       // "walking away from the viewer, one foot lifted"
    bool isValid() const { return !templateName.isEmpty(); }
};

// The spec of a pose in a direction; invalid when there is no template for
// it (arms raised from the side, a jump from the front or back).
Spec spec(const QString &direction, const QString &pose);
// The directions a pose has a template for.
QStringList directionsFor(const QString &pose);
// Every built-in template's name.
QStringList templateNames();
// The resource path of a built-in template: ":/templates/<name>.png".
QString templatePath(const QString &name);

// One cell of the walk sheet: its name in the atlas and what to draw.
struct Cell {
    QString name; // "front-walk-1"
    QString direction, pose;
};
// The 4x4 walk sheet, row by row: front, left, right, back; in each, a
// walk frame, standing, the other walk frame, then arms raised (front), a
// jump (left, right) or lying (back), as in the svntax sheets.
QList<Cell> walkSheet();
constexpr int sheetColumns = 4, sheetRows = 4;

// How far a candidate's raw image is from the reference's: the RMSE over
// red, green and blue, from 0 (the same) to 1. A candidate of another size
// is compared scaled to the reference's.
double distance(const QImage &reference, const QImage &candidate);
// Which candidates of one run are near-copies of the reference: those under
// half the run's median distance, in a run of three or more. A negative
// distance (no image to measure) is left out and never a near-copy. A clear copy
// stands out within its run, while no fixed threshold separates a weak copy
// from a back view of a symmetric figure (P4).
QList<bool> nearCopies(const QList<double> &distances);
// The candidates in ranked order: furthest from the reference first, ties
// in their own order, so near-copies come last, and negative distances
// after them.
QList<int> ranked(const QList<double> &distances);

} // namespace Pose
