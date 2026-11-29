#pragma once

// Taken from limgen (src/catalogue.h, MIT, commit 621d9e4) and extended for
// pixgen: licence classes, video models, LoRAs, files shared with limgen
// and files derived from others (docs/technical.md section 3).

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

// Where model files live: pixgen's own folder, and limgen's, where files
// both apps use (klein 4B, its VAE, the Qwen3-4B encoder) may already be.
struct ModelFolders {
    QString own;    // PIXGEN_MODELS, or $XDG_DATA_HOME/pixgen/models
    QString limgen; // LIMGEN_MODELS, or $XDG_DATA_HOME/limgen/models; read, never written

    static ModelFolders fromEnvironment();
};

// One file: a model's weights, a text encoder, a VAE, a preview decoder or
// a LoRA. A file several models use is listed once.
struct CatalogueFile {
    QString key;     // "qwen3-4b-q8_0"
    QString folder;  // where it lives under the models folder
    QString name;    // file name in that folder
    qint64 bytes = 0;
    QString sha256;
    QString url;     // pinned to the publisher's revision; empty for a derived file
    QString licence; // SPDX id
    QString source;  // the publisher's page
    // Used from limgen's folder when it is there at the right size, so it is
    // not downloaded twice.
    bool shared = false;
    // A file pixgen makes from another one instead of downloading it: the
    // other file's key and the transform ("rename-flux2-lora").
    QString deriveFrom, transform;

    bool isDerived() const { return !deriveFrom.isEmpty(); }
};

// What a game developer may do with what a model or LoRA makes
// (docs/design.md section 9).
enum class LicenceClass {
    Sellable,      // outputs may go into a game that is sold
    Restricted,    // conditions apply, shown in full
    NonCommercial, // not for a game that is sold
};

struct Licence {
    QString id;      // SPDX id or a short name
    LicenceClass type = LicenceClass::Sellable;
    QString summary; // one sentence
    QString url;

    static QString className(LicenceClass type); // "sellable", "restricted", "non-commercial"
    // {"id", "class", "summary", "url"}: as --json output and sidecars give it.
    QJsonObject toJson() const;
};

// One quantisation level of a model. files maps an sd-cli role
// ("diffusion-model", "high-noise-diffusion-model", "llm", "t5xxl", "vae",
// "tae", "model") to a file key.
struct ModelLevel {
    QString id;
    int minFreeMiB = 0;    // the least free video memory it was measured to run with
    int minFreeRamMiB = 0; // the least available system memory it needs; 0 when it does not matter
    QMap<QString, QString> files;
};

struct CatalogueModel {
    enum class Kind { Image, Video };
    QString id, name, publisher;
    Kind kind = Kind::Image;
    bool isDefault = false; // the default of its kind
    // An image model that draws from reference images (poses of a
    // character); only those measured with references say so.
    bool references = false;
    Licence licence;
    int width = 0, height = 0; // the size it draws best
    int steps = 0;
    double cfg = 1.0;
    QString sampler;
    // Video only.
    int frames = 0;
    int highNoiseSteps = 0;
    double highNoiseCfg = 1.0;
    double flowShift = 0;
    QList<ModelLevel> levels;

    static QString kindName(Kind kind); // "image", "video"
};

// A LoRA: one file, or a pair for Wan 2.2 A14B's two experts.
struct CatalogueLora {
    QString id, name, publisher;
    Licence licence;
    QStringList bases;            // the models it was checked on; it is offered only with them
    QMap<QString, QString> files; // "lora" -> key, or "low" and "high" -> keys
    double strength = 1.0;        // the default, measured in P0
    QString trigger;              // words the prompt must hold, if any
    bool isDefault = false;       // used by default with its bases
    QString note;

    QStringList fileKeys() const { return files.values(); }
};

// The models and LoRAs pixgen can run, compiled in from src/models.json.
// Parsing is separate from the disk: load() reads JSON it is given, and
// only the installed-state helpers look at files.
class Catalogue {
public:
    enum class FileState { Missing, WrongSize, Corrupt, Ok };

    // Every role a level may name.
    static const QStringList roles;
    // The transforms a derived file may name.
    static const QStringList transforms;

    static Catalogue load(const QByteArray &json, QString *error);
    // An invalid catalogue, with *error saying why, when it cannot be read.
    static Catalogue builtIn(QString *error = nullptr);
    // The built-in catalogue, or the file PIXGEN_CATALOGUE names: tests use
    // it to run downloads end to end with small files of their own.
    static Catalogue fromEnvironment(QString *error = nullptr);

    bool isValid() const { return !m_models.isEmpty(); }
    QString engine() const { return m_engine; }
    const QList<CatalogueModel> &models() const { return m_models; }
    const QList<CatalogueLora> &loras() const { return m_loras; }
    const CatalogueModel *model(const QString &id) const;
    const CatalogueModel *defaultModel(CatalogueModel::Kind kind) const;
    const CatalogueLora *lora(const QString &id) const;
    // The LoRAs checked on a model.
    QList<const CatalogueLora *> lorasFor(const QString &modelId) const;
    const CatalogueFile *file(const QString &key) const;

    // Where the file is installed: pixgen's own copy when it is there at the
    // right size, else limgen's copy of a shared file that is, otherwise
    // pixgen's own path (which may not exist yet). Sizes only: hashing
    // gigabytes on every lookup would be too slow; `state(..., true)` and
    // `pixgen doctor --verify` check the contents.
    static QString path(const CatalogueFile &file, const ModelFolders &folders);
    // pixgen's own path, where downloads go.
    static QString ownPath(const CatalogueFile &file, const QString &own);
    // Size only unless verify is set, which also checks the SHA-256 (slow:
    // several gigabytes are read).
    static FileState state(const CatalogueFile &file, const ModelFolders &folders, bool verify = false);
    // Files among `keys` that are not installed (Missing, WrongSize, or
    // Corrupt when verifying), in order, without repeats.
    QStringList missingFiles(const QStringList &keys, const ModelFolders &folders, bool verify = false) const;
    // The files of a level, the "tae" preview decoder left out when `skip`
    // names it.
    static QStringList levelFiles(const ModelLevel &level, const QStringList &skip = {});

private:
    QString m_engine;
    QList<CatalogueModel> m_models;
    QList<CatalogueLora> m_loras;
    QHash<QString, CatalogueFile> m_files;
};
