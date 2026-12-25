#include "PocketPc.h"

#ifdef FRONDLY_POCKET_PC
#include "PortAccess.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <unistd.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>

#include "Wipe.h"
#include "net/LegacySyncLink.h"
#include "sync/ActiveSync.h"

using namespace std::chrono_literals;
using Link = frondNet::LegacySyncLink;

namespace {
constexpr int vendor = 0x03f0, product = 0x1016;
constexpr int packetBytes = 64;       // on the USB cable
constexpr qsizetype writeBytes = 2048;
constexpr int patienceMs = 3000;      // for udev and another copy of Frondly to be done with the handheld
constexpr int driverMs = 5000;        // for the serial port to come back
constexpr int unplugMs = 2000;        // DTR off, long enough for the handheld to notice
constexpr int lookMs = 100;

QString tr(const char* text) { return QCoreApplication::translate("PocketPc", text); }

QString read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QString::fromLatin1(file.readAll()).trimmed() : QString{};
}

void close(int& file) {
    if (file >= 0) ::close(file);
    file = -1;
}

QString cannotOpen(const QString& path, int error) {
    return tr("Could not open %1: %2").arg(path, qt_error_string(error));
}

// The device itself says whether it has a serial number, which Linux can fail to read.
bool isOlder(int usb) {
    std::array<uint8_t, 18> descriptor{};
    return pread(usb, descriptor.data(), descriptor.size(), 0) == ssize_t(descriptor.size()) &&
           (descriptor[8] | descriptor[9] << 8) == vendor && (descriptor[10] | descriptor[11] << 8) == product && !descriptor[16];
}

// Turns DTR off for a while. The ipaq driver has no call for it, so the handheld is taken from the driver, which
// turns DTR on again when the port opens. Returns what went wrong.
QString restart(int usb, int interface, const PocketPcStop& stop) {
    usbdevfs_ioctl driver{interface, USBDEVFS_DISCONNECT, nullptr};
    stop.setBusy(true);
    // Whoever asked to stop before this isn't waiting for the driver.
    if (stop.requested()) {
        stop.setBusy(false);
        return {};
    }
    if (ioctl(usb, USBDEVFS_IOCTL, &driver) < 0 && errno != ENODATA) {
        const int error = errno;
        stop.setBusy(false);
        return tr("Could not restart the handheld's connection: %1").arg(qt_error_string(error));
    }
    usbdevfs_ctrltransfer lineState{};
    lineState.bRequestType = 0x21;
    lineState.bRequest = 0x22;  // SET_CONTROL_LINE_STATE, with DTR and RTS off
    lineState.wIndex = uint16_t(interface);
    lineState.timeout = 1000;
    // A handheld that was just plugged in connects without it.
    if (ioctl(usb, USBDEVFS_CONTROL, &lineState) < 0) qWarning("The handheld didn't take DTR off: %s", strerror(errno));
    unsigned claimed = unsigned(interface);
    ioctl(usb, USBDEVFS_RELEASEINTERFACE, &claimed);
    stop.wait(unplugMs);
    driver.ioctl_code = USBDEVFS_CONNECT;
    const bool back = ioctl(usb, USBDEVFS_IOCTL, &driver) >= 0;
    const int error = errno;
    stop.setBusy(false);
    return back ? QString{} : tr("Could not restart the handheld's connection: %1").arg(qt_error_string(error));
}

bool rawPort(int file) {
    termios settings{};
    if (tcgetattr(file, &settings)) return false;
    cfmakeraw(&settings);
    settings.c_cflag |= CLOCAL | CREAD;
    return !tcsetattr(file, TCSANOW, &settings);
}

// Bytes on their way to the handheld, which can hold its password.
struct Waiting {
    QByteArray bytes;
    ~Waiting() { wipe(bytes); }
    static void wipe(QByteArray& bytes) { Wipe(bytes.data(), size_t(bytes.size())); }
    // Makes room for a whole write and its flag, so adding to it leaves no copy behind.
    void reserve() {
        if (bytes.capacity() > writeBytes) return;
        QByteArray larger;
        larger.reserve(writeBytes + 1);
        larger.append(bytes);
        wipe(bytes);
        bytes.swap(larger);
    }
};

