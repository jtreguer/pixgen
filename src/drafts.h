#pragma once

#include <QLockFile>
#include <QString>
#include <memory>

#include "library.h"

// The window's drafts (docs/technical.md section 3): what its jobs make,
// filed in a library of their own until the user keeps it. Each window has
// a session folder, $XDG_DATA_HOME/pixgen/drafts/<session>/, held by
// <session>.lock while it runs and removed when it closes. Keeping moves a
// draft into the real library after the drafts it rests on.
class Drafts {
public:
    // Makes a new session folder under `root` and holds its lock, after
    // removing the folders no window holds. isValid() says whether it could.
    explicit Drafts(const QString &root = defaultRoot());
    ~Drafts();
    Drafts(const Drafts &) = delete;
    Drafts &operator=(const Drafts &) = delete;

    // $XDG_DATA_HOME/pixgen/drafts.
    static QString defaultRoot();
    QString root() const { return m_root; }
    QString directory() const { return m_library.directory(); }
    bool isValid() const { return m_locked; }
    QString error() const { return m_error; }

    // The drafts, as a library: jobs file into it.
    const Library &library() const { return m_library; }
    Library &library() { return m_library; }
    bool contains(const QString &id) const { return m_library.find(id).isValid(); }

    // The library ids an entry rests on: a sprite's or a cycle's `source`,
    // a sheet's `cells`, and the `references` taken from the library.
    static QStringList dependencies(const QJsonObject &metadata);

    // Moves the draft `id` into `library`, after every draft it rests on,
    // each in turn. An id already in the library is kept already, and is
    // returned as it is there. An entry it rests on that is in neither is
    // an error, and nothing more is moved. Returns the kept entry, or an
    // invalid one with *error set.
    LibraryEntry keep(const QString &id, Library &library, QString *error = nullptr);

    // Removes the session folders under `root` whose lock no running window
    // holds, and their lock files. Returns how many were removed.
    static int removeStale(const QString &root, const QString &except = QString());

private:
    LibraryEntry keepOne(const QString &id, Library &library, QStringList &path, QString *error);

    QString m_root;
    QString m_session;
    Library m_library;
    std::unique_ptr<QLockFile> m_lock;
    bool m_locked = false;
    QString m_error;
};
