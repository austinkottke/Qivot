// Tutorial 6: offline sync, step by step
//
// A phone and a laptop each keep their own copy of a notes database. They edit
// while offline, then sync through a server, and Qivot merges the edits.
//
// Everything runs inside this one program: three in-memory databases (phone,
// laptop, server) joined by QiSyncLocalTransport. There's no server to start
// and no network. Read it top to bottom, then run it and compare.
//
// For the same thing over real HTTP, see examples/syncnotes.

#include <QCoreApplication>
#include <QSqlDatabase>
#include <QThread>
#include <cstdio>
#include <qivot.h>

// ---------------------------------------------------------------------------
// Step 1: a model that can sync
//
// The only rule: the key must be a string that no other device will pick, so
// two devices creating notes offline never collide. qiUlid() makes one.
// ---------------------------------------------------------------------------

class Note : public QiModel {
    QI_MODEL
public:
    QiField<QString> noteId;      // the key: a ULID, e.g. "01JD3Q7Z8X5V0K2M4N6P8R0T2V"
    QiField<QString> title;
    QiField<QString> body;
};

QI_DECLARE_MODEL_NOID(Note, "note",                 // NOID: no auto-increment id
                      QI_FIELD(noteId, QiPrimary | QiNotNull),
                      QI_FIELD(title),
                      QI_FIELD(body));

// --- small helpers, so the steps below stay short -------------------------

/// A database in memory, with the note table.
static QiConnection openDatabase(const QString &name) {
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", name);
    db.setDatabaseName(":memory:");
    QiConnection connection;
    if (!db.open() || !connection.open(db, false))
        qFatal("cannot open the %s database", qPrintable(name));
    connection.addModel<Note>();
    if (!connection.createTables())
        qFatal("cannot create the note table");
    return connection;
}

/// Load a note by key from one device's database.
static Note find(QiConnection db, const QString &noteId) {
    Note note;
    note.setConnection(db);
    note.load(QiWhere("noteId") == noteId);
    return note;
}

static void step(const char *title) {
    std::printf("\n%s\n", title);
}

