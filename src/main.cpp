// pixgen: makes pixel-art sprites for 2D games with image and video models
// running on the local GPU. The window is `pixgen` or `pixgen open`;
// everything else is a headless command. The start follows limgen's
// main.cpp (MIT, commit 621d9e4).

#include <QGuiApplication>
#include <QIcon>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QUrl>

#include "animationdesk.h"
#include "backend.h"
#include "characterdesk.h"
#include "cli.h"
#include "pixelimage.h"
#include "spritedesk.h"
#include "theme.h"
#include "translator.h"

int main(int argc, char *argv[]) {
    // QGuiApplication removes the options it knows (-style, -platform...)
    // from argv; commands get the arguments as they were typed.
    QStringList arguments;
    for (int i = 0; i < argc; ++i)
        arguments << QString::fromLocal8Bit(argv[i]);
    // `pixgen open characters` opens on that screen, for a key binding that
    // goes straight to one. `open` with anything else after it is answered
    // as a command, which says what went wrong.
    const QString first = arguments.value(1), screen = arguments.value(2);
    const QStringList screens{"sprites", "characters", "animation"};
    const bool window = argc == 1 || (argc == 2 && first == "open") ||
                        (argc == 3 && first == "open" && screens.contains(screen));
    // Commands draw nothing, so they must not need a display: the platform
    // is chosen before QGuiApplication exists. Omarchy sessions also set
    // QT_QPA_PLATFORMTHEME=gtk3, whose plugin opens a display of its own.
    if (!window) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
        qunsetenv("QT_QPA_PLATFORMTHEME");
    }

    QGuiApplication app(argc, argv);
    app.setApplicationName("pixgen");
    app.setApplicationVersion("0.0.1");
    // Matches the window to pixgen.desktop, so the compositor (Wayland
    // app_id) and the launcher pick up the icon.
    app.setDesktopFileName("pixgen");

    if (!window) {
        // Commands speak English with English numbers, whatever the
        // desktop's language: scripts and agents read their output.
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        return Cli::run(arguments);
    }

    app.setWindowIcon(QIcon::fromTheme("pixgen"));
    // Installed before anything is translated; every qsTr() binding is
    // evaluated again when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    QQuickStyle::setStyle("Material");
    qmlRegisterType<PixelImage>("Pixgen", 1, 0, "PixelImage");
    Theme theme;
    Backend backend;
    SpriteDesk sprites(&backend);
    CharacterDesk characters(&backend);
    AnimationDesk animation(&backend);

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    QQmlContext *context = engine.rootContext();
    context->setContextProperty("translator", &translator);
    context->setContextProperty("theme", &theme);
    context->setContextProperty("backend", &backend);
    context->setContextProperty("sprites", &sprites);
    context->setContextProperty("characters", &characters);
    context->setContextProperty("animation", &animation);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    if (!screen.isEmpty())
        QMetaObject::invokeMethod(engine.rootObjects().first(), "openScreen", Q_ARG(QVariant, QVariant(screen)));
    return app.exec();
}
