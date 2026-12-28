#pragma once

// A Pocket PC 2003 or Windows Mobile 5 handheld on a USB cable: finding its serial port, opening it and moving its
// bytes for Frond's link, with no pppd. The newer kind is Windows Mobile 5 and the older one is anything before it.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

namespace frondSync { class ActiveSyncSession; }

struct PocketPcPort {
    QString socket;    // the USB port it's plugged into, like "3-3.2", the same each time
    bool newer{};      // has a USB serial number, as Windows Mobile 5 and later have
    QString usb;       // its USB device, a new one each time it's plugged in
    int interface{};
    QString path;      // its serial port, or nothing while the driver is off
    bool manual{};     // select the protocol and port explicitly, leave the USB driver attached
};

// Linux ipaq serial interfaces.
QList<PocketPcPort> pocketPcPorts(const QString& folder = "/sys/bus/usb/devices");
// The handheld of this kind in this USB port, or with no port the only one there is. problem says why there is none.
std::optional<PocketPcPort> choosePocketPc(const QList<PocketPcPort>& ports, const QString& socket, bool newer, QString& problem);

// Whether another running program holds this lock file, which starts with its process ID. Qt's has more lines after it.
bool lockedByProgram(const QString& lockFile);
// What to do when Frondly may not restart the handheld's connection. The folders are where udev reads installed rules.
QString restartDenied(const QStringList& ruleFolders = {"/usr/lib/udev/rules.d", "/usr/local/lib/udev/rules.d", "/etc/udev/rules.d"});

// Takes the next write from the waiting bytes. A write of a multiple of 64 bytes stays in the handheld until more
// comes, so one that ends a PPP frame gets another flag and any other one leaves a byte for the next.
QByteArray nextPocketPcWrite(QByteArray& waiting);

// Ends the opening of a port from another thread.
class PocketPcStop {
 public:
    PocketPcStop();
    void request() const;
    bool requested() const;
    // Whether it was requested within the time, in milliseconds.
    bool wait(int time) const;
    // Set while the handheld has no driver, when the program shouldn't end.
    void setBusy(bool busy) const;
    // Waits until that is over, for up to the time in milliseconds.
    void waitBusy(int time) const;

 private:
    struct State;
    std::shared_ptr<State> state;
};

struct PocketPcFiles {
    int port{-1};     // not blocking, and without line settings
    int usb{-1};      // kept open to keep other copies of Frondly off the handheld
    QString problem;  // why there is no port, or nothing after a stop
    QByteArray received{};  // what the last link had already read from it
    QString noRestart{};    // what to do if it never greets, when it couldn't be restarted
    bool woken{};           // a newer one that was restarted
};
// Runs on the link's thread and can take several seconds.
using PocketPcOpen = std::function<PocketPcFiles(const PocketPcStop&)>;
// What openPocketPc() does to the computer, which a test stands in for.
struct PocketPcSystem {
    std::function<QList<PocketPcPort>()> ports;
    std::function<int(const QString& usb)> openUsb;  // or -1 with errno set
    // Takes DTR off for a while, and returns what went wrong.
    std::function<QString(int usb, int interface, const PocketPcStop&)> restart;
    // Whether the open serial port belongs to the handheld in this USB port.
    std::function<bool(const QString& socket, const QString& path, int port)> owns;
};
PocketPcSystem pocketPcSystem();

// Opens the port and makes the handheld start a connection, as taking it out of the cradle and putting it back does.
// A newer one that may not be restarted is only opened, and greets if it was just plugged in.
PocketPcFiles openPocketPc(const QString& socket, bool newer, const PocketPcStop& stop,
                           const PocketPcSystem& system = pocketPcSystem());

// Frond's link for one connection, of either kind. Only used on one thread. Times are in nanoseconds.
class HandheldLink {
 public:
    enum class State { waiting, negotiating, up, closing, closed };
    virtual ~HandheldLink() = default;
    virtual void FromDevice(const uint8_t* data, size_t size, uint64_t nowNs) = 0;
    virtual size_t ToDevice(uint8_t* data, size_t max, uint64_t nowNs) = 0;
    // Whether the bytes of the last ToDevice may hold the handheld's password.
    virtual bool PasswordOnWire() const = 0;
    virtual void Service(uint64_t nowNs) = 0;
    virtual void Lost() = 0;
    virtual State GetState() const = 0;
};

// What differs between the two kinds of handheld. Each connection gets a new session and a new link.
struct HandheldKind {
    std::function<std::shared_ptr<frondSync::ActiveSyncSession>()> session;
    // Called on the link's thread.
    std::function<std::unique_ptr<HandheldLink>(std::shared_ptr<frondSync::ActiveSyncSession>)> link;
    int greetingMs{0};  // how long the handheld gets to say it's there, or zero for as long as it takes
    int cutGreetingMs{0};  // the same after a link that was cut, when it can take longer
    int wokenGreetingMs{0};  // the same after a restart, with no second try
};
HandheldKind handheldKind(bool newer);
std::unique_ptr<HandheldLink> infraredLink(bool newer, std::shared_ptr<frondSync::ActiveSyncSession> session);

// Runs the link for one connection on a thread of its own.
class PocketPcLink {
 public:
    PocketPcLink(std::shared_ptr<frondSync::ActiveSyncSession> session, const HandheldKind& kind, PocketPcOpen open);
    // Cuts the link if it's still up.
    ~PocketPcLink();
    PocketPcLink(const PocketPcLink&) = delete;
    PocketPcLink& operator=(const PocketPcLink&) = delete;

    bool finished() const;
    // Waits until the handheld has hung up, for up to 5 seconds or so. The session has to have ended.
    void finish();
    // Whether the handheld started a new connection in the middle of this one. The port is then still open.
    bool restarted() const;
    // Whether it ended because the handheld didn't say it's there in time. The port is closed by then.
    bool unanswered() const;
    // Whether its port was opened after restarting a newer handheld. Only known once it has ended.
    bool woken() const;
    // Whether the handheld had answered and the link didn't end by hanging up. One that is still up counts, as
    // destroying this cuts it.
    bool wasCut() const;
    // The open port for the next link, once.
    PocketPcFiles takePort();

 private:
    struct State;
    std::shared_ptr<State> state;
};