/// Print what a device has.
static void show(const char *device, QiConnection db) {
    QiList<Note> notes = Note::objects(db).all();
    if (notes.size() == 0)
        std::printf("   %-7s (no notes)\n", device);
    for (int i = 0; i < notes.size(); ++i)
        std::printf("   %-7s %s -- %s\n", device,
                    qPrintable(notes.at(i)->title->toString()),
                    qPrintable(notes.at(i)->body->toString()));
}

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);

    // -----------------------------------------------------------------------
    // Step 2: a server
    //
    // QiSyncHub is the server's logic. In a real app you'd serve it over HTTP
    // with QiSyncServer (or use the Node server); here it lives in-process.
    // -----------------------------------------------------------------------
    step("Step 1. A Note model with a string key (see the top of this file)");
    std::printf("   a new key looks like %s\n", qPrintable(qiUlid()));

    step("Step 2. A server");
    QiConnection serverDb = openDatabase("server");
    QiSyncHub server(serverDb);
    server.addModel<Note>();
    server.install();
    std::printf("   ready\n");

    // -----------------------------------------------------------------------
    // Step 3: two devices
    //
    // Each device has its own database and a QiSync. install() sets up the
    // change tracking; from now on every save() and remove() is recorded.
    // -----------------------------------------------------------------------
    QiConnection phoneDb = openDatabase("phone");
    QiSync phone(phoneDb);
    phone.addModel<Note>();
    phone.install();
    phone.setTransport(new QiSyncLocalTransport(&server));     // over HTTP: QiSyncHttpTransport

    QiConnection laptopDb = openDatabase("laptop");
    QiSync laptop(laptopDb);
    laptop.addModel<Note>();
    laptop.install();
    laptop.setTransport(new QiSyncLocalTransport(&server));

    // When two devices edit the same field without seeing each other's edit,
    // the device whose edit lost is told.
    auto tell = [](const char *device) {
        return [device](const QiSyncConflict &c) {
            std::printf("   %-7s conflict! your %s \"%s\" was replaced by %s\n", device,
                        qPrintable(c.col), qPrintable(c.localValue.toString()),
                        c.remoteValue.isValid() ? qPrintable("\"" + c.remoteValue.toString() + "\"")
                                                : "a delete");
        };
    };
    QObject::connect(&phone, &QiSync::conflict, tell("phone"));
    QObject::connect(&laptop, &QiSync::conflict, tell("laptop"));

    step("Step 3. Two devices, each with its own database");
    show("phone", phoneDb);
    show("laptop", laptopDb);

    // -----------------------------------------------------------------------
    // Step 4: the phone writes a note
    //
    // Plain Qivot: nothing here knows about sync. It works offline.
    // -----------------------------------------------------------------------
    step("Step 4. The phone writes a note");
    Note note;
    note.setConnection(phoneDb);
    note.noteId = qiUlid();
    note.title = "Shopping";
    note.body = "milk";
    note.save();
    const QString id = note.noteId->toString();
    show("phone", phoneDb);
    show("laptop", laptopDb);

    // -----------------------------------------------------------------------
    // Step 5: sync
    //
    // sync() pushes this device's edits and pulls everyone else's. The phone
    // goes first, so the server has the note when the laptop asks.
    // -----------------------------------------------------------------------
    step("Step 5. Both sync: the laptop gets the note");
    phone.sync();
    laptop.sync();
    show("phone", phoneDb);
    show("laptop", laptopDb);

    // -----------------------------------------------------------------------
    // Step 6: offline, they edit different fields
    //
    // The phone renames the note; the laptop changes its text. Neither knows
    // about the other. After syncing, both edits are kept: Qivot merges field
    // by field, not record by record.
    // -----------------------------------------------------------------------
    step("Step 6. Offline, the phone renames it and the laptop edits the text");
    Note onPhone = find(phoneDb, id);
    onPhone.title = "Groceries";
    onPhone.save();

    Note onLaptop = find(laptopDb, id);
    onLaptop.body = "milk, eggs";
    onLaptop.save();

    show("phone", phoneDb);
    show("laptop", laptopDb);

    step("        ...then they sync: both edits survive");
    phone.sync();
    laptop.sync();
    phone.sync();                 // the phone collects the laptop's edit
    show("phone", phoneDb);
    show("laptop", laptopDb);

    // -----------------------------------------------------------------------
    // Step 7: offline, they edit the same field
    //
    // Only one value can stay. The later edit wins, on every device, even if
    // their clocks disagree. The phone, whose edit lost, is told.
    // -----------------------------------------------------------------------
    step("Step 7. Offline, both rename it; the laptop does it a moment later");
    onPhone = find(phoneDb, id);
    onPhone.title = "Groceries for Monday";
    onPhone.save();

    QThread::msleep(5);           // "a moment later"

    onLaptop = find(laptopDb, id);
    onLaptop.title = "Groceries for Tuesday";
    onLaptop.save();

    phone.sync();
    laptop.sync();
    phone.sync();
    show("phone", phoneDb);
    show("laptop", laptopDb);

    // -----------------------------------------------------------------------
    // Step 8: one deletes, the other edits
    //
    // A delete is final: the note is gone everywhere, and the edit made to it
    // elsewhere is reported as lost.
    // -----------------------------------------------------------------------
    step("Step 8. The laptop deletes the note while the phone edits it");
    onLaptop = find(laptopDb, id);
    if (!onLaptop.remove())
        return 1;

    QThread::msleep(5);

    onPhone = find(phoneDb, id);
    onPhone.body = "milk, eggs, bread";
    onPhone.save();

    laptop.sync();
    phone.sync();
    show("phone", phoneDb);
    show("laptop", laptopDb);

    // -----------------------------------------------------------------------
    // That's offline sync. In a real app:
    //   - use QiSyncHttpTransport and a server (QiSyncServer or server/node);
    //   - call sync.setAutoSync(30 * 1000) instead of sync() by hand;
    //   - listen to QiSync::synced and QiSync::failed for status.
    // See the "Offline sync" section of the README, and examples/syncnotes.
    // -----------------------------------------------------------------------
    std::printf("\nDone. Every device ended up with the same notes.\n");
    return 0;
}
