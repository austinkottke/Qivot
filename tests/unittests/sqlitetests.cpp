#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>
#include <limits>
#include <QThread>
#include <QTemporaryDir>
#include <QFile>
#include <QDir>
#include <qijsonmapper.h>
#include <qicbormapper.h>
#include <qitransaction.h>
#include <qifieldref.h>
#include <qirelation.h>
#include <qikeyset.h>
#include <qimigrator.h>
#include <qirecorder.h>
#include <qiconnectionpool.h>
#include <qiasync.h>
#include <qilog.h>
#include <qilistmodel.h>
#include "sqlitetests.h"

// ---- models for the later-feature tests ----------------------------------

// Custom field type + converter (QI_DECLARE_CONVERTER).
struct Rgb { int r = 0, g = 0, b = 0; };
Q_DECLARE_METATYPE(Rgb)
static QVariant rgbToStorage(const Rgb &c) {
    return QStringLiteral("%1,%2,%3").arg(c.r).arg(c.g).arg(c.b);
}
static Rgb rgbFromStorage(const QVariant &v) {
    const QStringList p = v.toString().split(',');
    return Rgb{ p.value(0).toInt(), p.value(1).toInt(), p.value(2).toInt() };
}
QI_DECLARE_CONVERTER(Rgb, rgbToStorage, rgbFromStorage)

class Swatch : public QiModel {
    QI_MODEL
public:
    QiField<QString> swatchName;
    QiField<Rgb>     color;
};
QI_DECLARE_MODEL(Swatch, "swatch", QI_FIELD(swatchName), QI_FIELD_AS(color, "TEXT"));

// Lifecycle hooks + auto timestamps + soft delete.
static int g_afterSaveCount = 0;
class Tracked : public QiModel {
    QI_MODEL
public:
    QiField<QString>   trackTitle;
    QiField<QDateTime> createdAt;
    QiField<QDateTime> updatedAt;
    QiField<QDateTime> deletedAt;
    void afterSave(bool created) override { Q_UNUSED(created); g_afterSaveCount++; }
    bool beforeRemove() override { return trackTitle->toString() != QLatin1String("locked"); }
};
QI_DECLARE_MODEL(Tracked, "tracked",
                 QI_FIELD(trackTitle), QI_FIELD(createdAt),
                 QI_FIELD(updatedAt), QI_FIELD(deletedAt));

// Bidirectional many-to-many.
class LabelM;
class PostM : public QiModel {
    QI_MODEL
public:
    QiField<QString> postTitle;
    QI_MANY_TO_MANY(LabelM, labels, "postm_labelm")
};
QI_DECLARE_MODEL(PostM, "postm", QI_FIELD(postTitle));

class LabelM : public QiModel {
    QI_MODEL
public:
    QiField<QString> labelName;
    QI_MANY_TO_MANY(PostM, posts, "postm_labelm")
};
QI_DECLARE_MODEL(LabelM, "labelm", QI_FIELD(labelName));

// A model with a meaningful string primary key and NO auto-increment id column.
class Contact : public QiModel {
    QI_MODEL
public:
    QiField<QString> contactId;
    QiField<QString> name;
};
QI_DECLARE_MODEL_NOID(Contact, "contact",
                      QI_FIELD(contactId, QiPrimary | QiNotNull),
                      QI_FIELD(name));

// Composite primary key (two QiPrimary columns, no auto id).
class Enrollment : public QiModel {
    QI_MODEL
public:
    QiField<QString> studentId;
    QiField<QString> courseId;
    QiField<int>     grade;
};
QI_DECLARE_MODEL_NOID(Enrollment, "enrollment",
                      QI_FIELD(studentId, QiPrimary | QiNotNull),
                      QI_FIELD(courseId,  QiPrimary | QiNotNull),
                      QI_FIELD(grade));

// Foreign key with an ON DELETE CASCADE action, referencing an integer id.
class Author : public QiModel {
    QI_MODEL
public:
    QiField<QString> name;
};
QI_DECLARE_MODEL(Author, "author", QI_FIELD(name));

class Book : public QiModel {
    QI_MODEL
public:
    QiField<QString>                  title;
    QiForeignKey<Author, QiFkCascade> author;   // ON DELETE CASCADE
};
QI_DECLARE_MODEL(Book, "book", QI_FIELD(title), QI_FIELD(author));

// Foreign key that references a model with a custom string primary key.
class Team : public QiModel {
    QI_MODEL
public:
    QiField<QString> teamId;
    QiField<QString> teamName;
};
QI_DECLARE_MODEL_NOID(Team, "team",
                      QI_FIELD(teamId, QiPrimary | QiNotNull),
                      QI_FIELD(teamName));

class Member : public QiModel {
    QI_MODEL
public:
    QiField<QString>   memberName;
    QiForeignKey<Team> team;
};
QI_DECLARE_MODEL(Member, "member", QI_FIELD(memberName), QI_FIELD(team));

// #5 CHECK constraint
class Product : public QiModel {
    QI_MODEL
public:
    QiField<QString> sku;
    QiField<int>     qty;
};
QI_DECLARE_MODEL(Product, "product",
                 QI_FIELD(sku, QiNotNull),
                 QI_FIELD(qty, QiCheck("qty >= 0")));

// #9 WITHOUT ROWID (needs a primary key)
class Session : public QiModel {
    QI_MODEL
public:
    QiField<QString> token;
    QiField<QString> owner;
};
QI_DECLARE_MODEL_NOID(Session, "session",
                      QI_FIELD(token, QiPrimary | QiNotNull),
                      QI_FIELD(owner));

// #6 reverse relation (has many): a Blog has many Comments
class Blog : public QiModel {
    QI_MODEL
public:
    QiField<QString> blogTitle;
};
QI_DECLARE_MODEL(Blog, "blog", QI_FIELD(blogTitle));

class Comment : public QiModel {
    QI_MODEL
public:
    QiField<QString>   body;
    QiForeignKey<Blog> blog;
};
QI_DECLARE_MODEL(Comment, "comment", QI_FIELD(body), QI_FIELD(blog));

// #7 rename / drop column
class Migrate : public QiModel {
    QI_MODEL
public:
    QiField<QString> oldName;
    QiField<QString> dropMe;
    QiField<int>     keep;
};
QI_DECLARE_MODEL(Migrate, "migrate",
                 QI_FIELD(oldName), QI_FIELD(dropMe), QI_FIELD(keep));

// #8 enum field (stored as its underlying integer)
enum Priority { PrLow = 0, PrMedium = 1, PrHigh = 2 };
class Ticket : public QiModel {
    QI_MODEL
public:
    QiField<QString>   subject;
    QiField<Priority>  priority;
};
QI_DECLARE_MODEL(Ticket, "ticket", QI_FIELD(subject), QI_FIELD(priority));
Q_DECLARE_METATYPE(Priority)

// Per-column SQL type override (QI_FIELD_AS): a raw type, a typeless column.
class Activity : public QiModel {
    QI_MODEL
public:
    QiField<QString> ticketNumber;
    QiField<double>  billed;
    QiField<QString> closedUtc;
    QiField<int>     seq;
};
QI_DECLARE_MODEL(Activity, "activity",
                 QI_FIELD_AS(ticketNumber, "STRING", QiNotNull),
                 QI_FIELD_AS(billed,       "REAL"),
                 QI_FIELD_AS(closedUtc,    ""),        // typeless column
                 QI_FIELD(seq));                       // normal -> INTEGER

// Structured JSON fields: nested object + array held in memory, saved as TEXT.
class Doc : public QiModel {
    QI_MODEL
public:
    QiField<QString>     docName;
    QiField<QJsonObject> meta;
    QiField<QJsonArray>  tags;
};
QI_DECLARE_MODEL(Doc, "doc", QI_FIELD(docName), QI_FIELD(meta), QI_FIELD(tags));

// One field of every supported type, for typeRoundTrip().
class RtAll : public QiModel {
    QI_MODEL
public:
    QiField<int>          i;
    QiField<uint>         u;
    QiField<qlonglong>    ll;
    QiField<qulonglong>   ull;
    QiField<float>        f;
    QiField<double>       d;
    QiField<bool>         b;
    QiField<QString>      s;
    QiField<QStringList>  sl;
    QiField<QDateTime>    dt;
    QiField<QDate>        day;
    QiField<QTime>        tm;
    QiField<QByteArray>   bytes;
    QiField<QJsonObject>  jo;
    QiField<QJsonArray>   ja;
    QiField<QVariantMap>  vm;
    QiField<QVariantList> vl;
    QiField<Priority>     pr;
};
QI_DECLARE_MODEL(RtAll, "rt_all",
                 QI_FIELD(i), QI_FIELD(u), QI_FIELD(ll), QI_FIELD(ull), QI_FIELD(f), QI_FIELD(d),
                 QI_FIELD(b), QI_FIELD(s), QI_FIELD(sl), QI_FIELD(dt), QI_FIELD(day), QI_FIELD(tm),
                 QI_FIELD(bytes), QI_FIELD(jo), QI_FIELD(ja), QI_FIELD(vm), QI_FIELD(vl),
                 QI_FIELD(pr));

SqliteTests::SqliteTests(QObject* parent) : QObject(parent)
{
}

// For loadSkipsUnknownColumns(): the table gets a column this model never declares.
class SkipGadget : public QiModel {
    QI_MODEL
public:
    QiField<QString> name;
    QiField<int>     weight;
};
QI_DECLARE_MODEL(SkipGadget, "skip_gadget", QI_FIELD(name), QI_FIELD(weight));

// For saveModelWithOnlyAnId(): a table that is nothing but its key (a lookup a
// foreign key points at). The model lists QiModel's own id as its one field.
class IdOnly : public QiModel {
    QI_MODEL
public:
};
QI_DECLARE_MODEL_NOID(IdOnly, "id_only", QI_FIELD(id));

void SqliteTests::initTestCase()
{
    verifyCreateTable();
    foreignKey();

    QiConnection defaultConnection = QiConnection::defaultConnection();

    db = QSqlDatabase::addDatabase("QSQLITE");
    db.setDatabaseName( "tests.db" );

    QVERIFY( db.open() );

    QVERIFY( !defaultConnection.isOpen());
    QVERIFY (connect.open(db) );

    QVERIFY(defaultConnection.isOpen()); // connect become default connection

    QiSql sql = connect.sql();


    QVERIFY( sql.createTableIfNotExists<Model1>() );

    QVERIFY( sql.exists(qiMetaInfo<Model1>() ) );

    QVERIFY( sql.dropTable(qiMetaInfo<Model1>()) );

    QVERIFY( !sql.exists(qiMetaInfo<Model1>() ) );

    QVERIFY( sql.createTableIfNotExists<Model1>() );

    QVERIFY ( connect.addModel<Model1>() );
    QVERIFY ( connect.addModel<Model2>() );
    QVERIFY (!connect.addModel<Model1>() );
    QVERIFY (!connect.addModel<Model3>() );
    QVERIFY ( connect.addModel<Model4>() );
    QVERIFY ( connect.addModel<User>() );
    QVERIFY ( connect.addModel<Config>() );
    QVERIFY ( connect.addModel<ExamResult>() );
    QVERIFY ( connect.addModel<AllType>() );
    QVERIFY ( connect.addModel<HealthCheck>());
    QVERIFY ( connect.addModel<Contact>());   // string PK, no auto id
    QVERIFY ( connect.addModel<Enrollment>()); // composite PK
    QVERIFY ( connect.addModel<Author>());
    QVERIFY ( connect.addModel<Book>());       // FK ON DELETE CASCADE
    QVERIFY ( connect.addModel<Team>());
    QVERIFY ( connect.addModel<Member>());     // FK -> string PK target
    QVERIFY ( connect.addModel<Product>());    // CHECK constraint
    QVERIFY ( connect.addModel<Session>());    // WITHOUT ROWID
    QVERIFY ( connect.addModel<Blog>());
    QVERIFY ( connect.addModel<Comment>());    // has-many
    QVERIFY ( connect.addModel<Migrate>());    // rename/drop column
    QVERIFY ( connect.addModel<Ticket>());     // enum field
    QVERIFY ( connect.addModel<Activity>());   // QI_FIELD_AS type overrides
    QVERIFY ( connect.addModel<Doc>());        // structured JSON fields
    QVERIFY ( connect.addModel<RtAll>());      // every field type (typeRoundTrip)
    QVERIFY ( connect.addModel<Swatch>());     // custom type converter
    QVERIFY ( connect.addModel<Tracked>());    // hooks / timestamps / soft delete
    QVERIFY ( connect.addModel<PostM>());      // many-to-many
    QVERIFY ( connect.addModel<LabelM>());     // many-to-many
    qiWithoutRowid<Session>();                 // create session WITHOUT ROWID

    // Disable FK enforcement while tearing down so a leftover child row from a
    // previous run doesn't block dropping its parent table; restore it after.
    connect.setForeignKeysEnforced(false);
    QVERIFY( connect.dropTables() );
    QVERIFY( connect.createTables() ); // recreate table
    connect.setForeignKeysEnforced(true);

    /* Create index */

    QiIndex<Model1> index1("index1");
    index1 << "key" << "value";

    QVERIFY(connect.createIndex(index1));

    // drop the index
    QVERIFY(connect.dropIndex(index1.name()));
}

void SqliteTests::cleanupTestCase()
{
    connect.close();
}

void SqliteTests::verifyCreateTable(){
    QiSqliteStatement statement;
    QString sql = statement.createTableIfNotExists<Model1>();

    QString answer = "CREATE TABLE IF NOT EXISTS model1  (\n"
    "id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
    "key TEXT NOT NULL,\n"
    "value TEXT \n"
    ");";

    QCOMPARE(sql,answer);

    QString sql2 = statement.createTableIfNotExists<Model2>();
    sql2.replace("model2","model1");
    QCOMPARE(sql,sql2);

    sql = statement.createTableIfNotExists<AllType>();

    QStringList lines = sql.split("\n");

    int n = 8; // no. of field
    QVERIFY(lines.size()  == n +3);

}

void SqliteTests::foreignKey() {
    Model2 model;

    QVERIFY (model.metaInfo()->foreignKeyNameList().size() == 0 );

    QiForeignKey<Model2> key;


    model.key = "test key";
    model.value = "test value";

    key = model;

    QVERIFY(key->key() == "test key");

    QiSqliteStatement statement;
    QString sql = statement.createTableIfNotExists<Config>();


    QString answer = "CREATE TABLE IF NOT EXISTS config  (\n"
    "id INTEGER PRIMARY KEY AUTOINCREMENT,\n"
    "key TEXT ,\n"
    "value TEXT ,\n"
    "uid INTEGER NOT NULL,\n"
    "FOREIGN KEY(uid) REFERENCES user(id)\n"
    ");" ;

    QCOMPARE(sql,answer);

    Config config;
    QVERIFY (config.metaInfo()->foreignKeyNameList().size() == 1 );

}


