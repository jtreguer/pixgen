#include "catalogue.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>

const QStringList Catalogue::roles{"diffusion-model", "high-noise-diffusion-model", "llm", "t5xxl", "vae", "tae", "model"};
const QStringList Catalogue::transforms{"rename-flux2-lora"};

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Catalogue", text); }

// Folder and file names become paths under the models folder, so they
// must be single, plain path components.
bool isPlainName(const QString &name) {
    static const QRegularExpression valid(QRegularExpression::anchoredPattern("[A-Za-z0-9][A-Za-z0-9._-]*"));
    return valid.match(name).hasMatch() && !name.contains("..");
}

bool readLicence(const QJsonObject &o, Licence *licence) {
    licence->id = o.value("id").toString();
    licence->summary = o.value("summary").toString();
    licence->url = o.value("url").toString();
    const QString type = o.value("class").toString();
    if (type == "sellable")
        licence->type = LicenceClass::Sellable;
    else if (type == "restricted")
        licence->type = LicenceClass::Restricted;
    else if (type == "non-commercial")
        licence->type = LicenceClass::NonCommercial;
    else
        return false;
    return !licence->id.isEmpty() && !licence->summary.isEmpty();
}

} // namespace

ModelFolders ModelFolders::fromEnvironment() {
    const QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    ModelFolders folders;
    folders.own = qEnvironmentVariable("PIXGEN_MODELS");
    if (folders.own.isEmpty())
        folders.own = data + "/pixgen/models";
    folders.limgen = qEnvironmentVariable("LIMGEN_MODELS");
    if (folders.limgen.isEmpty())
        folders.limgen = data + "/limgen/models";
    return folders;
}

QJsonObject Licence::toJson() const {
    return {{"id", id}, {"class", className(type)}, {"summary", summary}, {"url", url}};
}

QString Licence::className(LicenceClass type) {
    switch (type) {
    case LicenceClass::Sellable: return "sellable";
    case LicenceClass::Restricted: return "restricted";
    case LicenceClass::NonCommercial: return "non-commercial";
    }
    return {};
}

QString CatalogueModel::kindName(Kind kind) { return kind == Kind::Video ? "video" : "image"; }

