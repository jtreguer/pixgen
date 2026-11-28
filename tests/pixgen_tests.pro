# Qt Test suite for pixgen. The sources under test are compiled straight in,
# so the tests see the same code as the app without linking the app itself.
QT += core gui testlib

CONFIG += c++17 testcase console
CONFIG -= app_bundle
TARGET = pixgen_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += \
    ../src/cli.h \
    ../src/finish.h \
    ../src/pixel/cycle.h \
    ../src/pixel/grid.h \
    ../src/pixel/key.h \
    ../src/pixel/oklab.h \
    ../src/pixel/palette.h \
    ../src/pixel/sheet.h \
    ../src/pixel/temporal.h

# main.cpp is left out: the test binary has its own main(). The CLI is tested
# through the built app (PIXGEN_BINARY, set by bin/test), as limgen does.
SOURCES += \
    pixgen_tests.cpp \
    ../src/cli.cpp \
    ../src/finish.cpp \
    ../src/pixel/cycle.cpp \
    ../src/pixel/grid.cpp \
    ../src/pixel/key.cpp \
    ../src/pixel/oklab.cpp \
    ../src/pixel/palette.cpp \
    ../src/pixel/sheet.cpp \
    ../src/pixel/temporal.cpp