void SqliteTests::insertInto(){
    QiSqliteStatement statement;
    QiModelMetaInfo *info = qiMetaInfo<Model2>();
    QString sql = statement.insertInto(info,info->fieldNameList());

    QVERIFY( sql == "INSERT INTO model2 (id,key,value) values (:id,:key,:value);" );

    sql = statement.replaceInto(info,info->fieldNameList());
    QVERIFY( sql == "REPLACE INTO model2 (id,key,value) values (:id,:key,:value);" );

    QiConnection connection = QiConnection::defaultConnection();
    QVERIFY (connection.isOpen() );


}

void SqliteTests::qiModelSave(){
    Model1 model1;

    QVERIFY(model1.id->isNull());

    model1.key = "save1";
    model1.value = "value1";

    QVERIFY ( model1.save() );
    QVERIFY (!model1.id->isNull());

    QVariant id = model1.id();

    QVERIFY ( model1.save() );
    QVERIFY ( model1.id() == id);

    QVERIFY ( model1.save(true) ); // Force insert
    QVERIFY ( model1.id() != id); // ID should be changed.
}

void SqliteTests::deleteAll() {
    QiQuery<Model1> query;

    QVERIFY(query.remove());

    int count = query.count();
    QVERIFY(count == 0);

    Model1 model1;
    model1.key = "temp";
    model1.value = "temp value";
    model1.save();

    query = QiQuery<Model1>();
    count = query.count();
    QVERIFY(count == 1);

    count = query.count(); // call it twice
    QVERIFY(count == 1);

    QVERIFY(!model1.id->isNull());
    QVERIFY(model1.remove());
    QVERIFY(model1.id->isNull());
    QVERIFY(query.count() == 0);
    QVERIFY(model1.save());
    QVERIFY(query.count() == 1);

    int id = model1.id().toInt();
    Model1 model1b;
    QVERIFY(model1b.load( QiWhere("id = ",id) ));
//    QVERIFY(model1.id() == model1b.id() );
    QVERIFY(model1.id == model1b.id );

    // DELETE ... LIMIT is a non-standard SQLite extension, only valid when SQLite
    // is built with SQLITE_ENABLE_UPDATE_DELETE_LIMIT (Debian/Ubuntu ship it on;
    // the Qt-bundled SQLite usually doesn't). Exercise the code path but don't
    // assert on the result — either outcome is valid, and asserting one way turns
    // CI red on the other (a QEXPECT_FAIL that passes is an XPASS = a test failure).
    query = QiQuery<Model1>().filter(QiWhere("key = " ,"temp")).limit(1);
    (void) query.remove();

    qDebug() << "delete-with-limit sql :" << query.lastQuery().lastQuery();

    query = QiQuery<Model1>().filter(QiWhere("key" , "=" , "temp"));
    QVERIFY(query.remove());

    qDebug() << query.lastQuery().lastQuery();

    query = QiQuery<Model1>();

    count = query.count();
    QVERIFY(count == 0);


}

void SqliteTests::prepareInitRecords() {
    Model1 model1;
    model1.key = "config1";
    model1.value ="value1";
    QVERIFY ( model1.save(true) );

    model1.key = "config2";
    model1.value ="value2";
    QVERIFY ( model1.save(true) );

    model1.key = "config3";
    model1.value ="value3";
    QVERIFY ( model1.save(true) );

    Model2 model2;
    model2.key = "config1";
    model2.value = "value1";
    QVERIFY(model2.save());

    model2.key = "config2";
    model2.value = "value2";
    QVERIFY(model2.save(true));

    User user;
    user.name = "Ben Lau";
    user.userId = "benlau";

    QVERIFY(!user.save()); // passwd is missed

    user.passwd = "123456";
    QVERIFY (!user.save()); // passwd is too short
    user.passwd = "12345678";
    QVERIFY (user.save());

    Config config;
    config.key = "config1";
    config.value = "value1";
    QVERIFY(!config.save()); // config.uid can not be null

    QVERIFY(config.id->isNull());

    config.uid = user;

    QVERIFY(config.save());

    ExamResult result;
    result.uid = user;
    result.subject = "English";
    result.mark = 50;
    QVERIFY(result.save());

    result.subject = "Maths";
    result.mark = 80;
    QVERIFY(result.save(true));
    QiQuery<ExamResult> examResultQuery;
    QVariant total = examResultQuery.filter(QiWhere("uid = " , user.id )).call("sum",QStringList("mark"));
    QVERIFY(total == 130);
    QVariant avg = examResultQuery.filter(QiWhere("uid = " , user.id() )).call("avg",QStringList("mark"));
    QVERIFY(avg == 65);

}

void SqliteTests::select()
{
    Model1 model1a,model1b;

    QiQuery<Model1> query1 = QiQuery<Model1>().filter(QiWhere("key","=","config1")).limit(1) ;

    QiSqliteStatement statement;
    QString sql = statement.select(query1);

    qDebug() << sql;

    QVERIFY (query1.exec() );
    QVERIFY (query1.next() );

    QVERIFY( query1.recordTo(model1a)) ;

    QVERIFY( !model1a.id->isNull());
    QVERIFY( model1a.key() == "config1");
    QVERIFY( model1a.value() == "value1");

    model1b = query1.record();

    QVERIFY( !model1b.id->isNull());
    QVERIFY( model1b.key() == "config1");
    QVERIFY( model1b.value() == "value1");

    QVERIFY( !query1.next());

}

void SqliteTests::queryAll(){
    QiQuery<Model2> query;

    QiList<Model2> record = query.all();

    QVERIFY(record.size() == 7); // 5 initial record + 2 newly inserted record
    QVERIFY(record.at(0)->key() == "initial0");
    QVERIFY(record.at(0)->value() == "value0");
    QVERIFY(record.at(1)->key() == "initial1");
    QVERIFY(record.at(1)->value() == "value1");

    // Alernative way

    record = Model2::objects().all();
    QVERIFY(record.size() == 7);

}

void SqliteTests::querySelect() {
    QiQuery<Model2> query;

    QiList<Model2> record = query.select("key").all();

    QVERIFY(record.size() == 7); // 5 initial record + 2 newly inserted record
    QVERIFY(record.at(0)->key() == "initial0");
    QVERIFY(record.at(0)->value().isNull()); // It is not loaded
    QVERIFY(record.at(1)->key() == "initial1");
    QVERIFY(record.at(1)->value().isNull()); // It is not loaded

    // Alernative way

    record = Model2::objects().all();
    QVERIFY(record.size() == 7);

}

void SqliteTests::querySelectWhere(){
    QiQuery<HealthCheck> query;

    QVERIFY(query.remove());

    QiList<HealthCheck> list;
    QiListWriter writer(&list);

    writer << "Tester 1 - Alvin" << 180 << 150 << writer.next()
           << "Tester 2 - Ben" << 170 << 120 << writer.next()
           << "Tester 3 - Candy" << 150 << 180 << writer.next()
           << "Tester 4 - David" << 130 << 130 << writer.next();

    list.save();

    query =query.filter(QiWhere("height") == (QiWhere("weight")));
    list = query.all();

    QString sql = query.lastQuery().lastQuery();
    qDebug() << sql;
    QVERIFY(sql == "SELECT ALL * FROM healthcheck WHERE height = weight ;");

    QVERIFY(list.size() == 1); // Tester 4;

    query.reset();
    QVERIFY(query.filter(QiWhere("height") != 130 ).all().size() == 3);
    QVERIFY(query.filter(QiWhere("height").isNot(130) ).all().size() == 3);
    QVERIFY(query.filter(QiWhere("height").is(130) ).all().size() == 1);

    query.reset();
    query =query.filter(QiWhere("height").between(150,170));
    list = query.all();
//    qDebug() << query.lastQuery().lastQuery();
    QVERIFY(list.size() == 2);

    query.reset();
    QList<QVariant> range;
    range << 120 << 130 << 150 << 300;

    query =query.filter(QiWhere("weight").in(range));
    list = query.all();
    qDebug() << query.lastQuery().lastQuery();
    QVERIFY(list.size() == 3);

    query.reset();
    QVERIFY(query.filter(QiWhere("weight").notIn(range)).all().size() == 1);

    QVERIFY(query.filter(QiWhere("name").like("Tester%")).all().size() == 4);
    QVERIFY(query.filter(QiWhere("name").like("Tester")).all().size() == 0);

    QCOMPARE(query.filter(QiWhere("name").glob("Tester*")).all().size() , 4);

    QVERIFY(query.remove());
}

void SqliteTests::foreignKeyLoad() {
    User user;
    user.name = "foreignKeyLoad";
    user.userId = "foreignKeyLoad";
    user.passwd = "12345678";

    QVERIFY(user.save());
    Config config1;
    config1.key = "autoLogin";
    config1.value = "true";
    QVERIFY(!config1.save()); // config.uid can not be null
    QVERIFY(config1.id->isNull());

    QVERIFY(!config1.uid.isLoaded());

    config1.uid = user; // Test can QiForeignKey read from QiModel.
    QVERIFY(config1.save());

    QVERIFY(config1.uid.isLoaded());

    QiQuery<Config> query = QiQuery<Config>().filter(QiWhere("key = ", "autoLogin")).limit(1);

    QVERIFY(query.exec());
    QVERIFY(query.next());

    Config config2 = query.record();
    QVERIFY(config2.key() == "autoLogin");

    QVERIFY(!config2.uid.isLoaded());
    QVERIFY(config2.uid->name() == "foreignKeyLoad");
    QVERIFY(config2.uid.isLoaded());
}

void SqliteTests::model4() {
    Model4 item1,item2;

    item1.key = "test";
    item1.value = "test";
    QVERIFY (item1.save());

//    qDebug() << item1.lastQuery().lastQuery();
    qDebug() << &item1;

    QVERIFY (item2.load(QiWhere("key = ","test")));

    QVERIFY(item2.help == "...");

}

void SqliteTests::datetime() {
    User user1;

    user1.userId = "tester";
    user1.name = "tester";
    user1.passwd = "12345678";

    QDateTime datetime = QDateTime::currentDateTime().toUTC();

    user1.lastLoginTime = datetime;

    QVERIFY(user1.clean());
    QVERIFY(user1.save());

    User user2;
    QVERIFY(user2.load(QiWhere("userId=","tester")));

    // The SQLite driver stores a QDateTime without its time zone, so compare at
    // second precision via a formatted string rather than exact `==` equality
    // (which is driver/version dependent).
    QString format("yyyy-MM-ddThh:mm:ss");
    QVERIFY(user2.lastLoginTime.get().toDateTime().toString(format) == datetime.toString(format));

    QVERIFY(!user2.creationTime->isNull());
}

void SqliteTests::checkTypeSaveAndLoad(){

    QStringList sl;
    sl << "a" << "b" << "c";

    AllType type1,type2;
    type1.d = "1.0";
    QByteArray data(100,'0');
    type1.data = data;
    type1.b = true;
    type1.sl = sl;

    QVERIFY(type1.save());

    QVERIFY(type2.load(QiWhere("id=",type1.id) ) );

    QVERIFY(type2.data == data);
    QVERIFY(type2.d == "1.0");
    QVERIFY(type2.b == true);
    qDebug() << type2.sl;
    QVERIFY(type2.sl == sl);

    // try again

    type1.b = false;

    QVERIFY(type1.save());

    QVERIFY(type2.load(QiWhere("id=",type1.id) ) );

    QVERIFY(type2.b == false);

}

void SqliteTests::queryOrderBy(){
    QiQuery<HealthCheck> query;

    QVERIFY(query.remove());

    QiList<HealthCheck> records;

    QiListWriter writer(&records);

    writer << "tester 1" << 160 << 120 << writer.next()
           << "tester 2" << 120 << 170 << writer.next()
           << "tester 3" << 140 << 110 << writer.next();

    writer.close();
    QVERIFY(records.save());

    QiList<HealthCheck> result = query.all();
    QVERIFY(result.size() == 3);

    result = query.orderBy("height asc").all();

    QVERIFY(result.size() == 3);

    QVERIFY(result.at(0)->name == "tester 2");
    QVERIFY(result.at(2)->name == "tester 1");

    result = query.orderBy("height desc").all();
    QVERIFY(result.at(0)->name == "tester 1");
    QVERIFY(result.at(2)->name == "tester 2");

    result = query.orderBy("weight desc").all();
    QVERIFY(result.at(0)->name == "tester 2");
    QVERIFY(result.at(2)->name == "tester 3");

    result = query.orderBy("weight asc").all();
    QVERIFY(result.at(0)->name == "tester 3");
    QVERIFY(result.at(2)->name == "tester 2");

}

