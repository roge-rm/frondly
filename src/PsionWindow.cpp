#ifdef FRONDLY_SERIAL
#include "PsionFiles.h"

#include <algorithm>
#include <QComboBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
using namespace frondDevice;

class Port final : public SerialLink {
    QSerialPort serial;
    std::atomic<bool> wake{false};
    std::atomic<bool>& stop;

public:
    Port(QObject* parent, std::atomic<bool>& stop) : serial(parent), stop(stop) {}
    void Wake() override { wake = true; }
    void Close() override { stop = true; }
    bool SetDtr(bool on) override { return serial.setDataTerminalReady(on); }
    bool SetRts(bool on) override { return serial.setRequestToSend(on); }
    bool Configure(const SerialSetup& s) override {
        return s.dataBits == 8 && s.stopBits == 1 && s.parity == SerialSetup::Parity::none &&
            serial.setBaudRate(s.speed) &&
            serial.setFlowControl(s.rtsCts ? QSerialPort::HardwareControl : QSerialPort::NoFlowControl) &&
            SetDtr(s.dtr) && (s.rtsCts || SetRts(s.rts));
    }
    QString open(const QString& name) {
        serial.setPortName(name);
        serial.setReadBufferSize(65536);
        return serial.open(QIODevice::ReadWrite) ? QString{} : serial.errorString();
    }

    // Bound a blocking driver wait so closing the window interrupts a stalled transfer.
    long transfer(uint8_t* out, const uint8_t* in, size_t size, int ms) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (!stop) {
            if (wake.exchange(false)) return 0;
            if (out && serial.bytesAvailable()) return serial.read(reinterpret_cast<char*>(out), size);
            if (in && serial.bytesToWrite() < 4096)
                return serial.write(reinterpret_cast<const char*>(in), size);
            const int wait = int(std::clamp<qint64>(ms - elapsed.elapsed(), 0, 20));
            bool ready = out ? serial.waitForReadyRead(wait) : serial.waitForBytesWritten(wait);
            if (!ready && serial.error() != QSerialPort::TimeoutError && serial.error() != QSerialPort::NoError)
                return -1;
            if (!ready && elapsed.elapsed() >= ms) return 0;
        }
        return -1;
    }
    long Read(uint8_t* out, size_t max, int ms) override { return transfer(out, nullptr, max, ms); }
    long Write(const uint8_t* in, size_t size, int ms) override { return transfer(nullptr, in, size, ms); }
};

struct Row {
    Path path;
    QString name;
    bool folder;
    std::optional<uint64_t> size;
};

struct Listing {
    std::vector<Row> rows;
    QString error;
};

Listing list(Session& device, const Path& folder) {
    Listing result;
    if (folder.volume.empty()) {
        auto volumes = device.Volumes();
        if (!volumes.ok()) return {{}, psionFiles::error(volumes.error)};
        for (const auto& v : volumes.value) {
            if (!v.present) continue;
            result.rows.push_back({{v.id, "/", v.media}, QString::fromStdString(v.id + ": " + v.label)
                + (v.locked ? QObject::tr(" (locked)") : QString{}), true, {}});
        }
    } else {
        auto entries = device.List(folder);
        if (!entries.ok()) return {{}, psionFiles::error(entries.error)};
        for (const auto& e : entries.value) {
            Path path = folder;
            if (path.path != "/") path.path += "/";
            path.path += e.name;
            result.rows.push_back({path, QString::fromStdString(e.name), e.folder, e.size});
        }
    }
    return result;
}

struct Worker : QObject {
    Port port;
    std::unique_ptr<Session> device;
    QTimer* timer = new QTimer(this);
    explicit Worker(std::atomic<bool>& stop) : port(this, stop) {}
};

class Browser final : public QDialog {
    std::atomic<bool> stop{false};
    QThread thread;
    Worker* worker = nullptr;
    QComboBox *ports = new QComboBox, *rates = new QComboBox;
    QPushButton *start = new QPushButton(tr("Connect read-only")), *up = new QPushButton(tr("Up")),
                *refresh = new QPushButton(tr("Refresh")), *open = new QPushButton(tr("Open")),
                *backup = new QPushButton(tr("Back up drive…"));
    QLabel* location = new QLabel;
    QTreeWidget* tree = new QTreeWidget;
    QPlainTextEdit* status = new QPlainTextEdit;
    Path folder;
    std::vector<Row> rows;
    bool busy = false;

    void updateActions() {
        const int index = tree->indexOfTopLevelItem(tree->currentItem());
        const bool ready = worker && !busy;
        const bool selected = index >= 0 && size_t(index) < rows.size();
        up->setEnabled(ready && !folder.volume.empty());
        refresh->setEnabled(ready);
        backup->setEnabled(ready && !folder.volume.empty());
        open->setEnabled(ready && selected);
        open->setText(selected && !rows.at(index).folder ? tr("Download…") : tr("Open"));
        tree->setEnabled(ready);
    }

    void finish(QString message) {
        busy = false;
        status->setPlainText(message);
        updateActions();
    }

    void disconnectPort(const QString& message) {
        stop = true;
        thread.quit();
        thread.wait();
        worker = nullptr;
        folder = {};
        tree->clear();
        rows.clear();
        location->clear();
        start->setEnabled(true);
        ports->setEnabled(true);
        rates->setEnabled(true);
        finish(message);
    }