uint64_t nowNs() {
    return uint64_t(std::chrono::nanoseconds(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// The bytes on the cable, for finding faults: seconds, H for the handheld or P for the computer, and hex. Those that
// may hold the handheld's password are left out.
struct Log {
    QFile file;
    bool leftOut{false};  // the last line said so
    Log() {
        const auto name = qEnvironmentVariable("FRONDLY_POCKET_PC_LOG");
        if (name.isEmpty()) return;
        file.setFileName(name);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) qWarning("Could not open the log %s.", qPrintable(name));
    }
    void add(char from, const char* data, qsizetype size) {
        if (!file.isOpen()) return;
        write(from, QByteArray::fromRawData(data, size).toHex());
        if (from == 'P') leftOut = false;
    }
    // One line for several writes in a row, as their number goes with the password's length.
    void leaveOut() {
        if (file.isOpen() && !std::exchange(leftOut, true)) write('P', "bytes left out, they may hold the password");
    }

 private:
    void write(char from, const QByteArray& text) {
        const auto time = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
        file.write(QByteArray::number(time, 'f', 3) + ' ' + from + ' ' + text + '\n');
        file.flush();
    }
};
}

QList<PocketPcPort> pocketPcPorts(const QString& folder) {
    QList<PocketPcPort> ports;
    // The entries are links into the device tree, and dangle while a handheld is being unplugged.
    for (const auto& name : QDir(folder).entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot, QDir::Name)) {
        if (name.contains(':')) continue;
        const auto device = QFileInfo(folder + '/' + name).canonicalFilePath();
        if (device.isEmpty() || read(device + "/idVendor").toInt(nullptr, 16) != vendor ||
            read(device + "/idProduct").toInt(nullptr, 16) != product) continue;
        PocketPcPort port;
        port.socket = name;
        port.newer = QFileInfo::exists(device + "/serial");
        port.usb = QStringLiteral("/dev/bus/usb/%1/%2").arg(read(device + "/busnum").toInt(), 3, 10, QChar('0'))
                       .arg(read(device + "/devnum").toInt(), 3, 10, QChar('0'));
        const auto interface = QStringLiteral("%1/%2:%3.%4").arg(device, name, read(device + "/bConfigurationValue")).arg(port.interface);
        const auto serial = QDir(interface).entryList({"ttyUSB*"}, QDir::Dirs);
        if (!serial.isEmpty()) port.path = "/dev/" + serial.first();
        ports.append(port);
    }
    return ports;
}

std::optional<PocketPcPort> choosePocketPc(const QList<PocketPcPort>& ports, const QString& socket, QString& problem) {
    std::optional<PocketPcPort> found;
    bool newer = false, elsewhere = false;
    for (const auto& port : ports) {
        const bool here = socket.isEmpty() || port.socket == socket;
        if (port.newer) {
            newer |= here;
        } else if (!here) {
            elsewhere = true;
        } else if (found) {
            problem = tr("More than one older Pocket PC is connected. Unplug the others, or choose this one's USB port in Edit device.");
            return std::nullopt;
        } else {
            found = port;
        }
    }
    if (found) problem.clear();
    else if (newer) problem = tr("The handheld on the USB cable has a newer Windows Mobile. Add it as Windows Mobile.");
    else if (elsewhere) problem = tr("The handheld isn't in USB port %1. Choose its port in Edit device.").arg(socket);
    else problem = tr("No older Pocket PC is connected. Plug it in, turn it on and try again.");
    return found;
}

bool lockedByProgram(const QString& lockFile) {
    bool number = false;
    const auto process = read(lockFile).section('\n', 0, 0).trimmed().toInt(&number);
    return number && process > 0 && process != getpid() && (!kill(process, 0) || errno == EPERM);
}

