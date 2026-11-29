#include "prompt.h"

#include <QRegularExpression>

namespace Prompt {

QStringList backgroundIds() { return {"magenta", "green"}; }

QString backgroundId(Background background) { return background == Background::Green ? "green" : "magenta"; }

bool backgroundFromId(const QString &id, Background *background) {
    if (id == "magenta")
        *background = Background::Magenta;
    else if (id == "green")
        *background = Background::Green;
    else
        return false;
    return true;
}

QString cleanDescription(const QString &description) {
    static const QRegularExpression trailing("[\\s.,;]+$");
    return description.simplified().remove(trailing);
}

QString sprite(const QString &description, const QStringList &triggers, Background background) {
    QStringList words;
    for (const QString &trigger : triggers)
        if (!trigger.trimmed().isEmpty())
            words << cleanDescription(trigger);
    const QString lead = words.join(", ");
    const QString subject = cleanDescription(description);
    QString body;
    if (lead.contains("pixel art sprite", Qt::CaseInsensitive))
        body = lead + ", " + subject;
    else if (lead.isEmpty())
        body = "A pixel art sprite of " + subject;
    else
        body = lead + ". A pixel art sprite of " + subject;
    return body + ", game asset, full body, centered, on a flat solid " + backgroundId(background) + " background";
}

} // namespace Prompt
