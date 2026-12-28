#pragma once

#include <functional>
#include <vector>

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QList>
#include <QString>

class QSocketNotifier;

struct PalmUsbPort {
    QString device;  // the same for each port of one Palm, and new each time it connects
    int number{};
    QString path;
    bool operator==(const PalmUsbPort& other) const {
        return device == other.device && number == other.number && path == other.path;
    }
    QString socket() const { return device.section('/', -1).section('#', 0, 0); }
};
using PalmUsbPorts = std::function<QList<PalmUsbPort>()>;

// The ports Linux's visor driver has made for Palms on a USB cable, in the driver's order.
QList<PalmUsbPort> palmUsbPorts(const QString& folder = "/sys/bus/usb-serial/devices");

// Waits for a Palm and its first bytes, then moves them for the HotSync. Which port HotSync uses depends on the model,
// so it listens on all of them. Closing one tells the Palm to hang up, so they stay open until the Palm is gone or the
// wait ends. QSerialPort would drop what the Palm sent before the port was opened.
class PalmUsb {
 public:
    explicit PalmUsb(PalmUsbPorts ports);
    ~PalmUsb() { close(); }
    PalmUsb(const PalmUsb&) = delete;
    PalmUsb& operator=(const PalmUsb&) = delete;

    // Whether a HotSync has started. Its first bytes are then the next to read.
    bool look();

    // The rest is for the port the HotSync is on.

    // Calls ready when there is something to read. Linux drops what hasn't been read once the Palm is gone.
    void notify(std::function<void()> ready);
    // Nothing if there is nothing yet.
    QByteArray read(size_t max);
    // Whether the last write is still waiting for room.
    bool sending();
    // Each write starts a USB packet of its own.
    void write(const QByteArray& bytes);
    // Whether the Palm has been unplugged or has ended the connection.
    bool gone();

    // Closes every port and looks for a Palm again. drop throws away what the Palm hasn't taken yet, for a HotSync
    // that was cut short.
    void close(bool drop = false);
    // Why a Palm that is there can't sync, or nothing.
    QString problem() const { return trouble; }
    // How long to wait before the next look, in milliseconds.
    int interval() const;

 private:
    struct Port {
        QString path;
        int file;
        QByteArray first;  // read while looking
    };

    void scan();
    void openPorts(const QList<PalmUsbPort>& ports);
    // Adds what the Palm has sent to the port's first bytes.
    void fill(Port& port, size_t max);
    void send();
    // Drops anything before the first bytes of either kind of HotSync.
    bool started(Port& port);
    void note(const QString& text);
    void log(const Port& port, const char* from, const QByteArray& bytes);

    const PalmUsbPorts find;
    std::vector<Port> open;
    int used{-1};  // the port the HotSync is on
    QString device, trouble;
    QString spoken;  // the last device that started a HotSync
    QByteArray unsent;
    QSocketNotifier* notifier{};
    QElapsedTimer scanned, waiting;
    bool missing{false};  // a port that couldn't be opened yet
    bool crowded{false}, lost{false};
    QFile logFile;
};