void SqliteTests::join(){
    // Prepare a user and two config records that reference it.
    User user;
    user.userId = "joinUser";
    user.name = "joinUser";
    user.passwd = "12345678";
    QVERIFY(user.save());

    Config config1;
    config1.key = "joinKey1";
    config1.value = "joinValue1";
    config1.uid = user;
    QVERIFY(config1.save());

    Config config2;
    config2.key = "joinKey2";
    config2.value = "joinValue2";
    config2.uid = user;
    QVERIFY(config2.save());

    // A config that references a *different* user - it must NOT be returned.
    User other;
    other.userId = "joinOther";
    other.name = "joinOther";
    other.passwd = "12345678";
    QVERIFY(other.save());

    Config config3;
    config3.key = "joinKey3";
    config3.value = "joinValue3";
    config3.uid = other;
    QVERIFY(config3.save());

    // INNER JOIN with a cross-table filter.
    // SELECT config.<cols> FROM config
    //   INNER JOIN user ON user.id = config.uid
    //   WHERE user.userId = 'joinUser'
    QiQuery<Config> query = QiQuery<Config>()
            .join( QiJoin<User>( QiWhere("user.id") == QiWhere("config.uid") ) )
            .filter( QiWhere("user.userId") == "joinUser" )
            .orderBy("config.key asc");

    QiList<Config> list = query.all();

    QVERIFY(list.size() == 2);
    QVERIFY(list.at(0)->key() == "joinKey1");
    QVERIFY(list.at(1)->key() == "joinKey2");

    // "id" exists on both config and user. The mapped id must be the config's,
    // proving the primary columns were qualified to avoid ambiguity.
    QVERIFY(list.at(0)->id() == config1.id());
    QVERIFY(list.at(1)->id() == config2.id());
    // The foreign key column of config must also be mapped (not user's id).
    QVERIFY(list.at(0)->uid.get() == user.id());

    // COUNT over the join.
    int n = QiQuery<Config>()
            .join( QiJoin<User>( QiWhere("user.id") == QiWhere("config.uid") ) )
            .filter( QiWhere("user.userId") == "joinUser" )
            .count();
    QVERIFY(n == 2);

    // A literal value inside the ON condition must be bound correctly and must
    // not collide with the WHERE clause's placeholders (both would otherwise be
    // ":arg0"). Here the ON restricts the join to config1 only.
    QiList<Config> list2 = QiQuery<Config>()
            .join( QiJoin<User>( (QiWhere("user.id") == QiWhere("config.uid"))
                                 && (QiWhere("config.key") == "joinKey1") ) )
            .filter( QiWhere("user.userId") == "joinUser" )
            .all();
    QVERIFY(list2.size() == 1);
    QVERIFY(list2.at(0)->key() == "joinKey1");

    // LEFT OUTER JOIN: every config still appears (config3 included).
    int total = QiQuery<Config>()
            .join( QiJoin<User>( QiWhere("user.id") == QiWhere("config.uid"),
                                 QiBaseJoin::Left ) )
            .count();
    QVERIFY(total >= 3);

    // --- Auto join: derive the ON condition from the declared foreign key ---
    // Config declares QiForeignKey<User> uid , so join<User>() must produce
    // the same result as the explicit ON above.
    QiList<Config> autoList = Config::objects()
            .join<User>()
            .filter( QiWhere("user.userId") == "joinUser" )
            .orderBy("config.key asc")
            .all();
    QVERIFY(autoList.size() == 2);
    QVERIFY(autoList.at(0)->key() == "joinKey1");
    QVERIFY(autoList.at(1)->key() == "joinKey2");

    // The auto join must also work in the other direction (User -> Config).
    int autoReverse = User::objects()
            .join( QiJoin<Config>() )
            .filter( QiWhere("user.userId") == "joinUser" )
            .count();
    QVERIFY(autoReverse == 2); // joinUser owns config1 and config2

    // --- distinct(): a one-to-many join duplicates the primary row ---
    // joinUser owns two configs, so joining User -> Config yields two identical
    // user rows. distinct() collapses them to one.
    QiList<User> dupRows = User::objects()
            .join( QiJoin<Config>( QiWhere("config.uid") == QiWhere("user.id") ) )
            .filter( QiWhere("user.userId") == "joinUser" )
            .all();
    QVERIFY(dupRows.size() == 2);

    QiList<User> distinctRows = User::objects()
            .join( QiJoin<Config>( QiWhere("config.uid") == QiWhere("user.id") ) )
            .filter( QiWhere("user.userId") == "joinUser" )
            .distinct()
            .all();
    QVERIFY(distinctRows.size() == 1);
    QVERIFY(distinctRows.at(0)->userId->toString() == "joinUser");

    // --- CROSS JOIN: cartesian product ---
    int nConfig = Config::objects().count();
    int nUser   = User::objects().count();
    int cross = Config::objects()
            .join( QiJoin<User>( QiWhere(), QiBaseJoin::Cross ) )
            .count();
    QVERIFY(cross == nConfig * nUser);

    // --- RIGHT OUTER JOIN (only if the SQLite backend supports it >= 3.39) ---
    bool supportsOuter = false;
    {
        QSqlQuery vq(db);
        if (vq.exec("SELECT sqlite_version()") && vq.next()) {
            QStringList parts = vq.value(0).toString().split(".");
            int major = parts.value(0).toInt();
            int minor = parts.value(1).toInt();
            supportsOuter = (major > 3) || (major == 3 && minor >= 39);
        }
    }
    if (supportsOuter) {
        int right = QiQuery<Config>()
                .join( QiJoin<User>( QiWhere("user.id") == QiWhere("config.uid"),
                                     QiBaseJoin::Right ) )
                .count();
        QVERIFY(right >= 3);

        int full = QiQuery<Config>()
                .join( QiJoin<User>( QiWhere("user.id") == QiWhere("config.uid"),
                                     QiBaseJoin::Full ) )
                .count();
        QVERIFY(full >= 3);
    } else {
        qDebug() << "Skipping RIGHT/FULL OUTER JOIN test (SQLite < 3.39)";
    }
}

void SqliteTests::jsonMapper() {
    // --- object -> model, extra keys ignored, missing keys left alone ---
    QJsonObject obj;
    obj["userId"] = "jsonUser";
    obj["name"]   = "Json User";
    obj["passwd"] = "12345678";
    obj["bogusField"] = "should be ignored";   // not a declared field

    User user = QiJsonMapper::map<User>(obj);
    QVERIFY(user.userId->toString() == "jsonUser");
    QVERIFY(user.name->toString()   == "Json User");
    QVERIFY(user.passwd->toString() == "12345678");

    // --- model -> object round trip ---
    QJsonObject out = QiJsonMapper::toJson(&user);
    QVERIFY(out.value("userId").toString() == "jsonUser");
    QVERIFY(out.value("name").toString()   == "Json User");
    QVERIFY(out.contains("id")); // the primary key field is serialized too

    // --- type coercion: ISO date-time string -> QDateTime field ---
    QJsonObject withTime;
    withTime["userId"] = "jsonTime";
    withTime["passwd"] = "12345678";
    withTime["lastLoginTime"] = "2020-01-02T03:04:05";
    User timed = QiJsonMapper::map<User>(withTime);
    QVERIFY(timed.lastLoginTime->toDateTime()
            == QDateTime::fromString("2020-01-02T03:04:05", Qt::ISODate));

    // --- array -> QiList, then persist to the database ---
    QJsonArray arr;
    QJsonObject a; a["userId"] = "jsonA"; a["name"] = "A"; a["passwd"] = "12345678";
    QJsonObject b; b["userId"] = "jsonB"; b["name"] = "B"; b["passwd"] = "12345678";
    arr.append(a);
    arr.append(b);

    QiList<User> list = QiJsonMapper::map<User>(arr);
    QVERIFY(list.size() == 2);
    QVERIFY(list.save());

    User loaded;
    QVERIFY(loaded.load(QiWhere("userId") == "jsonA"));
    QVERIFY(loaded.name->toString() == "A");
}

void SqliteTests::upsert() {
    // First upsert on the natural key "userId" -> INSERT
    User u1;
    u1.userId = "upsertUser";
    u1.name   = "First";
    u1.passwd = "12345678";
    QVERIFY(u1.upsert(QStringList() << "userId"));

    QVariant firstId = u1.id();
    QVERIFY(!firstId.isNull());

    // Second upsert with the SAME natural key but new data -> UPDATE in place
    User u2;
    u2.userId = "upsertUser";
    u2.name   = "Second";
    u2.passwd = "12345678";
    QVERIFY(u2.upsert(QStringList() << "userId"));

    // No duplicate row was created
    int count = User::objects().filter(QiWhere("userId") == "upsertUser").count();
    QVERIFY(count == 1);

    User loaded;
    QVERIFY(loaded.load(QiWhere("userId") == "upsertUser"));
    QVERIFY(loaded.name->toString() == "Second");   // the row was updated
    QVERIFY(loaded.id() == firstId);                 // ...in place: same primary key (non-destructive)
}

void SqliteTests::fts() {
    // Build an FTS5 index over User(userId, name)
    QiFtsIndex<User> idx("user_fts");
    idx << "userId" << "name";
    QVERIFY(connect.createFtsIndex(idx));

    User u1; u1.userId = "fts_alpha"; u1.name = "quick brown fox";   u1.passwd = "12345678";
    QVERIFY(u1.save());
    User u2; u2.userId = "fts_beta";  u2.name = "lazy sleeping dog";  u2.passwd = "12345678";
    QVERIFY(u2.save());

    // MATCH search
    QiList<User> hits = QiQuery<User>().search("user_fts", "brown").all();
    QVERIFY(hits.size() == 1);
    QVERIFY(hits.at(0)->userId->toString() == "fts_alpha");
    QVERIFY(QiQuery<User>().search("user_fts", "dog").all().size() == 1);

    // Update via save() (REPLACE) keeps the index in sync (recursive_triggers)
    u1.name = "swift red panda";
    QVERIFY(u1.save());
    QVERIFY(QiQuery<User>().search("user_fts", "brown").all().size() == 0);  // old term gone
    QVERIFY(QiQuery<User>().search("user_fts", "panda").all().size() == 1);  // new term indexed

    // Update via upsert() (ON CONFLICT DO UPDATE) keeps the index in sync too
    User u3; u3.userId = "fts_beta"; u3.name = "curious cat"; u3.passwd = "12345678";
    QVERIFY(u3.upsert(QStringList() << "userId"));
    QVERIFY(QiQuery<User>().search("user_fts", "dog").all().size() == 0);
    QVERIFY(QiQuery<User>().search("user_fts", "cat").all().size() == 1);

    // Delete removes it from the index
    QVERIFY(u1.remove());
    QVERIFY(QiQuery<User>().search("user_fts", "panda").all().size() == 0);

    // Tear down the index (drops triggers + virtual table)
    QVERIFY(connect.dropFtsIndex("user_fts"));
}

void SqliteTests::transaction() {
    // Rolled-back transaction leaves nothing behind
    {
        QiTransaction tx;
        Model1 m; m.key = "tx_rollback"; m.value = "1";
        QVERIFY(m.save());
        // tx goes out of scope without commit() -> rolled back
    }
    QVERIFY(QiQuery<Model1>().filter(QiWhere("key") == "tx_rollback").count() == 0);

    // Committed transaction persists
    {
        QiTransaction tx;
        Model1 m; m.key = "tx_commit"; m.value = "1";
        QVERIFY(m.save());
        QVERIFY(tx.commit());
    }
    QVERIFY(QiQuery<Model1>().filter(QiWhere("key") == "tx_commit").count() == 1);
}

void SqliteTests::fkEnforcement() {
    // Config.uid is a NOT NULL foreign key to user. With foreign keys enforced,
    // referencing a non-existent user must be rejected.
    Config c;
    c.key = "fk_reject";
    c.value = "x";
    c.uid = QVariant(9999999); // no such user id
    QVERIFY(!c.save());        // FK violation -> save fails

    // A reference to a real user is accepted
    User u; u.userId = "fk_owner"; u.name = "owner"; u.passwd = "12345678";
    QVERIFY(u.save());
    Config ok;
    ok.key = "fk_ok";
    ok.value = "x";
    ok.uid = u;
    QVERIFY(ok.save());
}

void SqliteTests::migration() {
    QiSql sql = connect.sql();
    QSqlQuery q = connect.query();

    // Recreate model1's table missing the "value" column
    QVERIFY(q.exec("DROP TABLE IF EXISTS model1"));
    QVERIFY(q.exec("CREATE TABLE model1 (id INTEGER PRIMARY KEY AUTOINCREMENT, key TEXT)"));

    QStringList before = sql.columnNames(qiMetaInfo<Model1>());
    QVERIFY(before.contains("key"));
    QVERIFY(!before.contains("value"));

    // createTables() should migrate the existing table (ALTER TABLE ADD COLUMN value)
    QVERIFY(connect.createTables());

    QStringList after = sql.columnNames(qiMetaInfo<Model1>());
    QVERIFY(after.contains("value"));

    // The migrated column is usable
    Model1 m; m.key = "migrated"; m.value = "works";
    QVERIFY(m.save());
    Model1 loaded;
    QVERIFY(loaded.load(QiWhere("key") == "migrated"));
    QVERIFY(loaded.value->toString() == "works");
}

void SqliteTests::batchSave() {
    QiList<User> list;

    // Two records with different non-null field sets: this exercises the
    // field-signature grouping (each group reuses its own prepared statement).
    User *u1 = new User(); u1->userId = "batch_one"; u1->name = "one"; u1->passwd = "12345678";
    User *u2 = new User(); u2->userId = "batch_two";                   u2->passwd = "12345678";
    list.append(u1);   // ownership passes to the list
    list.append(u2);

    QVERIFY(list.save());

    // Both persisted, and their ids were assigned back
    QVERIFY(!u1->id->isNull());
    QVERIFY(!u2->id->isNull());
    QVERIFY(u1->id() != u2->id());
    QVERIFY(QiQuery<User>().filter(QiWhere("userId") == "batch_one").count() == 1);
    QVERIFY(QiQuery<User>().filter(QiWhere("userId") == "batch_two").count() == 1);
}

void SqliteTests::errorHandling() {
    // 1. Validation error : clean() rejects, and its message surfaces via lastError()
    User bad;
    bad.userId = "err_user";
    bad.name   = "x";
    bad.passwd = "short";                  // < 8 chars -> clean() fails
    QVERIFY(!bad.save());
    QVERIFY(bad.lastError().type() == QiError::ValidationError);
    QVERIFY(bad.lastError().text() == "password must be at least 8 characters");

    // ...and a successful save clears the error
    bad.passwd = "12345678";
    QVERIFY(bad.save());
    QVERIFY(bad.lastError().type() == QiError::NoError);

    // 2. Statement error : a foreign-key violation
    Config cfg;
    cfg.key   = "err_cfg";
    cfg.value = "v";
    cfg.uid   = QVariant(88888888);        // no such user
    QVERIFY(!cfg.save());
    QVERIFY(cfg.lastError().type() == QiError::StatementError);
    QVERIFY(!cfg.lastError().text().isEmpty());

    // 3. Not found
    User missing;
    QVERIFY(!missing.load(QiWhere("userId") == "no_such_user"));
    QVERIFY(missing.lastError().type() == QiError::NotFound);

    // 4. Connection-level error : an index on a non-existent column
    QiIndex<Model1> badIndex("bad_index");
    badIndex << "no_such_column";
    QVERIFY(!connect.createIndex(badIndex));
    QVERIFY(connect.lastError().type() == QiError::StatementError);
    QVERIFY(!connect.lastError().text().isEmpty());
}

void SqliteTests::queryExtras() {
    // Seed a controlled, isolated set of users (prefix "qx")
    for (int i = 1; i <= 5; i++) {
        User u;
        u.userId = QString("qx%1").arg(i);
        u.name   = (i <= 3) ? "groupA" : "groupB";   // groupA x3, groupB x2
        u.passwd = "12345678";
        QVERIFY(u.save());
    }

    // --- OFFSET + LIMIT + ORDER BY together (also proves the clause order) ---
    QiList<User> page = QiQuery<User>()
            .filter(QiWhere("userId").like("qx%"))
            .orderBy("userId asc")
            .limit(2)
            .offset(1)
            .all();
    QVERIFY(page.size() == 2);
    QVERIFY(page.at(0)->userId->toString() == "qx2");   // qx1 skipped
    QVERIFY(page.at(1)->userId->toString() == "qx3");

    // --- GROUP BY + HAVING + value(int) ---
    // SELECT name, count(*) FROM user WHERE userId like 'qx%'
    //   GROUP BY name HAVING count(*) > 2
    QiQuery<User> grouped = QiQuery<User>()
            .filter(QiWhere("userId").like("qx%"))
            .select(QStringList() << "name" << "count(*)")
            .groupBy("name")
            .having(QiWhere("count(*)") > 2)
            .orderBy("name asc");
    QVERIFY(grouped.exec());
    QVERIFY(grouped.next());
    QVERIFY(grouped.value(0).toString() == "groupA");   // only groupA has > 2
    QVERIFY(grouped.value(1).toInt() == 3);
    QVERIFY(!grouped.next());                            // groupB filtered out by HAVING

    // --- WAL journal mode ---
    QVERIFY(connect.setJournalMode("WAL"));
    QVERIFY(connect.setJournalMode("DELETE"));           // restore for the rest of the suite

    // --- UNIQUE index ---
    QiIndex<User> uq("uq_userid");                       // userId is unique -> succeeds
    uq << "userId";
    uq.setUnique(true);
    QVERIFY(connect.createIndex(uq));

    QiIndex<User> dup("uq_name");                        // name has duplicates (groupA x3)
    dup << "name";
    dup.setUnique(true);
    QVERIFY(!connect.createIndex(dup));                  // fails: proves UNIQUE was applied
    QVERIFY(connect.lastError().type() == QiError::StatementError);

    QVERIFY(connect.dropIndex("uq_userid"));
}

