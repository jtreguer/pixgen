#pragma once

// What every headless command shares: exit codes, printing, and a parser
// that reports usage errors with exit 2. Internal to the cli*.cpp files.

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdio>

#include "finish.h"

namespace Cli {

// The commands in climodels.cpp.
int doctor(const QStringList &arguments);
int models(const QStringList &arguments);
// The commands in clisprite.cpp.
int sprite(const QStringList &arguments);
int refinish(const QStringList &arguments);
// The commands in clicharacter.cpp.
int character(const QStringList &arguments);
int pose(const QStringList &arguments);
int sheet(const QStringList &arguments);
// The commands in clianimate.cpp.
int animate(const QStringList &arguments);
int cycle(const QStringList &arguments);

namespace Support {

enum Exit { Ok = 0, Error = 1, Usage = 2, NotRunnable = 3, Interrupted = 130 };

// Set by SIGINT or SIGTERM; a timer in the command's event loop turns it
// into a cancel, since almost nothing is safe to do inside a signal handler.
inline std::atomic<bool> interrupted{false};
extern "C" inline void onInterrupt(int) { interrupted = true; }

// Installed for as long as a command that can be stopped runs.
struct InterruptHandlers {
    InterruptHandlers() {
        interrupted = false;
        std::signal(SIGINT, onInterrupt);
        std::signal(SIGTERM, onInterrupt);
    }
    ~InterruptHandlers() {
        std::signal(SIGINT, SIG_DFL);
        std::signal(SIGTERM, SIG_DFL);
    }
};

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

// --engine, for the commands that run the engine; defined in climodels.cpp.
void addEngineOption(Command &command);
// The engine program to run, or an empty string with *status set to the
// exit code when --engine names a build that is not installed.
QString engineProgram(const Command &command, int *status);

// Shared by the commands that write images; defined in cli.cpp.
bool saveImage(const QImage &image, const QString &path, QString *error);
bool saveText(const QByteArray &text, const QString &path, QString *error);
bool samePath(const QString &a, const QString &b);
bool makeParent(const QString &path, QString *error);
// --palette takes a file (.gpl, .hex, .txt) or colours typed out.
QList<QRgb> readPalette(const QString &value, QString *error);
QJsonArray hexList(const QList<QRgb> &colors);
QString describeGrid(const Grid &grid);

// The finish options of pixelate, palette, sprite and refinish: --size,
// --cell, --method, --alpha, and --key when `withKey`. `sizeDefault` names
// the default size in the help text.
void addFinishOptions(Command &command, const QString &sizeDefault, bool withKey);
// Reads them into `recipe`; returns a usage message, or "". With `onlySet`
// only options given on the command line change the recipe (refinish starts
// from a sprite's recipe); otherwise defaults apply too.
QString readFinishOptions(const Command &command, FinishRecipe &recipe, bool onlySet = false);
// --palette, --colors and --dither.
void addPaletteOptions(Command &command);
// As readFinishOptions. A palette file that cannot be read is not a usage
// error: *error says why and the recipe's palette is empty. *paletteFile
// gets the file a palette came from, when it came from one.
QString readPaletteOptions(const Command &command, FinishRecipe &recipe, bool onlySet, QString *paletteFile,
                           QString *error);

} // namespace Support

} // namespace Cli