QString restartDenied(const QStringList& ruleFolders) {
    const auto denied = tr("Frondly isn't allowed to restart the handheld's connection.") + ' ';
    if (std::any_of(ruleFolders.begin(), ruleFolders.end(), [](const QString& folder) { return QFileInfo::exists(folder + "/70-frondly.rules"); }))
        return denied + tr("Unplug the handheld and plug it in again.");
    return denied + tr("Run this command in Frondly's source folder, then unplug the handheld and plug it in again.") +
           "\nsudo cp packaging/70-frondly.rules /etc/udev/rules.d/";
}

QByteArray nextPocketPcWrite(QByteArray& waiting) {
    if (waiting.isEmpty()) return {};
    constexpr char flag = 0x7e;
    if (waiting.size() % packetBytes) return std::exchange(waiting, {});
    if (waiting.endsWith(flag)) return std::exchange(waiting, {}).append(flag);
    auto piece = std::exchange(waiting, waiting.last(1));
    // That byte can be part of a password, and what is wiped later doesn't reach it.
    piece.back() = 0;
    piece.chop(1);
    return piece;
}

struct PocketPcStop::State {
    std::mutex mutex;
    std::condition_variable changed;
    bool requested{false}, busy{false};
};

PocketPcStop::PocketPcStop() : state(std::make_shared<State>()) {}

void PocketPcStop::request() const {
    std::lock_guard lock(state->mutex);
    state->requested = true;
    state->changed.notify_all();
}

bool PocketPcStop::requested() const {
    std::lock_guard lock(state->mutex);
    return state->requested;
}

bool PocketPcStop::wait(int time) const {
    std::unique_lock lock(state->mutex);
    return state->changed.wait_for(lock, std::chrono::milliseconds(time), [this] { return state->requested; });
}

void PocketPcStop::setBusy(bool busy) const {
    std::lock_guard lock(state->mutex);
    state->busy = busy;
    state->changed.notify_all();
}

void PocketPcStop::waitBusy(int time) const {
    std::unique_lock lock(state->mutex);
    state->changed.wait_for(lock, std::chrono::milliseconds(time), [this] { return !state->busy; });
}

