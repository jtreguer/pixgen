#include "backend.h"

#include "pixel/palette.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QStandardPaths>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>
#include <cmath>

namespace {

QString paletteRoot() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/pixgen/palettes";
}

QList<QRgb> readPaletteFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return Palette::parse(QString::fromUtf8(file.readAll()));
}

} // namespace

Backend::Backend(const QString &engineProgram, const QString &draftsRoot, QObject *parent)
    : QObject(parent), m_folders(ModelFolders::fromEnvironment()), m_store(m_folders),
      m_drafts(std::make_unique<Drafts>(draftsRoot)) {
    m_engineProgram = engineProgram.isEmpty() ? SdCppEngine::programFor(m_config.engine()) : engineProgram;
    m_catalogue = Catalogue::fromEnvironment(&m_catalogueError);

    connect(&m_probing, &QFutureWatcher<Probe>::finished, this, [this] {
        const Probe probe = m_probing.result();
        m_probe = probe.engine;
        m_gpu = Hardware::matching(probe.gpus, m_probe.gpu().description);
        m_probed = true;
        emit engineChanged();
        emit modelsChanged();
    });

    connect(&m_store, &ModelStore::progress, this, [this](qint64 done, qint64 total, const QString &) {
        m_downloadDone = done;
        m_downloadTotal = total;
        emit downloadChanged();
    });
    auto ended = [this](const QString &message, bool error) {
        m_downloadLock.reset();
        setStatus(message, error);
        emit downloadChanged();
        emit busyChanged();
        emit modelsChanged();
    };
    connect(&m_store, &ModelStore::finished, this, [ended] { ended(tr("The download is complete."), false); });
    connect(&m_store, &ModelStore::failed, this, [ended](const QString &message) { ended(message, true); });
    connect(&m_store, &ModelStore::cancelled, this,
            [ended] { ended(tr("Download paused. Download again to resume where it stopped."), false); });

    // A palette file dropped into the folder shows up in the choice.
    QDir().mkpath(paletteRoot());
    m_paletteWatcher.addPath(paletteRoot());
    connect(&m_paletteWatcher, &QFileSystemWatcher::directoryChanged, this, &Backend::reloadPalettes);

    if (!m_catalogue.isValid())
        setStatus(m_catalogueError, true);
    else if (!m_drafts->isValid())
        setStatus(m_drafts->error(), true);
    m_memory = Hardware::memory();
    reloadCharacters();
    reloadPalettes();
    recheckEngine();
}

Backend::~Backend() {
    // The engine check runs in a worker thread and must end before the
    // objects it reports to.
    m_probing.waitForFinished();
}

void Backend::setStatus(const QString &status, bool error) {
    if (status == m_status && error == m_statusIsError)
        return;
    m_status = status;
    m_statusIsError = error;
    emit statusChanged();
}

void Backend::saveConfig() {
    QString error;
    if (!m_config.save(&error))
        setStatus(error, true);
}

// ------------------------------------------------------------ engine

void Backend::recheckEngine() {
    if (m_probing.isRunning())
        return;
    m_probed = false;
    const QString program = m_engineProgram;
    // Listing the engine's devices starts every GPU backend, which can take
    // seconds on the first run after boot, so it runs off the UI thread.
    m_probing.setFuture(QtConcurrent::run([program] {
        Probe probe;
        probe.engine = SdCppEngine(program).probe();
        probe.gpus = Hardware::detect();
        return probe;
    }));
    emit engineChanged();
}

void Backend::refreshMemory() {
    m_memory = Hardware::memory();
    emit engineChanged();
    emit modelsChanged();
}

QString Backend::gpuText() const {
    if (m_gpu.name.isEmpty())
        return m_probed ? tr("No GPU found") : QString();
    if (m_gpu.totalMiB < 0)
        return m_gpu.name;
    const QLocale locale;
    return tr("%1, %2 of %3 GB free")
        .arg(m_gpu.name, locale.toString(m_gpu.freeMiB / 1024.0, 'f', 1),
             locale.toString(m_gpu.totalMiB / 1024.0, 'f', 1));
}

QString Backend::memoryText() const {
    if (m_memory.availableMiB < 0)
        return {};
    const QLocale locale;
    return tr("RAM %1 of %2 GB available")
        .arg(locale.toString(m_memory.availableMiB / 1024.0, 'f', 1),
             locale.toString(m_memory.totalMiB / 1024.0, 'f', 1));
}

// ------------------------------------------------------------ models

QStringList Backend::setupKeys(const CatalogueModel &model) const {
    // What `pixgen models pull` fetches: the first level and the LoRAs used
    // by default with the model.
    QStringList keys = Catalogue::levelFiles(model.levels.first());
    for (const CatalogueLora *lora : m_catalogue.lorasFor(model.id))
        if (lora->isDefault)
            keys << lora->fileKeys();
    keys.removeDuplicates();
    return keys;
}

