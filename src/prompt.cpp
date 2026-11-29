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

QString pose(const QString &description, const QString &view, const QString &action, const QStringList &triggers,
             Background background) {
    QStringList words;
    for (const QString &trigger : triggers)
        if (!trigger.trimmed().isEmpty())
            words << cleanDescription(trigger);
    // "The a knight" reads wrong: the description's own article goes.
    static const QRegularExpression article("^(a|an|the)\\s+", QRegularExpression::CaseInsensitiveOption);
    const QString subject = cleanDescription(description).remove(article);
    QString text = "The " + subject + " from image 1, drawn in the pose of the figure in image 2";
    for (const QString &part : {action, view})
        if (!part.trimmed().isEmpty())
            text += ", " + part.trimmed();
    text += ", full body, same pixel art style, same colours, flat solid " + backgroundId(background) + " background";
    return words.isEmpty() ? text : words.join(", ") + ". " + text;
}

} // namespace Prompt
