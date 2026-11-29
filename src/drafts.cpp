#include "drafts.h"

#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QStandardPaths>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Drafts", text); }

// Only a window that is gone may lose its lock. A stale time of 0 turns off
// QLockFile's test by age, so a lock is taken over only when the process
// that wrote it is no longer running.
std::unique_ptr<QLockFile> lockFor(const QString &path) {
    auto lock = std::make_unique<QLockFile>(path);
    lock->setStaleLockTime(0);
    return lock;
}

} // namespace

Drafts::Drafts(const QString &root) : m_root(root) {
    m_session = QStringLiteral("%1-%2")
                    .arg(QCoreApplication::applicationPid())
                    .arg(QRandomGenerator::global()->bounded(0x1000000), 6, 16, QChar('0'));
    m_library = Library(m_root + "/" + m_session);
    if (!QDir().mkpath(m_root)) {
        m_error = tr("Cannot create %1").arg(m_root);
        return;
    }
    m_lock = lockFor(m_root + "/" + m_session + ".lock");
    if (!m_lock->tryLock(0)) {
        m_error = tr("Cannot lock %1").arg(m_root + "/" + m_session + ".lock");
        return;
    }
    m_locked = true;
    removeStale(m_root, m_session);
    if (!QDir().mkpath(m_library.directory())) {
        m_error = tr("Cannot create %1").arg(m_library.directory());
        m_locked = false;
        m_lock->unlock();
    }
}

Drafts::~Drafts() {
    if (!m_locked)
        return;
    // What was not kept goes with the window that made it.
    QDir(m_library.directory()).removeRecursively();
    m_lock->unlock();
}

QString Drafts::defaultRoot() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/pixgen/drafts";
}

int Drafts::removeStale(const QString &root, const QString &except) {
    int removed = 0;
    const QDir dir(root);
    for (const QString &name : dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (name == except)
            continue;
        const auto lock = lockFor(dir.filePath(name + ".lock"));
        // A folder whose lock is held belongs to a running window.
        if (!lock->tryLock(0))
            continue;
        if (QDir(dir.filePath(name)).removeRecursively())
            ++removed;
        lock->unlock();
    }
    return removed;
}

QStringList Drafts::dependencies(const QJsonObject &metadata) {
    QStringList ids;
    auto add = [&ids](const QString &id) {
        if (Library::isValidId(id) && !ids.contains(id))
            ids << id;
    };
    add(metadata.value("source").toString());
    for (const QJsonValue &cell : metadata.value("cells").toArray())
        add(cell.toObject().value("sprite").toString());
    for (const QJsonValue &reference : metadata.value("references").toArray())
        add(reference.toObject().value("library").toString());
    return ids;
}

LibraryEntry Drafts::keep(const QString &id, Library &library, QString *error) {
    QStringList path;
    return keepOne(id, library, path, error);
}

LibraryEntry Drafts::keepOne(const QString &id, Library &library, QStringList &path, QString *error) {
    const LibraryEntry kept = library.find(id);
    if (kept.isValid())
        return kept;
    const LibraryEntry draft = m_library.find(id);
    if (!draft.isValid()) {
        if (error)
            *error = path.isEmpty() ? tr("No draft %1").arg(id)
                                    : tr("%1 rests on %2, which is neither a draft nor in the library.")
                                          .arg(path.last(), id);
        return {};
    }
    // Sidecars only point back at older entries, but a damaged one must
    // not send this round in circles.
    if (path.contains(id)) {
        if (error)
            *error = tr("%1 rests on itself.").arg(id);
        return {};
    }
    path << id;
    for (const QString &dependency : dependencies(draft.metadata))
        if (!keepOne(dependency, library, path, error).isValid())
            return {};
    path.removeLast();
    return library.take(m_library, id, error);
}
