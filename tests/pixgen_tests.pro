# Qt Test suite for pixgen. The sources under test are compiled straight in,
# so the tests see the same code as the app without linking the app itself.
QT += core gui testlib network concurrent qml quick quickcontrols2

CONFIG += c++17 testcase console
CONFIG -= app_bundle
TARGET = pixgen_tests
TEMPLATE = app

INCLUDEPATH += ../src

# The repository root, for bin/fake-sd-cli and tests/data.
DEFINES += SOURCE_ROOT=\\\"$$PWD/..\\\"

HEADERS += \
    ../src/catalogue.h \
    ../src/clisupport.h \
    ../src/config.h \
    ../src/engine.h \
    ../src/hardware.h \
    ../src/lorafile.h \
    ../src/modelstore.h \
    ../src/progress.h \
    ../src/sdcppengine.h \
    ../src/cli.h \
    ../src/clijob.h \
    ../src/character.h \
    ../src/pose.h \
    ../src/motion.h \
    ../src/sheetjob.h \
    ../src/job.h \
    ../src/library.h \
    ../src/prompt.h \
    ../src/timings.h \
    ../src/finish.h \
    ../src/pixel/cycle.h \
    ../src/pixel/grid.h \
    ../src/pixel/key.h \
    ../src/pixel/oklab.h \
    ../src/pixel/palette.h \
    ../src/pixel/sheet.h \
    ../src/pixel/temporal.h \
    ../src/jobsettings.h \
    ../src/drafts.h \
    ../src/backend.h \
    ../src/desk.h \
    ../src/spritedesk.h \
    ../src/characterdesk.h \
    ../src/animationdesk.h \
    ../src/pixelimage.h \
    ../src/theme.h \
    ../src/translator.h

# main.cpp is left out: the test binary has its own main(). The CLI is tested
# through the built app (PIXGEN_BINARY, set by bin/test), as limgen does.
SOURCES += \
    main.cpp \
    pixgen_tests.cpp \
    engine_tests.cpp \
    sprite_tests.cpp \
    pose_tests.cpp \
    animation_tests.cpp \
    window_tests.cpp \
    ../src/cli.cpp \
    ../src/catalogue.cpp \
    ../src/climodels.cpp \
    ../src/clisprite.cpp \
    ../src/clicharacter.cpp \
    ../src/clianimate.cpp \
    ../src/character.cpp \
    ../src/pose.cpp \
    ../src/motion.cpp \
    ../src/sheetjob.cpp \
    ../src/job.cpp \
    ../src/library.cpp \
    ../src/prompt.cpp \
    ../src/timings.cpp \
    ../src/config.cpp \
    ../src/hardware.cpp \
    ../src/lorafile.cpp \
    ../src/modelstore.cpp \
    ../src/progress.cpp \
    ../src/sdcppengine.cpp \
    ../src/finish.cpp \
    ../src/pixel/cycle.cpp \
    ../src/pixel/grid.cpp \
    ../src/pixel/key.cpp \
    ../src/pixel/oklab.cpp \
    ../src/pixel/palette.cpp \
    ../src/pixel/sheet.cpp \
    ../src/pixel/temporal.cpp \
    ../src/jobsettings.cpp \
    ../src/drafts.cpp \
    ../src/backend.cpp \
    ../src/desk.cpp \
    ../src/spritedesk.cpp \
    ../src/characterdesk.cpp \
    ../src/animationdesk.cpp \
    ../src/pixelimage.cpp \
    ../src/theme.cpp \
    ../src/translator.cpp

RESOURCES += ../src/resources.qrc