QVariantMap Backend::setup(CatalogueModel::Kind kind) const {
    const CatalogueModel *model = m_catalogue.defaultModel(kind);
    if (!model || model->levels.isEmpty())
        return {{"installed", false}, {"model", QString()}};
    // Installed when a level (any) and the default LoRAs are, as a job
    // finds them; the preview decoder is not needed to draw.
    QStringList loraKeys;
    for (const CatalogueLora *lora : m_catalogue.lorasFor(model->id))
        if (lora->isDefault)
            loraKeys << lora->fileKeys();
    bool installed = false;
    for (const ModelLevel &level : model->levels)
        installed = installed ||
                    m_catalogue.missingFiles(Catalogue::levelFiles(level, {"tae"}) + loraKeys, m_folders).isEmpty();

    QVariantList items;
    auto item = [](const QString &title, const Licence &licence) {
        return QVariantMap{{"title", title},
                           {"licence", licence.id},
                           {"cls", Licence::className(licence.type)},
                           {"summary", licence.summary},
                           {"url", licence.url}};
    };
    items << item(tr("%1 by %2").arg(model->name, model->publisher), model->licence);
    for (const CatalogueLora *lora : m_catalogue.lorasFor(model->id))
        if (lora->isDefault)
            items << item(tr("%1 by %2, a LoRA").arg(lora->name, lora->publisher), lora->licence);

    const ModelStore::Plan plan = m_store.plan(m_catalogue, setupKeys(*model));
    const int ramNeeded = model->levels.first().minFreeRamMiB;
    const QLocale locale;
    QString ramText;
    if (ramNeeded > 0)
        ramText = m_memory.availableMiB >= 0
                      ? tr("Needs %1 GB of available memory; %2 GB available now.")
                            .arg(locale.toString(ramNeeded / 1024.0, 'f', 1),
                                 locale.toString(m_memory.availableMiB / 1024.0, 'f', 1))
                      : tr("Needs %1 GB of available memory.").arg(locale.toString(ramNeeded / 1024.0, 'f', 1));
    QString size = tr("%1 to download").arg(sizeText(plan.downloadBytes()));
    if (plan.partBytes > 0)
        size = tr("%1 to download (%2 already downloaded)").arg(sizeText(plan.downloadBytes()), sizeText(plan.partBytes));
    return {{"installed", installed},
            {"model", model->name},
            {"publisher", model->publisher},
            {"items", items},
            {"size", size},
            {"disk", plan.availableBytes >= 0 ? tr("%1 free in %2").arg(sizeText(plan.availableBytes), m_folders.own)
                                              : QString()},
            {"fits", plan.fitsOnDisk()},
            {"ramNeeded", ramNeeded},
            {"ramAvailable", double(m_memory.availableMiB)},
            {"ramText", ramText},
            {"ramEnough", ramNeeded <= 0 || m_memory.availableMiB < 0 || m_memory.availableMiB >= ramNeeded}};
}

bool Backend::previewsInstalled() const {
    const CatalogueModel *model = m_catalogue.defaultModel(CatalogueModel::Kind::Image);
    if (!model)
        return false;
    // The level a job would use, the first whose drawing files are there.
    for (const ModelLevel &level : model->levels)
        if (m_catalogue.missingFiles(Catalogue::levelFiles(level, {"tae"}), m_folders).isEmpty())
            return level.files.contains("tae") &&
                   m_catalogue.missingFiles({level.files.value("tae")}, m_folders).isEmpty();
    return false;
}

QString Backend::downloadText() const {
    return tr("%1 of %2").arg(sizeText(m_downloadDone), sizeText(m_downloadTotal));
}

void Backend::startDownload(const QString &kind) {
    if (downloading())
        return;
    const CatalogueModel *model =
        m_catalogue.defaultModel(kind == "video" ? CatalogueModel::Kind::Video : CatalogueModel::Kind::Image);
    if (!model || model->levels.isEmpty())
        return;
    const ModelStore::Plan plan = m_store.plan(m_catalogue, setupKeys(*model));
    if (plan.isEmpty()) {
        emit modelsChanged();
        return;
    }
    if (!plan.fitsOnDisk()) {
        setStatus(tr("Not enough disk space in %1: the download needs %2, and %3 more to spare.")
                      .arg(m_folders.own, sizeText(plan.downloadBytes() + plan.derivedBytes),
                           sizeText(ModelStore::headroomBytes)),
                  true);
        return;
    }
    // Two downloads into the same .part file would corrupt it, whether the
    // other one is another window or `pixgen models pull`.
    QDir().mkpath(m_folders.own);
    m_downloadLock = std::make_unique<QLockFile>(m_folders.own + "/.download.lock");
    m_downloadLock->setStaleLockTime(0);
    if (!m_downloadLock->tryLock(0)) {
        m_downloadLock.reset();
        setStatus(tr("Another pixgen is downloading into %1; try again when it is done.").arg(m_folders.own), true);
        return;
    }
    m_downloadKind = kind == "video" ? "video" : "image";
    m_downloadDone = plan.partBytes;
    m_downloadTotal = plan.totalBytes;
    setStatus(QString());
    m_store.start(plan, m_catalogue);
    emit downloadChanged();
    emit busyChanged();
}