void SqliteTests::fieldRef() {
    // A pointer-to-member resolves to the column name (compiler-checked, no string)
    QVERIFY(qiField(&User::userId).toString() == "userId");
    QVERIFY(qiField(&User::name).toString()   == "name");

    User u;
    u.userId = "fieldRefUser";
    u.name   = "Ada";
    u.passwd = "12345678";
    QVERIFY(u.save());

    // Use it in load() and in a query builder — no hardcoded "userId"
    User loaded;
    QVERIFY(loaded.load( qiField(&User::userId) == "fieldRefUser" ));
    QVERIFY(loaded.name->toString() == "Ada");

    int c = User::objects().filter( qiField(&User::userId) == "fieldRefUser" ).count();
    QVERIFY(c == 1);
}

void SqliteTests::columns() {
    // Each .field is a real member -> renaming a column is a compile error here.
    QVERIFY(User::col().userId.toString() == "userId");
    QVERIFY(User::col().name.toString()   == "name");
    QVERIFY(User::col().id.toString()     == "id");   // built-in primary key

    User a; a.userId = "colUserA"; a.name = "Grace"; a.passwd = "12345678"; QVERIFY(a.save());
    User b; b.userId = "colUserB"; b.name = "Alan";  b.passwd = "12345678"; QVERIFY(b.save());

    // Cache the descriptor once, reuse across a compound query
    auto U = User::col();

    User loaded;
    QVERIFY(loaded.load( U.userId == "colUserA" ));
    QVERIFY(loaded.name->toString() == "Grace");

    int both = User::objects()
                   .filter( U.userId == "colUserA" || U.userId == "colUserB" )
                   .count();
    QVERIFY(both == 2);

    int grace = User::objects()
                    .filter( U.name == "Grace" && U.userId != "colUserB" )
                    .count();
    QVERIFY(grace == 1);

    // Descriptor QiWhere and qiField() QiWhere are interchangeable
    QVERIFY(User::col().userId.toString() == qiField(&User::userId).toString());

    // Type-safe ordering terms
    QVERIFY(User::col().userId.asc()  == "userId asc");
    QVERIFY(User::col().name.desc()   == "name desc");

    // ... and they drive orderBy() end to end
    auto ordered = User::objects()
                       .filter( U.userId == "colUserA" || U.userId == "colUserB" )
                       .orderBy( User::col().userId.desc() )
                       .all();
    QVERIFY(ordered.size() == 2);
    QVERIFY(ordered.at(0)->userId->toString() == "colUserB");   // desc: B before A
}

void SqliteTests::logging() {
    // Capture into function-static storage so the installed handler never
    // dangles, even if a QVERIFY returns early.
    static QStringList capLines;
    static QList<int>  capLevels;
    capLines.clear();
    capLevels.clear();
    QiLog::setHandler([](QiLog::Level lvl, int, const QString &line) {
        capLevels << lvl;
        capLines  << line;
    });

    // 1) Enabled: statements are captured, timestamped and tagged [SQL ].
    QiLog::enableAll();
    User u; u.userId = "logUser"; u.name = "Log"; u.passwd = "12345678";
    QVERIFY(u.save());
    int c = User::objects().filter( User::col().userId == "logUser" ).count();
    QVERIFY(c == 1);

    bool sawSelect = false, sawSqlTag = false, sawTimestamp = false;
    for (const QString &l : capLines) {
        if (l.contains("SELECT"))  sawSelect = true;
        if (l.contains("[SQL ]"))  sawSqlTag = true;
        if (l.contains("] DEBUG ") || l.contains("] INFO ")) sawTimestamp = true;
    }
    QVERIFY(sawSelect);
    QVERIFY(sawSqlTag);
    QVERIFY(sawTimestamp);

    // 2) Category filter: with only Connection enabled, a SELECT logs no SQL.
    capLines.clear();
    QiLog::setCategories(QiLog::Connection);
    (void) User::objects().filter( User::col().userId == "logUser" ).count();
    for (const QString &l : capLines)
        QVERIFY(!l.contains("[SQL ]"));

    // 3) Level filter: at Error, a successful (Debug) query is silent, but a
    //    failing statement is still captured.
    capLines.clear();
    QiLog::setCategories(QiLog::AllCategories);
    QiLog::setLevel(QiLog::Error);
    (void) User::objects().filter( User::col().userId == "logUser" ).count();
    QVERIFY(capLines.isEmpty());

    User bad; bad.userId = "badUser"; bad.name = "Bad"; bad.passwd = "short"; // < 8 chars
    QVERIFY(!bad.save());   // clean() validation fails -> a Model ERROR line
    bool sawError = false;
    for (const QString &l : capLines)
        if (l.contains("ERROR")) sawError = true;
    QVERIFY(sawError);

    // Restore global logger to its default (off) state.
    QiLog::setHandler(nullptr);
    QiLog::setEnabled(false);
    QiLog::setLevel(QiLog::Debug);
    QiLog::setCategories(QiLog::AllCategories);
}

void SqliteTests::noAutoId() {
    // 1) DDL: a text PRIMARY KEY, no AUTOINCREMENT, and no hidden id column.
    QiSqliteStatement stmt;
    QString sql = stmt.createTableIfNotExists(qiMetaInfo<Contact>());
    QVERIFY(sql.contains("contactId TEXT"));
    QVERIFY(sql.contains("PRIMARY KEY"));
    QVERIFY(!sql.contains("AUTOINCREMENT"));         // invalid on a TEXT PK
    QVERIFY(!sql.contains("id INTEGER"));            // no auto id column

    // Column descriptors work for the string key.
    QVERIFY(Contact::col().contactId.toString() == "contactId");

    // 2) Round-trip keyed entirely on the string id.
    Contact a; a.contactId = "01HXULIDAAAA"; a.name = "Ada"; QVERIFY(a.save());
    Contact b; b.contactId = "01HXULIDBBBB"; b.name = "Linus"; QVERIFY(b.save());

    Contact loaded;
    QVERIFY(loaded.load( Contact::col().contactId == "01HXULIDAAAA" ));
    QVERIFY(loaded.name->toString() == "Ada");
    QVERIFY(Contact::objects().count() == 2);

    // 3) save() updates the existing row in place (REPLACE on the string PK).
    a.name = "Ada L.";
    QVERIFY(a.save());
    QVERIFY(Contact::objects().count() == 2);        // not a new row
    Contact reloaded;
    QVERIFY(reloaded.load( Contact::col().contactId == "01HXULIDAAAA" ));
    QVERIFY(reloaded.name->toString() == "Ada L.");

    // 4) remove() works via the declared primary key (no id column).
    QVERIFY(reloaded.remove());
    QVERIFY(Contact::objects().count() == 1);
    QVERIFY(Contact::objects().filter( Contact::col().contactId == "01HXULIDBBBB" ).count() == 1);
}

void SqliteTests::bulkUpdate() {
    User a; a.userId = "bu1"; a.name = "bulkOld"; a.passwd = "12345678"; QVERIFY(a.save());
    User b; b.userId = "bu2"; b.name = "bulkOld"; b.passwd = "12345678"; QVERIFY(b.save());

    // One statement updates both matching rows, no per-row load.
    int changed = User::objects()
                      .filter( User::col().name == "bulkOld" )
                      .update({ {"name", "bulkNew"} });
    QVERIFY(changed == 2);
    QVERIFY(User::objects().filter( User::col().name == "bulkNew" ).count() == 2);
    QVERIFY(User::objects().filter( User::col().name == "bulkOld" ).count() == 0);

    // Empty map is a no-op.
    QVERIFY(User::objects().filter( User::col().name == "bulkNew" ).update({}) == 0);

    (void) User::objects().filter( User::col().name == "bulkNew" ).remove();
}

void SqliteTests::compositeKey() {
    QiSqliteStatement stmt;
    QString sql = stmt.createTableIfNotExists(qiMetaInfo<Enrollment>());
    QVERIFY(sql.contains("PRIMARY KEY (studentId, courseId)"));   // table-level
    QVERIFY(!sql.contains("id INTEGER"));                          // no auto id
    QVERIFY(!sql.contains("studentId TEXT NOT NULL PRIMARY KEY")); // not per-column

    Enrollment e1; e1.studentId="s1"; e1.courseId="c1"; e1.grade=90; QVERIFY(e1.save());
    Enrollment e2; e2.studentId="s1"; e2.courseId="c2"; e2.grade=80; QVERIFY(e2.save());
    QVERIFY(Enrollment::objects().count() == 2);

    // Same composite key -> REPLACE in place, not a new row.
    Enrollment e1b; e1b.studentId="s1"; e1b.courseId="c1"; e1b.grade=95; QVERIFY(e1b.save());
    QVERIFY(Enrollment::objects().count() == 2);

    Enrollment loaded;
    QVERIFY(loaded.load( Enrollment::col().studentId == "s1" && Enrollment::col().courseId == "c1" ));
    QVERIFY(loaded.grade->toInt() == 95);

    // remove() matches on the whole composite key.
    QVERIFY(loaded.remove());
    QVERIFY(Enrollment::objects().count() == 1);
    QVERIFY(Enrollment::objects().filter( Enrollment::col().courseId == "c2" ).count() == 1);
}

void SqliteTests::foreignKeyActions() {
    QiSqliteStatement stmt;

    // 1) FK references the target's id and carries the ON DELETE action.
    QString bookSql = stmt.createTableIfNotExists(qiMetaInfo<Book>());
    QVERIFY(bookSql.contains("FOREIGN KEY(author) REFERENCES author(id)"));
    QVERIFY(bookSql.contains("ON DELETE CASCADE"));

    // 2) FK references a custom string primary key (not "id").
    QString memSql = stmt.createTableIfNotExists(qiMetaInfo<Member>());
    QVERIFY(memSql.contains("FOREIGN KEY(team) REFERENCES team(teamId)"));

    // 3) ON DELETE CASCADE actually cascades.
    Author au; au.name = "Ada"; QVERIFY(au.save());
    Book bk; bk.title = "ORM Internals"; bk.author = au; QVERIFY(bk.save());
    QVERIFY(Book::objects().filter( Book::col().title == "ORM Internals" ).count() == 1);
    QVERIFY(au.remove());   // cascades to the book
    QVERIFY(Book::objects().filter( Book::col().title == "ORM Internals" ).count() == 0);

    // 4) FK to a string-PK target: assign stores the key, lazy-load resolves it.
    Team t; t.teamId = "TEAM-X"; t.teamName = "X-Team"; QVERIFY(t.save());
    Member m; m.memberName = "Bob"; m.team = t; QVERIFY(m.save());
    Member ml;
    QVERIFY(ml.load( Member::col().memberName == "Bob" ));
    QVERIFY(ml.team->teamName->toString() == "X-Team");   // resolved via teamId
}

void SqliteTests::checkConstraint() {
    QiSqliteStatement stmt;
    QString sql = stmt.createTableIfNotExists(qiMetaInfo<Product>());
    QVERIFY(sql.contains("CHECK (qty >= 0)"));

    Product ok; ok.sku = "SKU1"; ok.qty = 5; QVERIFY(ok.save());
    Product bad; bad.sku = "SKU2"; bad.qty = -1;
    QVERIFY(!bad.save());   // violates CHECK (qty >= 0)
    QVERIFY(Product::objects().count() == 1);
}

void SqliteTests::withoutRowid() {
    QiSqliteStatement stmt;
    QString sql = stmt.createTableIfNotExists(qiMetaInfo<Session>());
    QVERIFY(sql.contains("WITHOUT ROWID"));
    QVERIFY(sql.contains("token TEXT NOT NULL PRIMARY KEY"));

    // Round-trips on the string key, same as a normal table.
    Session s; s.token = "tok-abc"; s.owner = "u1"; QVERIFY(s.save());
    Session l;
    QVERIFY(l.load( Session::col().token == "tok-abc" ));
    QVERIFY(l.owner->toString() == "u1");
    QVERIFY(l.remove());
    QVERIFY(Session::objects().count() == 0);
}

void SqliteTests::hasMany() {
    Blog b; b.blogTitle = "Qivot News"; QVERIFY(b.save());
    for (int i = 0; i < 3; i++) {
        Comment c; c.body = QString("c%1").arg(i); c.blog = b; QVERIFY(c.save());
    }
    Blog other; other.blogTitle = "Other"; QVERIFY(other.save());
    Comment oc; oc.body = "elsewhere"; oc.blog = other; QVERIFY(oc.save());

    // One query returns exactly this blog's comments (no per-child load).
    QiList<Comment> comments = qiHasMany<Comment>(b, "blog").all();
    QVERIFY(comments.size() == 3);

    // Composable like any query.
    int n = qiHasMany<Comment>(b, "blog").filter( Comment::col().body == "c1" ).count();
    QVERIFY(n == 1);
}

void SqliteTests::alterColumn() {
    QVERIFY(connect.renameColumn<Migrate>("oldName", "newName"));   // SQLite >= 3.25

    QSqlQuery q = connect.query();
    QVERIFY(q.exec("PRAGMA table_info(migrate)"));
    QStringList cols;
    while (q.next())
        cols << q.value(1).toString();
    QVERIFY(cols.contains("newName"));
    QVERIFY(!cols.contains("oldName"));
    QVERIFY(cols.contains("keep"));

    // DROP COLUMN needs SQLite >= 3.35; Qt's bundled SQLite may be older.
    bool supportsDrop = false;
    {
        QSqlQuery vq(db);
        if (vq.exec("SELECT sqlite_version()") && vq.next()) {
            const QStringList parts = vq.value(0).toString().split(".");
            const int major = parts.value(0).toInt();
            const int minor = parts.value(1).toInt();
            supportsDrop = (major > 3) || (major == 3 && minor >= 35);
        }
    }
    if (supportsDrop) {
        QVERIFY(connect.dropColumn<Migrate>("dropMe"));
        QSqlQuery q2 = connect.query();
        QVERIFY(q2.exec("PRAGMA table_info(migrate)"));
        QStringList cols2;
        while (q2.next())
            cols2 << q2.value(1).toString();
        QVERIFY(!cols2.contains("dropMe"));
    } else {
        qDebug() << "Skipping DROP COLUMN test (SQLite < 3.35)";
    }
}

void SqliteTests::enumField() {
    QiSqliteStatement stmt;
    QString sql = stmt.createTableIfNotExists(qiMetaInfo<Ticket>());
    QVERIFY(sql.contains("priority INTEGER"));   // enum -> integer column

    Ticket t; t.subject = "bug"; t.priority = PrHigh; QVERIFY(t.save());
    Ticket l;
    QVERIFY(l.load( Ticket::col().subject == "bug" ));
    QVERIFY(l.priority->toInt() == PrHigh);

    // Filter by the enum value.
    QVERIFY(Ticket::objects().filter( Ticket::col().priority == PrHigh ).count() == 1);
    QVERIFY(Ticket::objects().filter( Ticket::col().priority == PrLow ).count() == 0);
}

