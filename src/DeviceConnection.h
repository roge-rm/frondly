#pragma once

#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <QHostAddress>
#include <QList>
#include <QObject>
#include <QTcpServer>
#include <QTimer>
#include <QUdpSocket>

#include "PalmEndpoint.h"
#include "PollenLink.h"
#include "Rescue.h"
#include "PocketPc.h"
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
    QString model{};  // empty if it isn't known
};

// Palm names are in the handheld's own encoding.
QString handheldName(const std::string& name);

struct SyncTarget {
    QString profile;
    qint64 profileId{};      // zero syncs by name and makes a missing profile
    uint32_t profilePcId{};
    Handheld expected;       // empty takes the first handheld, except on a Pocket PC's USB cable, which asks
    bool sendMemos{false};   // the profile's own memos go to a Pocket PC 2003
    bool readOnly{};
    frondSync::BackupPlan backup{};
    bool restorePalm{};
    bool includePrivate{};
    std::string rulesId{};
    bool coordinated{}, previewAll{};
};

class DeviceConnection : public QObject {
    Q_OBJECT

 public:
    enum class Mode { palmNetwork, palmSerial, activeSync, palmUsb, pocketPc, windowsMobileUsb,
                      palmIr, pocketPcIr, windowsMobileIr };
    static bool infrared(Mode m) { return m == Mode::palmIr || m == Mode::pocketPcIr || m == Mode::windowsMobileIr; }
    static bool legacy(Mode m) { return m == Mode::pocketPc || m == Mode::pocketPcIr; }
    QString pollenStatus() const { return pollenPort ? pollenPort->status() : QString{}; }
    // A Pocket PC on a USB cable, before Windows Mobile 5 (pocketPc) or from it on (windowsMobileUsb).
    static bool usesPocketPcCable(Mode mode) { return mode == Mode::pocketPc || mode == Mode::windowsMobileUsb; }
    // Every kind of ActiveSync, over IP or a USB cable.
    static bool usesActiveSync(Mode mode) { return mode == Mode::activeSync || usesPocketPcCable(mode) || mode == Mode::pocketPcIr || mode == Mode::windowsMobileIr; }

    explicit DeviceConnection(quint16 activeSyncPort = 990, QObject* parent = nullptr);
    ~DeviceConnection() override;

    // For a direct USB cable, serialPort is the USB port the handheld is plugged into, or empty for the only one there is.
    QString start(Mode mode, const SyncTarget& target, const QString& serialPort,
                  const QHostAddress& host, const QHostAddress& device, PollenAddress pollen = {});
#ifdef FRONDLY_PALM_USB
    // Where palmUsb looks for a Palm's ports instead of asking Linux. For the next start.
    void setUsbPorts(std::function<QList<PalmUsbPort>()> ports);
#endif
#ifdef FRONDLY_POCKET_PC
    // How a Pocket PC's port is opened instead of on a real cable. For the next start.
    void setPocketPcOpen(PocketPcOpen open) { pocketPcOpen = std::move(open); }
    // The link and session for a Pocket PC's cable instead of the mode's own. For the next start.
    void setHandheldKind(HandheldKind kind) { otherKind = std::move(kind); }
#endif
    // Whether a Pocket PC on a USB cable still has to hang up, which takes up to 5 seconds after a sync or requestStop.
    bool hangsUp() const;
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
    // Whether a handheld is syncing. Not while it connects, waits to be unlocked or waits for the answer to handheldQuestion.
    bool syncing() const;
    // Whether the handheld has connected since start.
    bool answered() const { return (pollenPort && pollenPort->linked()) || !channels.empty() || (mode == Mode::palmUsb && palm.Running()) || (usesPocketPcCable(mode) && active && active->connections); }
    // Answers the open handheldQuestion.
    void answerHandheld(bool use);
    // Answers the open passwordQuestion. An empty one cancels. The text is wiped.
    void answerPassword(QString& password);
    // Cancels the open unlock wait, which ends the connection like requestStop.
    void cancelUnlock();
    // Whether the handheld is checking a password, which can take 2 minutes after a few wrong ones.
    bool checkingPassword() const { return active && active->passwordSent; }
    // Whether the last connection ended because the password question or the unlock wait was cancelled.
    bool passwordCancelled() const;
    // The last handheld assigned to the profile since start.
    Handheld handheld() const;
    // What the last sync left out while the rest of it went on, or nothing if all of it worked.
    QString leftOut() const;
    // False if the last sync left out more than backups.
    bool upToDate() const;

