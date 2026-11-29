#pragma once

// Taken from limgen (src/modelstore.h, MIT, commit 621d9e4) and extended for
// pixgen: files shared with limgen are used from its folder, and derived
// files are made after the downloads (docs/technical.md section 3).

#include <QFile>
#include <QFutureWatcher>
#include <QList>
#include <QObject>
#include <QTimer>
#include <memory>

#include "catalogue.h"

class QNetworkAccessManager;
class QNetworkReply;

// Downloads catalogue files into pixgen's models folder: each to a .part
// file beside its target, resumed with HTTP range requests after an
// interruption or a restart, checked for size and SHA-256, and only then
// renamed into place. Then makes the derived files, checked the same way.
// It never decides to download on its own; its caller starts it after the
// user confirmed (docs/design.md section 5). It never writes into limgen's
// folder.
class ModelStore : public QObject {
    Q_OBJECT

public:
    // What installing a set of files would take.
    struct Plan {
        QList<CatalogueFile> downloads; // not installed yet, in download order
        QList<CatalogueFile> derived;   // made after the downloads, from installed files
        qint64 totalBytes = 0;          // the downloads' full size
        qint64 partBytes = 0;           // already downloaded into .part files
        qint64 derivedBytes = 0;        // what the derived files take on disk
        qint64 availableBytes = -1;     // free space where they go, -1 when unknown
        qint64 downloadBytes() const { return totalBytes - partBytes; }
        bool isEmpty() const { return downloads.isEmpty() && derived.isEmpty(); }
        // Enough room for what is left, plus some headroom.
        bool fitsOnDisk() const;
    };

    static constexpr qint64 headroomBytes = 256ll * 1024 * 1024;

    // `network` is for tests, which point downloads at a local server; by
    // default the store makes its own when a download starts.
    explicit ModelStore(const ModelFolders &folders, QNetworkAccessManager *network = nullptr, QObject *parent = nullptr);
    ~ModelStore() override;

    const ModelFolders &folders() const { return m_folders; }

    // The files among `keys` that are not installed at the right size (or,
    // with `verify`, whose SHA-256 is wrong: slow, every file is read); a
    // derived file brings its source when that is missing too. A file
    // shared with an installed model is not downloaded twice.
    Plan plan(const Catalogue &catalogue, const QStringList &keys, bool verify = false) const;
    // Free space for the nearest existing folder of `directory`.
    static qint64 availableBytes(const QString &directory);

    // Makes a derived file from its installed source, checks it, and renames
    // it into place. Returns an error for the user, or an empty string.
    // Blocking: start() runs it off the event loop.
    static QString derive(const CatalogueFile &file, const Catalogue &catalogue, const ModelFolders &folders);

    void start(const Plan &plan, const Catalogue &catalogue);
    // Stops the download and keeps the .part file, so the next start
    // resumes where this one stopped.
    void cancel();
    bool isRunning() const { return m_running; }

    // How many times a failed request is retried before giving up.
    static constexpr int retries = 3;

signals:
    // Bytes on disk for the downloads so far, out of their total.
    void progress(qint64 done, qint64 total, const QString &file);
    void fileInstalled(const QString &key);
    void finished();
    // `message` is for the user; .part files are kept so a later start resumes.
    void failed(const QString &message);
    void cancelled();

private:
    void next();
    void nextDerived();
    void request();
    void readyRead();
    void replyFinished();
    void verify();
    void verified();
    void derivedDone();
    void stop(const QString &message);
    qint64 doneBytes() const;

    ModelFolders m_folders;
    Catalogue m_catalogue;
    QNetworkAccessManager *m_network;
    std::unique_ptr<QNetworkAccessManager> m_ownNetwork;
    QList<CatalogueFile> m_files;
    QList<CatalogueFile> m_derived;
    int m_index = -1;
    int m_derivedIndex = -1;
    qint64 m_totalBytes = 0;
    qint64 m_installedBytes = 0; // files of this list already finished
    QFile m_part;
    QNetworkReply *m_reply = nullptr;
    bool m_rangeChecked = false;
    // From verify() until verified() runs; the watcher alone says "not
    // running" while its finished signal is still queued.
    bool m_hashing = false;
    bool m_deriving = false;
    int m_attempt = 0;
    bool m_running = false;
    bool m_cancelling = false;
    QTimer m_retryTimer;
    QFutureWatcher<QByteArray> m_hash;
    QFutureWatcher<QString> m_derive;
};
