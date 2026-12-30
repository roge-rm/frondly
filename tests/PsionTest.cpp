#include "PsionFiles.h"
#include <QDir>
#include <QFile>

struct Device : frondDevice::Session {
    Device() : Session(frondDevice::Access::readOnly) {}
    bool fail = false;
    bool backedUp = false;
    void DoWake() override {}
    frondDevice::Error DoIdle(int) override { return {}; }
    frondDevice::Result<uint64_t> DoRead(const frondDevice::Path&, const frondDevice::Sink& sink) override {
        if (!sink(reinterpret_cast<const uint8_t*>("new"), 3) || fail)
            return {{frondDevice::ErrorCode::disconnected}, 0};
        return {{}, 3};
    }
    frondDevice::Result<std::vector<frondDevice::Volume>> DoVolumes() override {
        frondDevice::Volume volume;
        volume.id = "C";
        volume.media = "card";
        return {{}, {volume}};
    }
    frondDevice::Result<frondDevice::JobReport> DoBackup(const frondDevice::BackupRequest& r,
                                                          const frondDevice::JobControl&) override {
        backedUp = !r.closePrograms && r.volume == "C" && QDir(QString::fromStdString(r.folder)).exists();
        frondDevice::JobReport report;
        report.skipped.push_back({"Busy"});
        return {{}, report};
    }
};

int main() {
    Device device;
    QTemporaryDir dir;
    if (!dir.isValid()) return 1;
    const auto target = dir.filePath("local");
    QFile file(target);
    if (!file.open(QIODevice::WriteOnly) || file.write("old") != 3) return 2;
    file.close();
    auto contents = [&]() {
        if (!file.open(QIODevice::ReadOnly)) return QByteArray{};
        auto bytes = file.readAll();
        file.close();
        return bytes;
    };
    frondDevice::Path path{"C", "/document", "card"};
    device.fail = true;
    psionFiles::download(device, path, target, 3);
    if (contents() != "old") return 3;
    device.fail = false;
    psionFiles::download(device, path, target, 4);
    if (contents() != "old") return 4;
    psionFiles::download(device, path, target, 3);
    if (contents() != "new") return 5;
    psionFiles::backup(device, {"C", "/", "other"}, dir.path());
    if (device.backedUp) return 6;
    const auto result = psionFiles::backup(device, path, dir.path());
    return device.backedUp && result.startsWith("Partial backup") ? 0 : 7;
}
