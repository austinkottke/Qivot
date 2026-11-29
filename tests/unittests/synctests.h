#ifndef SYNCTESTS_H
#define SYNCTESTS_H

#include <QObject>

/// Offline sync engine (QiSyncReplica) and ULIDs. Each "device" and the
/// "server" is its own in-memory SQLite database; syncing goes through the
/// same push / pull steps the protocol uses (docs/sync-protocol.md).
class SyncTests : public QObject {
    Q_OBJECT
public:
    explicit SyncTests(QObject *parent = nullptr) : QObject(parent) {}
private slots:
    void ulidFormat();
    void ulidSortsAndIsUnique();
    void rejectsModelsWithoutStringKey();
    void capturesEveryWrite();
    void keyCannotChange();
    void newRecordReachesOtherDevice();
    void differentFieldsBothSurvive();
    void sameFieldLaterEditWins();
    void clockSkewRespectsCausality();
    void deleteIsFinal();
    void deleteMeetsUnsyncedEdit();
    void repeatedPushChangesNothing();
    void childBeforeParent();
    void unknownTableOrColumnRejected();
    void timestampsDontConflict();
    void orphanFollowsDeletedParent();
    void pagedPull();
    void liveModelsHearIncomingChanges();
    void randomEditsConverge();

    // Through the wire: QiSyncHub, QiSync, the JSON format
    void wireValuesRoundTrip();
    void wireRejectsMalformedInput();
    void hubAnswersBadRequests();
    void devicesSyncThroughHub();
    void offlineThenOnline();
    void lostPushReplyIsHarmless();
    void pagedSyncThroughHub();
    void autoSyncAfterLocalEdit();
    void workerThreadSync();
private:
    void runRandomHistory(quint32 seed);
};

#endif // SYNCTESTS_H
