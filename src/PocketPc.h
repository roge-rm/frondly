#pragma once

// A handheld before Windows Mobile 5 (Pocket PC 2003) on a USB cable: finding its serial port, opening it and
// moving its bytes for Frond's link, with no pppd.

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
};

// The handhelds with the USB ID of Pocket PC 2003, which Windows Mobile 5 shares.
QList<PocketPcPort> pocketPcPorts(const QString& folder = "/sys/bus/usb/devices");
// The older handheld in this USB port, or with no port the only one there is. problem says why there is none.
std::optional<PocketPcPort> choosePocketPc(const QList<PocketPcPort>& ports, const QString& socket, QString& problem);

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
};
// Runs on the link's thread and can take several seconds.
using PocketPcOpen = std::function<PocketPcFiles(const PocketPcStop&)>;
// Makes the handheld start a connection, as taking it out of the cradle and putting it back does.
PocketPcFiles openPocketPc(const QString& socket, const PocketPcStop& stop);

// Runs Frond's link for one connection on a thread of its own.
class PocketPcLink {
 public:
    PocketPcLink(std::shared_ptr<frondSync::ActiveSyncSession> session, PocketPcOpen open);
    // Cuts the link if it's still up.
    ~PocketPcLink();
    PocketPcLink(const PocketPcLink&) = delete;
    PocketPcLink& operator=(const PocketPcLink&) = delete;

    bool finished() const;
    // Waits until the handheld has hung up, for up to 5 seconds or so. The session has to have ended.
    void finish();
    // Whether the handheld started a new connection in the middle of this one. The port is then still open.
    bool restarted() const;
    // The open port for the next link, once.
    PocketPcFiles takePort();

 private:
    struct State;
    std::shared_ptr<State> state;
};
