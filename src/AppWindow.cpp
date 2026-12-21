#include "AppWindow.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QFrame>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>

#include "SyncWindow.h"
#include "sync/SyncStore.h"

namespace {

using Mode = DeviceConnection::Mode;

class ProfileWindow : public SyncWindow {
 public:
    using SyncWindow::SyncWindow;
    void reject() override {}
};

QLabel* label(const QString& text = {}, const char* style = nullptr) {
    auto* result = new QLabel(text);
    result->setTextFormat(Qt::PlainText);
    result->setWordWrap(true);
    if (style) result->setObjectName(style);
    return result;
}

QFrame* card() {
    auto* frame = new QFrame;
    frame->setObjectName("card");
    return frame;
}

QString openFiles(frondSync::SyncLibrary& library, qint64 id) {
    const auto profile = library.FindProfile(id);
    if (!profile) return QObject::tr("Choose a Windows Mobile device with a sync profile.");
    std::string error;
    frondSync::ProfileSyncLock lock;
    if (!lock.Acquire(library.Root(), id, error)) return QString::fromStdString(error);
    const auto confirmed = library.FindProfile(id);
    if (!confirmed || confirmed->folder != profile->folder)
        return QObject::tr("The sync profile changed.");
    try {
        const auto path = frondSync::ActiveSyncFilesFolder(library.ProfilePath(*confirmed), true);
        if (QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(path)))) return {};
        return QObject::tr("Could not open the profile Files folder.");
    } catch (const std::exception& failure) {
        return QString::fromUtf8(failure.what());
    }
}

}  // namespace

