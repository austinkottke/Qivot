# The sync server for qmake projects: QiSyncServer (Qt 6.8+, Qt HTTP Server).
# include() it after qivot.pri or qivot-network.pri.
QT += httpserver
HEADERS += $$PWD/qisyncserver.h
SOURCES += $$PWD/qisyncserver.cpp
