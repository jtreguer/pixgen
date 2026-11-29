#pragma once

// Taken from limgen (src/library.h, MIT, commit 621d9e4) and reworked for
// pixgen's kinds of entry (docs/technical.md sections 3 and 8).

#include <QDateTime>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QString>

struct LibraryEntry {
    QString id;
    QString image;   // the PNG
    QString sidecar; // the JSON beside it
    QJsonObject metadata;
    bool isValid() const { return !id.isEmpty(); }
    QString kind() const { return metadata.value("kind").toString(); }
};

// Every raw image and sprite pixgen made, with its metadata:
// <library>/<yyyy-mm>/<id>.png and <id>.json. Entries are written beside
// their target and renamed into place, an existing entry is never
// overwritten, and nothing here changes an entry once it is written.
class Library {
public:
    // The kinds of entry: "raw" (what the model drew, unchanged), "sprite"
    // (a raw image finished), "sheet" (sprites in a grid), "clip" (a video
    // model's frames, unchanged, in a grid) and "cycle" (frames of a clip
    // finished into one loop).
    static const QStringList kinds;

    explicit Library(const QString &directory = defaultDirectory());

    // $XDG_DATA_HOME/pixgen/library.
    static QString defaultDirectory();
    QString directory() const { return m_directory; }

    // "2026-11-29-a3f9c1": the UTC date, then six random hex digits.
    static bool isValidId(const QString &id);
    QString newId(const QDateTime &created) const;

    // Copies a PNG file into the library, bytes unchanged: a raw image.
    // `metadata` is the sidecar without id, kind and created, which are
    // filled in here. Returns an invalid entry and sets *error on failure.
    LibraryEntry addFile(const QString &kind, const QString &png, QJsonObject metadata,
                         const QDateTime &created = QDateTime::currentDateTimeUtc(), QString *error = nullptr);
    // Saves an image into the library as a PNG: a sprite.
    LibraryEntry addImage(const QString &kind, const QImage &image, QJsonObject metadata,
                          const QDateTime &created = QDateTime::currentDateTimeUtc(), QString *error = nullptr);

    // Moves the entry `id` of another library (the window's drafts) into
    // this one: its image, then its sidecar, renamed with the id unchanged,
    // so nothing is written anew and the entry stays as it was made. An id
    // already here is refused. Returns the entry in its new place, or an
    // invalid one with *error set.
    LibraryEntry take(const Library &from, const QString &id, QString *error = nullptr);

    LibraryEntry find(const QString &id) const;
    // Every entry, newest first. An image without its sidecar (a crash
    // between the two writes) is left out.
    QList<LibraryEntry> list() const;

private:
    LibraryEntry add(const QString &kind, const QString &png, const QImage &image, QJsonObject metadata,
                     const QDateTime &created, QString *error);

    QString m_directory;
};