void SqliteTests::fieldTypeOverride() {
    QiSqliteStatement stmt;
    QString sql = stmt.createTableIfNotExists(qiMetaInfo<Activity>());

    QVERIFY(sql.contains("ticketNumber STRING NOT NULL"));   // raw type + clause
    QVERIFY(sql.contains("billed REAL"));                     // REAL, not DOUBLE
    QVERIFY(!sql.contains("billed DOUBLE"));
    QVERIFY(sql.contains("seq INTEGER"));                     // inferred as usual
    QVERIFY(sql.contains("closedUtc,"));                      // typeless: no type slot
    QVERIFY(!sql.contains("closedUtc TEXT"));

    // Values still round-trip (SQLite's flexible typing).
    Activity a;
    a.ticketNumber = "T-1"; a.billed = 12.5; a.closedUtc = "2026-07-21T00:00:00Z"; a.seq = 1;
    QVERIFY(a.save());
    Activity l;
    QVERIFY(l.load( Activity::col().ticketNumber == "T-1" ));
    QVERIFY(qAbs(l.billed->toDouble() - 12.5) < 1e-9);
    QVERIFY(l.closedUtc->toString() == "2026-07-21T00:00:00Z");
    QVERIFY(l.seq->toInt() == 1);
}

void SqliteTests::jsonComplex() {
    QJsonObject src{
        { "docName", "report" },
        { "meta", QJsonObject{
            { "author", "Ada" },
            { "rev", 3 },
            { "nested", QJsonObject{ { "deep", true } } }
        }},
        { "tags", QJsonArray{ "sql", "orm", "json" } }
    };

    // 1) Deserialize a nested document into a model IN MEMORY — nothing persisted.
    Doc d = QiJsonMapper::map<Doc>(src);
    QVERIFY(d.meta->toJsonObject().value("author").toString() == "Ada");
    QVERIFY(d.meta->toJsonObject().value("nested").toObject().value("deep").toBool());
    QVERIFY(d.tags->toJsonArray().size() == 3);
    QVERIFY(Doc::objects().count() == 0);         // not saved yet

    // 2) Mutate the nested structure in memory, then persist when ready.
    QJsonObject m = d.meta->toJsonObject();
    m["rev"] = 4;
    d.meta = m;
    QVERIFY(d.save());
    QVERIFY(Doc::objects().count() == 1);

    // 3) Reload from the DB — nested structure survives the TEXT round-trip.
    Doc l;
    QVERIFY(l.load( Doc::col().docName == "report" ));
    QVERIFY(l.meta->toJsonObject().value("rev").toInt() == 4);
    QVERIFY(l.meta->toJsonObject().value("nested").toObject().value("deep").toBool());
    QVERIFY(l.tags->toJsonArray().size() == 3);

    // 4) Serialize back to JSON — nested object/array embedded, not stringified.
    QJsonObject out = QiJsonMapper::toJson(&l);
    QVERIFY(out.value("meta").isObject());
    QVERIFY(out.value("meta").toObject().value("rev").toInt() == 4);
    QVERIFY(out.value("tags").isArray());
    QVERIFY(out.value("tags").toArray().size() == 3);

    // 5) pure JSON string <-> object, no database involved.
    QByteArray bytes = QJsonDocument(src).toJson(QJsonDocument::Compact);
    Doc d2 = QiJsonMapper::deserialize<Doc>(bytes);          // JSON text -> object
    QVERIFY(d2.meta->toJsonObject().value("author").toString() == "Ada");
    QVERIFY(d2.tags->toJsonArray().size() == 3);

    QByteArray outBytes = QiJsonMapper::serialize(&d2);       // object -> JSON text
    QJsonObject reparsed = QJsonDocument::fromJson(outBytes).object();
    QVERIFY(reparsed.value("docName").toString() == "report");
    QVERIFY(reparsed.value("meta").toObject().value("author").toString() == "Ada");
    QVERIFY(reparsed.value("meta").toObject().value("nested").toObject().value("deep").toBool());
    QVERIFY(reparsed.value("tags").toArray().size() == 3);
}

void SqliteTests::cborMapper() {
    // 1) Every scalar type round-trips, and keeps its native CBOR type.
    const QByteArray blob("\x00\x01\x02\xff binary", 11);
    const QDateTime when = QDateTime::fromString("2026-03-04T05:06:07Z", Qt::ISODate);
    AllType a;
    a.string = "hello";
    a.integer = 42;
    a.d = 2.5;
    a.real = -0.125;
    a.lastModifiedTime = when;
    a.data = blob;
    a.b = true;
    a.sl = QStringList{ "x", "y", "z" };

    const QByteArray bytes = QiCborMapper::serialize(&a);
    const QCborMap raw = QCborValue::fromCbor(bytes).toMap();
    QVERIFY(raw.value(QStringLiteral("string")).isString());
    QVERIFY(raw.value(QStringLiteral("integer")).isInteger());
    QVERIFY(raw.value(QStringLiteral("d")).isDouble());
    QVERIFY(raw.value(QStringLiteral("lastModifiedTime")).isDateTime());   // tag 0, not a plain string
    QVERIFY(raw.value(QStringLiteral("data")).isByteArray());              // raw bytes, not base64
    QVERIFY(raw.value(QStringLiteral("data")).toByteArray() == blob);
    QVERIFY(raw.value(QStringLiteral("b")).isBool());
    QVERIFY(raw.value(QStringLiteral("sl")).isArray());                    // a list, not "x,y,z"
    QVERIFY(raw.value(QStringLiteral("id")).isNull());                     // unsaved: no id yet

    // CBOR is smaller than the same model as compact JSON.
    QVERIFY(bytes.size() < QiJsonMapper::serialize(&a, QJsonDocument::Compact).size());

    AllType back = QiCborMapper::deserialize<AllType>(bytes);
    QVERIFY(back.string->toString() == "hello");
    QVERIFY(back.integer->toInt() == 42);
    QVERIFY(qAbs(back.d->toDouble() - 2.5) < 1e-12);
    QVERIFY(qAbs(back.real->toDouble() + 0.125) < 1e-12);
    QVERIFY(back.lastModifiedTime->toDateTime() == when);
    QVERIFY(back.data->toByteArray() == blob);
    QVERIFY(back.b->toBool());
    QVERIFY(back.sl->toStringList() == (QStringList{ "x", "y", "z" }));

    // 2) An enum field is written as its integer and reads back.
    Ticket t; t.subject = "cbor"; t.priority = PrHigh;
    const QCborMap tmap = QiCborMapper::toCbor(&t);
    QVERIFY(tmap.value(QStringLiteral("priority")).isInteger());
    QVERIFY(tmap.value(QStringLiteral("priority")).toInteger() == PrHigh);
    Ticket tback = QiCborMapper::map<Ticket>(tmap);
    QVERIFY(tback.priority->toInt() == PrHigh);

    // 3) Nested JSON fields are embedded as nested CBOR, not stringified.
    Doc d;
    d.docName = "nested";
    d.meta = QJsonObject{ { "author", "Ada" }, { "inner", QJsonObject{ { "deep", true } } } };
    d.tags = QJsonArray{ "a", "b" };
    const QCborMap dmap = QiCborMapper::toCbor(&d);
    QVERIFY(dmap.value(QStringLiteral("meta")).isMap());
    QVERIFY(dmap.value(QStringLiteral("tags")).isArray());
    Doc dback = QiCborMapper::map<Doc>(dmap);
    QVERIFY(dback.meta->toJsonObject().value("inner").toObject().value("deep").toBool());
    QVERIFY(dback.tags->toJsonArray().size() == 2);

    // 4) A list round-trips and can then be persisted.
    QiSharedList pair;                             // owns its models
    User *u1 = new User; u1->userId = "cborA"; u1->name = "A"; u1->passwd = "12345678";
    User *u2 = new User; u2->userId = "cborB"; u2->name = "B"; u2->passwd = "12345678";
    pair.append(u1);
    pair.append(u2);
    const QByteArray listBytes = QiCborMapper::serialize(pair);
    QiList<User> users = QiCborMapper::deserializeList<User>(listBytes);
    QVERIFY(users.size() == 2);
    QVERIFY(users.save());
    User loaded;
    QVERIFY(loaded.load(QiWhere("userId") == "cborB"));
    QVERIFY(loaded.name->toString() == "B");

    // 5) Reading is forgiving: extra keys ignored, missing keys untouched,
    //    and JSON-style text (ISO date, base64 bytes) is coerced to the field type.
    QCborMap loose;
    loose.insert(QStringLiteral("string"), QStringLiteral("loose"));
    loose.insert(QStringLiteral("lastModifiedTime"), QStringLiteral("2020-01-02T03:04:05"));
    loose.insert(QStringLiteral("data"), QString::fromLatin1(blob.toBase64()));
    loose.insert(QStringLiteral("notAField"), 1);
    AllType l;
    l.integer = 7;                                  // not in the map: left alone
    QVERIFY(QiCborMapper::fromCbor(&l, loose));
    QVERIFY(l.string->toString() == "loose");
    QVERIFY(l.lastModifiedTime->toDateTime()
            == QDateTime::fromString("2020-01-02T03:04:05", Qt::ISODate));
    QVERIFY(l.data->toByteArray() == blob);
    QVERIFY(l.integer->toInt() == 7);

    // 6) CBOR null clears a field; bad bytes report an error and give a default model.
    QCborMap nulls;
    nulls.insert(QStringLiteral("string"), QCborValue(QCborValue::Null));
    AllType n; n.string = "set";
    QiCborMapper::fromCbor(&n, nulls);
    QVERIFY(!n.string->isValid() || n.string->isNull());

    QCborParserError err;
    AllType bad = QiCborMapper::deserialize<AllType>(QByteArray("\xff\x00 not cbor", 11), &err);
    QVERIFY(err.error != QCborError::NoError);
    QVERIFY(!bad.string->isValid() || bad.string->toString().isEmpty());

    // A list cut off halfway is an error, and nothing half-read is returned.
    QCborParserError cut;
    QiList<User> partial = QiCborMapper::deserializeList<User>(listBytes.left(listBytes.size() / 2), &cut);
    QVERIFY(cut.error != QCborError::NoError);
    QVERIFY(partial.size() == 0);

    // The stream reader and the QCborMap path agree.
    QiList<User> viaMap = QiCborMapper::map<User>(QCborValue::fromCbor(listBytes).toArray());
    QVERIFY(viaMap.size() == 2);
    QVERIFY(viaMap.at(1)->name->toString() == "B");
}

// --- typeRoundTrip helpers ---------------------------------------------------

namespace {

/// One value to send through the paths. `value` invalid = leave the field NULL.
struct RtCase {
    QString field;
    QVariant value;
    QVariant expected;          // invalid = same as value
    QString paths = "SJC";      // S = SQLite, J = JSON, C = CBOR
    QString why;                // why a path is left out
};

QString rtShow(const QVariant &v) {
    QString out;
    QDebug(&out).nospace() << v;
    return out.size() > 90 ? out.left(87) + "..." : out;
}

/// Containers in any of their forms (object, map, list, JSON text) as JSON.
QJsonValue rtJson(const QVariant &v) {
    switch (v.userType()) {
    case QMetaType::QJsonObject:  return v.toJsonObject();
    case QMetaType::QJsonArray:   return v.toJsonArray();
    case QMetaType::QVariantMap:  return QJsonObject::fromVariantMap(v.toMap());
    case QMetaType::QVariantList: return QJsonArray::fromVariantList(v.toList());
    case QMetaType::QString:
    case QMetaType::QByteArray: {
        const QJsonDocument doc = QJsonDocument::fromJson(v.toByteArray());
        if (doc.isObject()) return doc.object();
        if (doc.isArray())  return doc.array();
        return QJsonValue(QJsonValue::Undefined);
    }
    default:
        return QJsonValue::fromVariant(v);
    }
}

bool rtIsNull(const QVariant &v) {
    return !v.isValid() || v.isNull();
}

/// TRUE if `got` holds `want` for a field of QMetaType `type`; else says why.
bool rtSame(int type, const QVariant &want, const QVariant &got, QString *why) {
    if (rtIsNull(want)) {
        if (rtIsNull(got))
            return true;
        *why = "expected NULL, got " + rtShow(got);
        return false;
    }
    if (rtIsNull(got)) {
        *why = "came back NULL";
        return false;
    }

    bool same = false;
    switch (type) {
    case QMetaType::Int:
    case QMetaType::LongLong:   same = got.toLongLong() == want.toLongLong(); break;
    case QMetaType::UInt:
    case QMetaType::ULongLong:  same = got.toULongLong() == want.toULongLong(); break;
    case QMetaType::Float:      same = float(got.toDouble()) == want.toFloat(); break;
    case QMetaType::Double:     same = got.toDouble() == want.toDouble(); break;
    case QMetaType::Bool:       same = got.toBool() == want.toBool(); break;
    case QMetaType::QString:    same = got.toString() == want.toString(); break;
    case QMetaType::QStringList:same = got.toStringList() == want.toStringList(); break;
    case QMetaType::QByteArray: same = got.toByteArray() == want.toByteArray(); break;
    case QMetaType::QDate:      same = got.toDate() == want.toDate(); break;
    case QMetaType::QTime:      same = got.toTime() == want.toTime(); break;
    case QMetaType::QDateTime: {
        // The instant must survive; the time zone it is shown in may not.
        QDateTime g = got.toDateTime();
        if (!g.isValid() && got.userType() == QMetaType::QString)
            g = QDateTime::fromString(got.toString(), Qt::ISODateWithMs);
        same = g.isValid() && g.toMSecsSinceEpoch() == want.toDateTime().toMSecsSinceEpoch();
        break;
    }
    case QMetaType::QJsonObject:
    case QMetaType::QJsonArray:
    case QMetaType::QVariantMap:
    case QMetaType::QVariantList:
        same = rtJson(got) == rtJson(want);
        break;
    default:                    // enums: compared as their integer value
        same = got.toLongLong() == want.toLongLong();
        break;
    }
    if (!same)
        *why = "got " + rtShow(got);
    return same;
}

} // namespace

