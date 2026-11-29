# HTTP sync test programs (built with -DQIVOT_BUILD_SYNC_TESTS=ON):
#   qivot-sync-testserver  QiSyncServer on the test models, for tests/sync-protocol
#   qivot-sync-e2e         three devices syncing over HTTP
# tools/run-sync-tests.sh builds and runs them against both servers.

add_executable(qivot-sync-testserver testserver.cpp syncmodels.h)
target_link_libraries(qivot-sync-testserver PRIVATE Qivot::syncserver)

add_executable(qivot-sync-e2e e2e.cpp syncmodels.h)
target_link_libraries(qivot-sync-e2e PRIVATE Qivot::syncserver)
