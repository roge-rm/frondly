#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QTcpServer>
#include <QTimer>
#include <QUdpSocket>

#include "PalmEndpoint.h"
#include "sync/ActiveSync.h"

class QIODevice;
class QThread;
#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
#define FRONDLY_PALM_USB
class PalmUsb;
struct PalmUsbPort;
#endif
namespace frondSync { struct ConnectedHandheld; }

// The library's device key, "palm:ID:NAME" or "winmo:GUID", and the name to show.
struct Handheld {
    QString key, name;
};

// Palm names are in the handheld's own encoding.
QString handheldName(const std::string& name);

struct SyncTarget {
    QString profile;
    qint64 profileId{};      // zero syncs by name and makes a missing profile
    uint32_t profilePcId{};
    Handheld expected;       // empty takes the first handheld
};

class DeviceConnection : public QObject {
    Q_OBJECT

 public:
    enum class Mode { palmNetwork, palmSerial, activeSync, palmUsb };

    explicit DeviceConnection(quint16 activeSyncPort = 990, QObject* parent = nullptr);
    ~DeviceConnection() override;

    QString start(Mode mode, const SyncTarget& target, const QString& serialPort,
                  const QHostAddress& host, const QHostAddress& device);
#ifdef FRONDLY_PALM_USB
    // Where palmUsb looks for a Palm's ports instead of asking Linux. For the next start.
    void setUsbPorts(std::function<QList<PalmUsbPort>()> ports);
#endif
    // Why a Palm on the USB cable can't sync yet, or nothing.
    QString usbProblem() const;
    // Keeps the ActiveSync link open after a sync that worked, until stop or until the handheld goes. For the next start.
    void setKeepOpen(bool keep) { keepOpen = keep; }
    // Whether the link is being kept open after its sync.
    bool kept() const { return linkKept; }
    // The handheld on a kept link, or nothing. Its lock is held during each RAPI call, so don't take it on the UI thread.
    std::shared_ptr<frondSync::RapiAccess> keptHandheld() const { return linkKept ? access : nullptr; }
    void stop();
    // The same without waiting for the engine. stopped() follows once it has ended.
    void requestStop();
    bool isOpen() const;
    // Whether a handheld is syncing. Not while it connects or waits for the answer to handheldQuestion.
    bool syncing() const;
    // Whether the handheld has connected since start.
    bool answered() const { return !channels.empty() || (mode == Mode::palmUsb && palm.Running()); }
    // Answers the open handheldQuestion.
    void answerHandheld(bool use);
    // The last handheld assigned to the profile since start.
    Handheld handheld() const;
    // What the last sync left out while the rest of it went on, or nothing if all of it worked.
    QString leftOut() const;
    // False if the last sync left out more than backups.
    bool upToDate() const;

 signals:
    void statusChanged(const QString& status);
    void linkIsKept();
    void stopped();
    void partnershipRequested();
    // Another handheld than expected connected. A new or reset Palm has an empty key.
    void handheldQuestion(const Handheld& expected, const Handheld& connected);
    void handheldQuestionClosed();
    // The user chose this handheld and it is now assigned to the profile.
    void handheldReplaced(const Handheld& handheld);

 private:
    struct Channel {
        QIODevice* io;
        frondSync::SyncPipe* pipe;
        std::shared_ptr<frondSync::SyncPipe> keepAlive;
    };

    void poll();
    void pollUsb();
    bool pumpUsb();
    void endUsb();
    void closeLink();
    void keepLink();
    void finishStop();
    void accept(QTcpServer& server, bool airSync);
    bool pump(Channel& channel);
    bool admit(const frondSync::ConnectedHandheld& connected, const std::function<bool()>& keepAlive);
    void assigned(const frondSync::ConnectedHandheld& connected);
    void reportHandheld();

    const quint16 activeSyncPort;
    Mode mode{Mode::palmNetwork};
    QHostAddress device;
    QTcpServer listener, airListener;
    QUdpSocket wakeup;
    QTimer timer;
    PalmEndpoint palm;
    std::unique_ptr<frondSync::ActiveSyncSession> active;
    std::shared_ptr<frondSync::RapiAccess> access;  // only while the link is to be kept
    bool keepOpen{false}, linkKept{false};
    std::vector<Channel> channels;
    size_t activeChannels{0};
#ifdef FRONDLY_PALM_USB
    std::function<QList<PalmUsbPort>()> usbPorts;
    std::unique_ptr<PalmUsb> usb;
    QString shownUsbProblem;
#endif
    std::unique_ptr<QThread> stopper;  // ends the engine for requestStop, which owns palm and active until then
    bool asked{false};

    // Shared with the engine's thread.
    mutable std::mutex handheldMutex;
    std::condition_variable handheldAnswered;
    Handheld expected, connected, current;
    QString problem;
    bool behind{false};
    std::optional<bool> answer;
    quint64 question{0};  // counts questions, so an answer can't reach a later one
    bool questionOpen{false}, stopping{false}, accepted{false}, replaced{false};
    quint64 shownQuestion{0};  // zero when none is shown, UI thread only
};