AppWindow::AppWindow(quint16 activeSyncPort, const QString& syncRoot)
    : root(syncRoot), devices(loadDevices(root)), connection(activeSyncPort) {
    setWindowTitle(tr("Frondly"));
    resize(1080, 700);
    setMinimumSize(780, 520);
    setObjectName("appWindow");
    setStyleSheet(R"(
        QWidget#appWindow { background: #f5f7f3; color: #172c24; }
        QFrame#sidebar { background: #18342b; }
        QLabel#wordmark { color: #f6fbf4; font-size: 27px; font-weight: 700; }
        QListWidget#navigation { background: #18342b; color: #d3e4d8; border: none; outline: 0; }
        QListWidget#navigation::item { padding-left: 12px; border-radius: 6px; }
        QListWidget#navigation::item:hover { background: #26493c; }
        QListWidget#navigation::item:selected { background: #355746; color: white; font-weight: 600; }
        QListWidget#navigation::item:focus { border: 1px solid #9ad9af; }
        QLabel#pageTitle { color: #172c24; font-size: 33px; font-weight: 700; }
        QLabel#deviceTitle { color: #172c24; font-size: 23px; font-weight: 650; }
        QLabel#muted { color: #4b6357; }
        QLabel#deviceStatus { color: #244f3b; font-size: 16px; font-weight: 600; }
        QFrame#card { background: white; border: 1px solid #dae3d9; border-radius: 13px; }
        QListWidget#deviceList { background: white; color: #172c24; border: 1px solid #dae3d9;
                                 border-radius: 13px; padding: 7px; outline: 0; }
        QListWidget#deviceList::item { padding-left: 12px; border-radius: 7px; }
        QListWidget#deviceList::item:selected { background: #dcece0; color: #172c24; }
        QListWidget#deviceList::item:focus { border: 1px solid #32704f; }
        QWidget#appWindow QPushButton { background: #fff; color: #253e32; padding: 5px 11px;
                                        border: 1px solid #cbd8cd; border-radius: 6px; }
        QWidget#appWindow QPushButton:hover { background: #eaf2e9; }
        QWidget#appWindow QPushButton:focus { border-color: #4b8661; }
        QWidget#appWindow QPushButton:disabled { background: #eef2ec; color: #728176; }
        QWidget#appWindow QPushButton#primary { background: #266445; color: white; padding: 9px 16px; border-radius: 7px;
                              border: 2px solid transparent; font-weight: 600; }
        QWidget#appWindow QPushButton#primary:hover { background: #1d5036; }
        QWidget#appWindow QPushButton#primary:focus { border-color: #6db88b; }
        QWidget#appWindow QPushButton#primary:disabled { background: #dce5dc; color: #536458; }
    )");

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* sidebar = new QFrame;
    sidebar->setObjectName("sidebar");
    sidebar->setFixedWidth(198);
    auto* side = new QVBoxLayout(sidebar);
    side->setContentsMargins(12, 24, 12, 16);
    auto* wordmark = label(tr("Frondly"), "wordmark");
    wordmark->setContentsMargins(12, 0, 0, 15);
    side->addWidget(wordmark);

    navigation = new QListWidget;
    navigation->setObjectName("navigation");
    navigation->setFrameShape(QFrame::NoFrame);
    navigation->setAccessibleName(tr("Navigation"));
    navigation->addItems({tr("Devices"), tr("Contacts"), tr("Calendar"), tr("Tasks"), tr("Memos"),
                          tr("Files"), tr("Apps"), tr("Backups"), tr("Sync log"), tr("Sync sources")});
    for (int i = 0; i < navigation->count(); ++i) navigation->item(i)->setSizeHint(QSize(0, 37));
    side->addWidget(navigation, 1);
    layout->addWidget(sidebar);

    auto* content = new QWidget;
    auto* body = new QVBoxLayout(content);
    body->setContentsMargins(30, 25, 30, 25);
    body->setSpacing(18);
    auto* header = new QHBoxLayout;
    title = label({}, "pageTitle");
    header->addWidget(title, 1);
    add = new QPushButton(tr("Add device…"));
    add->setObjectName("primary");
    header->addWidget(add);
    body->addLayout(header);
    pages = new QStackedWidget;
    body->addWidget(pages, 1);
    layout->addWidget(content, 1);

    auto* home = new QWidget;
    auto* homeLayout = new QHBoxLayout(home);
    homeLayout->setContentsMargins(0, 0, 0, 0);
    homeLayout->setSpacing(16);
    deviceList = new QListWidget;
    deviceList->setObjectName("deviceList");
    deviceList->setAccessibleName(tr("Saved devices"));
    deviceList->setMinimumWidth(213);
    deviceList->setMaximumWidth(290);
    homeLayout->addWidget(deviceList, 2);

    deviceDetail = new QStackedWidget;
    auto* empty = card();
    auto* emptyLayout = new QVBoxLayout(empty);
    emptyLayout->setContentsMargins(28, 24, 28, 24);
    emptyLayout->addStretch();
    emptyLayout->addWidget(label(tr("Connect your first handheld"), "deviceTitle"));
    emptyLayout->addWidget(label(tr("Add a Palm or Windows Mobile device, then choose how to connect it."), "muted"));
    auto* first = new QPushButton(tr("Add a device…"));
    first->setObjectName("primary");
    emptyLayout->addSpacing(12);
    emptyLayout->addWidget(first, 0, Qt::AlignLeft);
    emptyLayout->addStretch();
    deviceDetail->addWidget(empty);

    auto* current = card();
    auto* details = new QVBoxLayout(current);
    details->setContentsMargins(26, 23, 26, 23);
    details->setSpacing(10);
    deviceName = label({}, "deviceTitle");
    deviceDetails = label({}, "muted");
    deviceStatus = label({}, "deviceStatus");
    lastSync = label({}, "muted");
    details->addWidget(deviceName);
    details->addWidget(deviceDetails);
    details->addSpacing(15);
    details->addWidget(deviceStatus);
    details->addWidget(lastSync);
    auto* actions = new QHBoxLayout;
    connectDevice = new QPushButton;
    connectDevice->setObjectName("primary");
    disconnect = new QPushButton(tr("Disconnect"));
    actions->addWidget(connectDevice);
    actions->addWidget(disconnect);
    actions->addStretch();
    details->addLayout(actions);
    details->addStretch();
    auto* management = new QHBoxLayout;
    edit = new QPushButton(tr("Edit device…"));
    remove = new QPushButton(tr("Remove device…"));
    management->addWidget(edit);
    management->addWidget(remove);
    management->addStretch();
    details->addLayout(management);
    deviceDetail->addWidget(current);
    homeLayout->addWidget(deviceDetail, 4);
    pages->addWidget(home);

    profiles = new ProfileWindow;
    profiles->setWindowFlags(Qt::Widget);
    pages->addWidget(profiles);
    profiles->refresh();
    std::string error;
    if (!library.Open(root.toStdString(), error))
        QMessageBox::warning(this, tr("Profiles"), QString::fromStdString(error));

    auto* files = card();
    auto* fileLayout = new QVBoxLayout(files);
    fileLayout->setContentsMargins(26, 23, 26, 23);
    fileLayout->addWidget(label(tr("Windows Mobile file exchange"), "deviceTitle"));
    filesInfo = label({}, "muted");
    fileLayout->addWidget(filesInfo);
    openFolder = new QPushButton(tr("Open sync folder…"));
    openFolder->setObjectName("primary");
    fileLayout->addWidget(openFolder, 0, Qt::AlignLeft);
    fileLayout->addStretch();
    pages->addWidget(files);

    auto* sources = card();
    auto* sourceLayout = new QVBoxLayout(sources);
    sourceLayout->setContentsMargins(26, 23, 26, 23);
    sourceLayout->addWidget(label(tr("Local profile"), "deviceTitle"));
    sourceProfile = label({}, "muted");
    sourceLayout->addWidget(sourceProfile);
    sourceLayout->addStretch();
    pages->addWidget(sources);

    partnership = new QMessageBox(QMessageBox::Question, tr("ActiveSync partnership"),
        tr("Set up a partnership with this handheld?"), QMessageBox::Yes | QMessageBox::No, this);
    partnership->button(QMessageBox::No)->setText(tr("Connect as guest"));
    connect(partnership, &QMessageBox::finished, this, [](int result) {
        frondSync::SyncManager::Get().AnswerPartnership(result == QMessageBox::Yes);
    });
    connect(&connection, &DeviceConnection::partnershipRequested, partnership, [this] { partnership->open(); });
    connect(&connection, &DeviceConnection::statusChanged, this, &AppWindow::updateStatus);
    connect(&connection, &DeviceConnection::stopped, this, [this] {
        rememberSync();
        connected = false;
        partnership->hide();
        profiles->refresh();
        const auto status = frondSync::SyncManager::Get().Status();
        const auto message = status.syncs > lastSyncCount && !status.message.empty()
            ? QString::fromStdString(status.message) : tr("Disconnected");
        showDevice();
        deviceStatus->setText(message);
    });

    connect(navigation, &QListWidget::currentRowChanged, this, &AppWindow::showPage);
    connect(profiles, &SyncWindow::sectionRequested, this, [this](int section) {
        if (section == 2) navigation->setCurrentRow(appsPage);
    });
    connect(deviceList, &QListWidget::currentRowChanged, this, [this] {
        if (const auto* device = selectedDevice(); device && !deviceProfileName(library, *device).isEmpty())
            profiles->selectProfile(device->profileId);
        showDevice();
    });
    connect(profiles, &SyncWindow::profileChanged, this, [this] {
        refreshDeviceLabels();
        sourceProfile->setText(profiles->selectedProfile().isEmpty()
            ? tr("Create a profile in Contacts to store records on this computer.")
            : tr("%1 stores its contacts, calendar, tasks and memos on this computer.").arg(profiles->selectedProfile()));
    });
    connect(add, &QPushButton::clicked, this, [this] { editDevice(false); });
    connect(first, &QPushButton::clicked, this, [this] { editDevice(false); });
    connect(edit, &QPushButton::clicked, this, [this] { editDevice(true); });
    connect(remove, &QPushButton::clicked, this, &AppWindow::removeDevice);
    connect(connectDevice, &QPushButton::clicked, this, &AppWindow::startConnection);
    connect(disconnect, &QPushButton::clicked, &connection, &DeviceConnection::stop);
    connect(openFolder, &QPushButton::clicked, this, [this] {
        if (const auto* device = selectedDevice(); device && !deviceProfileName(library, *device).isEmpty()) {
            const auto error = openFiles(library, device->profileId);
            if (!error.isEmpty()) QMessageBox::warning(this, tr("Files"), error);
        }
    });

    refreshDevices({});
    navigation->setCurrentRow(devicesPage);
}