Catalogue Catalogue::load(const QByteArray &json, QString *error) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return Catalogue{};
    };
    QJsonParseError parseError;
    const QJsonObject root = QJsonDocument::fromJson(json, &parseError).object();
    if (parseError.error != QJsonParseError::NoError)
        return fail(tr("The model catalogue is not valid JSON: %1").arg(parseError.errorString()));

    Catalogue catalogue;
    catalogue.m_engine = root.value("engine").toString();

    const QJsonObject files = root.value("files").toObject();
    for (auto it = files.begin(); it != files.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        CatalogueFile file;
        file.key = it.key();
        file.folder = o.value("folder").toString();
        file.name = o.value("name").toString();
        file.bytes = o.value("bytes").toInteger();
        file.sha256 = o.value("sha256").toString();
        file.url = o.value("url").toString();
        file.licence = o.value("licence").toString();
        file.source = o.value("source").toString();
        file.shared = o.value("shared").toBool();
        const QJsonObject derive = o.value("derive").toObject();
        file.deriveFrom = derive.value("from").toString();
        file.transform = derive.value("transform").toString();
        static const QRegularExpression hex(QRegularExpression::anchoredPattern("[0-9a-f]{64}"));
        const bool fetched = file.url.startsWith("https://") && !file.isDerived();
        const bool derived = file.url.isEmpty() && file.isDerived() && transforms.contains(file.transform);
        if (!isPlainName(file.folder) || !isPlainName(file.name) || file.bytes <= 0 || !hex.match(file.sha256).hasMatch() ||
            file.licence.isEmpty() || !(fetched || derived))
            return fail(tr("Catalogue file %1 is incomplete").arg(it.key()));
        catalogue.m_files.insert(file.key, file);
    }
    for (const CatalogueFile &file : std::as_const(catalogue.m_files)) {
        // A derived file is made from a downloaded one, not from another
        // derived file, so making it never needs more than one step.
        const CatalogueFile *from = catalogue.file(file.deriveFrom);
        if (file.isDerived() && (!from || from->isDerived()))
            return fail(tr("Catalogue file %1 is derived from an unknown or derived file").arg(file.key));
    }

    QSet<int> defaults;
    for (const QJsonValue &value : root.value("models").toArray()) {
        const QJsonObject o = value.toObject();
        CatalogueModel model;
        model.id = o.value("id").toString();
        model.name = o.value("name").toString();
        model.publisher = o.value("publisher").toString();
        const QString kind = o.value("kind").toString("image");
        model.kind = kind == "video" ? CatalogueModel::Kind::Video : CatalogueModel::Kind::Image;
        model.isDefault = o.value("default").toBool();
        model.references = o.value("references").toBool();
        const QJsonArray native = o.value("native").toArray();
        model.width = native.at(0).toInt();
        model.height = native.at(1).toInt();
        model.steps = o.value("steps").toInt();
        model.cfg = o.value("cfg").toDouble(1.0);
        model.sampler = o.value("sampler").toString();
        model.frames = o.value("frames").toInt();
        model.highNoiseSteps = o.value("highNoiseSteps").toInt();
        model.highNoiseCfg = o.value("highNoiseCfg").toDouble(1.0);
        model.flowShift = o.value("flowShift").toDouble();
        if (model.id.isEmpty() || catalogue.model(model.id) || (kind != "image" && kind != "video") ||
            !readLicence(o.value("licence").toObject(), &model.licence) || model.width <= 0 || model.height <= 0 ||
            model.steps <= 0 ||
            // Wan works on groups of four frames after the first.
            (model.kind == CatalogueModel::Kind::Video && (model.frames <= 0 || model.frames % 4 != 1)))
            return fail(tr("Catalogue model %1 is incomplete or listed twice").arg(model.id));

        for (const QJsonValue &levelValue : o.value("levels").toArray()) {
            const QJsonObject l = levelValue.toObject();
            ModelLevel level{l.value("id").toString(), l.value("minFreeMiB").toInt(), l.value("minFreeRamMiB").toInt(), {}};
            const QJsonObject levelFiles = l.value("files").toObject();
            for (auto it = levelFiles.begin(); it != levelFiles.end(); ++it) {
                if (!roles.contains(it.key()) || !catalogue.m_files.contains(it.value().toString()))
                    return fail(tr("Catalogue model %1 names an unknown role or file: %2").arg(model.id, it.key()));
                level.files.insert(it.key(), it.value().toString());
            }
            // A model is either one file (-m) or a diffusion model with its
            // VAE beside it; a two-expert video model also has its
            // high-noise expert.
            const bool whole = level.files.contains("model");
            const bool split = level.files.contains("diffusion-model") && level.files.contains("vae");
            const bool experts = level.files.contains("high-noise-diffusion-model") == (model.highNoiseSteps > 0);
            // A split model needs its text encoder: an LLM for an image
            // model, umt5-xxl for Wan.
            const bool encoder = whole || level.files.contains(model.kind == CatalogueModel::Kind::Video ? "t5xxl" : "llm");
            if (level.id.isEmpty() || whole == split || !experts || !encoder || level.minFreeMiB <= 0 || level.minFreeRamMiB < 0)
                return fail(tr("Catalogue model %1 has an incomplete level %2").arg(model.id, level.id));
            model.levels << level;
        }
        if (model.levels.isEmpty())
            return fail(tr("Catalogue model %1 has no level").arg(model.id));
        if (model.isDefault) {
            if (defaults.contains(int(model.kind)))
                return fail(tr("The model catalogue has two default %1 models").arg(kind));
            defaults.insert(int(model.kind));
        }
        catalogue.m_models << model;
    }
    if (catalogue.m_models.isEmpty() || !defaults.contains(int(CatalogueModel::Kind::Image)))
        return fail(tr("The model catalogue must list models and one default image model"));

    for (const QJsonValue &value : root.value("loras").toArray()) {
        const QJsonObject o = value.toObject();
        CatalogueLora lora;
        lora.id = o.value("id").toString();
        lora.name = o.value("name").toString();
        lora.publisher = o.value("publisher").toString();
        lora.strength = o.value("strength").toDouble(1.0);
        lora.trigger = o.value("trigger").toString();
        lora.isDefault = o.value("default").toBool();
        lora.note = o.value("note").toString();
        for (const QJsonValue &base : o.value("bases").toArray())
            lora.bases << base.toString();
        const QJsonObject loraFiles = o.value("files").toObject();
        for (auto it = loraFiles.begin(); it != loraFiles.end(); ++it)
            lora.files.insert(it.key(), it.value().toString());
        const bool one = lora.files.keys() == QStringList{"lora"};
        const bool pair = lora.files.keys() == QStringList{"high", "low"};
        bool known = !lora.files.isEmpty();
        // The engine finds a LoRA by name in one folder, as NAME.safetensors.
        for (const QString &key : lora.files) {
            const CatalogueFile *f = catalogue.file(key);
            known = known && f && f->folder == QLatin1String("loras") && f->name.endsWith(QLatin1String(".safetensors"));
        }
        bool basesKnown = !lora.bases.isEmpty();
        const bool licenceRead = readLicence(o.value("licence").toObject(), &lora.licence);
        for (const QString &base : lora.bases) {
            const CatalogueModel *model = catalogue.model(base);
            // A pair is for a model with two experts; one file for one
            // without. A LoRA's own licence does not lift its base model's
            // terms, so it may not be listed as freer than its base.
            basesKnown = basesKnown && model && (pair == (model->highNoiseSteps > 0)) &&
                         int(lora.licence.type) >= int(model->licence.type);
            // One LoRA is used by default with a model, or none.
            if (model && lora.isDefault)
                for (const CatalogueLora *other : catalogue.lorasFor(base))
                    basesKnown = basesKnown && !other->isDefault;
        }
        if (lora.id.isEmpty() || catalogue.lora(lora.id) || catalogue.model(lora.id) || !licenceRead || !(one || pair) ||
            !known || !basesKnown ||
            lora.strength <= 0 || lora.strength > 4)
            return fail(tr("Catalogue LoRA %1 is incomplete, listed twice, or names unknown files or models").arg(lora.id));
        catalogue.m_loras << lora;
    }
    return catalogue;
}

