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
#include "net/SerialSyncLink.h"
#include "sync/ActiveSync.h"

using namespace std::chrono_literals;

namespace {
constexpr int vendor = 0x03f0, product = 0x1016;
constexpr int packetBytes = 64;       // on the USB cable
constexpr qsizetype writeBytes = 2048;
constexpr int patienceMs = 3000;      // for udev and another copy of Frondly to be done with the handheld
constexpr int driverMs = 5000;        // for the serial port to come back
constexpr int unplugMs = 2000;        // DTR off, long enough for the handheld to notice
constexpr int lookMs = 100;
// A newer handheld says it's there up to four times in about 10 seconds, then not until it's restarted or plugged in.
constexpr int greetingMs = 15000;
// After a cut an older one was seen to take 35 seconds.
constexpr int cutGreetingMs = 60000;
// A restarted newer one usually greets within 2 seconds, but took about 60 after a greeting nobody answered.
constexpr int wokenGreetingMs = 75000;
constexpr int hangUpMs = 4900;        // Frond's links give up on the handheld hanging up after 5 seconds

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

// One of Frond's links, which have the same functions and states.
template <class Link>
class FrondLink : public HandheldLink {
 public:
    explicit FrondLink(std::shared_ptr<frondSync::ActiveSyncSession> session, bool usb = true) : link(std::move(session), usb) {}
    void FromDevice(const uint8_t* data, size_t size, uint64_t nowNs) override { link.FromDevice(data, size, nowNs); }
    size_t ToDevice(uint8_t* data, size_t max, uint64_t nowNs) override { return link.ToDevice(data, max, nowNs); }
    bool PasswordOnWire() const override { return link.PasswordOnWire(); }
    void Service(uint64_t nowNs) override { link.Service(nowNs); }
    void Lost() override { link.Lost(); }
    State GetState() const override {
        switch (link.GetState()) {
            case Link::State::waiting: return State::waiting;
            case Link::State::negotiating: return State::negotiating;
            case Link::State::up: return State::up;
            case Link::State::closing: return State::closing;
            case Link::State::closed: break;
        }
        return State::closed;
    }

