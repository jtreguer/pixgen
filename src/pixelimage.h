#pragma once

#include <QImage>
#include <QQuickPaintedItem>
#include <QRect>
#include <QString>

// A pixel image in the window (docs/design.md section 8): a PNG, or one
// rectangle of it (a frame of a cycle or a clip), drawn at the largest
// whole zoom that fits, with nearest neighbour, on a checkerboard so
// transparency shows. An image larger than its place is drawn smaller and
// smoothed: a raw image of 512 pixels in a small tile.
class PixelImage : public QQuickPaintedItem {
    Q_OBJECT
    // A file path or a file:// URL.
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    // In the image's pixels; empty for all of it.
    Q_PROPERTY(QRect region READ region WRITE setRegion NOTIFY regionChanged)
    // The largest zoom used; 0 for no limit.
    Q_PROPERTY(int maxZoom READ maxZoom WRITE setMaxZoom NOTIFY maxZoomChanged)
    Q_PROPERTY(bool checker READ checker WRITE setChecker NOTIFY checkerChanged)
    // The zoom drawn at, and whether the image could be read.
    Q_PROPERTY(double zoom READ zoom NOTIFY layoutChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY sourceChanged)
    // The size of what is shown, in the image's pixels.
    Q_PROPERTY(QSize imageSize READ imageSize NOTIFY layoutChanged)

public:
    explicit PixelImage(QQuickItem *parent = nullptr);

    QString source() const { return m_source; }
    void setSource(const QString &source);
    QRect region() const { return m_region; }
    void setRegion(const QRect &region);
    int maxZoom() const { return m_maxZoom; }
    void setMaxZoom(int zoom);
    bool checker() const { return m_checker; }
    void setChecker(bool checker);
    double zoom() const;
    bool ready() const { return !m_image.isNull(); }
    QSize imageSize() const { return shown().size(); }

    // The zoom for an image of `image` pixels in `room`: the largest whole
    // number that fits, at most `maxZoom` when it is above 0, or the
    // fraction that fits when even 1 does not. Pure, for the tests.
    static double fitZoom(const QSizeF &image, const QSizeF &room, int maxZoom = 0);

    void paint(QPainter *painter) override;

signals:
    void sourceChanged();
    void regionChanged();
    void maxZoomChanged();
    void checkerChanged();
    void layoutChanged();

protected:
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;

private:
    QRect shown() const;
    void updateImplicitSize();

    QString m_source;
    QImage m_image;
    QRect m_region;
    int m_maxZoom = 0;
    bool m_checker = true;
};
