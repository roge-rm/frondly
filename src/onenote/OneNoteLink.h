#pragma once

#include "OneNoteSync.h"

#include <memory>
#include <optional>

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
    virtual QString create(const QString& section, const QString& marker, const QString& schema) = 0;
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

// Files and programs on the handheld. All of them throw Failure, and none may run on the UI thread.
class HandheldFiles {
public:
    virtual ~HandheldFiles() = default;
    // Nothing if the file isn't there.
    virtual std::optional<QByteArray> get(const QString& path) = 0;
    virtual void put(const QString& path, const QByteArray& bytes) = 0;
    // Clears running if the program surely didn't start.
    virtual void run(const QString& path, const QString& args, bool& running) = 0;
    virtual void remove(const QString& path) = 0;
};

// Runs the handheld helper. The wait is for each reply from the helper, in milliseconds.
std::unique_ptr<MobileLink> openMobile(std::unique_ptr<HandheldFiles> handheld, const QByteArray& helper, int wait = 25000);

// The same through a Frond RAPI socket.
std::unique_ptr<MobileLink> openMobile(const QString& socket, const QByteArray& helper, int wait = 25000);

// The unlocked sections of the notebooks stored on this computer.
QList<Section> localSections(DesktopLink& desktop);

void syncSection(DesktopLink& desktop, MobileLink& mobile, const QString& section, const QString& ledgerPath,
                 const Choices& choices, Result& result);

} // namespace oneNote
