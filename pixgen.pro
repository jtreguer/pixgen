QT += core gui network concurrent

CONFIG += c++17 release
TARGET = pixgen
TEMPLATE = app

INCLUDEPATH += src

HEADERS += \
    src/catalogue.h \
    src/clisupport.h \
    src/config.h \
    src/engine.h \
    src/hardware.h \
    src/lorafile.h \
    src/modelstore.h \
    src/progress.h \
    src/sdcppengine.h \
    src/cli.h \
    src/clijob.h \
    src/character.h \
    src/pose.h \
    src/motion.h \
    src/sheetjob.h \
    src/job.h \
    src/library.h \
    src/prompt.h \
    src/timings.h \
    src/finish.h \
    src/pixel/cycle.h \
    src/pixel/grid.h \
    src/pixel/key.h \
    src/pixel/oklab.h \
    src/pixel/palette.h \
    src/pixel/sheet.h \
    src/pixel/temporal.h

SOURCES += \
    src/main.cpp \
    src/cli.cpp \
    src/catalogue.cpp \
    src/climodels.cpp \
    src/clisprite.cpp \
    src/clicharacter.cpp \
    src/clianimate.cpp \
    src/character.cpp \
    src/pose.cpp \
    src/motion.cpp \
    src/sheetjob.cpp \
    src/job.cpp \
    src/library.cpp \
    src/prompt.cpp \
    src/timings.cpp \
    src/config.cpp \
    src/hardware.cpp \
    src/lorafile.cpp \
    src/modelstore.cpp \
    src/progress.cpp \
    src/sdcppengine.cpp \
    src/finish.cpp \
    src/pixel/cycle.cpp \
    src/pixel/grid.cpp \
    src/pixel/key.cpp \
    src/pixel/oklab.cpp \
    src/pixel/palette.cpp \
    src/pixel/sheet.cpp \
    src/pixel/temporal.cpp

RESOURCES += src/resources.qrc