AppWindow::~AppWindow() {
    QObject::disconnect(&connection, nullptr, this, nullptr);
    connection.stop();
}

void AppWindow::showPage(int page) {
    title->setText(navigation->item(page)->text());
    add->setVisible(page == devicesPage && !devices.isEmpty());
    if (page == devicesPage) {
        pages->setCurrentIndex(0);
        showDevice();
    } else if (page == filesPage) {
        pages->setCurrentIndex(2);
        const auto* device = selectedDevice();
        const auto name = device && device->mode == Mode::activeSync ? deviceProfileName(library, *device) : QString{};
        openFolder->setEnabled(!connected && !name.isEmpty());
        filesInfo->setText(name.isEmpty()
            ? tr("Select a Windows Mobile device on the Devices page to open its sync folder.")
            : tr("Files in the %1 profile folder sync with My Documents/Frond Sync on %2.").arg(name, device->name));
    } else if (page == sourcesPage) {
        pages->setCurrentIndex(3);
        sourceProfile->setText(profiles->selectedProfile().isEmpty()
            ? tr("Create a profile in Contacts to store records on this computer.")
            : tr("%1 stores its contacts, calendar, tasks and memos on this computer.").arg(profiles->selectedProfile()));
    } else {
        pages->setCurrentIndex(1);
        if (page == backupsPage) profiles->showSection(1);
        else if (page == appsPage) profiles->showSection(2);
        else if (page == logPage) profiles->showSection(3);
        else profiles->showSection(0, page - contactsPage);
    }
}