Catalogue Catalogue::builtIn(QString *error) {
    QFile file(":/models.json");
    QString reason = tr("it is missing from the program");
    Catalogue catalogue = file.open(QIODevice::ReadOnly) ? load(file.readAll(), &reason) : Catalogue{};
    // The catalogue is compiled in and covered by tests, so a broken one is a
    // build mistake, and the message says so.
    if (!catalogue.isValid() && error)
        *error = tr("The built-in model catalogue is broken, which is a bug in pixgen: %1").arg(reason);
    return catalogue;
}

Catalogue Catalogue::fromEnvironment(QString *error) {
    const QString path = qEnvironmentVariable("PIXGEN_CATALOGUE");
    if (path.isEmpty())
        return builtIn(error);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = tr("PIXGEN_CATALOGUE names %1, which cannot be read: %2").arg(path, file.errorString());
        return {};
    }
    QString reason;
    Catalogue catalogue = load(file.readAll(), &reason);
    if (!catalogue.isValid() && error)
        *error = tr("PIXGEN_CATALOGUE names %1, which cannot be used: %2").arg(path, reason);
    return catalogue;
}

const CatalogueModel *Catalogue::model(const QString &id) const {
    for (const auto &model : m_models)
        if (model.id == id)
            return &model;
    return nullptr;
}

const CatalogueModel *Catalogue::defaultModel(CatalogueModel::Kind kind) const {
    for (const auto &model : m_models)
        if (model.isDefault && model.kind == kind)
            return &model;
    return nullptr;
}

const CatalogueLora *Catalogue::lora(const QString &id) const {
    for (const auto &lora : m_loras)
        if (lora.id == id)
            return &lora;
    return nullptr;
}

QList<const CatalogueLora *> Catalogue::lorasFor(const QString &modelId) const {
    QList<const CatalogueLora *> list;
    for (const auto &lora : m_loras)
        if (lora.bases.contains(modelId))
            list << &lora;
    return list;
}

const CatalogueFile *Catalogue::file(const QString &key) const {
    const auto it = m_files.constFind(key);
    return it == m_files.constEnd() ? nullptr : &it.value();
}

QString Catalogue::ownPath(const CatalogueFile &file, const QString &own) {
    return own + "/" + file.folder + "/" + file.name;
}

QString Catalogue::path(const CatalogueFile &file, const ModelFolders &folders) {
    // pixgen's own copy comes first: it is the one a pull with --verify
    // replaces when limgen's copy turns out to be corrupt.
    const QString own = ownPath(file, folders.own);
    const QFileInfo mine(own);
    if (mine.isFile() && mine.size() == file.bytes)
        return own;
    if (file.shared && !folders.limgen.isEmpty()) {
        const QFileInfo theirs(folders.limgen + "/" + file.folder + "/" + file.name);
        // limgen's copy counts only at the right size; otherwise pixgen
        // downloads its own rather than touch limgen's folder.
        if (theirs.isFile() && theirs.size() == file.bytes)
            return theirs.filePath();
    }
    return ownPath(file, folders.own);
}

Catalogue::FileState Catalogue::state(const CatalogueFile &file, const ModelFolders &folders, bool verify) {
    const QFileInfo info(path(file, folders));
    if (!info.isFile())
        return FileState::Missing;
    if (info.size() != file.bytes)
        return FileState::WrongSize;
    if (!verify)
        return FileState::Ok;
    QFile data(info.filePath());
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!data.open(QIODevice::ReadOnly) || !hash.addData(&data))
        return FileState::Corrupt;
    return hash.result().toHex() == file.sha256.toLatin1() ? FileState::Ok : FileState::Corrupt;
}

QStringList Catalogue::levelFiles(const ModelLevel &level, const QStringList &skip) {
    QStringList keys;
    for (auto it = level.files.begin(); it != level.files.end(); ++it)
        if (!skip.contains(it.key()) && !keys.contains(it.value()))
            keys << it.value();
    return keys;
}

QStringList Catalogue::missingFiles(const QStringList &keys, const ModelFolders &folders, bool verify) const {
    QStringList missing;
    for (const QString &key : keys) {
        const CatalogueFile *f = file(key);
        if ((!f || state(*f, folders, verify) != FileState::Ok) && !missing.contains(key))
            missing << key;
    }
    return missing;
}