    void answerRescue(quint64 id, const QString& parent);

 signals:
    void rulePreview(quint64 id, const QString& summary, int choices);
    void restorePreview(quint64 id, const QString& summary);
    void rescuePreview(quint64 id, const QString& inventory);
    void statusChanged(const QString& status);
    void linkIsKept();
    void stopped();
    void partnershipRequested();
    // Another handheld than expected connected. A new or reset Palm has an empty key. On a Pocket PC's USB cable
    // the first one is asked about too, with nothing expected.
    void handheldQuestion(const Handheld& expected, const Handheld& connected);
    void handheldQuestionClosed();
    // The handheld has a password. name is the handheld's, or its model, or empty. wrongTries counts the wrong
    // answers so far. A new question replaces the open one.
    void passwordQuestion(const QString& name, int wrongTries);
    void passwordQuestionClosed();
    // Windows Mobile 6 has a password, which only its own screen takes.
    void unlockWaitStarted();
    void unlockWaitEnded();
    // The user chose this handheld and it is now assigned to the profile.
    void handheldReplaced(const Handheld& handheld);

 private:
    struct Channel {
        QIODevice* io;
        frondSync::SyncPipe* pipe;
        std::shared_ptr<frondSync::SyncPipe> keepAlive;
    };

    void poll();
    bool pollInfrared();
    void pollUsb();
    bool pumpUsb();
    void endUsb();
    void endPocketPc();
#ifdef FRONDLY_POCKET_PC
    void startPocketPc(PocketPcOpen open);
#endif
    void startSession();  // starts active
    void endSession();
    std::optional<std::u16string> askPassword(const frondSync::ActiveSyncSession::PasswordQuestion& asked,
                                              const std::function<bool()>& ended);
    void forgetPassword();  // needs handheldMutex
    void closeLink();
    void keepLink();
    void finishStop();
    // False if the handheld has started over, so its new connection doesn't belong to this session.
    bool accept(QTcpServer& server, bool airSync);
    void handheldLeft();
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
    std::unique_ptr<PollenLink> pollenPort;
    std::unique_ptr<::HandheldLink> infraredCe;
    QElapsedTimer infraredClosing;
    quint64 infraredSyncs{};
    std::shared_ptr<frondSync::ActiveSyncSession> active;  // shared with a Pocket PC's link
#ifdef FRONDLY_POCKET_PC
    PocketPcOpen pocketPcOpen;
    PocketPcOpen pocketPcReopen;  // for another try with the open connection
    HandheldKind cableKind;
    std::optional<HandheldKind> otherKind;
    bool afterCut{false};         // the last link didn't end by hanging up
    int unreadyLinks{0};          // in a row that ended because port 990 didn't answer
    bool reopened{false};         // after a link the handheld didn't answer, once a start
    std::unique_ptr<PocketPcLink> pocketPc;
#endif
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
    std::string chooseRescue(const std::string& inventory, const std::function<bool()>& alive, bool restore = false, int choices = 0);
    quint64 rescueId{};
    std::optional<QString> rescueParent;

    // Shared with the engine's thread.
    mutable std::mutex handheldMutex;
    std::condition_variable handheldAnswered;
    bool checkFirst{};
    Handheld expected, connected, current;
    QString problem;
    bool behind{false};
    std::optional<bool> answer;
    quint64 question{0};  // counts questions, so an answer can't reach a later one
    bool questionOpen{false}, stopping{false}, accepted{false}, replaced{false};
    quint64 shownQuestion{0};  // zero when none is shown, UI thread only

    // The password question, also under handheldMutex.
    std::optional<std::u16string> password;  // the answer, kept for the automatic tries of one connection
    bool passwordReusable{false};            // the next question of this session can take it without asking
    bool passwordOpen{false}, passwordAnswered{false};
    bool admitted{false};                    // the session got past every password check
    quint64 passwordNumber{0};
    QString passwordName;
    int passwordTries{0};
    bool unlockWaiting{false};
    quint64 shownPassword{0};                // zero when none is shown, UI thread only
    bool shownUnlock{false};                 // UI thread only
    bool cancelledPassword{false};           // the same, also for the unlock wait
};
