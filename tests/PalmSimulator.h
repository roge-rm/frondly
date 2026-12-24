#pragma once

// The handheld's side of a HotSync over Network HotSync or a serial cradle, with no databases by default.

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

#include <QByteArray>

#include "sync/Dlp.h"
#include "sync/Link.h"

class PalmSimulator {
 public:
    uint32_t userId{0};
    std::string name;
    std::vector<uint8_t> calls;  // the DLP requests so far
    bool ended{false};
    uint16_t endStatus{0};
    std::function<void(const QByteArray&)> send;
    int holdAt{-1};         // Never answers this request.
    bool held{};
    uint32_t topRate{9600};   // The serial rate it asks for.
    uint32_t lineRate{9600};  // The one it uses now.
    bool quietAtRate{};       // Stops answering once the rate has changed.
    std::vector<std::string> databases;  // Empty ones it lists.
    std::vector<std::string> locked;     // Listed too, but they can't be opened.
    uint32_t modification{};             // Of every database.

    PalmSimulator(uint32_t userId, std::string name, bool serial) : userId(userId), name(std::move(name)), serial(serial) {}

    int count(uint8_t function) const { return int(std::count(calls.begin(), calls.end(), function)); }
    // Whether the desktop did anything but look at the handheld and end the sync.
    bool untouched() const {
        return std::all_of(calls.begin(), calls.end(), [](uint8_t call) {
            return call == frondSync::dlpReadSysInfo || call == frondSync::dlpReadUserInfo ||
                   call == frondSync::dlpGetSysDateTime || call == frondSync::dlpEndOfSync;
        });
    }

    void start() {
        lineRate = 9600;
        if (serial) padp(1, {1, 0xc0, 0, 10, 1, 0, 1, 1, 0, 0, uint8_t(topRate >> 24), uint8_t(topRate >> 16), uint8_t(topRate >> 8), uint8_t(topRate)});
        else send(QByteArray::fromHex("01ff0000000190"));
    }

    void receive(const QByteArray& bytes) {
        input += bytes;
        while (serial ? readPadp() : readNet()) {}
    }

 private:
    static QByteArray raw(const frondSync::Bytes& bytes) {
        return {reinterpret_cast<const char*>(bytes.data()), qsizetype(bytes.size())};
    }
    static uint16_t get16(const QByteArray& bytes, int at) { return uint16_t(uint8_t(bytes[at]) << 8 | uint8_t(bytes[at + 1])); }
    void padp(uint8_t id, const frondSync::Bytes& body) { send(raw(frondSync::SlpPacket(3, 3, 2, id, body))); }

    bool readNet() {
        if (input.size() < 6) return false;
        const int size = get16(input, 4);
        if (input.size() < 6 + size) return false;
        const auto id = input[1];
        const auto message = input.mid(6, size);
        input.remove(0, 6 + size);
        if (uint8_t(id) == 0xff) {
            send(QByteArray::fromHex(message[0] == '\x12' ? "01ff0000000192" : "01ff0000000193"));
            return true;
        }
        const auto answer = raw(dlp(message));
        if (held) return false;
        QByteArray header(6, '\0');
        header[0] = 1;
        header[1] = id;
        header[4] = char(answer.size() >> 8);
        header[5] = char(answer.size());
        send(header + answer);
        return true;
    }

    bool readPadp() {
        if (input.size() < 12) return false;
        const int size = get16(input, 6);
        if (input.size() < 12 + size) return false;
        const auto id = uint8_t(input[8]);
        const auto body = input.mid(10, size);
        input.remove(0, 12 + size);
        if (body[0] != 1 || (quietAtRate && lineRate != 9600)) return true;
        padp(id, {2, uint8_t(body[1]), uint8_t(body[2]), uint8_t(body[3])});
        const auto message = body.mid(4);
        if (message[0] == '\x02') {  // the answer to the wakeup
            if (message[1] & 0x80) lineRate = uint32_t(get16(message, 6)) << 16 | get16(message, 8);
            return true;
        }
        const auto answer = dlp(message);
        if (held) return false;
        frondSync::Bytes reply{1, 0xc0, uint8_t(answer.size() >> 8), uint8_t(answer.size())};
        reply.insert(reply.end(), answer.begin(), answer.end());
        padp(id, reply);
        return true;
    }

    frondSync::Bytes dlp(const QByteArray& message) {
        using namespace frondSync;
        uint8_t function = 0;
        std::vector<DlpArg> args;
        if (!DlpParseRequest(Bytes(message.begin(), message.end()), function, args)) return {};
        calls.push_back(function);
        if (function == holdAt) {
            held = true;
            return {};
        }
        const auto put32 = [](Bytes& out, uint32_t value) {
            for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(value >> shift));
        };
        switch (function) {
            case dlpReadSysInfo: return DlpResponse(function, 0, {{0x20, {3, 0x50, 0, 0, 0, 0, 0, 0, 0, 0}}});
            case dlpReadUserInfo: {
                Bytes data;
                put32(data, userId);
                data.resize(28);
                data.push_back(uint8_t(name.size() + 1));
                data.push_back(0);
                data.insert(data.end(), name.begin(), name.end());
                data.push_back(0);
                return DlpResponse(function, 0, {{0x20, data}});
            }
            case dlpWriteUserInfo: {
                const auto& data = args.at(0).data;
                if (data[20] & 0x80) userId = uint32_t(data[0]) << 24 | uint32_t(data[1]) << 16 | uint32_t(data[2]) << 8 | data[3];
                if (data[20] & 0x10) name.assign(data.begin() + 22, data.end() - 1);
                return DlpResponse(function, 0, {});
            }
            case dlpGetSysDateTime: return DlpResponse(function, 0, {{0x20, {0x07, 0xd4, 1, 1, 12, 0, 0, 0}}});
            case dlpReadDBList: {
                auto all = databases;
                all.insert(all.end(), locked.begin(), locked.end());
                const auto index = get16(message, int(message.size()) - 2);
                if (index >= all.size()) return DlpResponse(function, dlpErrNotFound, {});
                const auto& database = all[index];
                Bytes data{0, uint8_t(index), 0, 1, uint8_t(44 + database.size() + 1), 0, 0, 8};
                put32(data, 0x44415441);  // DATA
                put32(data, 0x54455354);  // TEST
                data.resize(4 + 14);
                put32(data, modification);
                data.resize(4 + 43);
                data.push_back(uint8_t(index));
                data.insert(data.end(), database.begin(), database.end());
                data.push_back(0);
                return DlpResponse(function, 0, {{0x20, data}});
            }
            case dlpOpenDB: {
                const auto& data = args.at(0).data;
                const std::string database(data.begin() + 2, data.end() - 1);
                if (std::find(databases.begin(), databases.end(), database) == databases.end())
                    return DlpResponse(function, dlpErrNotFound, {});
                return DlpResponse(function, 0, {{0x20, {1}}});
            }
            case dlpReadOpenDBInfo: return DlpResponse(function, 0, {{0x20, {0, 0}}});
            case dlpReadAppBlock:
            case dlpReadSortBlock: return DlpResponse(function, dlpErrNotFound, {});
            case dlpEndOfSync:
                ended = true;
                endStatus = uint16_t(args.at(0).data[0] << 8 | args.at(0).data[1]);
                return DlpResponse(function, 0, {});
            default: return DlpResponse(function, 0, {});
        }
    }

    const bool serial;
    QByteArray input;
};
