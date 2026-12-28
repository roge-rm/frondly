#include "PalmUsb.h"
#include "PortAccess.h"

#if defined(FRONDLY_SERIAL) && defined(Q_OS_LINUX)
#include <algorithm>
#include <cerrno>
#include <thread>
#include <tuple>
#include <utility>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSet>
#include <QSocketNotifier>

namespace {
constexpr int idleMs = 200, retryMs = 50, patienceMs = 3000, settleMs = 1000;

QString tr(const char* text) { return QCoreApplication::translate("PalmUsb", text); }
}

QList<PalmUsbPort> palmUsbPorts(const QString& folder) {
    // From the driver's table: Palm, Handspring, Sony, GSPDA, Acer, Samsung, Tapwave, Garmin, Aceeca, Kyocera, Fossil.
    static const QSet<int> vendors{0x0830, 0x082d, 0x054c, 0x115e, 0x0502, 0x04e8, 0x12ef, 0x091e, 0x4766, 0x0c88, 0x0e67};
    static const QSet<QString> drivers{"visor", "clie_5", "clie_3.5"};
    const auto read = [](const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? QString::fromLatin1(file.readAll()).trimmed() : QString{};
    };
    QList<PalmUsbPort> ports;
    // The entries are links into the device tree, and dangle while a Palm is being unplugged.
    for (const auto& name : QDir(folder).entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot)) {
        const auto port = QFileInfo(folder + '/' + name).canonicalFilePath();
        if (port.isEmpty() || !drivers.contains(QFileInfo(QFileInfo(port + "/driver").canonicalFilePath()).fileName())) continue;
        const auto usb = QDir::cleanPath(port + "/../..");
        if (!vendors.contains(read(usb + "/idVendor").toInt(nullptr, 16))) continue;
        bool valid = false;
        const int number = read(port + "/port_number").toInt(&valid);
        const auto devnum = read(usb + "/devnum");
        if (!valid || number < 0 || devnum.toInt() <= 0 || !name.startsWith("ttyUSB")) continue;
        ports.append({usb + '#' + devnum, number, "/dev/" + name});
    }
    std::sort(ports.begin(), ports.end(), [](const auto& a, const auto& b) {
        return std::tie(a.device, a.number) < std::tie(b.device, b.number);
    });
    return ports;
}

