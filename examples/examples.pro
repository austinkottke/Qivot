# Build all examples:
#   tutorial1-5, index - ORM basics: models, queries, joins, indexes
#   tutorial6          - offline sync, step by step (no server needed)
#   schema             - string/composite keys, CHECK, enums, FK cascade,
#                        has-many relations, bulk update, column migrations
#   jsonhttp           - fetch JSON from an HTTP/REST API on a worker thread
#                        and map it into models (offline via a local server)
#   syncnotes          - offline sync from the command line: devices edit
#                        notes offline, then merge through a sync server

TEMPLATE = subdirs

SUBDIRS += \
    tutorial1 \
    tutorial2 \
    tutorial3 \
    tutorial4 \
    tutorial5 \
    tutorial6 \
    schema \
    migrations \
    relations \
    keyset \
    asyncquery \
    manytomany \
    dashboard \
    prefetch \
    savepoints \
    jsonnested \
    jsonhttp \
    syncnotes \
    qmlmodel \
    reactive \
    infinitescroll \
    fluxo \
    lexica \
    clinic \
    erp \
    contacts \
    forms \
    multidb \
    vision \
    index