void SqliteTests::typeRoundTrip() {
    const qlonglong big53 = qlonglong(1) << 53;
    const QString unicode = QString::fromUtf8("ünïcödé ✓ 日本語 😀");
    QByteArray allBytes;
    for (int b = 0; b < 256; ++b)
        allBytes.append(char(b));
    const QString lossyJson = "JSON numbers are doubles: integers past 2^53 lose precision (documented)";

    QDateTime offset(QDate(2026, 3, 4), QTime(10, 36, 7, 123), Qt::OffsetFromUTC, 5 * 3600 + 1800);
    QDateTime local(QDate(2026, 7, 1), QTime(9, 0, 0), Qt::LocalTime);

    QVariantMap vmap{ { "k", 1 }, { "s", "x" }, { "list", QVariantList{ 1, "a" } } };
    QJsonObject jobj{ { "k", 1 }, { "s", "x" }, { "n", QJsonValue::Null },
                      { "nested", QJsonObject{ { "a", QJsonArray{ 1, 2, QJsonObject{ { "b", true } } } } } } };

    const QList<RtCase> cases = {
        { "i", 0 }, { "i", -1 }, { "i", std::numeric_limits<int>::max() },
        { "i", std::numeric_limits<int>::min() }, { "i", QVariant() },
        { "u", 0u }, { "u", std::numeric_limits<uint>::max() }, { "u", QVariant() },
        { "ll", qlonglong(0) }, { "ll", qlonglong(-1) }, { "ll", big53 },
        { "ll", big53 + 1, QVariant(), "SC", lossyJson },
        { "ll", std::numeric_limits<qlonglong>::max(), QVariant(), "SC", lossyJson },
        { "ll", std::numeric_limits<qlonglong>::min(), QVariant(), "SC", lossyJson },
        { "ll", QVariant() },
        { "ull", qulonglong(0) }, { "ull", qulonglong(big53) },
        { "ull", qulonglong(std::numeric_limits<qlonglong>::max()), QVariant(), "SC", lossyJson },
        // Not tested: quint64 values past qint64's max. SQLite integers are signed
        // 64-bit, so it returns them as an approximate double; JSON goes through a
        // double; Qt's CBOR integers are signed 64-bit.
        { "ull", QVariant() },
        { "f", 0.0f }, { "f", 1.5f }, { "f", -0.1f }, { "f", 3.4e38f }, { "f", QVariant() },
        { "d", 0.0 }, { "d", 0.1 }, { "d", -2.5 }, { "d", 1e300 }, { "d", 5e-324 }, { "d", QVariant() },
        { "b", true }, { "b", false }, { "b", QVariant() },
        { "s", QString("") }, { "s", "plain" }, { "s", unicode }, { "s", "quote ' \" \\ back" },
        { "s", "line\nbreak\ttab" }, { "s", "a & b \" c" }, { "s", "NULL" },
        { "s", QString(10000, QChar('x')) }, { "s", QVariant() },
        { "sl", QStringList() }, { "sl", QStringList{ "a" } }, { "sl", QStringList{ "a", "b c" } },
        { "sl", QStringList{ "a & b", "say \"hi\"" } },
        // A list holding one empty string is stored as "", like an empty list.
        { "sl", QStringList{ "" }, QStringList(), "SJ", "stored as text" },
        { "sl", QStringList{ "" }, QVariant(), "C" },
        { "sl", QStringList{ "&amp;", "&quot;" } }, { "sl", QStringList{ unicode } }, { "sl", QVariant() },
        { "dt", QDateTime::fromString("2026-03-04T05:06:07.123Z", Qt::ISODateWithMs) },
        { "dt", offset }, { "dt", local },
        { "dt", QDateTime::fromMSecsSinceEpoch(0, Qt::UTC) },
        { "dt", QDateTime(QDate(1900, 1, 1), QTime(0, 0), Qt::UTC) },
        { "dt", QDateTime(QDate(9999, 12, 31), QTime(23, 59, 59, 999), Qt::UTC) },
        { "dt", QVariant() },
        { "day", QDate(2026, 2, 28) }, { "day", QDate(1900, 1, 1) }, { "day", QDate(9999, 12, 31) },
        { "day", QVariant() },
        { "tm", QTime(0, 0) }, { "tm", QTime(23, 59, 59, 999) }, { "tm", QTime(12, 34, 56, 789) },
        { "tm", QVariant() },
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        { "bytes", QByteArray("") },
#else
        // Qt 5's SQLite driver reads a zero-length blob back as a null QByteArray.
        { "bytes", QByteArray(""), QVariant(), "JC", "Qt 5 SQLite: empty blob reads as NULL" },
#endif
        { "bytes", QByteArray("hello") },
        { "bytes", QByteArray("\x00\x01\xff", 3) }, { "bytes", allBytes }, { "bytes", QVariant() },
        { "jo", QJsonObject() }, { "jo", jobj }, { "jo", QVariant() },
        { "ja", QJsonArray() }, { "ja", QJsonArray{ 1, "two", QJsonValue::Null, QJsonObject{ { "a", true } }, QJsonArray{ 3 } } },
        { "ja", QVariant() },
        { "vm", QVariantMap() }, { "vm", vmap }, { "vm", QVariant() },
        { "vl", QVariantList() }, { "vl", QVariantList{ 1, "a", true, vmap } }, { "vl", QVariant() },
        { "pr", QVariant::fromValue(PrLow), 0 }, { "pr", QVariant::fromValue(PrHigh), 2 },
        { "pr", QVariant() },
    };

    QiModelMetaInfo *meta = qiMetaInfo<RtAll>();
    QHash<QString, int> types;
    for (int i = 0; i < meta->size(); ++i)
        types.insert(meta->at(i)->name, meta->at(i)->type);
    QVERIFY(RtAll::objects().remove());

    QStringList failures;
    int checks = 0;
    for (const RtCase &c : cases) {
        QVERIFY2(types.contains(c.field), qPrintable("no field " + c.field));
        const int type = types.value(c.field);
        const QVariant want = c.expected.isValid() ? c.expected : c.value;
        auto check = [&](const QString &path, const RtAll &got) {
            ++checks;
            QString why;
            if (!rtSame(type, want, meta->value(&got, c.field), &why))
                failures << QString("%1 %2 = %3: %4").arg(path, c.field, rtShow(c.value), why);
        };

        RtAll m;
        if (c.value.isValid())
            meta->setValue(&m, c.field, c.value);

        if (c.paths.contains('S')) {
            RtAll l;
            if (!m.save())
                failures << QString("SQLite %1 = %2: save failed: %3")
                                .arg(c.field, rtShow(c.value), m.lastError().text());
            else if (!l.load(QiWhere("id") == m.id()))
                failures << QString("SQLite %1 = %2: load failed").arg(c.field, rtShow(c.value));
            else
                check("SQLite", l);
        }
        if (c.paths.contains('J')) {
            RtAll j;
            QiJsonMapper::fromJson(&j, QJsonDocument::fromJson(QiJsonMapper::serialize(&m)).object());
            check("JSON", j);
        }
        if (c.paths.contains('C'))
            check("CBOR", QiCborMapper::deserialize<RtAll>(QiCborMapper::serialize(&m)));
    }

    for (const QString &f : failures)
        qWarning().noquote() << "round trip:" << f;
    QVERIFY2(failures.isEmpty(),
             qPrintable(QString("%1 of %2 round trips lost data").arg(failures.size()).arg(checks)));
}

void SqliteTests::reactive() {
    // A live model auto-refreshes when its table changes — no manual refresh.
    QiListModel model;
    model.setLive<User>(connect, []{ return User::objects().all(); });
    const int before = model.count();

    User u; u.userId = "reactiveU"; u.name = "R"; u.passwd = "12345678";
    QVERIFY(u.save());
    QVERIFY(model.count() == before);          // notification is deferred to the event loop
    QTest::qWait(30);
    QVERIFY(model.count() == before + 1);       // refreshed automatically after save()

    // A change through a *different* code path (bulk update) also triggers it —
    // here we just prove remove() shrinks the live model on its own.
    User loaded;
    QVERIFY(loaded.load( User::col().userId == "reactiveU" ));
    QVERIFY(loaded.remove());
    QVERIFY(model.count() == before + 1);       // still deferred
    QTest::qWait(30);
    QVERIFY(model.count() == before);           // shrank automatically

    // Bursts coalesce into a single refresh (no per-write storm).
    for (int i = 0; i < 5; i++) {
        User b; b.userId = QString("burst%1").arg(i); b.name = "B"; b.passwd = "12345678";
        QVERIFY(b.save());
    }
    QTest::qWait(30);
    QVERIFY(model.count() == before + 5);
    (void) User::objects().filter( User::col().userId.expr("like", "burst%") ).remove();
    QTest::qWait(30);
    QVERIFY(model.count() == before);
}

void SqliteTests::lazyScroll() {
    // Seed 25 rows.
    QiList<User> seed;
    QiListWriter writer(&seed);
    for (int i = 0; i < 25; i++)
        writer << QString("lazy%1").arg(i, 3, 10, QChar('0')) << "L" << "12345678" << writer.next();
    QVERIFY(seed.save());

    QiLazyListModel model;
    model.setQuery(
        User::objects().filter( User::col().userId.expr("like", "lazy%") )
                       .orderBy( User::col().userId.asc() ),
        10);                                   // 10 rows per page
    model.reset();

    QVERIFY(model.count() == 10);              // first page loaded eagerly
    QVERIFY(!model.atEnd());
    QVERIFY(model.canFetchMore(QModelIndex()));

    model.fetchMore(QModelIndex());
    QVERIFY(model.count() == 20);              // page 2

    model.fetchMore(QModelIndex());
    QVERIFY(model.count() == 25);              // page 3 (short) -> end
    QVERIFY(model.atEnd());
    QVERIFY(!model.canFetchMore(QModelIndex()));

    model.fetchMore(QModelIndex());            // no-op past the end
    QVERIFY(model.count() == 25);

    // data() maps correctly across pages, in order.
    int uidRole = -1;
    const QHash<int, QByteArray> roles = model.roleNames();
    for (auto it = roles.begin(); it != roles.end(); ++it)
        if (it.value() == "userId") uidRole = it.key();
    QVERIFY(uidRole != -1);
    QVERIFY(model.data(model.index(0, 0),  uidRole).toString() == "lazy000");
    QVERIFY(model.data(model.index(24, 0), uidRole).toString() == "lazy024");

    (void) User::objects().filter( User::col().userId.expr("like", "lazy%") ).remove();
}



// ======================= later-feature tests ==============================

void SqliteTests::keysetPaging() {
    for (int i = 0; i < 25; i++) { Ticket t; t.subject = QString("k%1").arg(i); t.priority = 1; QVERIFY(t.save()); }
    QVERIFY(Ticket::objects().count() >= 25);

    QiKeyset<Ticket> pager("id", 10);
    QiList<Ticket> p1 = pager.next();
    QVERIFY(p1.size() == 10);
    const int firstId = p1.at(0)->id->toInt();
    const int lastId  = p1.at(9)->id->toInt();
    QVERIFY(lastId > firstId);                       // ascending
    QVERIFY(!pager.atEnd());

    QiList<Ticket> p2 = pager.next();
    QVERIFY(p2.size() == 10);
    QVERIFY(p2.at(0)->id->toInt() > lastId);          // strictly after the cursor

    // resume from a saved cursor
    const QVariant cursor = pager.cursor();
    QiKeyset<Ticket> resumed("id", 10);
    resumed.seek(cursor);
    QiList<Ticket> p3 = resumed.next();
    QVERIFY(p3.size() > 0);
    QVERIFY(p3.at(0)->id->toInt() > cursor.toInt());

    (void) Ticket::objects().filter( Ticket::col().subject.expr("like", "k%") ).remove();
}

void SqliteTests::migrator() {
    // Scope the connection + migrator so every handle to "migtest" is released
    // before removeDatabase() (otherwise Qt warns it's still in use).
    {
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", "migtest");
    db.setDatabaseName(":memory:");
    QVERIFY(db.open());
    QiConnection c;
    QVERIFY(c.open(db, false));

    QiMigrator m(c);
    m.add(1, "create", [](QiConnection &cc) {
        return cc.query().exec("CREATE TABLE mig (id INTEGER PRIMARY KEY, a TEXT)");
    });
    m.add(2, "add col", [](QiConnection &cc) {
        return cc.query().exec("ALTER TABLE mig ADD COLUMN b TEXT");
    });

    QVERIFY(m.currentVersion() == 0);
    QVERIFY(m.targetVersion() == 2);
    QVERIFY(m.migrate() == 2);                        // applied both
    QVERIFY(m.currentVersion() == 2);
    QVERIFY(m.migrate() == 0);                        // idempotent

    m.add(3, "boom", [](QiConnection &cc) {
        return cc.query().exec("ALTER TABLE does_not_exist ADD COLUMN x TEXT");
    });
    QVERIFY(m.migrate() == -1);                       // failed
    QVERIFY(m.currentVersion() == 2);                 // rolled back, unchanged
    QVERIFY(!m.lastError().isEmpty());
    }   // db / c / m released here

    QSqlDatabase::removeDatabase("migtest");
}

// A private in-memory database for one migrator test.
static bool openMigDb(const QString &name, QiConnection &c) {
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", name);
    db.setDatabaseName(":memory:");
    return db.open() && c.open(db, false);
}

static bool hasColumn(QiConnection &c, const QString &table, const QString &column) {
    QSqlQuery q = c.query();
    q.exec(QString("PRAGMA table_info(%1)").arg(table));
    while (q.next())
        if (q.value(1).toString() == column)
            return true;
    return false;
}

void SqliteTests::migratorSql() {
    {
    QiConnection c;
    QVERIFY(openMigDb("migsql", c));

    QiMigrator m(c);
    m.addSql(1, "create", "CREATE TABLE a (id INTEGER PRIMARY KEY, x TEXT);\n"
                          "CREATE TABLE b (id INTEGER PRIMARY KEY);\n"
                          "INSERT INTO a (x) VALUES ('semi;colon');");
    m.addSql(2, "it's 100%1 an index", "CREATE INDEX a_x ON a (x)");   // quotes and %1 stay as written

    QVERIFY(m.pending().size() == 2);
    QVERIFY(m.migrate() == 2);
    QVERIFY(m.pending().isEmpty());
    QVERIFY(m.currentVersion() == 2);

    QSqlQuery q = c.query();
    QVERIFY(q.exec("SELECT x FROM a") && q.next() && q.value(0).toString() == "semi;colon");

    // Recorded in qivot_migrations, and user_version kept in step.
    QVERIFY(q.exec("SELECT version, name, checksum, applied_at FROM qivot_migrations ORDER BY version"));
    QVERIFY(q.next() && q.value(0).toInt() == 1 && q.value(1).toString() == "create");
    QVERIFY(q.value(2).toString().size() == 64);
    QVERIFY(QDateTime::fromString(q.value(3).toString(), Qt::ISODate).isValid());
    QVERIFY(q.next() && q.value(0).toInt() == 2 && q.value(1).toString() == "it's 100%1 an index");
    QVERIFY(q.exec("PRAGMA user_version") && q.next() && q.value(0).toInt() == 2);

    const QVector<QiMigrator::Migration> st = m.status();
    QVERIFY(st.size() == 2 && st[0].applied && st[0].known && !st[0].changed && st[1].durationMs >= 0);

    // A failing statement in the middle undoes the whole migration.
    m.addSql(3, "half", "CREATE TABLE c (id INTEGER);\nALTER TABLE nope ADD COLUMN y TEXT;");
    QVERIFY(m.migrate() == -1);
    QVERIFY(m.lastError().contains("migration 3"));
    QVERIFY(m.lastError().contains("nope"));
    QVERIFY(!c.sql().database().tables().contains("c"));
    QVERIFY(m.currentVersion() == 2);

    // migrateTo stops where it's told.
    m.addSql(3, "c", "CREATE TABLE c (id INTEGER)");
    m.addSql(4, "d", "CREATE TABLE d (id INTEGER)");
    QVERIFY(m.migrateTo(3) == 1);
    QVERIFY(m.currentVersion() == 3);
    QVERIFY(m.migrate() == 1);
    QVERIFY(m.currentVersion() == 4);
    }
    QSqlDatabase::removeDatabase("migsql");
}

