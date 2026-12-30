#pragma once

// The device's side of ActiveSync over IP, with an empty Frond Sync folder and no registry
// besides the desktop partnership.

#include <functional>
#include <initializer_list>

#include <QByteArray>
#include <QHostAddress>
#include <QMap>
#include <QTcpSocket>

struct MobileSimulator {
    QTcpSocket control, rapi;
    QList<uint32_t> operations;
    int cutOnCall{-1};  // One-based, before the reply.
    int versions{0}, folders{0}, lists{0}, others{0};
    bool failFolder{};  // The device can't make its sync folder.
    QByteArray platform, model;
    QByteArray documents;  // its documents folder, empty if it doesn't say
    bool syncing{};     // The device says it is in the middle of a Pocket Outlook sync.
    int asked{0};       // how often it said whether it is
    std::function<void()> syncStarted;
    bool silent{};      // The device stops answering.
    QMap<QString, QByteArray> files;
    bool listDocuments{};
    QString program;    // the last one started
    // The last number of its information record. 0 is no password, 0xffffffff is for its own unlock screen, and the low
    // byte of any other is the key for one the desktop sends.
    uint32_t lockState{0};
    QString password;
    bool muteReply{};   // The device doesn't say whether a password was right.
    int rightPasswords{0}, wrongPasswords{0};
    int unlockScreens{0};  // times it was asked to show it

    explicit MobileSimulator(quint16 port) {
        const QHostAddress desktop(QStringLiteral("127.0.0.1"));
        QObject::connect(&control, &QTcpSocket::connected, [this] { control.write(words({0})); });
        QObject::connect(&control, &QTcpSocket::readyRead, [this, desktop, port] {
            fromDesktop += control.readAll();
            if (!known && take({3})) {
                known = true;
                const uint32_t minor = lockState == UINT32_MAX ? 2 : 1;
                QByteArray info = QByteArray(16, '\xab') + words({5, minor, 3}) + QByteArray("S\0a\0m\0\0\0", 8) + QByteArray(20, '\0') +
                                  words({uint32_t(platform.size())}) + platform + words({uint32_t(model.size())}) + model +
                                  '\0' + words({0, lockState});
                control.write(words({4, uint32_t(info.size())}) + info);
            }
            if (lockState == UINT32_MAX) {
                if (take({8})) ++unlockScreens;
                if (take({0, 12})) lockState = 0;
            } else if (known && lockState) {
                takePassword();
            }
            if (!lockState && take({5, 4, 1})) rapi.connectToHost(desktop, port);
        });
        QObject::connect(&rapi, &QTcpSocket::connected, [this] { rapi.write(words({1})); });
        QObject::connect(&rapi, &QTcpSocket::readyRead, [this] {
            calls += rapi.readAll();
            while (!silent && calls.size() >= 8 && calls.size() >= 4 + int(word(0))) {
                const auto call = word(4);
                const auto body = calls.mid(8, int(word(0)) - 4);
                calls.remove(0, 4 + int(word(0)));
                operations.append(call);
                if (operations.size() == cutOnCall) {
                    rapi.abort();
                    control.abort();
                    return;
                }
                rapi.write(answer(call, body));
            }
        });
        control.connectToHost(desktop, port);
    }
    // The person unlocks it, or it gives up on that.
    void unlock(bool unlocked = true) { control.write(words({unlocked ? 0 : UINT32_MAX})); }
    // What the desktop sent that it had no use for.
    QByteArray unread() const { return fromDesktop; }

