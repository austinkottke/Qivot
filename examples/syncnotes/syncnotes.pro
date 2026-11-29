QT       += core network
QT       -= gui

TARGET = syncnotes
CONFIG   += console c++17
CONFIG   -= app_bundle
TEMPLATE = app

SOURCES += main.cpp

# Offline sync over HTTP (QiSyncHttpTransport) comes with the network add-on.
include(../../src/qivot-network.pri)

# `syncnotes serve` needs QiSyncServer: Qt 6.8+ with the HttpServer module.
qtHaveModule(httpserver):greaterThan(QT_MAJOR_VERSION, 5) {
    include(../../src/qisyncserver.pri)
    DEFINES += SYNCNOTES_WITH_SERVER
}