void SqliteTests::migratorFiles() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto write = [&](const QString &name, const QByteArray &text) {
        QFile f(QDir(dir.path()).filePath(name));
        return f.open(QIODevice::WriteOnly) && f.write(text) == text.size();
    };
    QVERIFY(write("0001_create_notes.sql", "CREATE TABLE note (id INTEGER PRIMARY KEY, title TEXT);\r\n"));
    QVERIFY(write("0002_add_body.up.sql", "ALTER TABLE note ADD COLUMN body TEXT;"));
    QVERIFY(write("0002_add_body.down.sql", "ALTER TABLE note DROP COLUMN body;"));
    QVERIFY(write("10_tags.sql",
                  "CREATE TABLE tag (id INTEGER PRIMARY KEY, name TEXT);\n"
                  "-- keep the count current\n"
                  "CREATE TRIGGER tag_touch AFTER INSERT ON tag BEGIN\n"
                  "  UPDATE tag SET name = CASE WHEN new.name IS NULL THEN 'x' ELSE new.name END WHERE id = new.id;\n"
                  "END;\n"));
    {
    QiConnection c;
    QVERIFY(openMigDb("migfiles", c));
    QiMigrator m(c);
    QVERIFY(m.addDirectory(dir.path()) == 3);
    QVERIFY(m.targetVersion() == 10);

    const QVector<QiMigrator::Migration> p = m.pending();
    QVERIFY(p.size() == 3);
    QVERIFY(p[0].name == "create notes");
    QVERIFY(p[1].name == "add body" && p[1].reversible);
    QVERIFY(!p[0].reversible);
    QVERIFY(p[0].checksum == QiMigrator::checksum("CREATE TABLE note (id INTEGER PRIMARY KEY, title TEXT);\n"));

    QVERIFY2(m.migrate() == 3, qPrintable(m.lastError()));
    QVERIFY(hasColumn(c, "note", "body"));
    QSqlQuery q = c.query();
    QVERIFY(q.exec("INSERT INTO tag (name) VALUES (NULL)"));
    QVERIFY(q.exec("SELECT name FROM tag") && q.next() && q.value(0).toString() == "x");
    }
    QSqlDatabase::removeDatabase("migfiles");

    // Bad folders are refused without registering anything.
    QiMigrator bad;
    QVERIFY(bad.addDirectory(dir.path() + "/missing") == -1);
    QVERIFY(write("notes.sql", "SELECT 1"));
    QVERIFY(bad.addDirectory(dir.path()) == -1);
    QVERIFY(bad.lastError().contains("notes.sql"));
    QVERIFY(bad.targetVersion() == 0);
    QVERIFY(QFile::remove(QDir(dir.path()).filePath("notes.sql")));
    QVERIFY(write("0001_again.sql", "SELECT 1"));
    QVERIFY(bad.addDirectory(dir.path()) == -1);
    QVERIFY(bad.lastError().contains("more than one"));
}

void SqliteTests::migratorChecksums() {
    {
    QiConnection c;
    QVERIFY(openMigDb("migsum", c));
    {
        QiMigrator m(c);
        m.addSql(1, "create", "CREATE TABLE s (id INTEGER)");
        QVERIFY(m.migrate() == 1);
    }

    // The same migration, edited after it ran.
    QiMigrator m(c);
    m.addSql(1, "create", "CREATE TABLE s (id INTEGER, extra TEXT)");
    m.addSql(2, "next", "CREATE TABLE t (id INTEGER)");
    QVERIFY(m.changed().size() == 1);
    QVERIFY(m.status()[0].changed);
    QVERIFY(m.migrate() == -1);
    QVERIFY(m.lastError().contains("changed"));
    QVERIFY(!c.sql().database().tables().contains("t"));    // nothing ran

    QVERIFY(m.acceptChecksums());
    QVERIFY(m.changed().isEmpty());
    QVERIFY(m.migrate() == 1);

    // Line endings alone don't count as a change.
    QVERIFY(QiMigrator::checksum("A;\r\nB;") == QiMigrator::checksum("A;\nB;"));
    QVERIFY(QiMigrator::checksum("").isEmpty());
    }
    QSqlDatabase::removeDatabase("migsum");
}

void SqliteTests::migratorRollback() {
    {
    QiConnection c;
    QVERIFY(openMigDb("migdown", c));
    QiMigrator m(c);
    m.addSql(1, "create", "CREATE TABLE r (id INTEGER)", "DROP TABLE r");
    // (An index rather than a column: DROP COLUMN needs SQLite 3.35, newer than Qt 5.15.2's.)
    m.addSql(2, "index", "CREATE INDEX r_id ON r (id)", "DROP INDEX r_id");
    bool downRan = false;
    m.add(3, "code", [](QiConnection &cc) { return cc.query().exec("CREATE TABLE r3 (id INTEGER)"); },
                     [&](QiConnection &cc) { downRan = true; return cc.query().exec("DROP TABLE r3"); });
    QVERIFY(m.migrate() == 3);

    QVERIFY(m.rollback(1) == 2);
    QVERIFY(downRan);
    QVERIFY(m.currentVersion() == 1);
    QSqlQuery idx = c.query();
    QVERIFY(idx.exec("SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' AND name = 'r_id'") && idx.next());
    QCOMPARE(idx.value(0).toInt(), 0);
    idx.finish();
    QVERIFY(!c.sql().database().tables().contains("r3"));
    QSqlQuery q = c.query();
    QVERIFY(q.exec("PRAGMA user_version") && q.next() && q.value(0).toInt() == 1);
    QVERIFY(m.rollback(1) == 0);                // nothing newer

    QVERIFY(m.migrate() == 2);                  // and forward again

    // One step without a down: nothing is undone.
    m.add(4, "one way", [](QiConnection &cc) { return cc.query().exec("CREATE TABLE r4 (id INTEGER)"); });
    QVERIFY(m.migrate() == 1);
    QVERIFY(m.rollback(0) == -1);
    QVERIFY(m.lastError().contains("no down step"));
    QVERIFY(m.currentVersion() == 4);
    QVERIFY(c.sql().database().tables().contains("r3"));
    }
    QSqlDatabase::removeDatabase("migdown");
}

void SqliteTests::migratorUpgrade() {
    {
    // A database migrated by the old user_version-only migrator, at v2.
    QiConnection c;
    QVERIFY(openMigDb("migold", c));
    QSqlQuery q = c.query();
    QVERIFY(q.exec("CREATE TABLE old (id INTEGER PRIMARY KEY, a TEXT, b TEXT)"));
    QVERIFY(q.exec("PRAGMA user_version = 2"));

    QiMigrator m(c);
    m.add(1, "create", [](QiConnection &cc) { return cc.query().exec("CREATE TABLE old (id INTEGER PRIMARY KEY, a TEXT)"); });
    m.add(2, "add b", [](QiConnection &cc) { return cc.query().exec("ALTER TABLE old ADD COLUMN b TEXT"); });
    m.add(3, "add c", [](QiConnection &cc) { return cc.query().exec("ALTER TABLE old ADD COLUMN c TEXT"); });

    QVERIFY(m.currentVersion() == 2);           // read without writing anything
    QVERIFY(m.pending().size() == 1 && m.pending()[0].version == 3);
    QVERIFY(!c.sql().database().tables().contains("qivot_migrations"));

    QVERIFY2(m.migrate() == 1, qPrintable(m.lastError()));   // 1 and 2 are not run again
    QVERIFY(hasColumn(c, "old", "c"));
    QVERIFY(q.exec("SELECT COUNT(*) FROM qivot_migrations") && q.next() && q.value(0).toInt() == 3);
    QVERIFY(q.exec("PRAGMA user_version") && q.next() && q.value(0).toInt() == 3);
    q.finish();

    // A migrator with a table of its own is a separate history: user_version isn't its.
    QiMigrator other(c);
    other.setTable("plugin_migrations");
    other.addSql(1, "plugin", "CREATE TABLE plugin (id INTEGER)");
    QVERIFY(other.currentVersion() == 0 && other.pending().size() == 1);
    QVERIFY(other.migrate() == 1);
    QVERIFY(q.exec("PRAGMA user_version") && q.next() && q.value(0).toInt() == 3);
    QVERIFY(m.currentVersion() == 3 && m.migrate() == 0);
    }
    QSqlDatabase::removeDatabase("migold");

    // A database whose user_version means something else: off, it's left alone.
    {
    QiConnection c;
    QVERIFY(openMigDb("migother", c));
    QSqlQuery q = c.query();
    QVERIFY(q.exec("PRAGMA user_version = 7"));
    QiMigrator m(c);
    m.setUseUserVersion(false);
    QVERIFY(!m.useUserVersion());
    m.addSql(1, "one", "CREATE TABLE one (id INTEGER)");
    QVERIFY(m.currentVersion() == 0 && m.pending().size() == 1);
    QVERIFY(m.migrate() == 1);
    QVERIFY(q.exec("PRAGMA user_version") && q.next() && q.value(0).toInt() == 7);
    q.finish();
    }
    QSqlDatabase::removeDatabase("migother");
}

void SqliteTests::migratorForeignKeys() {
    {
    QiConnection c;
    QVERIFY(openMigDb("migfk", c));
    QSqlQuery q = c.query();
    QVERIFY(q.exec("PRAGMA foreign_keys") && q.next() && q.value(0).toInt() == 1);   // Qivot turns them on
    q.finish();

    QiMigrator m(c);
    m.addSql(1, "tables", "BEGIN;\n"                                    // left out: the migrator has its own
                          "CREATE TABLE parent (id INTEGER PRIMARY KEY, name TEXT);\n"
                          "CREATE TABLE child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES parent(id) ON DELETE CASCADE);\n"
                          "INSERT INTO parent VALUES (1, 'a'), (2, 'b');\n"
                          "INSERT INTO child VALUES (10, 1), (11, 1), (12, 2);\n"
                          "COMMIT;");
    // SQLite's way to change a table: build the new one, copy, drop the old, rename.
    m.addSql(2, "rebuild parent", "CREATE TABLE parent_new (id INTEGER PRIMARY KEY, name TEXT NOT NULL DEFAULT '');\n"
                                  "INSERT INTO parent_new SELECT id, name FROM parent;\n"
                                  "DROP TABLE parent;\n"
                                  "ALTER TABLE parent_new RENAME TO parent;");
    QVERIFY2(m.migrate() == 2, qPrintable(m.lastError()));
    QVERIFY(q.exec("SELECT COUNT(*) FROM child") && q.next() && q.value(0).toInt() == 3);   // nothing cascaded
    QVERIFY(q.exec("PRAGMA foreign_keys") && q.next() && q.value(0).toInt() == 1);          // and back on
    q.finish();

    // One that leaves a child pointing nowhere fails and is undone.
    m.addSql(3, "orphan", "DELETE FROM parent WHERE id = 2");
    QVERIFY(m.migrate() == -1);
    QVERIFY(m.lastError().contains("child"));
    QVERIFY(q.exec("SELECT COUNT(*) FROM parent") && q.next() && q.value(0).toInt() == 2);
    QVERIFY(q.exec("PRAGMA foreign_keys") && q.next() && q.value(0).toInt() == 1);
    q.finish();
    QVERIFY(m.currentVersion() == 2);
    }
    QSqlDatabase::removeDatabase("migfk");
}

void SqliteTests::whereSnakeCase() {
    QiWhere w("author_id = ", 3);
    QCOMPARE(w.op(), QString("="));
    QVERIFY2(w.toString().contains("author_id"), qPrintable(w.toString()));
    QVERIFY(!w.toString().contains("author _id"));
    QiWhere spaced("  created_at >= ", 1);
    QCOMPARE(spaced.op(), QString(">="));
}

void SqliteTests::recorder() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath("app.qrec");
    QVERIFY(!QiRecorder::isRecording());
    QVERIFY(QiRecorder::start(path, 3));          // keep 3 samples of each statement
    QVERIFY(QiRecorder::isRecording());
    for (int i = 0; i < 5; ++i) {
        Model1 m;
        m.key = QString("rec-%1").arg(i);
        m.value = QStringLiteral("it's \"quoted\"");
        QVERIFY(m.save());
    }
    QVERIFY(QiQuery<Model1>().filter(QiWhere("key = ", "rec-1")).count() == 1);
    QiRecorder::stop();
    QVERIFY(!QiRecorder::isRecording());

    QString error;
    const QVector<QiRecorder::Query> qs = QiRecorder::read(path, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    const QiRecorder::Query *insert = nullptr, *count = nullptr;
    for (const QiRecorder::Query &q : qs) {
        if ((q.sql.startsWith("INSERT") || q.sql.startsWith("REPLACE")) && q.sql.contains(Model1::TableName())) insert = &q;
        if (q.sql.contains("count(", Qt::CaseInsensitive) && q.sql.contains(Model1::TableName())) count = &q;
    }
    QVERIFY(insert && count);
    QCOMPARE(insert->driver, QString("QSQLITE"));
    QCOMPARE(insert->runs, qint64(5));             // 3 samples + 2 counted
    QCOMPARE(insert->samples.size(), 3);
    QVERIFY(insert->samples.at(0).values.contains(QVariant("rec-0")));
    QVERIFY(insert->samples.at(0).values.contains(QVariant("it's \"quoted\"")));
    QVERIFY(count->samples.first().values.contains(QVariant("rec-1")));
    QVERIFY(count->samples.first().ms >= 0);

    // Values keep their types through JSON.
    const QDateTime when(QDate(2026, 10, 3), QTime(12, 30, 15, 250), Qt::UTC);
    QCOMPARE(QiRecorder::decode(QiRecorder::encode(when)).toDateTime(), when);
    QCOMPARE(QiRecorder::decode(QiRecorder::encode(QByteArray("\x00\x01b", 3))).toByteArray(), QByteArray("\x00\x01b", 3));
    QCOMPARE(QiRecorder::decode(QJsonValue(42.0).toVariant()).userType(), int(QMetaType::LongLong));
    QVERIFY(QiRecorder::decode(QVariant()).isNull());

    // Nothing is recorded once stopped.
    { Model1 m; m.key = "after"; QVERIFY(m.save()); }
    QCOMPARE(QiRecorder::read(path).size(), qs.size());
}

