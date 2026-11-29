#include "character.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>

namespace {

QString tr(const char *text) { return QCoreApplication::translate("Character", text); }

} // namespace

QJsonObject Character::toJson() const {
    QJsonArray loraList;
    for (const auto &lora : loras)
        loraList << QJsonObject{{"id", lora.first}, {"strength", lora.second}};
    return {{"id", id},
            {"name", name},
            {"description", description},
            {"created", created.toUTC().toString(Qt::ISODate)},
            {"sprite", spriteId},
            {"raw", rawId},
            {"size", QJsonArray{size.width(), size.height()}},
            {"background", background},
            {"palette", QJsonArray::fromStringList(Palette::hexNames(palette))},
            {"finish", recipeToJson(recipe)},
            {"loras", loraList}};
}

Character Character::fromJson(const QJsonObject &json, QString *error) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return Character{};
    };
    Character c;
    c.id = json.value("id").toString();
    if (!Characters::isValidId(c.id))
        return fail(tr("The character has no valid id."));
    c.name = json.value("name").toString();
    c.description = json.value("description").toString();
    c.created = QDateTime::fromString(json.value("created").toString(), Qt::ISODate);
    c.spriteId = json.value("sprite").toString();
    c.rawId = json.value("raw").toString();
    const QJsonArray size = json.value("size").toArray();
    c.size = QSize(size.at(0).toInt(), size.at(1).toInt());
    c.background = json.value("background").toString("magenta");
    for (const QJsonValue &v : json.value("palette").toArray()) {
        const QList<QRgb> one = Palette::parse(v.toString());
        if (one.size() != 1)
            return fail(tr("Character %1 has a bad palette colour.").arg(c.id));
        c.palette << one.first();
    }
    if (c.palette.isEmpty() || !Library::isValidId(c.rawId) || !Library::isValidId(c.spriteId))
        return fail(tr("Character %1 has no palette or no reference.").arg(c.id));
    QString why;
    if (!recipeFromJson(json.value("finish").toObject(), &c.recipe, &why))
        return fail(tr("Character %1: %2").arg(c.id, why));
    // The palette is the character's whatever the recipe says.
    c.recipe.palette = c.palette;
    for (const QJsonValue &v : json.value("loras").toArray())
        c.loras << qMakePair(v.toObject().value("id").toString(), v.toObject().value("strength").toDouble(1.0));
    return c;
}

Character Character::fromSprite(const LibraryEntry &sprite, const LibraryEntry &raw, const QString &id,
                                const QString &name, const QString &description, QString *error) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return Character{};
    };
    const QJsonObject &m = sprite.metadata;
    Character c;
    c.id = id;
    c.name = name;
    c.description = description.trimmed().isEmpty() ? m.value("description").toString() : description.simplified();
    c.created = QDateTime::currentDateTimeUtc();
    c.spriteId = sprite.id;
    c.rawId = raw.id;
    const QJsonArray size = m.value("size").toArray();
    c.size = QSize(size.at(0).toInt(), size.at(1).toInt());
    c.background = m.value("background").toString("magenta");
    for (const QString &hex : m.value("palette").toObject().value("colors").toVariant().toStringList()) {
        const QList<QRgb> one = Palette::parse(hex);
        if (one.size() == 1)
            c.palette << one.first();
    }
    QString why;
    if (c.palette.isEmpty() || !m.value("finish").isObject() ||
        !recipeFromJson(m.value("finish").toObject(), &c.recipe, &why))
        return fail(tr("Sprite %1 has no palette or finish recipe to lock.").arg(sprite.id));
    c.recipe.palette = c.palette;
    // Poses are finished to the sprite's own size: a grid left to detection
    // could give each pose a size of its own, and a sheet needs one.
    const GridFit::Hints &grid = c.recipe.grid;
    if (grid.columns <= 0 && grid.longest <= 0 && grid.period <= 0 && c.size.isValid()) {
        c.recipe.grid.columns = c.size.width();
        c.recipe.grid.rows = c.size.height();
    }
    if (c.description.isEmpty())
        return fail(tr("Sprite %1 has no description; give one with --description.").arg(sprite.id));
    for (const QJsonValue &v : m.value("loras").toArray())
        c.loras << qMakePair(v.toObject().value("id").toString(), v.toObject().value("strength").toDouble(1.0));
    return c;
}

Characters::Characters(const QString &directory) : m_directory(directory) {}

QString Characters::defaultDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/pixgen/characters";
}

bool Characters::isValidId(const QString &id) {
    static const QRegularExpression valid(QRegularExpression::anchoredPattern("[a-z0-9]+(-[a-z0-9]+)*"));
    return id.size() <= 40 && valid.match(id).hasMatch();
}

QString Characters::idFor(const QString &name) {
    QString id;
    for (const QChar c : name.normalized(QString::NormalizationForm_KD).toLower()) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            id += c;
        else if (c.category() == QChar::Mark_NonSpacing)
            continue; // the accent of a letter split from it above
        else if (!id.isEmpty() && !id.endsWith('-'))
            id += '-';
    }
    while (id.endsWith('-'))
        id.chop(1);
    id = id.left(40);
    while (id.endsWith('-'))
        id.chop(1);
    return id;
}

bool Characters::add(const Character &character, QString *error) {
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!isValidId(character.id))
        return fail(tr("%1 is not a valid character id: lower case letters, digits and dashes.").arg(character.id));
    if (!QDir().mkpath(m_directory))
        return fail(tr("Cannot create %1").arg(m_directory));
    const QString target = m_directory + "/" + character.id + ".json";
    if (QFileInfo::exists(target))
        return fail(tr("There is already a character %1.").arg(character.id));
    // Beside the target, then renamed: rename() refuses an existing file,
    // so a character made at the same moment by another pixgen is kept.
    const QString part = target + ".part";
    QFile out(part);
    const QByteArray data = QJsonDocument(character.toJson()).toJson();
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || out.write(data) != data.size() || !out.flush()) {
        out.remove();
        return fail(tr("Cannot write %1").arg(part));
    }
    out.close();
    if (!QFile::rename(part, target)) {
        QFile::remove(part);
        return fail(QFileInfo::exists(target) ? tr("There is already a character %1.").arg(character.id)
                                              : tr("Cannot write %1").arg(target));
    }
    return true;
}

Character Characters::find(const QString &id, QString *error) const {
    if (!isValidId(id))
        return {};
    QFile in(m_directory + "/" + id + ".json");
    if (!in.open(QIODevice::ReadOnly))
        return {};
    const Character c = Character::fromJson(QJsonDocument::fromJson(in.readAll()).object(), error);
    if (c.isValid() && c.id != id) {
        if (error)
            *error = tr("The file of character %1 names another id.").arg(id);
        return {};
    }
    return c;
}

QList<Character> Characters::list() const {
    QList<Character> out;
    for (const QFileInfo &file : QDir(m_directory).entryInfoList({"*.json"}, QDir::Files, QDir::Name)) {
        const Character c = find(file.completeBaseName());
        if (c.isValid())
            out << c;
    }
    return out;
}
