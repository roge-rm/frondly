#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

#include "sync/PimRecord.h"

namespace frondly::pim {

// For a write, this also says whether the desktop can have it and whether the next record is worth trying.
enum class Status {
    ok,
    unsupported,   // Not written. The record or collection can't take it.
    rejected,      // Not written. The server refused this record.
    conflict,      // Not written. The desktop record changed, or a create found other content under its key.
    unconfirmed,   // May be written. Only this record is affected.
    unauthorized,  // Not written. Stops the run.
    unavailable,   // Not written, like a rate limit or no connection. Stops the run.
    retryLater,    // May be written. Stops the run.
    failed         // May be written. Stops the run.
};

struct Error {
    Status status{Status::ok};
    QString message;
};

// Sorts an error from the reads before a write is sent. An earlier attempt can still have arrived.
inline Error beforeWrite(Error error, bool retry) {
    if (error.status == Status::retryLater) error.status = Status::unavailable;
    if (error.status == Status::failed || error.status == Status::unconfirmed)
        error.status = retry ? Status::unconfirmed : Status::rejected;
    return error;
}

// Sorts an error from the reads after a write was accepted.
inline Error afterWrite(Error error) {
    const bool stops = error.status == Status::unauthorized || error.status == Status::unavailable ||
                       error.status == Status::retryLater;
    if (error.status != Status::ok) error.status = stops ? Status::retryLater : Status::unconfirmed;
    return error;
}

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
    QString problem{};  // Why the record isn't supported.
    bool otherKind{};   // A task in a calendar of events, or the reverse. Only listed when it has a link.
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
    bool retry{};  // An earlier attempt may have reached the desktop.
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
    // A rejected create also means that no earlier attempt with its key is stored.
    virtual Error write(const Collection& collection, const WriteRequest& request, RemoteRecord& result) = 0;

    // The record as it would read back from the desktop, or nothing if the desktop can't store it.
    virtual std::optional<frondSync::PimRecord> projected(const Collection&, const frondSync::PimRecord& record) const {
        return record;
    }

    // The IDs in the last snapshot that a create with this key made or would make. Empty if they can't be told.
    virtual QStringList createdIds(const Collection&, const QString&) const { return {}; }
};

}  // namespace frondly::pim
