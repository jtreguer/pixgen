#include "config.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

Config::Config(const QString &file) : m_file(file) {
    QFile in(file);
    if (in.open(QIODevice::ReadOnly))
        m_values = QJsonDocument::fromJson(in.readAll()).object();
}

QString Config::defaultFile() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/pixgen/config.json";
}

bool Config::save(QString *error) const {
    QDir().mkpath(QFileInfo(m_file).absolutePath());
    QSaveFile out(m_file);
    const QByteArray data = QJsonDocument(m_values).toJson();
    if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size() || !out.commit()) {
        if (error)
            *error = QCoreApplication::translate("Config", "Cannot write %1: %2").arg(m_file, out.errorString());
        return false;
    }
    return true;
}
