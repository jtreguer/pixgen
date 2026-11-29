// Taken from limgen (src/library.cpp, MIT, commit 621d9e4) and reworked for
// pixgen's kinds of entry.

#include "library.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Library", text); }

QString monthOf(const QString &id) { return id.left(7); }

// Writes to `target` through a .part file beside it. rename() refuses an
// existing target, so nothing is ever overwritten.
bool placeFile(const QString &part, const QString &target) {
    if (!QFile::rename(part, target)) {
        QFile::remove(part);
        return false;
    }
    return true;
}

bool copyInto(const QString &file, const QString &target) {
    const QString part = target + ".part";
    QFile::remove(part);
    return QFile::copy(file, part) && placeFile(part, target);
}

bool saveInto(const QImage &image, const QString &target) {
    const QString part = target + ".part";
    QFile::remove(part);
    return image.save(part, "PNG") && placeFile(part, target);
}

bool writeSidecar(const QString &path, const QJsonObject &metadata) {
    QSaveFile sidecar(path);
    return sidecar.open(QIODevice::WriteOnly) && sidecar.write(QJsonDocument(metadata).toJson()) >= 0 &&
           sidecar.commit();
}

} // namespace

const QStringList Library::kinds = {"raw", "sprite", "sheet", "clip", "cycle"};

Library::Library(const QString &directory) : m_directory(directory) {}

QString Library::defaultDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/pixgen/library";
}

bool Library::isValidId(const QString &id) {
    static const QRegularExpression valid(QRegularExpression::anchoredPattern("\\d{4}-\\d{2}-\\d{2}-[0-9a-f]{6}"));
    return valid.match(id).hasMatch();
}

QString Library::newId(const QDateTime &created) const {
    const QString date = created.toUTC().toString("yyyy-MM-dd");
    for (;;) {
        const QString id =
            QString("%1-%2").arg(date).arg(QRandomGenerator::global()->bounded(0x1000000), 6, 16, QChar('0'));
        const QString base = m_directory + "/" + monthOf(id) + "/" + id;
        bool taken = false;
        for (const char *suffix : {".png", ".json", ".png.part"})
            taken = taken || QFileInfo::exists(base + suffix);
        if (!taken)
            return id;
    }
}

LibraryEntry Library::addFile(const QString &kind, const QString &png, QJsonObject metadata, const QDateTime &created,
                              QString *error) {
    return add(kind, png, {}, metadata, created, error);
}

LibraryEntry Library::addImage(const QString &kind, const QImage &image, QJsonObject metadata,
                               const QDateTime &created, QString *error) {
    return add(kind, {}, image, metadata, created, error);
}

LibraryEntry Library::add(const QString &kind, const QString &png, const QImage &image, QJsonObject metadata,
                          const QDateTime &created, QString *error) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return LibraryEntry{};
    };
    if (!kinds.contains(kind))
        return fail(tr("Unknown kind of library entry: %1").arg(kind));
    const QString id = newId(created);
    const QString folder = m_directory + "/" + monthOf(id);
    if (!QDir().mkpath(folder))
        return fail(tr("Cannot create %1").arg(folder));
    metadata.insert("id", id);
    metadata.insert("kind", kind);
    metadata.insert("created", created.toUTC().toString(Qt::ISODate));
    LibraryEntry entry{id, folder + "/" + id + ".png", folder + "/" + id + ".json", metadata};
    const bool placed = png.isEmpty() ? saveInto(image, entry.image) : copyInto(png, entry.image);
    if (!placed)
        return fail(png.isEmpty() ? tr("Cannot write %1").arg(entry.image)
                                  : tr("Cannot copy %1 into the library").arg(png));
    if (!writeSidecar(entry.sidecar, entry.metadata)) {
        QFile::remove(entry.image);
        return fail(tr("Cannot write %1").arg(entry.sidecar));
    }
    return entry;
}

namespace {

// Renames when both folders are on one file system. Otherwise copies beside
// the target and renames the copy into place, then removes the original:
// QFile::rename would fall back to copying straight into the target, which
// a crash could leave half written.
bool moveFile(const QString &file, const QString &target) {
    const QByteArray from = QFile::encodeName(file), to = QFile::encodeName(target);
    // RENAME_NOREPLACE refuses a target that exists, with no gap between a
    // check and the rename; a file system without it gets that check.
    int renamed = renameat2(AT_FDCWD, from.constData(), AT_FDCWD, to.constData(), RENAME_NOREPLACE);
    if (renamed != 0 && errno == EINVAL) {
        if (QFileInfo::exists(target))
            return false;
        renamed = std::rename(from.constData(), to.constData());
    }
    if (renamed == 0)
        return true;
    // Only another file system is a reason to copy; anything else (no
    // permission, a target already there) is a failure.
    if (errno != EXDEV)
        return false;
    if (!copyInto(file, target))
        return false;
    if (!QFile::remove(file)) {
        QFile::remove(target);
        return false;
    }
    return true;
}

} // namespace

LibraryEntry Library::take(const Library &from, const QString &id, QString *error) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return LibraryEntry{};
    };
    const LibraryEntry entry = from.find(id);
    if (!entry.isValid())
        return fail(tr("No entry %1 in %2").arg(id, from.directory()));
    if (find(id).isValid() || QFileInfo::exists(m_directory + "/" + monthOf(id) + "/" + id + ".png"))
        return fail(tr("The library already has an entry %1").arg(id));
    const QString folder = m_directory + "/" + monthOf(id);
    if (!QDir().mkpath(folder))
        return fail(tr("Cannot create %1").arg(folder));
    LibraryEntry moved{id, folder + "/" + id + ".png", folder + "/" + id + ".json", entry.metadata};
    // The image first: an image without its sidecar is not listed, so a
    // failure between the two leaves nothing half there.
    if (!moveFile(entry.image, moved.image))
        return fail(tr("Cannot move %1 into the library").arg(entry.image));
    if (!moveFile(entry.sidecar, moved.sidecar)) {
        moveFile(moved.image, entry.image);
        return fail(tr("Cannot move %1 into the library").arg(entry.sidecar));
    }
    return moved;
}

LibraryEntry Library::find(const QString &id) const {
    if (!isValidId(id))
        return {};
    const QString folder = m_directory + "/" + monthOf(id);
    LibraryEntry entry{id, folder + "/" + id + ".png", folder + "/" + id + ".json", {}};
    QFile sidecar(entry.sidecar);
    if (!QFileInfo::exists(entry.image) || !sidecar.open(QIODevice::ReadOnly))
        return {};
    entry.metadata = QJsonDocument::fromJson(sidecar.readAll()).object();
    return entry.metadata.value("id").toString() == id ? entry : LibraryEntry{};
}

QList<LibraryEntry> Library::list() const {
    static const QRegularExpression month(QRegularExpression::anchoredPattern("\\d{4}-\\d{2}"));
    QList<LibraryEntry> entries;
    const QDir root(m_directory);
    for (const QString &folder : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (!month.match(folder).hasMatch())
            continue;
        for (const QFileInfo &sidecar : QDir(root.filePath(folder)).entryInfoList({"*.json"}, QDir::Files)) {
            const LibraryEntry entry = find(sidecar.completeBaseName());
            if (entry.isValid())
                entries << entry;
        }
    }
    // Ids start with the date, so they sort by day; the time breaks ties.
    std::sort(entries.begin(), entries.end(), [](const LibraryEntry &a, const LibraryEntry &b) {
        const QString first = a.metadata.value("created").toString(), second = b.metadata.value("created").toString();
        return first != second ? first > second : a.id > b.id;
    });
    return entries;
}
