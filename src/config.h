#pragma once

#include <QJsonObject>
#include <QString>

// The user's choices that outlive a session, in ~/.config/pixgen/config.json
// (docs/technical.md section 7): the engine build, and the window's sprite
// settings. Unknown keys
// are kept, so a newer pixgen's settings survive an older one.
class Config {
public:
    explicit Config(const QString &file = defaultFile());

    // $XDG_CONFIG_HOME/pixgen/config.json.
    static QString defaultFile();
    QString file() const { return m_file; }

    // The engine build in use, by backend ("vulkan", "cuda"); empty for the
    // first one installed.
    QString engine() const { return m_values.value("engine").toString(); }
    void setEngine(const QString &backend) { m_values.insert("engine", backend); }

    // The window's choices for new sprites (P6): the size (the longer side,
    // 0 when unset), the palette (a file name in the palettes folder, or
    // empty for one extracted from the sprite) and the background.
    int size() const { return m_values.value("size").toInt(0); }
    void setSize(int size) { m_values.insert("size", size); }
    QString palette() const { return m_values.value("palette").toString(); }
    void setPalette(const QString &name) { m_values.insert("palette", name); }
    QString background() const { return m_values.value("background").toString(); }
    void setBackground(const QString &id) { m_values.insert("background", id); }

    // Written beside the file and renamed into place.
    bool save(QString *error = nullptr) const;

private:
    QString m_file;
    QJsonObject m_values;
};
