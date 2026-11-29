# Optional Qivot add-on: everything that needs Qt Network. QiJsonRequest (JSON
# over HTTP on a worker thread) and QiSyncHttpTransport (offline sync over HTTP).
#
# Include this file INSTEAD OF qivot.pri when you want either. It pulls in the
# QtNetwork module (which the core library does not require) and adds those
# sources on top of the core ones.
#
#   include(path/to/qivot/src/qivot-network.pri)

QT += network

include($$PWD/qivot.pri)

QIVOT_HEADERS += $$PWD/qijsonrequest.h $$PWD/qisynchttp.h

HEADERS += $$PWD/qijsonrequest.h $$PWD/qisynchttp.h
SOURCES += $$PWD/qijsonrequest.cpp $$PWD/qisynchttp.cpp