void AppWindow::refreshDeviceLabels() {
    for (int row = 0; row < deviceList->count(); ++row) {
        const auto& device = devices.at(row);
        const auto profile = deviceProfileName(library, device);
        const auto state = connected && row == deviceList->currentRow()
            ? (device.mode == Mode::activeSync ? tr("ActiveSync open") : tr("HotSync listener open"))
            : device.lastSync.isValid() ? tr("Last sync %1").arg(QLocale().toString(device.lastSync.toLocalTime().date(), QLocale::ShortFormat))
            : tr("Never synced");
        deviceList->item(row)->setText(tr("%1\n%2 · %3").arg(device.name, profile.isEmpty() ? tr("Profile needed") : profile, state));
    }
}

const SavedDevice* AppWindow::selectedDevice() const {
    const int row = deviceList->currentRow();
    return row >= 0 && row < devices.size() ? &devices.at(row) : nullptr;
}

void AppWindow::refreshDevices(const QString& select) {
    const QSignalBlocker block(deviceList);
    deviceList->clear();
    int row = 0;
    for (const auto& device : devices) {
        auto* item = new QListWidgetItem(deviceList);
        item->setSizeHint(QSize(0, 58));
        if (device.id == select) row = deviceList->count() - 1;
    }
    if (!devices.isEmpty()) deviceList->setCurrentRow(row);
    if (const auto* device = selectedDevice(); device && !deviceProfileName(library, *device).isEmpty())
            profiles->selectProfile(device->profileId);
    showDevice();
}

