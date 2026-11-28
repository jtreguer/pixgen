// pixgen: makes pixel-art sprites for 2D games with image and video models
// running on the local GPU. Until the window exists (P6), it is a set of
// headless commands.

#include <QGuiApplication>
#include <QLocale>

#include "cli.h"

int main(int argc, char *argv[]) {
    // Commands draw nothing, so they must not need a display: the platform
    // is chosen before QGuiApplication exists. Omarchy sessions also set
    // QT_QPA_PLATFORMTHEME=gtk3, whose plugin opens a display of its own.
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qunsetenv("QT_QPA_PLATFORMTHEME");
    // QGuiApplication removes the options it knows (-style, -platform...)
    // from argv; commands get the arguments as they were typed.
    QStringList arguments;
    for (int i = 0; i < argc; ++i)
        arguments << QString::fromLocal8Bit(argv[i]);

    QGuiApplication app(argc, argv);
    app.setApplicationName("pixgen");
    app.setApplicationVersion("0.0.1");
    app.setDesktopFileName("pixgen");
    // Commands speak English with English numbers, whatever the desktop's
    // language: scripts and agents read their output.
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
    return Cli::run(arguments);
}