 private:
    Link link;
};

template <class Link>
std::unique_ptr<HandheldLink> makeLink(std::shared_ptr<frondSync::ActiveSyncSession> session) {
    return std::make_unique<FrondLink<Link>>(std::move(session));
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

// Another handheld can have got this serial port's number since it was looked up.
bool isPortOf(const QString& socket, const QString& path, int port) {
    const auto tty = "/sys/class/tty/" + QFileInfo(path).fileName();
    struct stat opened{};
    return !fstat(port, &opened) && QFileInfo(tty).canonicalFilePath().contains('/' + socket + '/') &&
           read(tty + "/dev") == QStringLiteral("%1:%2").arg(major(opened.st_rdev)).arg(minor(opened.st_rdev));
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

std::unique_ptr<HandheldLink> infraredLink(bool newer, std::shared_ptr<frondSync::ActiveSyncSession> session) {
    if (newer) return std::make_unique<FrondLink<frondNet::SerialSyncLink>>(std::move(session), false);
    return std::make_unique<FrondLink<frondNet::LegacySyncLink>>(std::move(session), false);
}

HandheldKind handheldKind(bool newer) {
    using Transport = frondSync::ActiveSyncSession::Transport;
    HandheldKind kind;
    kind.session = [transport = newer ? Transport::serial : Transport::legacy] {
        return std::make_shared<frondSync::ActiveSyncSession>(transport);
    };
    if (newer) {
        kind.greetingMs = greetingMs;
        kind.cutGreetingMs = cutGreetingMs;
        kind.wokenGreetingMs = wokenGreetingMs;
        kind.link = makeLink<frondNet::SerialSyncLink>;
    } else {
        kind.link = makeLink<frondNet::LegacySyncLink>;
    }
    return kind;
}

QList<PocketPcPort> pocketPcPorts(const QString& folder) {
    QList<PocketPcPort> ports;
    // The entries are links into the device tree, and dangle while a handheld is being unplugged.
    for (const auto& name : QDir(folder).entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot, QDir::Name)) {
        if (name.contains(':')) continue;
        const auto device = QFileInfo(folder + '/' + name).canonicalFilePath();
        if (device.isEmpty()) continue;
        const auto vid = read(device + "/idVendor"), pid = read(device + "/idProduct");
        if (vid.size() != 4 || pid.size() != 4 || !vid.toUInt(nullptr, 16) || !pid.toUInt(nullptr, 16)) continue;
        const auto prefix = name + ':' + read(device + "/bConfigurationValue") + '.';
        for (const auto& entry : QDir(device).entryList({prefix + "*"}, QDir::Dirs)) {
            bool valid = false;
            PocketPcPort port;
            port.interface = entry.mid(prefix.size()).toInt(&valid);
            if (!valid || port.interface < 0 || port.interface > 255) continue;
            const auto interface = device + '/' + entry;
            const auto driver = QFileInfo(interface + "/driver").canonicalFilePath();
            if (QFileInfo(driver).fileName() != "ipaq") continue;
            const auto serial = QDir(interface).entryList({"ttyUSB*"}, QDir::Dirs);
            if (serial.size() != 1) continue;
            port.path = "/dev/" + serial.first();
            port.manual = port.interface || vid.toUInt(nullptr, 16) != vendor || pid.toUInt(nullptr, 16) != product;
            port.socket = port.manual ? entry + " (" + vid + ':' + pid + ')' : name;
            port.newer = QFileInfo::exists(device + "/serial");
            port.usb = QStringLiteral("/dev/bus/usb/%1/%2").arg(read(device + "/busnum").toInt(), 3, 10, QChar('0'))
                           .arg(read(device + "/devnum").toInt(), 3, 10, QChar('0'));
            ports.append(port);
        }
    }
    return ports;
}

std::optional<PocketPcPort> choosePocketPc(const QList<PocketPcPort>& ports, const QString& socket, bool newer, QString& problem) {
    std::optional<PocketPcPort> found;
    bool other = false, elsewhere = false, manual = false;
    for (const auto& port : ports) {
        const bool here = socket.isEmpty() || port.socket == socket;
        if (port.manual && socket.isEmpty()) {
            manual = true;
            continue;
        }
        if (!port.manual && port.newer != newer) {
            other |= here;
        } else if (!here) {
            elsewhere = true;
        } else if (found) {
            problem = newer ? tr("More than one Windows Mobile handheld is connected. Unplug the others, or choose this one's USB port in Edit device.")
                            : tr("More than one older Pocket PC is connected. Unplug the others, or choose this one's USB port in Edit device.");
            return std::nullopt;
        } else {
            found = port;
        }
    }
    if (found) problem.clear();
    else if (manual) problem = tr("Choose the handheld’s USB port in Edit device, then connect again.");
    else if (other) problem = newer ? tr("The handheld on the USB cable is an older Pocket PC. Add it as Pocket PC 2003.")
                                    : tr("The handheld on the USB cable has a newer Windows Mobile. Add it as Windows Mobile.");
    else if (elsewhere) problem = tr("The handheld isn't in USB port %1. Choose its port in Edit device.").arg(socket);
    else problem = newer ? tr("No Windows Mobile serial USB port found. For PPP or RNDIS, choose ActiveSync over IP. Otherwise check the ipaq driver.")
                         : tr("No older Pocket PC is connected. Plug it in, turn it on and try again.");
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

PocketPcSystem pocketPcSystem() {
    return {[] { return pocketPcPorts(); },
            [](const QString& usb) { return open(QFile::encodeName(usb).constData(), O_RDWR | O_CLOEXEC); }, restart, isPortOf};
}

PocketPcFiles openPocketPc(const QString& socket, bool newer, const PocketPcStop& stop, const PocketPcSystem& system) {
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
        found = choosePocketPc(system.ports(), socket, newer, problem);
        if (found) {
            if (found->manual) {
                if (lockedByProgram("/run/lock/LCK.." + QFileInfo(found->path).fileName())) return fail(portBusy(found->path));
                files.noRestart = tr("Unplug the cable, plug it in and try again.");
                break;
            }
            files.usb = system.openUsb(found->usb);
            const int error = errno;
            const bool denied = files.usb < 0 && (error == EACCES || error == EPERM);
            // A newer one greets by itself after being plugged in, so it can do without the restart.
            if (files.usb >= 0 || (newer && denied)) {
                if (!newer && !isOlder(files.usb)) problem = tr("The handheld on the USB cable has a newer Windows Mobile. Add it as Windows Mobile.");
                else if (files.usb >= 0 && flock(files.usb, LOCK_EX | LOCK_NB)) problem = portBusy(newer && !found->path.isEmpty() ? found->path : found->usb);
                else if (!found->path.isEmpty() && lockedByProgram("/run/lock/LCK.." + QFileInfo(found->path).fileName())) problem = portBusy(found->path);
                else if (const auto access = portAccess(found->path); !found->path.isEmpty() && !access.allowed)
                    problem = portDenied(found->path, access);
                else {
                    if (denied) files.noRestart = restartDenied();
                    break;
                }
                ::close(std::exchange(files.usb, -1));
            } else if (!denied) {
                problem = cannotOpen(found->usb, error);
            } else if (QFileInfo(found->usb).group() == "root") {
                problem = restartDenied();
            } else {
                problem = portDenied(found->usb, portAccess(found->usb));
            }
        }
        if (timer.hasExpired(patienceMs)) return fail(problem);
    }

    if (files.usb >= 0) {
        if (problem = system.restart(files.usb, found->interface, stop); !problem.isEmpty()) return fail(problem);
        files.woken = newer;
    }

    timer.start();
    problem = tr("Linux has no serial port for the handheld. Its ipaq driver may be missing.");
    for (; !stop.requested(); stop.wait(lookMs)) {
        // The serial port can have another number now.
        QString path;
        for (const auto& port : system.ports())
            if (port.socket == found->socket && port.usb == found->usb && (port.manual || port.newer == newer)) path = port.path;
        if (!path.isEmpty()) {
            // The driver can take a while here when the handheld doesn't answer.
            files.port = open(QFile::encodeName(path).constData(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
            const int error = errno;
            // The older kind has only the USB device for this, and the newer one may not have that.
            const bool taken = files.port < 0 ? error == EBUSY : (newer || found->manual) && flock(files.port, LOCK_EX | LOCK_NB);
            if (files.port >= 0 && !taken && system.owns(found->socket.section(':', 0, 0), path, files.port) && rawPort(files.port)) {
                ioctl(files.port, TIOCEXCL);
                if (stop.requested()) break;
                return files;
            }
            if (taken) problem = portBusy(path);
            else if (files.port < 0)
                problem = error == EACCES || error == EPERM ? portDenied(path, portAccess(path)) : cannotOpen(path, error);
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
    std::atomic<bool> cut{false}, unanswered{false}, woken{false};
    std::atomic<bool> greeted{false}, hungUp{false};
    HandheldKind kind;

    void run(const std::shared_ptr<frondSync::ActiveSyncSession>& session, const PocketPcOpen& open);
    ~State() {
        if (kept.port >= 0) ::close(kept.port);
        if (kept.usb >= 0) ::close(kept.usb);
    }
    // Returns the new CLIENT if the handheld started over, or nothing.
    QByteArray move(HandheldLink& link, frondSync::ActiveSyncSession& session, const PocketPcFiles& files);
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
    woken = files.woken;
    {
        const auto link = kind.link(session);
        files.received = move(*link, *session, files);
    }
    tcflush(files.port, TCOFLUSH);
    if (!files.received.isEmpty() && !cut && !stop.requested()) {
        std::lock_guard lock(mutex);
        kept = files;
        finished = true;
        changed.notify_all();
        return;
    }
    // The next try has to open the port again, and nothing was sent that closing could wait for.
    if (unanswered) ::close(std::exchange(files.port, -1));
    // Linux can wait for unsent bytes when the port closes.
    end();
    ::close(files.port);
    ::close(files.usb);
}

// Never blocks for longer than the poll, so the link's pings and timers go on.
QByteArray PocketPcLink::State::move(HandheldLink& link, frondSync::ActiveSyncSession& session, const PocketPcFiles& files) {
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
    QElapsedTimer open, closing;
    open.start();
    const int greetingLimit = files.woken ? std::max(kind.greetingMs, kind.wokenGreetingMs) : (!kind.greetingMs && !files.noRestart.isEmpty() ? greetingMs : kind.greetingMs);
    while (link.GetState() != HandheldLink::State::closed) {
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
        const auto now = link.GetState();
        if (now != HandheldLink::State::waiting && now != HandheldLink::State::closed) greeted = true;
        if (now == HandheldLink::State::closing && !closing.isValid()) closing.start();
        if (greetingLimit && link.GetState() == HandheldLink::State::waiting && open.hasExpired(greetingLimit)) {
            unanswered = true;
            const auto problem = files.noRestart.isEmpty()
                ? tr("The handheld didn't answer. Unplug the cable, plug it back in and connect again.")
                : tr("The handheld didn't answer.") + ' ' + files.noRestart;
            session.GiveUp(problem.toStdString());
            return lost();
        }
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
    hungUp = closing.isValid() && !closing.hasExpired(hangUpMs);
    const auto greeting = framed ? tail.indexOf("CLIENT") : -1;
    return greeting < 0 ? QByteArray{} : tail.mid(greeting);
}

PocketPcLink::PocketPcLink(std::shared_ptr<frondSync::ActiveSyncSession> session, const HandheldKind& kind, PocketPcOpen open)
    : state(std::make_shared<State>()) {
    state->kind = kind;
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

bool PocketPcLink::unanswered() const {
    return state->unanswered;
}

bool PocketPcLink::woken() const {
    return state->woken;
}

bool PocketPcLink::wasCut() const {
    return state->greeted && !state->hungUp;
}

PocketPcFiles PocketPcLink::takePort() {
    std::lock_guard lock(state->mutex);
    return std::exchange(state->kept, {});
}
#endif