 private:
    bool take(std::initializer_list<uint32_t> values) {
        const auto message = words(values);
        if (!fromDesktop.startsWith(message)) return false;
        fromDesktop.remove(0, message.size());
        return true;
    }
    // A 16 bit size, then the text with its ending zero, each byte XORed with the key.
    void takePassword() {
        if (fromDesktop.size() < 2) return;
        const int size = uint8_t(fromDesktop[0]) | uint8_t(fromDesktop[1]) << 8;
        if (fromDesktop.size() < 2 + size) return;
        auto letters = fromDesktop.mid(2, size);
        fromDesktop.remove(0, 2 + size);
        for (auto& letter : letters) letter = char(letter ^ char(lockState));
        QByteArray wanted;
        for (const auto letter : password + QChar(0)) wanted += char(letter.unicode()), wanted += char(letter.unicode() >> 8);
        const bool right = letters == wanted;
        ++(right ? rightPasswords : wrongPasswords);
        if (muteReply) return;
        if (right) lockState = 0;
        control.write(QByteArray(right ? "\1\0" : "\0\0", 2));
    }
    static QByteArray words(std::initializer_list<uint32_t> values) {
        QByteArray out;
        for (const auto value : values)
            for (int shift = 0; shift < 32; shift += 8) out += char(value >> shift);
        return out;
    }
    uint32_t word(int at) const {
        uint32_t value = 0;
        for (int i = 3; i >= 0; --i) value = value << 8 | uint8_t(calls[at + i]);
        return value;
    }
    static uint32_t number(const QByteArray& body, int at) {
        uint32_t value = 0;
        for (int i = 3; i >= 0; --i) value = value << 8 | uint8_t(body[at + i]);
        return value;
    }
    // A string starts with its size and ends with a zero.
    static QString text(const QByteArray& body) {
        return QString::fromUtf16(reinterpret_cast<const char16_t*>(body.mid(4).constData()), number(body, 0) / 2 - 1);
    }
    // Each answer has its length, the last error and the result.
    QByteArray answer(uint32_t call, const QByteArray& body) {
        switch (call) {
            case 0x0e: return configure(body);
            case 0x4b: {
                QByteArray path;
                for (const char letter : documents) path += letter, path += '\0';
                return words({uint32_t(8 + path.size()), 0, uint32_t(documents.size())}) + path;
            }
            case 0x43: ++versions; return words({8, 0, 1});
            case 0x28: ++folders; return failFolder ? words({8, 5, 0}) : words({8, 0, 1});
            case 0x14:
                if (text(body) == "\\My Documents") return words({8,0,16});
                return files.contains(text(body)) ? words({8,0,32}) : words({8,2,UINT32_MAX});
            case 0x5c: return words({32,0,1,1u<<25,0,1u<<26,0,1u<<25,0});
            case 0x42: return words({8,0,1});
            case 0x1a: {
                ++lists;
                const auto pattern = text(body);
                if (listDocuments || (pattern.endsWith(".cab") && files.contains(pattern))) {
                    const auto prefix = pattern.chopped(1);
                    QMap<QString,int> children;
                    for (auto it=files.begin(); it!=files.end(); ++it) {
                        if (!pattern.endsWith("\\*")) {
                            if (pattern == it.key()) children[pattern.section('\\',-1)] = it.value().size();
                            continue;
                        }
                        if (!it.key().startsWith(prefix)) continue;
                        const auto tail = it.key().mid(prefix.size());
                        children[tail.section('\\',0,0)] = tail.contains('\\') ? -1 : it.value().size();
                    }
                    QByteArray rows;
                    for (auto it=children.begin(); it!=children.end(); ++it) {
                        QByteArray name(reinterpret_cast<const char*>(it.key().utf16()),(it.key().size()+1)*2);
                        rows += words({uint32_t(name.size()),it.value()<0 ? 16u : 32u});
                        if (number(body, body.size()-4) & 8) rows += words({0,0});
                        rows += words({0,uint32_t(std::max(0,it.value()))}) + name;
                    }
                    return words({uint32_t(12+rows.size()),0,1,uint32_t(children.size())}) + rows;
                }
                if (pattern != "\\pim.vol" || !files.contains(pattern)) return words({12, 0, 1, 0});
                const QByteArray name("p\0i\0m\0.\0v\0o\0l\0\0\0", 16);
                return words({44, 0, 1, 1, 16, 0x20, 0, uint32_t(files.value(pattern).size())}) + name;
            }
            case 0x59: if (syncStarted) syncStarted(); return words({8, 0, 0});
            case 0x16: {
                const auto path = text(body);
                const bool writes = number(body, 4 + int(number(body, 0))) & 0x40000000;
                if (!writes && !files.contains(path)) return words({8, 2, UINT32_MAX});
                if (writes && number(body, 12 + int(number(body, 0))) != 3) files[path].clear();
                open = path;
                offset = 0;
                return words({8, 0, 7});
            }
            case 0x17: {
                const auto part = files[open].mid(offset, number(body, 4));
                offset += part.size();
                return words({uint32_t(12 + part.size()), 0, 1, uint32_t(part.size())}) + part;
            }
            case 0x18: files[open] += body.mid(8, number(body, 4)); return words({12, 0, 1, number(body, 4)});
            case 0x19: return words({8, 0, 1});
            case 0x2b: {
                const auto from = text(body), to = text(body.mid(4 + number(body,0)));
                if (!files.contains(from) || files.contains(to)) return words({8,5,0});
                files[to] = files.take(from);
                return words({8,0,1});
            }
            case 0x2d: return files.remove(text(body)) ? words({8, 0, 1}) : words({8, 2, 0});
            case 0x2a: program = text(body); return words({24, 0, 1, 0, 0, 0, 0});
            default: ++others; return words({8, 0, 1});
        }
    }