void AppWindow::showDevice() {
    refreshDeviceLabels();
    const auto* device = selectedDevice();
    deviceDetail->setCurrentIndex(device ? 1 : 0);
    deviceList->setVisible(device);
    add->setVisible(navigation->currentRow() == devicesPage && device);
    add->setEnabled(!connected);
    deviceList->setEnabled(!connected);
    profiles->setEnabled(!connected);
    if (!device) return;
    const auto profile = deviceProfileName(library, *device);
    deviceName->setText(device->name);
    const auto address = device->mode == Mode::palmSerial ? device->serialPort : device->peer;
    deviceDetails->setText(tr("%1 (%2)  ·  %3").arg(deviceConnectionName(device->mode), address,
                            profile.isEmpty() ? tr("Profile needed") : profile));
    lastSync->setText(device->lastSync.isValid()
        ? tr("Last sync %1").arg(QLocale().toString(device->lastSync.toLocalTime(), QLocale::ShortFormat))
        : tr("Never synced"));
    connectDevice->setText(device->mode == Mode::activeSync ? tr("Connect") : tr("Listen for HotSync"));
    connectDevice->setVisible(!connected);
    connectDevice->setEnabled(!profile.isEmpty());
    disconnect->setVisible(connected);
    edit->setEnabled(!connected);
    remove->setEnabled(!connected);
    if (!connected) deviceStatus->setText(profile.isEmpty() ? tr("Choose a profile in Edit device.") : tr("Disconnected"));
}

void AppWindow::editDevice(bool existing) {
    const auto result = configureDevice(this, root, existing ? selectedDevice() : nullptr);
    if (!result) return;
    auto updated = changeDevices(root, *result, existing ? DeviceChange::edit : DeviceChange::add);
    if (!updated) {
        QMessageBox::warning(this, tr("Devices"), tr("Could not save the device settings."));
        return;
    }
    devices = std::move(*updated);
    profiles->refresh();
    refreshDevices(result->id);
}

void AppWindow::removeDevice() {
    const auto* device = selectedDevice();
    if (!device || QMessageBox::question(this, tr("Remove device"),
        tr("Remove %1 from the Devices list? Its sync profile will be kept.").arg(device->name)) != QMessageBox::Yes) return;
    auto updated = changeDevices(root, *device, DeviceChange::remove);
    if (!updated) {
        QMessageBox::warning(this, tr("Devices"), tr("Could not save the device settings."));
        return;
    }
    devices = std::move(*updated);
    refreshDevices({});
}

void AppWindow::startConnection() {
    const auto* device = selectedDevice();
    if (!device) return;
    savedSyncCount = lastSyncCount = frondSync::SyncManager::Get().Status().syncs;
    const auto error = connection.start(device->mode, deviceProfileName(library, *device), device->serialPort,
                                        QHostAddress(device->host), QHostAddress(device->peer));
    if (!error.isEmpty()) {
        deviceStatus->setText(error);
        return;
    }
    connected = true;
    showDevice();
    updateStatus({});
}

void AppWindow::updateStatus(const QString& text) {
    if (!connected) {
        if (!text.isEmpty()) deviceStatus->setText(text);
        return;
    }
    const auto* device = selectedDevice();
    if (!device) return;
    const auto status = frondSync::SyncManager::Get().Status();
    using State = frondSync::SyncStatus::State;
    QString message;
    if (status.syncs > lastSyncCount && (status.state == State::done || status.state == State::failed)) {
        rememberSync();
        message = QString::fromStdString(status.message);
    } else if (status.state == State::syncing && status.stage != "connecting") {
        message = tr("Syncing %1…").arg(device->name);
        if (!status.item.empty()) message += QStringLiteral(" ") + QString::fromStdString(status.item);
        if (status.total > 0) message += tr(" (%1 of %2)").arg(status.done).arg(status.total);
    } else if (device->mode == Mode::activeSync) {
        message = tr("Connecting to %1…").arg(device->name);
    } else {
        message = tr("Waiting for you to press HotSync");
    }
    if (deviceStatus->text() != message) deviceStatus->setText(message);
}

void AppWindow::rememberSync() {
    const auto status = frondSync::SyncManager::Get().Status();
    if (status.syncs <= savedSyncCount || status.state != frondSync::SyncStatus::State::done ||
        deviceList->currentRow() < 0 || status.time <= 0) return;
    savedSyncCount = status.syncs;
    auto& device = devices[deviceList->currentRow()];
    device.lastSync = QDateTime::fromSecsSinceEpoch(status.time).toUTC();
    changeDevices(root, device, DeviceChange::rememberSync);
    refreshDeviceLabels();
    lastSync->setText(tr("Last sync %1").arg(QLocale().toString(device.lastSync.toLocalTime(), QLocale::ShortFormat)));
}
