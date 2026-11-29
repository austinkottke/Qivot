#ifndef QIVOT_H
#define QIVOT_H

/* DQuest general header file*/
#include <qierror.h>
#include <qilog.h>
#include <qimodel.h>
#include <qilistwriter.h>
#include <qistream.h>
#include <qijoin.h>
#include <qifieldref.h>
#include <qicolumns.h>
#include <qirelation.h>
#include <qikeyset.h>
#include <qiconnectionpool.h>
#include <qiftsindex.h>
#include <qitransaction.h>
#include <qimigrator.h>
#include <qirecorder.h>
#include <qivalidation.h>
#include <qischema.h>
#include <qijsonmapper.h>
#include <qicbormapper.h>
#include <qiulid.h>
#include <qisyncreplica.h>
#include <qisyncwire.h>
#include <qisynchub.h>
#include <qisync.h>
// Note: <qiasync.h> is intentionally NOT included here — it depends on
// QtConcurrent. Include it explicitly (and add QT += concurrent) where needed.

#endif // QIVOT_H
