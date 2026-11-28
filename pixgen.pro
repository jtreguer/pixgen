QT += core gui

CONFIG += c++17 release
TARGET = pixgen
TEMPLATE = app

INCLUDEPATH += src

HEADERS += \
    src/cli.h \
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
    src/finish.cpp \
    src/pixel/cycle.cpp \
    src/pixel/grid.cpp \
    src/pixel/key.cpp \
    src/pixel/oklab.cpp \
    src/pixel/palette.cpp \
    src/pixel/sheet.cpp \
    src/pixel/temporal.cpp