void Backend::pauseDownload() { m_store.cancel(); }

void Backend::stopAll() {
    emit stopRequested();
    pauseDownload();
}

// ------------------------------------------------------------ the GPU

bool Backend::claimGpu(const QString &who) {
    if (!m_gpuJob.isEmpty() && m_gpuJob != who) {
        setStatus(gpuWaitText(), true);
        return false;
    }
    m_gpuJob = who;
    emit gpuJobChanged();
    emit busyChanged();
    return true;
}

void Backend::releaseGpu(const QString &who) {
    if (m_gpuJob != who)
        return;
    m_gpuJob.clear();
    m_gpuWhat.clear();
    emit gpuJobChanged();
    emit busyChanged();
}

QString Backend::gpuWaitText() const {
    if (m_gpuJob.isEmpty())
        return {};
    return tr("Wait: %1 holds the GPU.").arg(m_gpuWhat.isEmpty() ? tr("another job") : m_gpuWhat);
}

// ------------------------------------------------------------ drafts and library

LibraryEntry Backend::keep(const QString &id) {
    QString error;
    const LibraryEntry kept = m_drafts->keep(id, m_library, &error);
    if (!kept.isValid()) {
        setStatus(error, true);
        return {};
    }
    emit libraryChanged();
    return kept;
}

QString Backend::makeCharacter(const LibraryEntry &sprite, const QString &name) {
    const QString clean = name.simplified();
    QString id = Characters::idFor(clean);
    if (id.isEmpty()) {
        setStatus(tr("No id can be made from the name %1; use letters or digits.").arg(clean), true);
        return {};
    }
    // A second "Knight" becomes knight-2, rather than being refused.
    const QString base = id.left(36);
    for (int n = 2; m_characters.find(id).isValid(); ++n)
        id = QStringLiteral("%1-%2").arg(base).arg(n);
    const LibraryEntry raw = m_library.find(sprite.metadata.value("source").toString());
    if (!raw.isValid()) {
        setStatus(tr("The raw image of sprite %1 is no longer in the library.").arg(sprite.id), true);
        return {};
    }
    QString error;
    const Character character = Character::fromSprite(sprite, raw, id, clean, QString(), &error);
    if (!character.isValid() || !m_characters.add(character, &error)) {
        setStatus(error, true);
        return {};
    }
    reloadCharacters();
    emit libraryChanged();
    setStatus(tr("%1 is a character now, with %n colours.", "", character.palette.size()).arg(character.name));
    return id;
}

void Backend::reloadCharacters() {
    QVariantList list;
    for (const Character &c : m_characters.list()) {
        const LibraryEntry sprite = m_library.find(c.spriteId);
        list << QVariantMap{{"id", c.id},
                            {"name", c.name},
                            {"description", c.description},
                            {"sprite", sprite.isValid() ? url(sprite.image) : QString()},
                            {"spriteId", c.spriteId},
                            {"width", c.size.width()},
                            {"height", c.size.height()},
                            {"colors", Palette::hexNames(c.palette)}};
    }
    m_characterList = list;
    emit charactersChanged();
}

QString Backend::palettesFolder() const { return paletteRoot(); }

void Backend::reloadPalettes() {
    QVariantList list{QVariantMap{{"name", QString()}, {"file", QString()}, {"colors", QStringList()}}};
    const QDir dir(paletteRoot());
    for (const QFileInfo &file : dir.entryInfoList({"*.gpl", "*.hex", "*.txt"}, QDir::Files, QDir::Name)) {
        const QList<QRgb> colors = readPaletteFile(file.filePath());
        if (!colors.isEmpty())
            list << QVariantMap{{"name", file.completeBaseName()},
                                {"file", file.fileName()},
                                {"colors", Palette::hexNames(colors)}};
    }
    m_paletteList = list;
    emit palettesChanged();
}

QList<QRgb> Backend::paletteColors(int index) const {
    if (index <= 0 || index >= m_paletteList.size())
        return {};
    return Palette::parse(m_paletteList.at(index).toMap().value("colors").toStringList().join(','));
}

QString Backend::paletteFile(int index) const {
    if (index <= 0 || index >= m_paletteList.size())
        return {};
    return paletteRoot() + "/" + m_paletteList.at(index).toMap().value("file").toString();
}

// ------------------------------------------------------------ text

QString Backend::durationText(double seconds) {
    const int total = qMax(1, int(std::lround(seconds)));
    const QLocale locale;
    if (total < 60)
        return tr("%1 s").arg(locale.toString(total));
    return tr("%1 min %2 s").arg(locale.toString(total / 60), locale.toString(total % 60));
}

QString Backend::sizeText(qint64 bytes) { return QLocale().formattedDataSize(bytes, 1, QLocale::DataSizeSIFormat); }

QString Backend::url(const QString &path) { return path.isEmpty() ? QString() : QUrl::fromLocalFile(path).toString(); }
