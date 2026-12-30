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
    std::function<void()> disconnect;
    int cutOnCall{-1};  // One-based, before the reply.
    int holdAt{-1};         // Never answers this request.
    bool held{};
    uint32_t topRate{9600};   // The serial rate it asks for.
    uint32_t lineRate{9600};  // The one it uses now.
    bool quietAtRate{};       // Stops answering once the rate has changed.
    std::vector<std::string> databases;  // Empty ones it lists.
    std::vector<std::string> locked;     // Listed too, but they can't be opened.
    bool restoring{}, application{}, memo{};
    QByteArray writtenMemo;
    uint8_t product{1};
    uint32_t freeRam{1024 * 1024};
    int recordCount{}, stallAtRecord{-1};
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
        if (uint8_t(id) == 0xff && calls.empty()) {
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
        if (int(calls.size()) == cutOnCall && disconnect) {
            held = true;
            disconnect();
            return {};
        }
        if (function == holdAt) {
            held = true;
            return {};
        }
        const auto put32 = [](Bytes& out, uint32_t value) {
            for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(value >> shift));
        };
        switch (function) {
            case dlpReadSysInfo: return DlpResponse(function, 0, {{0x20, {3, 0x50, 0, 0, 0, 0, 0, 0, 0, 1, product}}});
            case dlpReadStorageInfo: {
                Bytes data(24);
                data[3] = 1;
                data[4] = 26;
                put32(data, freeRam);
                data.resize(30);
                return DlpResponse(function, 0, {{0x20, data}});
            }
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
                if (!(args.at(0).data.at(0) & 0x80)) return DlpResponse(function, dlpErrNotFound, {});
                auto all = databases;
                all.insert(all.end(), locked.begin(), locked.end());
                const auto index = get16(message, int(message.size()) - 2);
                if (index >= all.size()) return DlpResponse(function, dlpErrNotFound, {});
                const auto& database = all[index];
                Bytes data{0, uint8_t(index), 0, 1, uint8_t(44 + database.size() + 1), 0, 0, 8};
                if (application) data[7] |= dbResource;
                put32(data, application ? FourCc("appl") : FourCc("DATA"));
                put32(data, memo ? FourCc("memo") : FourCc("TEST"));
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
            case dlpCreateDB: {
                const auto& data = args.at(0).data;
                if (restoring) databases.emplace_back(data.begin() + 14, data.end() - 1);
                return DlpResponse(function, 0, {{0x20, {1}}});
            }
            case dlpWriteRecord: {
                if (memo && !restoring) {
                    writtenMemo = raw(args.at(0).data).mid(8);
                    return DlpResponse(function, 0, {{0x20, {0,0,0,1}}});
                }
                if (!restoring) return DlpResponse(function, 0, {});
                const auto& data = args.at(0).data;
                if (data.size() != 8 + 0x7bcc || data[5] != recordCount + 1 ||
                    !std::all_of(data.begin() + 8, data.end(), [](auto b) { return b == 0x55; }))
                    return DlpResponse(function, dlpErrSize, {});
                Bytes uid;
                put32(uid, ++recordCount);
                return DlpResponse(function, 0, {{0x20, uid}});
            }
            case dlpReadOpenDBInfo:
                return DlpResponse(function, 0, {{0x20, {uint8_t(recordCount >> 8), uint8_t(recordCount)}}});
            case dlpReadResource:
                return DlpResponse(function, 0, {{0x20, {'c','o','d','e',0,1,0,0,0,2,0x4e,0x75}}});
            case dlpReadRecord: {
                // The TX stopped replying at index 86 after two 31,710-byte DLP replies.
                const auto& arg = args.at(0);
                const int index = arg.id == 0x20 ? int(get16(raw(arg.data), 4)) - 1 : get16(raw(arg.data), 2);
                if (index < 0) return DlpResponse(function, dlpErrNotFound, {});
                if (index >= recordCount) return DlpResponse(function, dlpErrNotFound, {});
                if (memo && index == stallAtRecord) return DlpResponse(function, dlpErrNotFound, {});
                if (memo) return DlpResponse(function, 0, {{0x20, {0,0,0,uint8_t(index + 1),0,uint8_t(index),
                                                                   0,5,0,0,'K','e','e','p',0}}});
                if (index == stallAtRecord) {
                    held = true;
                    return {};
                }
                Bytes data;
                put32(data, index + 1);
                data.insert(data.end(), {uint8_t(index >> 8), uint8_t(index), 0x7b, 0xcc, 0, 0});
                data.resize(10 + 0x7bcc, 0x55);
                return DlpResponse(function, 0, {{0x20, data}});
            }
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