void SqliteTests::migratorSplit() {
    // Quotes, comments and empty statements.
    QStringList s = QiMigrator::splitStatements(
        "-- header\nCREATE TABLE a (x TEXT DEFAULT ';');\n/* ; */ INSERT INTO a VALUES ('it''s;');;\n"
        "INSERT INTO \"we;ird\" VALUES (1) -- trailing ;\n");
    QVERIFY(s.size() == 3);
    QVERIFY(s[0].endsWith("DEFAULT ';')"));
    QVERIFY(s[1].contains("'it''s;'"));
    QVERIFY(s[2].startsWith("INSERT INTO \"we;ird\""));
    QVERIFY(QiMigrator::splitStatements("-- only a comment\n").isEmpty());

    // PostgreSQL function bodies.
    s = QiMigrator::splitStatements(
        "CREATE FUNCTION f() RETURNS trigger AS $body$ BEGIN NEW.x := 1; RETURN NEW; END; $body$ LANGUAGE plpgsql;\n"
        "DO $$ BEGIN PERFORM 1; END $$;\nSELECT $1;", "QPSQL");
    QVERIFY(s.size() == 3);
    QVERIFY(s[0].endsWith("LANGUAGE plpgsql"));
    QVERIFY(s[1].startsWith("DO $$"));

    // MySQL procedures, with END IF that doesn't close the body, and backslash escapes.
    s = QiMigrator::splitStatements(
        "CREATE PROCEDURE p() BEGIN IF 1 THEN SELECT 1; END IF; SELECT CASE WHEN 1 THEN 2 END; END;\n"
        "INSERT INTO t VALUES ('a\\';b');", "QMYSQL");
    QVERIFY(s.size() == 2);
    QVERIFY(s[0].endsWith("END"));
    QVERIFY(s[1] == "INSERT INTO t VALUES ('a\\';b')");

    // SQL Server: GO separates batches and a procedure keeps its semicolons.
    s = QiMigrator::splitStatements(
        "CREATE TABLE [a;b] (id INT);\nGO\nCREATE PROCEDURE p AS SELECT 1; SELECT 2;\ngo\nSELECT 3", "QODBC");
    QVERIFY(s.size() == 3);
    QVERIFY(s[0] == "CREATE TABLE [a;b] (id INT)");
    QVERIFY(s[1] == "CREATE PROCEDURE p AS SELECT 1; SELECT 2;");
    QVERIFY(s[2] == "SELECT 3");

    // Opting out.
    s = QiMigrator::splitStatements("-- qivot:no-split\nSELECT 1; SELECT 2;");
    QVERIFY(s.size() == 1);

    // A column named like a keyword doesn't make a table a trigger.
    s = QiMigrator::splitStatements("CREATE TABLE t (trigger_at TEXT, \"begin\" INT); SELECT 1;");
    QVERIFY(s.size() == 2);
}

void SqliteTests::relationsManyToMany() {
    PostM p; p.postTitle = "hello"; QVERIFY(p.save());
    LabelM a; a.labelName = "news"; QVERIFY(a.save());
    LabelM b; b.labelName = "tech"; QVERIFY(b.save());
    LabelM c; c.labelName = "old";  QVERIFY(c.save());

    QVERIFY(p.labels().add(a));
    p.labels() << b << c;
    QVERIFY(p.labels().count() == 3);
    QVERIFY(p.labels().contains(a));
    QVERIFY(p.labels().remove(c));
    QVERIFY(p.labels().count() == 2);
    QVERIFY(!p.labels().contains(c));

    QiList<LabelM> ls = p.labels().all();
    QVERIFY(ls.size() == 2);

    // reverse direction
    QVERIFY(a.posts().count() == 1);
    QVERIFY(a.posts().contains(p));

    // set() replaces the whole set
    QiList<LabelM> just; just.append(new LabelM(c));
    QVERIFY(p.labels().set(just));
    QVERIFY(p.labels().count() == 1);
    QVERIFY(p.labels().contains(c));
}

void SqliteTests::relationsHasManyPrefetch() {
    Blog b1; b1.blogTitle = "pf1"; QVERIFY(b1.save());
    Blog b2; b2.blogTitle = "pf2"; QVERIFY(b2.save());
    for (int i = 0; i < 3; i++) { Comment c; c.body = QString("b1-%1").arg(i); c.blog = b1; QVERIFY(c.save()); }
    for (int i = 0; i < 2; i++) { Comment c; c.body = QString("b2-%1").arg(i); c.blog = b2; QVERIFY(c.save()); }

    QiList<Blog> blogs; blogs.append(new Blog(b1)); blogs.append(new Blog(b2));
    QiPrefetch<Comment> pf = qiPrefetchHasMany<Comment>(blogs, "blog");   // ONE query
    QVERIFY(pf.forKey(b1.id()).size() == 3);
    QVERIFY(pf.forKey(b2.id()).size() == 2);
}

void SqliteTests::converterField() {
    Swatch s; s.swatchName = "sky"; s.color = QVariant::fromValue(Rgb{10, 20, 30}); QVERIFY(s.save());

    Swatch loaded;
    QVERIFY(loaded.load(Swatch::col().id == s.id()));
    Rgb got = qvariant_cast<Rgb>(loaded.color());
    QVERIFY(got.r == 10 && got.g == 20 && got.b == 30);

    // stored form is the TEXT "r,g,b"
    QSqlQuery q = connect.query();
    q.exec(QString("SELECT color FROM swatch WHERE id = %1").arg(s.id().toInt()));
    QVERIFY(q.next());
    QVERIFY(q.value(0).toString() == "10,20,30");
}

void SqliteTests::lifecycleHooks() {
    const int before = g_afterSaveCount;
    Tracked t; t.trackTitle = "a"; QVERIFY(t.save());
    QVERIFY(g_afterSaveCount == before + 1);           // afterSave fired
    t.trackTitle = "b"; QVERIFY(t.save());
    QVERIFY(g_afterSaveCount == before + 2);

    Tracked locked; locked.trackTitle = "locked"; QVERIFY(locked.save());
    QVERIFY(!locked.remove());                          // beforeRemove vetoed
    QVERIFY(Tracked::objects().filter( Tracked::col().trackTitle == "locked" ).count() == 1);
}

void SqliteTests::autoTimestamps() {
    Tracked t; t.trackTitle = "ts"; QVERIFY(t.save());
    QVERIFY(!t.createdAt->isNull());                    // set on insert
    QVERIFY(!t.updatedAt->isNull());                    // set on save
    const QDateTime created = t.createdAt->toDateTime();

    t.trackTitle = "ts2"; QVERIFY(t.save());
    QVERIFY(t.createdAt->toDateTime() == created);      // createdAt unchanged
    QVERIFY(t.updatedAt->toDateTime() >= created);      // updatedAt refreshed
}

void SqliteTests::softDelete() {
    Tracked keep; keep.trackTitle = "keep"; QVERIFY(keep.save());
    Tracked gone; gone.trackTitle = "gone"; QVERIFY(gone.save());

    const int aliveBefore = qiAlive<Tracked>().count();
    const int totalBefore = Tracked::objects().count();
    QVERIFY(gone.softRemove());
    QVERIFY(qiAlive<Tracked>().count()   == aliveBefore - 1);
    QVERIFY(qiTrashed<Tracked>().count() >= 1);
    QVERIFY(Tracked::objects().count()   == totalBefore);   // row still there
}

void SqliteTests::nestedTransaction() {
    Ticket seed; seed.subject = "nt-seed"; seed.priority = 1; QVERIFY(seed.save());
    const int base = Ticket::objects().count();

    {
        QiTransaction outer;
        QVERIFY(outer.depth() == 1);
        Ticket a; a.subject = "nt-outer"; a.priority = 1; QVERIFY(a.save());
        {
            QiTransaction inner;                        // SAVEPOINT
            QVERIFY(inner.depth() == 2);
            Ticket b; b.subject = "nt-inner"; b.priority = 1; QVERIFY(b.save());
            QVERIFY(inner.rollback());                  // undo only b
        }
        QVERIFY(outer.commit());                        // keep a
    }

    QVERIFY(Ticket::objects().count() == base + 1);     // a kept, b gone
    QVERIFY(Ticket::objects().filter( Ticket::col().subject == "nt-outer" ).count() == 1);
    QVERIFY(Ticket::objects().filter( Ticket::col().subject == "nt-inner" ).count() == 0);
    (void) Ticket::objects().filter( Ticket::col().subject.expr("like", "nt-%") ).remove();
}

void SqliteTests::rawTypedQuery() {
    for (int i = 1; i <= 3; i++) { Ticket t; t.subject = QString("raw%1").arg(i); t.priority = i; QVERIFY(t.save()); }

    // window function + subquery, mapped back into typed Ticket objects
    QiList<Ticket> rows = qiRawQuery<Ticket>(
        "SELECT *, row_number() OVER (ORDER BY priority DESC) AS rnk "
        "FROM ticket WHERE subject LIKE ? ORDER BY priority DESC", { QString("raw%") });
    QVERIFY(rows.size() == 3);
    QVERIFY(rows.at(0)->subject->toString() == "raw3");   // highest priority first
    QVERIFY(rows.at(0)->priority->toInt() == 3);

    // IN (subquery)
    QiList<Ticket> hi = qiRawQuery<Ticket>(
        "SELECT * FROM ticket WHERE id IN (SELECT id FROM ticket WHERE priority >= ?)",
        { 3 });
    QVERIFY(hi.size() >= 1);

    (void) Ticket::objects().filter( Ticket::col().subject.expr("like", "raw%") ).remove();
}

void SqliteTests::connectionPool() {
    Ticket t; t.subject = "pool"; t.priority = 1; QVERIFY(t.save());

    QiConnectionPool pool("QSQLITE", "tests.db");
    QiConnection c = pool.connection();
    QVERIFY(c.isOpen());
    QVERIFY(Ticket::objects(c).count() == Ticket::objects().count());   // sees the same data

    (void) Ticket::objects().filter( Ticket::col().subject == "pool" ).remove();
}

void SqliteTests::asyncQuery() {
    Ticket t; t.subject = "async"; t.priority = 1; QVERIFY(t.save());
    const int expected = Ticket::objects().count();

    QiAsync::configure("QSQLITE", "tests.db");
    QFuture<int> f = QiAsync::run([](QiConnection &c) {
        return Ticket::objects(c).count();              // runs on a worker thread
    });
    // Bounded wait: if a worker never gets scheduled (thread-pool starvation on a
    // constrained CI runner), fail with a message instead of hanging f.result() forever.
    for (int waited = 0; !f.isFinished() && waited < 10000; waited += 10) QThread::msleep(10);
    QVERIFY2(f.isFinished(), "async worker never completed within 10s");
    QVERIFY(f.result() == expected);

    // cancellation token
    QiCancelToken token;
    QVERIFY(!token.isCanceled());
    token.cancel();
    QVERIFY(token.isCanceled());

    (void) Ticket::objects().filter( Ticket::col().subject == "async" ).remove();
}


// ---- more later-feature tests --------------------------------------------

void SqliteTests::windowedModel() {
    for (int i = 0; i < 150; i++) {
        Ticket t; t.subject = QString("w%1").arg(i, 3, 10, QChar('0')); t.priority = 1; QVERIFY(t.save());
    }

    QiWindowedListModel model;
    model.setQuery<Ticket>(
        Ticket::objects().filter( Ticket::col().subject.expr("like", "w%") ).orderBy("subject asc"), 50);
    model.refresh();

    // Full count is known up front (one count(*)), even though only a page loaded.
    QVERIFY(model.count() == 150);
    QVERIFY(model.rowCount() == 150);

    // valueAt() fetches the page holding a row on demand — first, last, middle.
    QVERIFY(model.valueAt(0,   "subject").toString() == "w000");
    QVERIFY(model.valueAt(149, "subject").toString() == "w149");
    QVERIFY(model.valueAt(75,  "subject").toString() == "w075");

    // data() maps through the roles the same way a QML ListView would read it.
    int subjRole = -1;
    const QHash<int, QByteArray> roles = model.roleNames();
    for (auto it = roles.begin(); it != roles.end(); ++it)
        if (it.value() == "subject") subjRole = it.key();
    QVERIFY(subjRole != -1);
    QVERIFY(model.data(model.index(0, 0),   subjRole).toString() == "w000");
    QVERIFY(model.data(model.index(149, 0), subjRole).toString() == "w149");

    (void) Ticket::objects().filter( Ticket::col().subject.expr("like", "w%") ).remove();
}

void SqliteTests::prefetchManyToMany() {
    PostM p1; p1.postTitle = "pm1"; QVERIFY(p1.save());
    PostM p2; p2.postTitle = "pm2"; QVERIFY(p2.save());
    LabelM a; a.labelName = "pf-a"; QVERIFY(a.save());
    LabelM b; b.labelName = "pf-b"; QVERIFY(b.save());

    QVERIFY(p1.labels().add(a));
    QVERIFY(p1.labels().add(b));
    QVERIFY(p2.labels().add(a));

    QiList<PostM> posts;
    posts.append(new PostM(p1));
    posts.append(new PostM(p2));

    // Resolves both posts' labels in two queries (join table + targets).
    QiPrefetch<LabelM> pf =
        qiPrefetchManyToMany<LabelM>(posts, "postm_labelm", "postmId", "labelmId");
    QVERIFY(pf.forKey(p1.id()).size() == 2);
    QVERIFY(pf.forKey(p2.id()).size() == 1);
}

void SqliteTests::asyncCancel() {
    QiAsync::configure("QSQLITE", "tests.db");

    QiCancelToken token;
    QFuture<int> f = QiAsync::runCancelable(token,
        [](QiConnection &c, const QiCancelToken &t) -> int {
            Q_UNUSED(c);
            for (int i = 0; i < 2000; i++) {
                if (t.isCanceled()) return -1;     // stop early
                QThread::msleep(2);
            }
            return 2000;
        });

    QThread::msleep(60);      // let the worker get into the loop
    token.cancel();

    // Bounded wait so a starved/never-scheduled worker fails cleanly instead of hanging CI.
    for (int waited = 0; !f.isFinished() && waited < 10000; waited += 10) QThread::msleep(10);
    QVERIFY2(f.isFinished(), "cancelable worker never completed within 10s");
    QVERIFY(f.result() == -1);   // the job noticed the cancel and returned early
}

void SqliteTests::loadSkipsUnknownColumns()
{
    QSqlQuery q(db);
    QVERIFY(q.exec("DROP TABLE IF EXISTS skip_gadget"));
    // "extra" sits before columns the model knows, so a load that stopped at
    // the first unknown column would miss name and weight entirely.
    QVERIFY(q.exec("CREATE TABLE skip_gadget (id INTEGER PRIMARY KEY AUTOINCREMENT, extra TEXT,"
                   " name TEXT, weight INTEGER)"));
    QVERIFY(q.exec("INSERT INTO skip_gadget (extra, name, weight) VALUES ('added later', 'widget', 7)"));

    SkipGadget g;
    QVERIFY(g.load(QiWhere("name = ", "widget")));
    QCOMPARE(QString(g.name), QString("widget"));
    QCOMPARE(int(g.weight), 7);
    QVERIFY(g.id.get().toInt() > 0);

    const auto all = SkipGadget::objects().all();
    QCOMPARE(all.size(), 1);
    QCOMPARE(int(all.at(0)->weight), 7);

    QVERIFY(q.exec("DROP TABLE skip_gadget"));
}

void SqliteTests::saveModelWithOnlyAnId()
{
    // Saving it sets no columns at all, which used to produce the invalid
    // "REPLACE INTO id_only () values ()".
    QSqlQuery q(db);
    QVERIFY(q.exec("DROP TABLE IF EXISTS id_only"));
    QVERIFY(q.exec("CREATE TABLE id_only (id INTEGER PRIMARY KEY AUTOINCREMENT)"));

    IdOnly a, b;
    QVERIFY(a.save());
    QVERIFY(b.save());
    QVERIFY(a.id.get().toInt() > 0);
    QCOMPARE(b.id.get().toInt(), a.id.get().toInt() + 1);

    IdOnly back;
    QVERIFY(back.load(QiWhere("id = ", b.id.get())));
    QCOMPARE(back.id.get().toInt(), b.id.get().toInt());
    QCOMPARE(IdOnly::objects().all().size(), 2);

    QVERIFY(q.exec("DROP TABLE id_only"));
}
