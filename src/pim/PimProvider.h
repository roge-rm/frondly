#pragma once

#include <QList>
#include <QString>

#include "sync/PimRecord.h"

namespace frondly::pim {

enum class Status { ok, unsupported, conflict, unauthorized, retryLater, failed };

struct Error {
    Status status{Status::ok};
    QString message;
};

struct Collection {
    QString id;
    QString label;
    frondSync::PimKind kind{frondSync::PimKind::memos};
    bool writable{true};
    bool deletable{true};
};

struct RemoteRecord {
    QString id;
    QString revision;
    frondSync::PimRecord record;
    bool supported{true};
};

struct Snapshot {
    QList<RemoteRecord> records;
    bool complete{true};
};

struct WriteRequest {
    enum class Operation { create, update, remove };
    Operation operation{Operation::create};
    frondSync::PimRecord record;
    QString id;
    QString expectedRevision;
    QString createKey;
};

class Provider {
 public:
    virtual ~Provider() = default;

    // IDs identify the actual account and collection across restarts and refreshes.
    virtual Error collections(QString& accountId, QList<Collection>& result) = 0;
    virtual Error snapshot(const Collection& collection, Snapshot& result) = 0;

    // Reusing a create key must return the first created record or an explicit error.
    // Update only supported fields after checking the expected revision.
    // Acknowledge a write with the stored content and revision, or the deleted ID.
    // An unsupported request must leave the external record unchanged.
    virtual Error write(const Collection& collection, const WriteRequest& request, RemoteRecord& result) = 0;
};

}  // namespace frondly::pim
