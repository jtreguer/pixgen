#pragma once

// What every headless command shares: exit codes, printing, and a parser
// that reports usage errors with exit 2. Internal to the cli*.cpp files.

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <cmath>
#include <cstdio>

namespace Cli {

// The commands in climodels.cpp.
int doctor(const QStringList &arguments);
int models(const QStringList &arguments);

namespace Support {

enum Exit { Ok = 0, Error = 1, Usage = 2, NotRunnable = 3 };

inline QString tr(const char *text) { return QCoreApplication::translate("Cli", text); }

inline void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
inline void print(const QJsonObject &object) { fputs(QJsonDocument(object).toJson().constData(), stdout); }

inline double rounded(double value, int places = 2) {
    const double scale = std::pow(10.0, places);
    return std::round(value * scale) / scale;
}

inline int fail(const QString &message, int code = Error) {
    print(stderr, message);
    return code;
}

// A parser for one command. QCommandLineParser::process() would exit with
// status 1 on a bad option, but usage errors exit 2, so parse() is used and
// the result handled here.
struct Command {
    QCommandLineParser parser;
    int status = -1; // set when the command should stop: help printed or a usage error

    Command(const QString &name, const QString &description, const QString &arguments) {
        parser.setApplicationDescription(description);
        parser.addHelpOption();
        parser.addPositionalArgument(name, description, arguments);
        parser.addOption({"json", tr("Print the result as JSON")});
    }

    bool parse(const QStringList &arguments, int least, int most) {
        if (!parser.parse(arguments)) {
            status = fail(parser.errorText() + "\n" + parser.helpText().trimmed(), Usage);
            return false;
        }
        if (parser.isSet("help")) {
            print(stdout, parser.helpText().trimmed());
            status = Ok;
            return false;
        }
        const int given = int(parser.positionalArguments().size()) - 1; // the first is the command
        if (most >= 0 && given > most) {
            status = usage(tr("Unexpected argument: %1").arg(parser.positionalArguments().value(most + 1)));
            return false;
        }
        if (given < least) {
            status = usage(tr("Missing argument."));
            return false;
        }
        return true;
    }
    int usage(const QString &message) { return fail(message + "\n" + parser.helpText().trimmed(), Usage); }
    bool json() const { return parser.isSet("json"); }
    QStringList arguments() const { return parser.positionalArguments().mid(1); }
    QString value(const QString &name) const { return parser.value(name); }
    bool isSet(const QString &name) const { return parser.isSet(name); }
};

} // namespace Support

} // namespace Cli