    void browse(Path path) {
        busy = true;
        status->setPlainText(tr("Reading…"));
        updateActions();
        QMetaObject::invokeMethod(worker, [this, path] {
            auto result = list(*worker->device, path);
            QMetaObject::invokeMethod(this, [this, path, result = std::move(result)] {
                if (!result.error.isEmpty()) return finish(result.error);
                folder = path;
                location->setText(path.volume.empty() ? tr("Drives") : QString::fromStdString(path.volume + ":" + path.path));
                tree->clear();
                rows = result.rows;
                for (const auto& row : rows)
                    new QTreeWidgetItem(tree, {row.name, row.folder ? tr("Folder") :
                        row.size ? locale().formattedDataSize(*row.size) : QString{}});
                finish(tr("%1 items").arg(rows.size()));
            });
        });
    }

    void transfer(Row row, bool drive) {
        const auto target = drive ? QFileDialog::getExistingDirectory(this, tr("Create a backup in…"))
                                   : QFileDialog::getSaveFileName(this, tr("Download as…"), QFileInfo(row.name).fileName());
        if (target.isEmpty() || !worker || busy) return;
        busy = true;
        status->setPlainText(drive ? tr("Backing up the drive…") : tr("Downloading…"));
        updateActions();
        QMetaObject::invokeMethod(worker, [this, row, drive, target] {
            const auto message = drive ? psionFiles::backup(*worker->device, row.path, target)
                                       : psionFiles::download(*worker->device, row.path, target, row.size);
            QMetaObject::invokeMethod(this, [this, message] { finish(message); });
        });
    }

    void connectPort() {
        stop = false;
        worker = new Worker(stop);
        worker->moveToThread(&thread);
        connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.start();
        start->setEnabled(false);
        ports->setEnabled(false);
        rates->setEnabled(false);
        busy = true;
        status->setPlainText(tr("Connecting…"));
        QMetaObject::invokeMethod(worker, [this, name = ports->currentText(), speed = rates->currentText().toUInt()] {
            auto message = worker->port.open(name);
            if (message.isEmpty()) {
                PsionOptions options;
                options.serial->speed = speed;
                auto result = OpenPsion(worker->port, options);
                if (result.ok()) worker->device = std::move(result.value);
                else message = psionFiles::error(result.error);
            }
            if (!worker->device) {
                QMetaObject::invokeMethod(this, [this, message] { disconnectPort(message); });
                return;
            }
            connect(worker->timer, &QTimer::timeout, worker, [this] {
                const auto error = worker->device->Idle(10);
                if (!error.ok()) {
                    worker->timer->stop();
                    QMetaObject::invokeMethod(this, [this, error] { disconnectPort(psionFiles::error(error)); });
                }
            });
            worker->timer->start(10);
            QMetaObject::invokeMethod(this, [this] { browse({}); });
        });
    }

public:
    explicit Browser(QWidget* parent) : QDialog(parent) {
        setWindowTitle(tr("Psion EPOC files"));
        resize(660, 520);
        auto* body = new QVBoxLayout(this);
        auto* setup = new QHBoxLayout;
        ports->setEditable(true);
        ports->setAccessibleName(tr("Serial port"));
        for (auto port : QSerialPortInfo::availablePorts()) ports->addItem(port.systemLocation());
        rates->addItems({"115200", "57600", "38400", "19200", "9600"});
        rates->setAccessibleName(tr("Baud rate"));
        setup->addWidget(ports, 1);
        setup->addWidget(rates);
        setup->addWidget(start);
        body->addLayout(setup);
        location->setTextFormat(Qt::PlainText);
        location->setWordWrap(true);
        body->addWidget(location);
        tree->setHeaderLabels({tr("Name"), tr("Size")});
        tree->setRootIsDecorated(false);
        tree->setSelectionMode(QAbstractItemView::SingleSelection);
        tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        body->addWidget(tree, 1);
        status->setReadOnly(true);
        status->setMaximumHeight(96);
        body->addWidget(status);
        auto* buttons = new QHBoxLayout;
        auto* close = new QPushButton(tr("Disconnect and close"));
        for (auto button : {up, refresh, open, backup, close}) buttons->addWidget(button);
        body->addLayout(buttons);
        connect(close, &QPushButton::clicked, this, &QDialog::reject);
        connect(start, &QPushButton::clicked, this, &Browser::connectPort);
        connect(tree, &QTreeWidget::currentItemChanged, this, &Browser::updateActions);
        connect(tree, &QTreeWidget::itemDoubleClicked, open, &QPushButton::click);
        connect(refresh, &QPushButton::clicked, this, [this] { browse(folder); });
        connect(up, &QPushButton::clicked, this, [this] {
            Path parent = folder;
            if (parent.path == "/") parent = {};
            else parent.path.resize(std::max<size_t>(1, parent.path.rfind('/')));
            browse(parent);
        });
        connect(open, &QPushButton::clicked, this, [this] {
            const auto index = tree->indexOfTopLevelItem(tree->currentItem());
            if (index < 0 || size_t(index) >= rows.size()) return;
            const auto row = rows.at(index);
            if (row.folder) browse(row.path);
            else transfer(row, false);
        });
        connect(backup, &QPushButton::clicked, this, [this] { transfer({folder, {}, true, {}}, true); });
        finish(tr("Turn on Remote link on the Psion and select the same baud rate here."));
    }

    ~Browser() override {
        stop = true;
        thread.quit();
        thread.wait();
    }
};
}

void browsePsion(QWidget* parent) { Browser(parent).exec(); }
#endif
