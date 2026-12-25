#pragma once

// A Pocket PC 2003 on a USB cable: a pseudoterminal with CLIENT, PPP, TCP, the control connection and RAPI 1.
// It runs on a thread of its own, so it goes on while the window's thread waits.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <initializer_list>
#include <mutex>
#include <thread>

#include <fcntl.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include <QByteArray>
#include <QMap>
#include <QString>

#include "PocketPc.h"

class PocketPcSimulator {
 public:
    // Set before the port opens.
    QByteArray guid{QByteArray(16, '\xcd')}, name{"Sam"};
    std::atomic<bool> refuse990{false};  // as after a link that was cut
    std::atomic<bool> silent{false};     // never sends CLIENT
    std::atomic<bool> staysUp{false};    // doesn't hang up after a session
    std::atomic<bool> closesOnWrong{false};  // the connection, after a wrong password
    std::atomic<int> muteRestart{0};  // starts over by itself when this password comes, counted from 1, with no reply
    std::atomic<int> cutAfter{-1};       // unplugged once this many bytes of files have been written to it

    std::atomic<int> greetings{0}, refusals{0}, pings{0}, versions{0}, reads{0}, writes{0}, hangUps{0};
    std::atomic<int> turnedAway{0};  // its connection for internet sharing
    std::atomic<int> unknown{0};  // calls it has no answer for
    std::atomic<int> rightPasswords{0}, wrongPasswords{0};  // on either connection
    static constexpr uint8_t passwordKey = 0x3e;

    PocketPcSimulator() { worker = std::thread([this] { run(); }); }
    ~PocketPcSimulator() {
        ending = true;
        worker.join();
        closePort();
    }

