#include "pose.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Pose {

namespace {

QString viewOf(const QString &direction) {
    if (direction == "front")
        return "front view, facing the viewer";
    if (direction == "back")
        return "back view, facing away from the viewer";
    return "side view, facing " + direction;
}

} // namespace

QStringList directions() { return {"front", "back", "left", "right"}; }

QStringList poses() { return {"stand", "walk", "walk-b", "arms-raised", "jump", "lying"}; }

Spec spec(const QString &direction, const QString &pose) {
    if (!directions().contains(direction))
        return {};
    const bool side = direction == "left" || direction == "right";
    Spec out{direction, pose, {}, viewOf(direction), {}};
    if (pose == "stand") {
        out.templateName = direction + "-stand";
        out.action = "standing still";
    } else if (pose == "walk" || pose == "walk-b") {
        // The model draws a stride for any side walk pose (P4), so both side
        // frames come from the stride; front and back lift one foot or the
        // other.
        if (side) {
            out.templateName = direction + "-walk";
            out.action = "walking, mid-stride with the legs wide apart";
        } else {
            out.templateName = direction + (pose == "walk" ? "-walk-a" : "-walk-b");
            out.action = direction == "front" ? "walking towards the viewer, one foot lifted"
                                              : "walking away from the viewer, one foot lifted";
        }
    } else if (pose == "arms-raised" && direction == "front") {
        out.templateName = "arms-raised";
        out.action = "both arms raised above the head";
    } else if (pose == "jump" && side) {
        out.templateName = "jump-" + direction;
        out.action = "jumping, both feet off the ground";
    } else if (pose == "lying") {
        // One figure on the floor serves every direction; the view words say
        // it is seen from the side, as measured.
        out.templateName = "lying";
        out.view = "seen from the side";
        out.action = "lying on the floor, knocked out";
    }
    return out.templateName.isEmpty() ? Spec{} : out;
}

QStringList directionsFor(const QString &pose) {
    QStringList out;
    for (const QString &direction : directions())
        if (spec(direction, pose).isValid())
            out << direction;
    return out;
}

QStringList templateNames() {
    QStringList names;
    for (const QString &direction : directions())
        for (const QString &pose : poses()) {
            const QString name = spec(direction, pose).templateName;
            if (!name.isEmpty() && !names.contains(name))
                names << name;
        }
    return names;
}

QString templatePath(const QString &name) { return ":/templates/" + name + ".png"; }

QList<Cell> walkSheet() {
    QList<Cell> cells;
    const QStringList extras = {"arms-raised", "jump", "jump", "lying"};
    const QStringList rows = {"front", "left", "right", "back"};
    for (int r = 0; r < rows.size(); ++r) {
        const QString &d = rows[r];
        cells << Cell{d + "-walk-1", d, "walk"} << Cell{d + "-stand", d, "stand"} << Cell{d + "-walk-2", d, "walk-b"}
              << Cell{extras[r] == "jump" ? "jump-" + d : extras[r], d, extras[r]};
    }
    return cells;
}

double distance(const QImage &reference, const QImage &candidate) {
    if (reference.isNull() || candidate.isNull())
        return 1;
    const QImage a = reference.convertToFormat(QImage::Format_RGB32);
    const QImage b = (candidate.size() == reference.size() ? candidate
                                                           : candidate.scaled(reference.size(), Qt::IgnoreAspectRatio,
                                                                              Qt::FastTransformation))
                         .convertToFormat(QImage::Format_RGB32);
    double sum = 0;
    for (int y = 0; y < a.height(); ++y) {
        const QRgb *p = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const QRgb *q = reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            const double dr = qRed(p[x]) - qRed(q[x]), dg = qGreen(p[x]) - qGreen(q[x]), db = qBlue(p[x]) - qBlue(q[x]);
            sum += dr * dr + dg * dg + db * db;
        }
    }
    return std::sqrt(sum / (3.0 * a.width() * a.height())) / 255.0;
}

QList<bool> nearCopies(const QList<double> &distances) {
    QList<bool> out(distances.size(), false);
    QList<double> sorted;
    for (double d : distances)
        if (d >= 0)
            sorted << d;
    if (sorted.size() < 3)
        return out;
    std::sort(sorted.begin(), sorted.end());
    const int n = int(sorted.size());
    const double median = n % 2 ? sorted[n / 2] : (sorted[n / 2 - 1] + sorted[n / 2]) / 2;
    for (int i = 0; i < distances.size(); ++i)
        out[i] = distances[i] >= 0 && distances[i] < median / 2;
    return out;
}

QList<int> ranked(const QList<double> &distances) {
    QList<int> order(distances.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return distances[a] > distances[b]; });
    return order;
}

} // namespace Pose
