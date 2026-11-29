# Console examples — each is a single main.cpp linking the qivot library.
foreach(ex tutorial1 tutorial2 tutorial3 tutorial4 tutorial5 tutorial6 schema jsonnested index)
    add_executable(${ex} ${ex}/main.cpp)
    target_link_libraries(${ex} PRIVATE Qivot::qivot)
endforeach()

# The threaded HTTP importer example needs the network-enabled library.
if(QIVOT_WITH_NETWORK)
    add_executable(jsonhttp jsonhttp/main.cpp)
    target_link_libraries(jsonhttp PRIVATE Qivot::qivot)

    # Offline sync from the command line; `syncnotes serve` when the sync server is built.
    add_executable(syncnotes syncnotes/main.cpp)
    target_link_libraries(syncnotes PRIVATE Qivot::qivot)
    if(TARGET qivotsyncserver)
        target_link_libraries(syncnotes PRIVATE Qivot::syncserver)
        target_compile_definitions(syncnotes PRIVATE SYNCNOTES_WITH_SERVER)
    endif()
endif()

# The QML example (examples/qmlmodel) uses Qt Quick + QML type registration;
# build it with qmake (qmlmodel.pro). See the README.