PalmUsb::PalmUsb(PalmUsbPorts ports) : find(std::move(ports)) {
    const auto name = qEnvironmentVariable("FRONDLY_USB_LOG");
    if (name.isEmpty()) return;
    logFile.setFileName(name);
    if (!logFile.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
        qWarning("Could not open the USB log %s.", qPrintable(name));
}

bool PalmUsb::look() {
    scan();
    for (size_t i = 0; i < open.size(); ++i) {
        if (!started(open[i])) continue;
        used = int(i);
        // The other port isn't needed.
        spoken = device;
        trouble.clear();
        note("HotSync on " + open[i].path);
        return true;
    }
    // Nothing is sent before the Palm speaks, as an early message can restart it.
    return false;
}

void PalmUsb::notify(std::function<void()> ready) {
    notifier = new QSocketNotifier(open[size_t(used)].file, QSocketNotifier::Read);
    QObject::connect(notifier, &QSocketNotifier::activated, notifier, [this, ready = std::move(ready)] {
        notifier->setEnabled(false);
        ready();
    });
}

QByteArray PalmUsb::read(size_t max) {
    auto& port = open[size_t(used)];
    if (port.first.isEmpty()) fill(port, max);
    return std::exchange(port.first, {});
}

bool PalmUsb::sending() {
    if (!unsent.isEmpty()) send();
    return !unsent.isEmpty();
}

void PalmUsb::write(const QByteArray& bytes) {
    log(open[size_t(used)], "PC  ", bytes);
    unsent += bytes;
    send();
}

bool PalmUsb::gone() {
    scan();
    return lost || device.isEmpty();
}

void PalmUsb::close(bool drop) {
    if (notifier) {
        notifier->setEnabled(false);
        notifier->deleteLater();
        notifier = nullptr;
    }
    if (!open.empty()) note("closed");
    for (const auto& port : open) {
        if (drop) tcflush(port.file, TCOFLUSH);
        // Linux waits up to 30 seconds for unsent bytes here.
        std::thread([file = port.file] { ::close(file); }).detach();
    }
    open.clear();
    device.clear();
    unsent.clear();
    used = -1;
    missing = lost = false;
}

int PalmUsb::interval() const {
    return device.isEmpty() ? idleMs : retryMs;
}

void PalmUsb::scan() {
    // The other port can show up a moment later, and udev sets the permissions after that.
    const bool settling = !device.isEmpty() && used < 0 && (missing || !waiting.hasExpired(settleMs));
    if (scanned.isValid() && !scanned.hasExpired(settling ? retryMs : idleMs)) return;
    scanned.start();
    const auto ports = find();
    QSet<QString> devices;
    for (const auto& port : ports) devices.insert(port.device);
    if (!device.isEmpty() && !devices.contains(device)) {
        note("the Palm is gone");
        trouble.clear();
        // The owner still reads the port in use and then closes it.
        if (used >= 0) return device.clear();
        close();
    }
    if (used >= 0) return;
    if (devices.size() > 1) {
        close();
        crowded = true;
        trouble = tr("More than one Palm is connected. Unplug all but the one to sync.");
        return;
    }
    if (std::exchange(crowded, false)) trouble.clear();
    if (devices.isEmpty()) return;
    if (device.isEmpty()) {
        device = ports.first().device;
        waiting.start();
        note("found " + device);
    }
    openPorts(ports);
}

void PalmUsb::openPorts(const QList<PalmUsbPort>& ports) {
    missing = false;
    QString failed;
    for (const auto& port : ports) {
        if (std::any_of(open.begin(), open.end(), [&](const Port& known) { return known.path == port.path; })) continue;
        const int file = ::open(QFile::encodeName(port.path).constData(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        termios settings{};
        if (file >= 0 && !tcgetattr(file, &settings)) {
            // The Zire starts sending as soon as the driver opens. Disable echo before scanning sysfs.
            const auto original = settings;
            cfmakeraw(&settings);
            settings.c_cflag |= CLOCAL | CREAD;
            if (!tcsetattr(file, TCSANOW, &settings)) {
                // Linux can reuse a tty number between discovery and open.
                if (!find().contains(port)) {
                    tcsetattr(file, TCSANOW, &original);
                    ::close(file);
                    missing = true;
                    continue;
                }
                ioctl(file, TIOCEXCL);
                note("opened " + port.path);
                if (open.empty()) waiting.start();
                open.push_back({port.path, file, {}});
                continue;
            }
        }
        const int error = errno;
        if (file >= 0) ::close(file);
        failed = error == EACCES || error == EPERM ? portDenied(port.path, portAccess(port.path))
            : error == EBUSY ? portBusy(port.path)
            : tr("Could not open %1: %2").arg(port.path, qt_error_string(error));
        missing = true;
    }
    if (!missing) {
        trouble.clear();
    } else if (device != spoken && waiting.hasExpired(patienceMs) && trouble != failed) {
        trouble = failed;
        note(failed);
    }
}

void PalmUsb::fill(Port& port, size_t max) {
    if (!max) return;
    QByteArray bytes(qsizetype(max), Qt::Uninitialized);
    const auto count = ::read(port.file, bytes.data(), max);
    const int error = errno;
    if (count > 0) {
        bytes.truncate(qsizetype(count));
        log(port, "Palm", bytes);
        port.first += bytes;
    } else if (!count || (error != EAGAIN && error != EINTR)) {
        // No bytes and no error is a port that has been hung up.
        if (used >= 0 && !std::exchange(lost, true)) note("the port was hung up");
        return;
    }
    if (notifier) notifier->setEnabled(true);
}

void PalmUsb::send() {
    const auto& port = open[size_t(used)];
    const auto count = ::write(port.file, unsent.constData(), size_t(unsent.size()));
    if (count > 0) unsent.remove(0, qsizetype(count));
    else if (count < 0 && errno != EAGAIN && errno != EINTR && !std::exchange(lost, true)) note(qt_error_string(errno));
}

bool PalmUsb::started(Port& port) {
    const auto slp = QByteArray::fromHex("beefed"), netSync = QByteArray::fromHex("01ff");
    fill(port, 4096);
    for (auto& first = port.first; !first.isEmpty(); first.remove(0, 1)) {
        if (first.startsWith(slp) || first.startsWith(netSync)) return true;
        if (slp.startsWith(first) || netSync.startsWith(first)) return false;
    }
    return false;
}

void PalmUsb::note(const QString& text) {
    if (!logFile.isOpen()) return;
    logFile.write(QDateTime::currentDateTime().toString("HH:mm:ss.zzz ").toUtf8() + text.toUtf8() + '\n');
    logFile.flush();
}

void PalmUsb::log(const Port& port, const char* from, const QByteArray& bytes) {
    if (logFile.isOpen())
        note(QStringLiteral("%1 %2 %3 %4").arg(port.path, from).arg(bytes.size()).arg(QString::fromLatin1(bytes.toHex())));
}
#endif
