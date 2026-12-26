QT += core gui qml quick network

TEMPLATE = app
TARGET = YouTubeApp

CONFIG += c++11
CONFIG -= app_bundle

INCLUDEPATH += $$PWD/include $$PWD/../../include

LIBS += -llaf-core -llaf-window

SOURCES += \
    src/main.cpp \
    src/YouTubeBackend.cpp \
    src/YouTubeMediaInput.cpp \
    src/YouTubeTls.cpp

HEADERS += src/YouTubeBackend.h src/YouTubeMediaInput.h src/YouTubeTls.h src/QrCodeGen.h

RESOURCES += \
    qml.qrc

YT_CID = $$(YT_CLIENT_ID)
YT_CSEC = $$(YT_CLIENT_SECRET)
!isEmpty(YT_CID): DEFINES += YT_DEFAULT_CLIENT_ID=\\\"$$YT_CID\\\"
!isEmpty(YT_CSEC): DEFINES += YT_DEFAULT_CLIENT_SECRET=\\\"$$YT_CSEC\\\"