    // The port of a new connection, started over as the DTR step does.
    PocketPcFiles open(const PocketPcStop& stop) {
        std::lock_guard lock(mutex);
        if (stop.requested()) return {};
        closePort();
        reset();
        master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        if (master < 0 || grantpt(master) || unlockpt(master)) qFatal("pseudoterminal");
        const int port = ::open(ptsname(master), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        termios settings{};
        if (port < 0 || tcgetattr(port, &settings)) qFatal("pseudoterminal");
        cfmakeraw(&settings);
        tcsetattr(port, TCSANOW, &settings);
        return {port, -1, {}};
    }
    PocketPcOpen opener() {
        return [this](const PocketPcStop& stop) { return open(stop); };
    }
    // Lifted out of its cradle and put back, which a serial port doesn't notice.
    void recradle() {
        std::lock_guard lock(mutex);
        reset();
    }
    // An empty one is no password.
    void setPassword(const QString& text) {
        std::lock_guard lock(mutex);
        password = text;
    }
    void unplug() {
        std::lock_guard lock(mutex);
        closePort();
    }
    QMap<QString, QByteArray> stored() {
        std::lock_guard lock(mutex);
        return files;
    }
    void store(const QString& path, const QByteArray& data) {
        std::lock_guard lock(mutex);
        files[path] = data;
    }

 private:
    using Clock = std::chrono::steady_clock;
    enum : uint8_t { fin = 1, syn = 2, rst = 4, push = 8, ack = 16 };
    struct Tcp {
        uint16_t port{}, peer{};
        uint32_t next{}, acknowledged{}, received{};
        uint32_t window{};
        QByteArray out, in;
        bool open{false}, ending{false}, finSent{false}, peerEnded{false};
        bool done() const { return finSent && peerEnded && next == acknowledged; }
    };

    void closePort() {
        if (master >= 0) ::close(master);
        master = -1;
    }
    void reset() {
        toCable.clear();
        fromCable.clear();
        answered = up = false;
        ourLcp = theirLcp = ourIpcp = theirIpcp = false;
        address = 0;
        greeted = 0;
        nextGreeting = Clock::now();
        control = rapi = {};
        controlLocked = rapiLocked = !password.isEmpty();
        hungUp = false;
        written = 0;
    }

    void run() {
        while (!ending) {
            {
                std::lock_guard lock(mutex);
                if (master >= 0) step();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    void step() {
        char bytes[4096];
        for (int i = 0; i < 8; ++i) {
            const auto count = ::read(master, bytes, sizeof(bytes));
            if (count <= 0) break;
            fromCable.append(bytes, count);
        }
        if (!answered) {
            // Four times in about 8 seconds, then nothing.
            if (!silent && greeted < 4 && Clock::now() >= nextGreeting) {
                toCable += "CLIENT";
                ++greeted;
                nextGreeting = Clock::now() + std::chrono::seconds(2);
            }
            const auto at = fromCable.indexOf("CLIENTSERVER");
            if (at >= 0) {
                fromCable.remove(0, at + 12);
                answered = true;
                ++greetings;
                sendControl(0xc021, 1, 1, QByteArray::fromHex("020600000000"));
            }
        }
        if (answered) {
            for (qsizetype end; (end = fromCable.indexOf('\x7e')) >= 0;) {
                const auto frame = fromCable.left(end);
                fromCable.remove(0, end + 1);
                if (!frame.isEmpty()) receiveFrame(frame);
                if (master < 0) return;
            }
            flush(control);
            flush(rapi);
            // It hangs up by itself once both connections have ended.
            if (up && !hungUp && !staysUp && control.port && control.done() && (!rapi.port || rapi.done())) {
                hungUp = true;
                ++hangUps;
                sendControl(0xc021, 5, 9, {});
            }
        }
        if (!toCable.isEmpty()) {
            const auto count = ::write(master, toCable.constData(), size_t(toCable.size()));
            if (count > 0) toCable.remove(0, count);
        }
    }

    // PPP
    static uint16_t fcs(const QByteArray& data) {
        uint16_t value = 0xffff;
        for (const char byte : data) {
            value ^= uint8_t(byte);
            for (int bit = 0; bit < 8; ++bit) value = value & 1 ? value >> 1 ^ 0x8408 : value >> 1;
        }
        return value;
    }
    void sendFrame(uint16_t protocol, const QByteArray& payload) {
        QByteArray frame = QByteArray::fromHex("ff03") + char(protocol >> 8) + char(protocol) + payload;
        const auto sum = uint16_t(~fcs(frame));
        frame += char(sum);
        frame += char(sum >> 8);
        toCable += '\x7e';
        for (const char byte : frame) {
            if (uint8_t(byte) < 0x20 || byte == '\x7d' || byte == '\x7e') toCable += '\x7d', toCable += char(byte ^ 0x20);
            else toCable += byte;
        }
        toCable += '\x7e';
    }
    void sendControl(uint16_t protocol, uint8_t code, uint8_t id, const QByteArray& data) {
        const auto size = data.size() + 4;
        sendFrame(protocol, QByteArray() + char(code) + char(id) + char(size >> 8) + char(size) + data);
    }
    void askAddress() {
        QByteArray option = QByteArray::fromHex("0306");
        for (int shift = 24; shift >= 0; shift -= 8) option += char(address >> shift);
        sendControl(0x8021, 1, 2, option);
    }
    void receiveFrame(const QByteArray& escaped) {
        QByteArray frame;
        for (qsizetype i = 0; i < escaped.size(); ++i)
            frame += escaped[i] == '\x7d' && i + 1 < escaped.size() ? char(escaped[++i] ^ 0x20) : escaped[i];
        if (frame.size() < 6 || fcs(frame) != 0xf0b8) return;
        frame.chop(2);
        if (frame.startsWith(QByteArray::fromHex("ff03"))) frame.remove(0, 2);
        const auto protocol = uint16_t(uint8_t(frame[0]) << 8 | uint8_t(frame[1]));
        frame.remove(0, 2);
        if (protocol == 0x0021) return receiveIp(frame);
        if ((protocol != 0xc021 && protocol != 0x8021) || frame.size() < 4) return;
        const auto code = frame[0];
        const auto id = uint8_t(frame[1]);
        const auto data = frame.mid(4);
        const bool lcp = protocol == 0xc021;
        if (code == 1) {
            sendControl(protocol, 2, id, data);
            (lcp ? theirLcp : theirIpcp) = true;
        } else if (code == 2) {
            (lcp ? ourLcp : ourIpcp) = true;
        } else if (code == 3 && !lcp && data.size() >= 6) {
            address = get32(data, 2, true);
            askAddress();
        }
        if (lcp && ourLcp && theirLcp && !address) {
            address = 1;
            askAddress();
        }
        if (ourIpcp && theirIpcp && !up) {
            up = true;
            // Internet sharing, which it tries first. A refusal is fine.
            sendTcp(sharing = {1024, 7438, 100}, syn, {});
            control = {1025, 5679, 1000};
            sendTcp(control, syn, {});
            ++control.next;
        }
    }

    // TCP over a cable that loses nothing
    static uint32_t get32(const QByteArray& data, qsizetype at, bool big = false) {
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) value |= uint32_t(uint8_t(data[at + i])) << (big ? 24 - 8 * i : 8 * i);
        return value;
    }
    static void put16(QByteArray& data, qsizetype at, uint32_t value) {
        data[at] = char(value >> 8);
        data[at + 1] = char(value);
    }
    static void put32(QByteArray& data, qsizetype at, uint32_t value) {
        put16(data, at, value >> 16);
        put16(data, at + 2, value & 0xffff);
    }
    static uint16_t sum(const QByteArray& data, uint32_t start = 0) {
        for (qsizetype i = 0; i < data.size(); i += 2)
            start += uint32_t(uint8_t(data[i])) << 8 | (i + 1 < data.size() ? uint8_t(data[i + 1]) : 0);
        while (start >> 16) start = (start & 0xffff) + (start >> 16);
        return uint16_t(~start);
    }
    void sendTcp(const Tcp& to, uint8_t flags, const QByteArray& data) {
        constexpr uint32_t host = 0x0a000202;
        QByteArray ip(20, '\0'), tcp(20, '\0');
        ip[0] = 0x45;
        put16(ip, 2, uint32_t(40 + data.size()));
        ip[8] = char(128);
        ip[9] = 6;
        put32(ip, 12, address);
        put32(ip, 16, host);
        put16(ip, 10, sum(ip));
        put16(tcp, 0, to.port);
        put16(tcp, 2, to.peer);
        put32(tcp, 4, to.next);
        put32(tcp, 8, flags & ack ? to.received : 0);
        tcp[12] = 0x50;
        tcp[13] = char(flags);
        put16(tcp, 14, 32768);
        tcp += data;
        put16(tcp, 16, sum(tcp, uint32_t(6 + tcp.size()) + (address >> 16) + (address & 0xffff) + (host >> 16) + (host & 0xffff)));
        sendFrame(0x0021, ip + tcp);
    }
    void flush(Tcp& to) {
        while (to.open && !to.out.isEmpty() && to.next - to.acknowledged < std::min<uint32_t>(to.window, 8192)) {
            const auto data = to.out.left(1400);
            to.out.remove(0, data.size());
            sendTcp(to, ack | push, data);
            to.next += uint32_t(data.size());
        }
        if (to.open && to.ending && !to.finSent && to.out.isEmpty()) {
            sendTcp(to, ack | fin, {});
            ++to.next;
            to.finSent = true;
        }
    }
    void receiveIp(QByteArray ip) {
        if (ip.size() < 40 || ip[9] != 6) return;
        ip.truncate(uint8_t(ip[2]) << 8 | uint8_t(ip[3]));
        const auto tcp = ip.mid((ip[0] & 15) * 4);
        const auto peer = uint16_t(uint8_t(tcp[0]) << 8 | uint8_t(tcp[1])), port = uint16_t(uint8_t(tcp[2]) << 8 | uint8_t(tcp[3]));
        const auto sequence = get32(tcp, 4, true), acknowledged = get32(tcp, 8, true);
        const auto flags = uint8_t(tcp[13]);
        const auto data = tcp.mid((uint8_t(tcp[12]) >> 4) * 4);
        if (port == sharing.port) {
            if (flags & rst) ++turnedAway;
            return;
        }
        if (port == 990 && (flags & (syn | ack)) == syn) {
            rapi = {990, peer, 5000};
            rapi.received = sequence + 1;
            if (refuse990) {
                ++refusals;
                rapi.next = 0;
                sendTcp(rapi, rst | ack, {});
                rapi = {};
            } else {
                rapi.window = uint32_t(uint8_t(tcp[14])) << 8 | uint8_t(tcp[15]);
                sendTcp(rapi, syn | ack, {});
                rapi.acknowledged = ++rapi.next;
                rapi.open = true;
            }
            return;
        }
        auto& to = port == 990 ? rapi : control;
        if (!to.port || port != to.port || peer != to.peer) return;
        if (flags & rst) {
            to.open = false;
            to.finSent = to.peerEnded = true;
            to.acknowledged = to.next;
            return;
        }
        to.window = uint32_t(uint8_t(tcp[14])) << 8 | uint8_t(tcp[15]);
        if (flags & ack) to.acknowledged = acknowledged;
        if (flags & syn) {
            to.received = sequence + 1;
            to.open = true;
            sendTcp(to, ack, {});
            to.out += QByteArray(4, '\0');
            if (controlLocked) to.out += words({0x00040000u | passwordKey});
            to.out += information();
            return;
        }
        const auto wanted = sequence == to.received;
        if (wanted) {
            to.in += data;
            to.received += uint32_t(data.size());
            if (flags & fin) {
                ++to.received;
                to.peerEnded = to.ending = true;
            }
        }
        if (!data.isEmpty() || (flags & fin)) sendTcp(to, ack, {});
        if (&to == &control ? controlLocked : rapiLocked) {
            takePassword(to, &to == &control ? controlLocked : rapiLocked, &to == &control ? 2 : 1);
            return;
        }
        if (&to == &control) answerPings();
        else answerCalls();
    }

    static QByteArray words(std::initializer_list<uint32_t> values) {
        QByteArray out;
        for (const auto value : values)
            for (int shift = 0; shift < 32; shift += 8) out += char(value >> shift);
        return out;
    }
    static QByteArray wide(const QByteArray& text) {
        QByteArray out;
        for (const char letter : text) out += letter, out += '\0';
        return out + QByteArray(2, '\0');
    }
    // Its version, processor, partners (none), name, platform and model.
    QByteArray information() const {
        const auto label = wide(name), platform = wide("PocketPC"), model = wide("Made Up 1000");
        const auto start = uint32_t(36);
        const auto record = QByteArray::fromHex("0100000004140000") + words({0, 2577, 0, 0, start, start + uint32_t(label.size()),
                                start + uint32_t(label.size() + platform.size())}) + label + platform + model;
        return words({uint32_t(record.size())}) + record;
    }
    // A 16 bit size and the letters with their ending zero, each byte XORed with the key. The reply isn't zero for
    // the right one.
    void takePassword(Tcp& from, bool& locked, int replySize) {
        if (from.in.size() < 2) return;
        const auto size = qsizetype(uint8_t(from.in[0]) | uint8_t(from.in[1]) << 8);
        if (from.in.size() < 2 + size) return;
        auto letters = from.in.mid(2, size);
        from.in.remove(0, 2 + size);
        for (auto& letter : letters) letter = char(letter ^ passwordKey);
        const bool right = size >= 2 && text(letters, 0, size / 2) == password;
        ++(right ? rightPasswords : wrongPasswords);
        if (muteRestart && !--muteRestart) return reset();
        if (right) locked = false;
        else if (closesOnWrong) from.ending = true;
        from.out += QByteArray(1, char(right)) + QByteArray(replySize - 1, '\0');
    }
    void answerPings() {
        while (control.in.size() >= 4) {
            control.out += control.in.left(4);
            control.in.remove(0, 4);
            ++pings;
        }
    }
    void answerCalls() {
        while (rapi.in.size() >= 8 && rapi.in.size() >= 4 + qsizetype(get32(rapi.in, 0))) {
            const auto size = qsizetype(get32(rapi.in, 0));
            const auto call = get32(rapi.in, 4);
            const auto body = rapi.in.mid(8, size - 4);
            rapi.in.remove(0, 4 + size);
            const auto reply = words({0}) + answer(call, body);
            if (master < 0) return;
            rapi.out += words({uint32_t(reply.size())}) + reply;
        }
    }
    static QString text(const QByteArray& body, qsizetype at, qsizetype letters) {
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(body.mid(at).constData()), letters - 1);
    }
    // An optional string: 1, its size in bytes, 1 and the letters.
    static QString optional(const QByteArray& body, qsizetype& at) {
        const auto size = qsizetype(get32(body, at + 4));
        at += 12 + size;
        return text(body, at - size, size / 2);
    }
    QByteArray answer(uint32_t call, const QByteArray& body) {
        qsizetype at = 0;
        switch (call) {
            case 0x3b: ++versions; return words({0, 1, 20}) + QByteArray(20, '\1');
            case 0x1e: return words({0, 0, 5});
            case 0x26: return words({0, 0, 1, 4, 1, 3, 1, 16, 1}) + guid + words({1, 4, 1, 16});
            case 0x21: return words({0, 0});
            case 0x44: return words({0, 13}) + wide("\\My Documents").chopped(2);
            case 0x17: return words({0, 1});
            case 0x03: return words({0, 0x10});
            case 0x09: {
                auto folder = text(body, 8, get32(body, 4));
                folder.chop(1);
                QByteArray entries;
                uint32_t count = 0;
                for (auto file = files.constBegin(); file != files.constEnd(); ++file) {
                    if (!file.key().startsWith(folder)) continue;
                    const auto name = file.key().mid(folder.size()).toLatin1();
                    entries += words({uint32_t(name.size() + 1), 0x20, 0, 0, 0, uint32_t(file.value().size())}) + wide(name);
                    ++count;
                }
                return words({count}) + entries;
            }
            case 0x05: {
                const auto path = text(body, 28, get32(body, 24));
                const bool writing = get32(body, 0) & 0x40000000;
                if (writing ? get32(body, 8) == 1 && files.contains(path) : !files.contains(path)) return words({2, UINT32_MAX});
                if (writing) files[path].clear();
                used = path;
                offset = 0;
                return words({0, 7});
            }
            case 0x06: {
                ++reads;
                const auto part = files[used].mid(offset, get32(body, 8));
                offset += part.size();
                return words({0, 1, uint32_t(part.size())}) + part;
            }
            case 0x07: {
                ++writes;
                const auto size = get32(body, 8);
                files[used] += body.mid(12, size);
                written += int(size);
                if (cutAfter >= 0 && written > cutAfter) closePort();
                return words({0, 1, size});
            }
            case 0x08: return words({0, 1});
            case 0x1a: {
                const auto from = optional(body, at), to = optional(body, at);
                if (!files.contains(from)) return words({2, 0});
                files[to] = files.take(from);
                return words({0, 1});
            }
            case 0x1c: return files.remove(optional(body, at)) ? words({0, 1}) : words({2, 0});
            default: ++unknown; return words({0, 0});
        }
    }

    std::mutex mutex;
    std::atomic<bool> ending{false};
    int master{-1};
    QString password;
    bool controlLocked{false}, rapiLocked{false};
    QByteArray toCable, fromCable;
    bool answered{false}, up{false}, ourLcp{false}, theirLcp{false}, ourIpcp{false}, theirIpcp{false}, hungUp{false};
    uint32_t address{0};
    int greeted{0}, written{0};
    Clock::time_point nextGreeting;
    Tcp control, rapi, sharing;
    QMap<QString, QByteArray> files;
    QString used;
    qsizetype offset{0};
    std::thread worker;
};