    // Keeps the partnership the desktop writes and gives it back when asked.
    QByteArray configure(const QByteArray& body) {
        QByteArray request, found;
        for (int i = 4; i < body.size(); i += 2)
            if (body[i]) request += body[i];
        const auto quoted = [&](const char* before) {
            const auto start = request.indexOf(before) + int(qstrlen(before));
            return request.mid(start, request.indexOf('"', start) - start);
        };
        const auto entry = [&](const QByteArray& type, const QByteArray& values) {
            return values.isEmpty() ? "<nocharacteristic type=\"" + type + "\"/>"
                                    : "<characteristic type=\"" + type + "\">" + values + "</characteristic>";
        };
        if (request.contains("<characteristic-query recursive=\"false\" type=\"Sources\"/>")) {
            found = "<characteristic recursive=\"false\" type=\"Sources\">" +
                    (source.isEmpty() ? QByteArray() : entry(sourceId, source)) + "</characteristic>";
        } else if (request.contains("<characteristic-query")) {
            const auto type = quoted("<characteristic-query type=\"");
            found = entry(type, type.endsWith("\\P1") ? slot : type.endsWith("\\P2") ? QByteArray()
                              : type.endsWith("Partners") ? "<parm name=\"PCur\" value=\"" + current + "\"/>" : source);
        } else if (request.contains("\"StoreType\"")) {
            sourceId = quoted("type=\"Sources\"><characteristic type=\"");
            source = "<parm name=\"Server\" value=\"" + quoted("name=\"Server\" value=\"") + "\"/><parm name=\"StoreType\" value=\"2\"/>";
        } else if (request.contains("\"Providers\"")) {
            ++asked;
            if (syncing) return words({8, 0, 0x80070005});
        } else {
            if (request.contains("DataSourceID")) {
                slot.clear();
                for (const char* name : {"DataSourceID", "PName", "PId"}) {
                    const auto start = QByteArray("<parm name=\"") + name + "\" value=\"";
                    slot += start + quoted(start.constData()) + "\"/>";
                }
            }
            if (request.contains("PCur")) current = quoted("name=\"PCur\" value=\"");
        }
        QByteArray reply;
        for (const char letter : "<wap-provisioningdoc>" + found + "</wap-provisioningdoc>") reply += letter, reply += '\0';
        return words({uint32_t(12 + reply.size()), 0, 0, uint32_t(reply.size())}) + reply;
    }

    QString open;
    qsizetype offset{0};
    bool known{false};  // it has sent its information record
    QByteArray fromDesktop, calls, slot, source, sourceId, current{"0"};
};
