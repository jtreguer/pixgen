#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QSize>
#include <QString>

#include "finish.h"
#include "library.h"

// A character: a sprite of the library whose raw image is the reference
// for new poses, whose palette is locked, and whose finish recipe finishes
// every pose (docs/design.md section 6, docs/technical.md section 3).
struct Character {
    QString id;   // "sir-lantern"
    QString name; // "Sir Lantern"
    QString description;
    QDateTime created;
    QString spriteId, rawId;
    QSize size; // the sprite's
    QString background; // "magenta" or "green", as the sprite was drawn
    QList<QRgb> palette; // locked
    FinishRecipe recipe; // the sprite's, with the palette set to the locked one
    QList<QPair<QString, double>> loras; // LoRA id and strength, as the sprite used them

    bool isValid() const { return !id.isEmpty(); }
    // The file's contents (docs/technical.md section 8).
    QJsonObject toJson() const;
    static Character fromJson(const QJsonObject &json, QString *error = nullptr);

    // A character from a sprite and its raw image. The description is the
    // sprite's unless one is given. Sets *error and returns an invalid
    // character when the sprite has no palette or recipe to lock.
    static Character fromSprite(const LibraryEntry &sprite, const LibraryEntry &raw, const QString &id,
                                const QString &name, const QString &description, QString *error = nullptr);
};

// The characters, one JSON file each in $XDG_DATA_HOME/pixgen/characters.
// A file is written once, beside its target and renamed into place, and an
// id in use is never written over.
class Characters {
public:
    explicit Characters(const QString &directory = defaultDirectory());
    static QString defaultDirectory();
    QString directory() const { return m_directory; }

    // Lower case letters, digits and single dashes, 1 to 40 characters,
    // starting and ending with a letter or digit.
    static bool isValidId(const QString &id);
    // "Sir Lantern!" -> "sir-lantern"; empty when nothing usable is left.
    static QString idFor(const QString &name);

    bool add(const Character &character, QString *error = nullptr);
    // An invalid character when there is none, or its file cannot be read
    // (then *error says why).
    Character find(const QString &id, QString *error = nullptr) const;
    // Every readable character, by id.
    QList<Character> list() const;

private:
    QString m_directory;
};