PocketPcFiles openPocketPc(const QString& socket, const PocketPcStop& stop) {
    PocketPcFiles files;
    const auto fail = [&](const QString& problem) {
        for (const int file : {files.port, files.usb})
            if (file >= 0) ::close(file);
        return PocketPcFiles{-1, -1, stop.requested() ? QString{} : problem};
    };
    QString problem;
    std::optional<PocketPcPort> found;
    QElapsedTimer timer;
    timer.start();
    // udev sets the permissions a moment after the handheld is plugged in.
    for (;; stop.wait(lookMs)) {
        if (stop.requested()) return fail({});
        found = choosePocketPc(pocketPcPorts(), socket, problem);
        if (found) {
            files.usb = open(QFile::encodeName(found->usb).constData(), O_RDWR | O_CLOEXEC);
            if (files.usb >= 0) {
                if (!isOlder(files.usb)) problem = tr("The handheld on the USB cable has a newer Windows Mobile. Add it as Windows Mobile.");
                else if (flock(files.usb, LOCK_EX | LOCK_NB)) problem = portBusy(found->usb);
                else if (!found->path.isEmpty() && lockedByProgram("/run/lock/LCK.." + QFileInfo(found->path).fileName())) problem = portBusy(found->path);
                else if (const auto access = portAccess(found->path); !found->path.isEmpty() && !access.allowed)
                    problem = portDenied(found->path, access);
                else break;
                ::close(std::exchange(files.usb, -1));
            } else if (errno != EACCES && errno != EPERM) {
                problem = cannotOpen(found->usb, errno);
            } else if (QFileInfo(found->usb).group() == "root") {
                problem = restartDenied();
            } else {
                problem = portDenied(found->usb, portAccess(found->usb));
            }
        }
        if (timer.hasExpired(patienceMs)) return fail(problem);
    }

    if (problem = restart(files.usb, found->interface, stop); !problem.isEmpty()) return fail(problem);

    timer.start();
    problem = tr("Linux has no serial port for the handheld. Its ipaq driver may be missing.");
    for (; !stop.requested(); stop.wait(lookMs)) {
        // The serial port can have another number now.
        QString path;
        for (const auto& port : pocketPcPorts())
            if (port.socket == found->socket && port.usb == found->usb && !port.newer) path = port.path;
        if (!path.isEmpty()) {
            // The driver can take a while here when the handheld doesn't answer.
            files.port = open(QFile::encodeName(path).constData(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
            const int error = errno;
            struct stat opened{};
            const auto number = read("/sys/class/tty/" + QFileInfo(path).fileName() + "/dev");
            const auto owner = QFileInfo("/sys/class/tty/" + QFileInfo(path).fileName()).canonicalFilePath();
            // Another handheld can have got this number in between.
            if (files.port >= 0 && !fstat(files.port, &opened) && owner.contains('/' + found->socket + '/') &&
                number == QStringLiteral("%1:%2").arg(major(opened.st_rdev)).arg(minor(opened.st_rdev)) && rawPort(files.port)) {
                ioctl(files.port, TIOCEXCL);
                if (stop.requested()) break;
                return files;
            }
            if (files.port < 0)
                problem = error == EACCES || error == EPERM ? portDenied(path, portAccess(path))
                    : error == EBUSY ? portBusy(path) : cannotOpen(path, error);
            ::close(std::exchange(files.port, -1));
        }
        if (timer.hasExpired(driverMs)) break;
    }
    return fail(problem);
}

struct PocketPcLink::State {
    PocketPcStop stop;
    std::mutex mutex;
    std::condition_variable changed;
    bool linked{false}, finished{false};
    PocketPcFiles kept;  // the port of a handheld that started over
    std::atomic<bool> cut{false};

    void run(const std::shared_ptr<frondSync::ActiveSyncSession>& session, const PocketPcOpen& open);
    ~State() {
        if (kept.port >= 0) ::close(kept.port);
        if (kept.usb >= 0) ::close(kept.usb);
    }
    // Returns the new CLIENT if the handheld started over, or nothing.
    QByteArray move(Link& link, const PocketPcFiles& files);
    void end() {
        std::lock_guard lock(mutex);
        finished = true;
        changed.notify_all();
    }
};

void PocketPcLink::State::run(const std::shared_ptr<frondSync::ActiveSyncSession>& session, const PocketPcOpen& open) {
    auto files = open(stop);
    if (files.port < 0) {
        session->GiveUp(files.problem.isEmpty() ? "Sync cancelled." : files.problem.toStdString());
        return end();
    }
    {
        std::lock_guard lock(mutex);
        linked = true;
    }
    {
        Link link(session, true);
        files.received = move(link, files);
    }
    tcflush(files.port, TCOFLUSH);
    if (!files.received.isEmpty() && !cut && !stop.requested()) {
        std::lock_guard lock(mutex);
        kept = files;
        finished = true;
        changed.notify_all();
        return;
    }
    // Linux can wait for unsent bytes when the port closes.
    end();
    ::close(files.port);
    ::close(files.usb);
}

// Never blocks for longer than the poll, so the link's pings and timers go on.
QByteArray PocketPcLink::State::move(Link& link, const PocketPcFiles& files) {
    const int port = files.port;
    const auto lost = [&] {
        link.Lost();
        return QByteArray{};
    };
    Log log;
    Waiting pending;
    auto& waiting = pending.bytes;
    qsizetype secret = 0;  // how much of waiting, from its start, may hold the password
    std::array<char, 4096> bytes;
    bool sending = false;
    // What came after the last PPP frame, where a handheld that starts over sends CLIENT.
    QByteArray tail;
    bool framed = false;
    const auto receive = [&](const char* data, qsizetype size) {
        tail.append(data, size);
        if (const auto flag = tail.lastIndexOf('\x7e'); flag >= 0) {
            framed = true;
            tail.remove(0, flag + 1);
        }
        link.FromDevice(reinterpret_cast<const uint8_t*>(data), size_t(size), nowNs());
    };
    if (!files.received.isEmpty()) receive(files.received.constData(), files.received.size());
    while (link.GetState() != Link::State::closed) {
        if (cut) return lost();
        pollfd ready{port, POLLIN, 0};
        // Linux doesn't say when the last write has left.
        poll(&ready, 1, sending ? 1 : 5);
        // A few at a time, so a busy handheld can't hold up the rest.
        for (int i = 0; i < 4; ++i) {
            const auto count = ::read(port, bytes.data(), bytes.size());
            if (count > 0) {
                log.add('H', bytes.data(), count);
                receive(bytes.data(), qsizetype(count));
                continue;
            }
            // No bytes and no error is a port that has been hung up.
            if (!count || (errno != EAGAIN && errno != EINTR)) return lost();
            break;
        }
        link.Service(nowNs());
        if (waiting.size() < writeBytes) {
            const auto count = link.ToDevice(reinterpret_cast<uint8_t*>(bytes.data()), size_t(writeBytes - waiting.size()), nowNs());
            if (count) pending.reserve();
            waiting.append(bytes.data(), qsizetype(count));
            if (count && link.PasswordOnWire()) {
                secret = waiting.size();
                Wipe(bytes.data(), count);
            }
        }
        // Each write has to start a USB packet of its own, so the driver has to be done with the last one.
        int queued = 0;
        sending = !ioctl(port, TIOCOUTQ, &queued) && queued;
        if (sending || waiting.isEmpty()) continue;
        auto piece = nextPocketPcWrite(waiting);
        const auto count = ::write(port, piece.constData(), size_t(piece.size()));
        const bool failed = count < 0 && errno != EAGAIN && errno != EINTR;
        const auto sent = std::max<qsizetype>(count, 0);
        if (secret && sent) log.leaveOut();
        else if (sent) log.add('P', piece.constData(), sent);
        if (sent < piece.size()) {
            pending.reserve();
            waiting.prepend(QByteArrayView(piece).sliced(sent));
        }
        if (secret) Waiting::wipe(piece);
        if (failed) return lost();
        secret = std::max<qsizetype>(secret - sent, 0);
        sending = true;
    }
    const auto greeting = framed ? tail.indexOf("CLIENT") : -1;
    return greeting < 0 ? QByteArray{} : tail.mid(greeting);
}

PocketPcLink::PocketPcLink(std::shared_ptr<frondSync::ActiveSyncSession> session, PocketPcOpen open)
    : state(std::make_shared<State>()) {
    // On its own, as opening the port can take the driver minutes when the handheld doesn't answer.
    std::thread([state = state, session = std::move(session), open = std::move(open)] { state->run(session, open); }).detach();
}

PocketPcLink::~PocketPcLink() {
    state->cut = true;
    state->stop.request();
    // The handheld has to get its driver back before the program can end.
    state->stop.waitBusy(3000);
    std::unique_lock lock(state->mutex);
    state->changed.wait_for(lock, 1s, [this] { return state->finished || !state->linked; });
}

bool PocketPcLink::finished() const {
    std::lock_guard lock(state->mutex);
    return state->finished;
}

void PocketPcLink::finish() {
    state->stop.request();
    state->stop.waitBusy(3000);
    std::unique_lock lock(state->mutex);
    state->changed.wait_for(lock, 8s, [this] { return state->finished || !state->linked; });
}

bool PocketPcLink::restarted() const {
    std::lock_guard lock(state->mutex);
    return state->kept.port >= 0;
}

PocketPcFiles PocketPcLink::takePort() {
    std::lock_guard lock(state->mutex);
    return std::exchange(state->kept, {});
}
#endif
