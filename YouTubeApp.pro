QT += core gui qml quick network

TEMPLATE = app
TARGET = YouTubeApp

CONFIG += c++11
CONFIG -= app_bundle

INCLUDEPATH += $$PWD/include

LIBS += -llaf-core -llaf-window

SOURCES += \
    src/main.cpp \
    src/YouTubeBackend.cpp \
    src/YouTubeMediaInput.cpp \
    src/YouTubeTls.cpp

HEADERS += src/YouTubeBackend.h src/YouTubeMediaInput.h src/YouTubeTls.h src/QrCodeGen.h

RESOURCES += \
    qml.qrc
