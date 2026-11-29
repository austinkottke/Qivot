// qivot-sync-testserver: QiSyncServer on the test models, for the protocol
// test suite (tests/sync-protocol/conformance.mjs).
//
//   qivot-sync-testserver [--port N] [--db path] [--token SECRET] [--print-schema]
//
// Prints "listening on http://127.0.0.1:<port>/sync" once it is serving.

#include <QCoreApplication>
#include <QCommandLineParser>
#include <QHttpServerRequest>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cstdio>
#include <qisyncserver.h>
#include "syncmodels.h"

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser args;
    args.addOption({ "port", "Port (0: any free one).", "port", "0" });
    args.addOption({ "db", "SQLite file (default: a temporary one).", "path" });
    args.addOption({ "token", "Require Authorization: Bearer <token>.", "token" });
    args.addOption({ "print-schema", "Print the sync schema as JSON and exit." });
    args.process(app);

    QTemporaryDir tmp;
    const QString path = args.isSet("db") ? args.value("db") : tmp.filePath("server.db");
    QiConnection conn = openSyncDatabase(QStringLiteral("server"), path);
    if (!conn.isOpen()) {
        std::fprintf(stderr, "cannot open %s\n", qPrintable(path));
        return 1;
    }

    QiSyncServer server(conn);
    if (!server.addModel<SyncNote>() || !server.addModel<SyncTag>() || !server.install()) {
        std::fprintf(stderr, "install failed: %s\n", qPrintable(server.hub().replica().lastError()));
        return 1;
    }
    if (args.isSet("print-schema")) {
        std::printf("%s\n", QJsonDocument(server.hub().replica().schema()).toJson().constData());
        return 0;
    }
    if (args.isSet("token")) {
        const QByteArray wanted = "Bearer " + args.value("token").toUtf8();
        server.setAuthenticator([wanted](const QHttpServerRequest &r) {
            return r.value("Authorization") == wanted;
        });
    }
    const quint16 port = server.listen(QHostAddress::LocalHost, quint16(args.value("port").toUInt()));
    if (!port) {
        std::fprintf(stderr, "cannot listen\n");
        return 1;
    }
    std::printf("listening on http://127.0.0.1:%u/sync\n", unsigned(port));
    std::fflush(stdout);
    return app.exec();
}
