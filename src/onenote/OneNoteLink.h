#pragma once

#include "OneNoteSync.h"

namespace oneNote {

struct Failure { QString text; };

// An error that OneNote or its helper answered with, instead of no answer at all.
struct DesktopError : Failure { quint32 code; };

struct MobileList {
    QList<quint32> ids;
    // False when the provider has notes on another storage volume that it didn't list.
    bool complete{true};
};

struct MobileReply {
    enum Word { magic, version, stage, error, setup0, count = 9, unchanged, changed, more,
        setResult, sizeResult, getResult, startResult, findResult, setupResult, packetResult,
        resetResult, cleanupResult, newOid, words };
    QByteArray payload;
    QByteArray report;
    quint32 word(qsizetype index) const;
};

MobileReply parseMobileReply(const QByteArray& output);
MobileList mobileList(const MobileReply& reply);

// The two ends of a sync. Both throw Failure.
class DesktopLink {
public:
    virtual ~DesktopLink() = default;
    virtual QByteArray call(const QByteArray& op, const QString& text = {}) = 0;
    virtual QString create(const QString& section, const QString& marker) = 0;
    virtual bool write(const QString& id, const QString& changes, const QByteArray& expected, double date) = 0;
};

class MobileLink {
public:
    virtual ~MobileLink() = default;
    virtual QString identity() = 0;
    virtual MobileList list() = 0;
    virtual QByteArray read(quint32 oid) = 0;
    virtual bool write(quint32 oid, const QByteArray& expected, const QByteArray& contents) = 0;
};

void syncSection(DesktopLink& desktop, MobileLink& mobile, const QString& section, const QString& ledgerPath,
                 const Choices& choices, Result& result);

} // namespace oneNote
