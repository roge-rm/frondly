#include "ConnectedHandheld.h"

#include <QCoreApplication>
#include <QThread>

#include <algorithm>
#include <array>

#include "sync/RapiAccess.h"

namespace oneNote {
namespace {
using frondSync::RapiAccess;

constexpr uint32_t noFile = 2, invalidHandle = UINT32_MAX;
constexpr uint32_t chunk = 1024;
constexpr qsizetype maxFile = 16 * 1024 * 1024;

QString tr(const char* text) { return QCoreApplication::translate("OneNoteSync", text); }

[[noreturn]] void fail(const QString& text) { throw Failure{text}; }

class ConnectedHandheld : public HandheldFiles {
    template<typename Call>
    auto with(Call call) {
        return access->WithClient([&](RapiAccess::State state, FrondRapi* client) {
            if (state == RapiAccess::State::busy) fail(tr("Wait for the current ActiveSync operation to finish."));
            if (state == RapiAccess::State::disconnected) fail(tr("The handheld disconnected."));
            return call(client);
        });
    }

    [[noreturn]] void failed(FrondRapi* client) { failed(client, FrondRapiError(client)); }

    [[noreturn]] void failed(FrondRapi* client, uint32_t error) {
        if (!FrondRapiConnected(client)) fail(tr("The handheld disconnected."));
        fail(tr("The handheld returned error %1.").arg(error));
    }

public:
    explicit ConnectedHandheld(std::shared_ptr<RapiAccess> access) : access(std::move(access)) {}

    std::optional<QByteArray> get(const QString& path) override {
        return with([&](FrondRapi* client) -> std::optional<QByteArray> {
            const auto file = FrondRapiOpenFile(client, path.utf16());
            if (file == invalidHandle) {
                if (FrondRapiConnected(client) && FrondRapiError(client) == noFile) return {};
                failed(client);
            }
            QByteArray bytes;
            std::array<char, chunk> part;
            uint32_t count = 0;
            bool read;
            while ((read = FrondRapiRead(client, file, part.data(), chunk, &count)) && count && bytes.size() <= maxFile)
                bytes.append(part.data(), count);
            const auto error = read ? 0 : FrondRapiError(client);
            FrondRapiCloseFile(client, file);
            if (!read) failed(client, error);
            if (bytes.size() > maxFile) fail(tr("The OneNote connection returned too much data."));
            return bytes;
        });
    }

    void put(const QString& path, const QByteArray& bytes) override {
        with([&](FrondRapi* client) {
            const auto file = FrondRapiReplace(client, path.utf16());
            if (file == invalidHandle) failed(client);
            bool written = true;
            // Larger RAPI writes can stall.
            for (qsizetype i = 0; written && i < bytes.size(); i += chunk)
                written = FrondRapiWrite(client, file, bytes.constData() + i,
                                         uint32_t(std::min<qsizetype>(chunk, bytes.size() - i)));
            const auto error = written ? 0 : FrondRapiError(client);
            const bool closed = FrondRapiCloseFile(client, file);
            if (!written) failed(client, error);
            if (!closed) failed(client);
        });
    }

    void run(const QString& path, const QString& args, bool& running) override {
        with([&](FrondRapi* client) {
            if (FrondRapiRun(client, path.utf16(), args.utf16())) return;
            // With the link gone it may have started.
            running = !FrondRapiConnected(client);
            failed(client);
        });
    }

    // Windows CE keeps a program's file locked until it has closed, just after its reply appears.
    void remove(const QString& path) override {
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (attempt) QThread::msleep(200);
            const bool gone = with([&](FrondRapi* client) {
                return FrondRapiRemove(client, path.utf16()) || !FrondRapiConnected(client) ||
                    FrondRapiError(client) == noFile;
            });
            if (gone) return;
        }
    }

private:
    const std::shared_ptr<RapiAccess> access;
};
} // namespace

std::unique_ptr<HandheldFiles> connectedHandheld(std::shared_ptr<RapiAccess> access) {
    return std::make_unique<ConnectedHandheld>(std::move(access));
}

} // namespace oneNote
