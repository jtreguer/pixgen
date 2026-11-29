#include "pixelimage.h"

#include <QCache>
#include <QImageReader>
#include <QPainter>
#include <QUrl>
#include <cmath>

namespace {

// Library and draft files never change once written, so an image read
// once is good until it is dropped from here. A clip of 33 frames is about
// 20 MB decoded; the cost is counted in kilobytes.
QCache<QString, QImage> &cache() {
    static QCache<QString, QImage> images(256 * 1024);
    return images;
}

QImage load(const QString &path) {
    if (QImage *cached = cache().object(path))
        return *cached;
    QImageReader reader(path);
    QImage image = reader.read();
    if (image.isNull())
        return {};
    image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    cache().insert(path, new QImage(image), qMax<qsizetype>(1, image.sizeInBytes() / 1024));
    return image;
}

} // namespace

PixelImage::PixelImage(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setAntialiasing(false);
}

void PixelImage::setSource(const QString &source) {
    if (source == m_source)
        return;
    m_source = source;
    const QUrl url(source);
    const QString path = url.isLocalFile() ? url.toLocalFile() : source;
    m_image = path.isEmpty() ? QImage() : load(path);
    updateImplicitSize();
    emit sourceChanged();
    emit layoutChanged();
    update();
}

void PixelImage::setRegion(const QRect &region) {
    if (region == m_region)
        return;
    m_region = region;
    updateImplicitSize();
    emit regionChanged();
    emit layoutChanged();
    update();
}

void PixelImage::setMaxZoom(int zoom) {
    if (zoom == m_maxZoom)
        return;
    m_maxZoom = zoom;
    emit maxZoomChanged();
    emit layoutChanged();
    update();
}

void PixelImage::setChecker(bool checker) {
    if (checker == m_checker)
        return;
    m_checker = checker;
    emit checkerChanged();
    update();
}

QRect PixelImage::shown() const {
    if (m_image.isNull())
        return {};
    const QRect all = m_image.rect();
    return m_region.isEmpty() ? all : m_region.intersected(all);
}

void PixelImage::updateImplicitSize() {
    const QRect r = shown();
    setImplicitSize(r.width(), r.height());
}

double PixelImage::fitZoom(const QSizeF &image, const QSizeF &room, int maxZoom) {
    if (image.isEmpty() || room.isEmpty())
        return 0;
    const double fit = std::min(room.width() / image.width(), room.height() / image.height());
    double zoom = fit >= 1 ? std::floor(fit) : fit;
    if (maxZoom > 0)
        zoom = std::min(zoom, double(maxZoom));
    return zoom;
}

double PixelImage::zoom() const { return fitZoom(shown().size(), size(), m_maxZoom); }

void PixelImage::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) {
    QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size())
        emit layoutChanged();
}

void PixelImage::paint(QPainter *painter) {
    const QRect source = shown();
    const double z = zoom();
    if (source.isEmpty() || z <= 0)
        return;
    // Whole pixels on screen too, so every image pixel is the same size.
    const QSizeF drawn(std::round(source.width() * z), std::round(source.height() * z));
    const QRectF target(std::floor((width() - drawn.width()) / 2), std::floor((height() - drawn.height()) / 2),
                        drawn.width(), drawn.height());
    if (m_checker) {
        // Squares of eight screen pixels, whatever the zoom, so the board
        // never looks like part of the sprite.
        const int square = 8;
        painter->save();
        painter->setClipRect(target);
        painter->fillRect(target, QColor("#26262c"));
        for (int y = 0; y < int(target.height()); y += square)
            for (int x = (y / square) % 2 ? square : 0; x < int(target.width()); x += 2 * square)
                painter->fillRect(QRectF(target.x() + x, target.y() + y, square, square), QColor("#1b1b20"));
        painter->restore();
    }
    painter->setRenderHint(QPainter::SmoothPixmapTransform, z < 1);
    painter->drawImage(target, m_image, source);
}
