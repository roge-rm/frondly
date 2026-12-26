#include "AppWindow.h"

#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMargins>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>

#include <utility>

#include "SyncWindow.h"
#include "Theme.h"
#include "onenote/OneNotePage.h"
#include "pim/PimSourcesPage.h"
#include "sync/SyncStore.h"

namespace {

using Mode = DeviceConnection::Mode;

constexpr QMargins cardMargins(20, 20, 20, 20);
constexpr int slowConnectionMs = 10000;

// A sync that left something out still counts as done in the engine.
QString syncResult(const frondSync::SyncStatus& status, const QString& leftOut) {
    const auto message = QString::fromStdString(status.message);
    return leftOut.isEmpty() || status.state != frondSync::SyncStatus::State::done ? message
        : QObject::tr("Partly synced. %1").arg(leftOut);
}

class ProfileWindow : public SyncWindow {
 public:
    explicit ProfileWindow(QWidget* parent = nullptr) : SyncWindow(parent) {
        setWindowFlags(Qt::Widget);
        // The page or dialog around it has its own margins.
        const auto* tabs = findChild<QTabWidget*>();
        for (int i = 0; i < tabs->count(); ++i)
            if (auto* page = tabs->widget(i)->layout()) page->setContentsMargins(0, 0, 0, 0);
        findChild<QWidget*>("syncProfileBar")->layout()->setContentsMargins(0, 0, 0, 0);
        for (auto* table : findChildren<QTableWidget*>()) {
            table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            table->horizontalHeader()->setHighlightSections(false);
        }
        // Its row has no room for it in a small window.
        auto* conduits = findChild<QCheckBox*>("profilePalmConduits");
        auto* installs = static_cast<QVBoxLayout*>(conduits->parentWidget()->layout());
        installs->insertWidget(installs->count() - 1, conduits);
        restore = findChild<QPushButton*>("backupRestore");
        restore->installEventFilter(this);
    }
    void reject() override {}
    void setMainAction(const char* name) {
        if (auto* button = findChild<QPushButton*>(QString::fromLatin1(name))) theme::setMainAction(button);
    }
    void hideProfileBar() {
        if (auto* bar = findChild<QWidget*>(QStringLiteral("syncProfileBar"))) bar->hide();
    }
    // Takes effect with the next refresh.
    void setReadOnly(bool on) { readOnly = on; }

 protected:
    // The page turns the button on again each time it lists backups.
    bool eventFilter(QObject* object, QEvent* event) override {
        if (object == restore && event->type() == QEvent::EnabledChange && readOnly && restore->isEnabled())
            restore->setEnabled(false);
        return SyncWindow::eventFilter(object, event);
    }

 private:
    QPushButton* restore;
    bool readOnly{false};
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

    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* sidebar = new QFrame;
    sidebar->setObjectName("appSidebar");  // Qt's file dialog has a "sidebar" too
    sidebar->setFixedWidth(164);
    auto* side = new QVBoxLayout(sidebar);
    side->setContentsMargins(12, 24, 12, 16);

    navigation = new QListWidget;
    navigation->setObjectName("navigation");
    navigation->setFrameShape(QFrame::NoFrame);
    navigation->setAccessibleName(tr("Navigation"));
    navigation->addItems({tr("Devices"), tr("Personal data"), tr("Sync sources")});
    for (int i = 0; i < navigation->count(); ++i) navigation->item(i)->setSizeHint(QSize(0, 37));
    side->addWidget(navigation, 1);
    layout->addWidget(sidebar);

    auto* content = new QWidget;
    auto* body = new QVBoxLayout(content);
    body->setContentsMargins(20, 22, 20, 22);
    body->setSpacing(18);
    auto* header = new QHBoxLayout;
    title = label({}, "pageTitle");
    title->setWordWrap(false);
    header->addWidget(title);
    // Beside the title, so nothing moves on the page when it appears.
    notice = label({}, "warning");
    header->addSpacing(16);
    header->addWidget(notice, 1);
    add = new QPushButton(tr("Add device…"));
    header->addWidget(add);
    body->addLayout(header);
    pages = new QStackedWidget;
    body->addWidget(pages, 1);
    layout->addWidget(content, 1);

    auto* home = new QWidget;
    auto* homeLayout = new QHBoxLayout(home);
    homeLayout->setContentsMargins(0, 0, 0, 0);
    homeLayout->setSpacing(10);
    deviceList = new QListWidget;
    deviceList->setObjectName("deviceList");
    deviceList->setAccessibleName(tr("Saved devices"));
    deviceList->setMinimumWidth(162);
    deviceList->setMaximumWidth(235);
    homeLayout->addWidget(deviceList, 2);

    deviceDetail = new QStackedWidget;
    auto* empty = card();
    auto* emptyLayout = new QVBoxLayout(empty);
    emptyLayout->setContentsMargins(cardMargins);
    emptyLayout->addStretch();
    emptyLayout->addWidget(label(tr("No saved handhelds"), "deviceTitle"));
    auto* first = new QPushButton(tr("Add device…"));
    theme::setMainAction(first);
    emptyLayout->addSpacing(12);
    emptyLayout->addWidget(first, 0, Qt::AlignLeft);
    emptyLayout->addStretch();
    deviceDetail->addWidget(empty);

    auto* current = card();
    auto* details = new QVBoxLayout(current);
    details->setContentsMargins(cardMargins);
    details->setSpacing(10);
    deviceName = label({}, "deviceTitle");
    deviceDetails = label({}, "muted");
    details->addWidget(deviceName);
    details->addWidget(deviceDetails);
    auto* actions = new QHBoxLayout;
    connectDevice = new QPushButton;
    theme::setMainAction(connectDevice);
    disconnect = new QPushButton(tr("Disconnect"));
    actions->addWidget(connectDevice);
    actions->addWidget(disconnect);
    actions->addStretch();
    edit = new QPushButton(tr("Edit…"));
    edit->setAccessibleName(tr("Edit device"));
    remove = new QPushButton(tr("Remove…"));
    remove->setAccessibleName(tr("Remove device"));
    actions->addWidget(edit);
    actions->addWidget(remove);
    details->addLayout(actions);

    deviceTabs = new QTabBar;
    deviceTabs->setObjectName("sectionTabs");
    deviceTabs->setAccessibleName(tr("Device sections"));
    deviceTabs->setExpanding(false);
    details->addWidget(deviceTabs);
    devicePanels = new QStackedWidget;
    details->addWidget(devicePanels, 1);

    auto* overview = new QWidget;
    auto* overviewLayout = new QVBoxLayout(overview);
    overviewLayout->setContentsMargins(0, 6, 0, 0);
    deviceStatus = label({}, "deviceStatus");
    // It can hold a command to copy.
    deviceStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lastSync = label({}, "muted");
    overviewLayout->addWidget(deviceStatus);
    overviewLayout->addWidget(lastSync);
    overviewLayout->addStretch();
    devicePanels->addWidget(overview);

    auto* files = new QWidget;
    auto* fileLayout = new QVBoxLayout(files);
    fileLayout->setContentsMargins(0, 6, 0, 0);
    filesInfo = label({}, "muted");
    fileLayout->addWidget(filesInfo);
    openFolder = new QPushButton(tr("Open sync folder…"));
    fileLayout->addWidget(openFolder, 0, Qt::AlignLeft);
    fileLayout->addStretch();
    devicePanels->addWidget(files);

    auto* tools = new ProfileWindow;
    deviceTools = tools;
    tools->hideProfileBar();
    devicePanels->addWidget(deviceTools);
    deviceDetail->addWidget(current);
    homeLayout->addWidget(deviceDetail, 5);
    pages->addWidget(home);

    auto* personal = card();
    auto* personalLayout = new QVBoxLayout(personal);
    personalLayout->setContentsMargins(cardMargins);
    personalLayout->setSpacing(14);
    auto* personalTabs = new QTabBar;
    personalTabs->setObjectName("sectionTabs");
    personalTabs->setAccessibleName(tr("Personal data types"));
    personalTabs->setExpanding(false);
    for (const auto& name : {tr("Contacts"), tr("Calendar"), tr("Tasks"), tr("Memos")})
        personalTabs->addTab(name);
    auto* personalActions = new QHBoxLayout;
    personalActions->addWidget(personalTabs, 1);
    profileTools = new QToolButton;
    profileTools->setObjectName("menuButton");
    profileTools->setText(tr("Profile tools"));
    profileTools->setPopupMode(QToolButton::InstantPopup);
    auto* profileMenu = new QMenu(profileTools);
    const auto backups = tr("Backups");
    const auto apps = tr("Apps");
    const auto log = tr("Sync log");
    profileMenu->addAction(backups, this, [this, backups] { showProfileTool(1, backups); });
    profileMenu->addAction(apps, this, [this, apps] { showProfileTool(2, apps); });
    profileMenu->addAction(log, this, [this, log] { showProfileTool(3, log); });
    profileTools->setMenu(profileMenu);
    personalActions->addWidget(profileTools);
    personalLayout->addLayout(personalActions);
    auto* data = new ProfileWindow;
    data->setMainAction("recordNew");
    profiles = data;
    personalLayout->addWidget(profiles, 1);
    pages->addWidget(personal);
    profiles->refresh();
    std::string error;
    if (!library.Open(root.toStdString(), error))
        QMessageBox::warning(this, tr("Profiles"), QString::fromStdString(error));
    if (const auto problem = setAsideDamagedDevices(root); !problem.isEmpty())
        QMessageBox::warning(this, tr("Devices"), problem);

    auto* sourceCard = card();
    auto* sourceLayout = new QVBoxLayout(sourceCard);
    sourceLayout->setContentsMargins(cardMargins);
    sourceLayout->setSpacing(0);
    auto* sourceTabs = new QTabBar;
    sourceTabs->setObjectName("sectionTabs");
    sourceTabs->setAccessibleName(tr("Sync source sections"));
    sourceTabs->setExpanding(false);
    sourceTabs->setAutoHide(true);
    sourceLayout->addWidget(sourceTabs);
    auto* sourcePages = new QStackedWidget;
    sourceLayout->addWidget(sourcePages);
    sources = new frondly::pim::SourcesPage;
    sources->recordsChanged = [this] { profiles->refresh(); };
    const auto addSource = [=](QWidget* page, const QString& name) {
        sourcePages->addWidget(theme::scrollable(page));
        sourceTabs->addTab(name);
    };
    addSource(sources, tr("Desktop PIM"));
    if (oneNote::available()) {
        oneNotePage = new OneNotePage;
        addSource(oneNotePage, tr("OneNote"));
        oneNotePage->finished = [this] {
            if (stopping) return;
            // The page may have been all that kept the link open.
            if (!disconnecting) return closeUnusedLink();
            endConnection();
        };
        oneNotePage->deviceChanged = [this] { closeUnusedLink(); };
    }
    connect(sourceTabs, &QTabBar::currentChanged, sourcePages, &QStackedWidget::setCurrentIndex);
    pages->addWidget(sourceCard);

    partnership = new QMessageBox(QMessageBox::Question, tr("ActiveSync partnership"),
        tr("Set up a partnership with this handheld?"), QMessageBox::Yes | QMessageBox::No, this);
    partnership->button(QMessageBox::No)->setText(tr("Connect as guest"));
    connect(partnership, &QMessageBox::finished, this, [](int result) {
        frondSync::SyncManager::Get().AnswerPartnership(result == QMessageBox::Yes);
    });
    connect(&connection, &DeviceConnection::partnershipRequested, partnership, [this] {
        closeQuestion->hide();
        partnership->open();
    });

    // Not modal, so Disconnect and closing the window still work.
    handheldQuestion = new QMessageBox(QMessageBox::Warning, tr("Different handheld"), {}, QMessageBox::Cancel, this);
    handheldQuestion->setWindowModality(Qt::NonModal);
    handheldQuestion->setTextFormat(Qt::PlainText);
    handheldQuestion->installEventFilter(this);
    auto* useHandheld = handheldQuestion->addButton(tr("Use this handheld"), QMessageBox::AcceptRole);
    handheldQuestion->setDefaultButton(QMessageBox::Cancel);
    handheldQuestion->setEscapeButton(QMessageBox::Cancel);
    connect(handheldQuestion, &QMessageBox::finished, this, [this, useHandheld] {
        connection.answerHandheld(handheldQuestion->clickedButton() == useHandheld);
    });
    connect(&connection, &DeviceConnection::handheldQuestion, this, &AppWindow::askHandheld);
    connect(&connection, &DeviceConnection::handheldQuestionClosed, handheldQuestion, &QWidget::hide);
    connect(&connection, &DeviceConnection::handheldReplaced, this, &AppWindow::rememberHandheld);

    buildPasswordQuestion();
    buildUnlockMessage();

    closeQuestion = new QMessageBox(QMessageBox::Question, tr("Close Frondly"),
        tr("A sync is still running. Stop it and close Frondly?"), QMessageBox::NoButton, this);
    closeQuestion->setObjectName("closeQuestion");
    auto* stay = closeQuestion->addButton(tr("Keep open"), QMessageBox::RejectRole);
    auto* stopAll = closeQuestion->addButton(tr("Stop and close"), QMessageBox::DestructiveRole);
    closeQuestion->setDefaultButton(stay);
    closeQuestion->setEscapeButton(stay);
    connect(stopAll, &QPushButton::clicked, this, &AppWindow::stopAndClose);
    // A question from the sync goes first.
    sources->previewReady = [this] { closeQuestion->hide(); };
    closeTimer.setInterval(50);
    connect(&closeTimer, &QTimer::timeout, this, &AppWindow::finishClosing);
    connect(&connection, &DeviceConnection::statusChanged, this, &AppWindow::updateStatus);
    connect(&connection, &DeviceConnection::linkIsKept, this, [this] {
        linkWasKept = true;
        rememberSync();
        profiles->refresh();
        showDevice();
        updateSources();
        if (oneNotePage) oneNotePage->setHandheld(connection.keptHandheld());
        // The page can have changed during the sync. The link can't close while it is reporting this.
        QMetaObject::invokeMethod(this, &AppWindow::closeUnusedLink, Qt::QueuedConnection);
    });
    connect(&connection, &DeviceConnection::stopped, this, [this] {
        rememberSync();
        connected = false;
        if (oneNotePage) oneNotePage->setHandheld({});
        partnership->hide();
        profiles->refresh();
        const auto status = frondSync::SyncManager::Get().Status();
        const bool synced = status.syncs > lastSyncCount && !status.message.empty();
        // A finished sync that is already shown stays, however the connection ended.
        if (!synced || status.syncs != shownSyncCount) {
            const bool done = synced && status.state == frondSync::SyncStatus::State::done;
            if (done) shownSyncCount = status.syncs;
            const auto text = connection.passwordCancelled() ? tr("Cancelled") : synced ? syncResult(status, connection.leftOut())
                : disconnecting ? tr("Disconnected") : tr("The handheld disconnected.");
            const bool cancelled = disconnecting || connection.passwordCancelled();
            showResult(text, done ? connection.leftOut() : cancelled ? QString{} : text);
        }
        if (std::exchange(linkWasKept, false) && !disconnecting) {
            const auto lost = tr("The handheld disconnected.");
            showResult(lost + u'\n' + result, unseenProblem.isEmpty() ? lost : lost + u' ' + unseenProblem);
        }
        showDevice();
        // The sources can't be read while the profile is syncing.
        updateSources();
        // A Disconnect still waiting for OneNote ends with its link. Closing the window keeps it set.
        if (!stopping) disconnecting = false;
    });

    connect(navigation, &QListWidget::currentRowChanged, this, &AppWindow::showPage);
    connect(personalTabs, &QTabBar::currentChanged, this, [this](int kind) { profiles->showSection(0, kind); });
    connect(deviceTabs, &QTabBar::currentChanged, this, &AppWindow::showDeviceTab);
    connect(deviceTools, &SyncWindow::sectionRequested, this, [this](int section) {
        if (section == 2) deviceTabs->setCurrentIndex(deviceTabIndex(appsTab));
    });
    connect(deviceList, &QListWidget::currentRowChanged, this, [this] {
        if (const auto* device = selectedDevice(); device && !deviceProfileName(library, *device).isEmpty())
            profiles->selectProfile(device->profileId);
        showDevice();
    });
    connect(profiles, &SyncWindow::profileChanged, this, [this] {
        showDevice();
        updateSources();
    });
    connect(add, &QPushButton::clicked, this, [this] { editDevice(false); });
    connect(first, &QPushButton::clicked, this, [this] { editDevice(false); });
    connect(edit, &QPushButton::clicked, this, [this] { editDevice(true); });
    connect(remove, &QPushButton::clicked, this, &AppWindow::removeDevice);
    connect(connectDevice, &QPushButton::clicked, this, &AppWindow::startConnection);
    connect(disconnect, &QPushButton::clicked, this, [this] {
        // OneNote finishes its note and clears its files off the handheld first. A second click doesn't wait.
        const bool wait = oneNoteUsesLink() && !disconnecting;
        disconnecting = true;
        if (wait) return oneNotePage->stop();
        endConnection();
    });
    connect(openFolder, &QPushButton::clicked, this, [this] {
        if (const auto* device = selectedDevice(); !profileInUse() && device && DeviceConnection::usesActiveSync(device->mode) &&
            !deviceProfileName(library, *device).isEmpty()) {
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
    if (page < 0) return;
    title->setText(navigation->item(page)->text());
    add->setVisible(page == devicesPage && !devices.isEmpty());
    pages->setCurrentIndex(page);
    if (page == devicesPage) showDevice();
    else deviceTools->selectProfile(0);
    if (page == sourcesPage) updateSources();
    updateNotice();
}

int AppWindow::deviceTabIndex(DeviceTab tab) const {
    for (int index = 0; index < deviceTabs->count(); ++index)
        if (deviceTabs->tabData(index).toInt() == tab) return index;
    return -1;
}

void AppWindow::showResult(const QString& text, const QString& problem) {
    const auto* device = selectedDevice();
    if (!device) return;
    result = text;
    resultDevice = device->id;
    unseenProblem = problem;
    deviceStatus->setText(text);
    updateNotice();
}

// Shows a problem on the other pages and tabs until Overview has shown it.
void AppWindow::updateNotice() {
    const auto* device = selectedDevice();
    const bool overview = navigation->currentRow() == devicesPage && deviceTabs->currentIndex() == 0;
    if (!device || device->id != resultDevice || overview) unseenProblem.clear();
    QString text;
    if (stopping) text = tr("Stopping the sync…");
    else if (!unseenProblem.isEmpty()) text = tr("%1: %2").arg(device->name, unseenProblem);
    else if (profileInUse() && navigation->currentRow() == personalPage)
        text = DeviceConnection::usesActiveSync(device->mode) ? tr("Unavailable while ActiveSync is open.") : tr("Unavailable while HotSync is open.");
    notice->setText(text);
}

void AppWindow::showDeviceTab(int index) {
    updateNotice();
    const auto tab = DeviceTab(deviceTabs->tabData(index).toInt());
    const auto* device = selectedDevice();
    const auto profile = device ? deviceProfileName(library, *device) : QString{};
    if (tab <= overviewTab || profile.isEmpty()) {
        devicePanels->setCurrentIndex(overviewTab);
        deviceTools->selectProfile(0);
        return;
    }
    if (tab == filesTab) {
        devicePanels->setCurrentIndex(filesTab);
        deviceTools->selectProfile(0);
        openFolder->setEnabled(!profileInUse());
        const auto folder = handheldFilesFolder(library, root, *device);
        filesInfo->setText(folder.isEmpty()
            ? tr("The %1 folder syncs with Frond Sync in the documents folder on %2.").arg(profile, device->name)
            : tr("The %1 folder syncs with %2 on %3.").arg(profile, folder, device->name));
        return;
    }
    devicePanels->setCurrentWidget(deviceTools);
    deviceTools->machineNames = windowsMobileNames();
    static_cast<ProfileWindow*>(deviceTools)->setReadOnly(profileInUse());
    deviceTools->refresh();
    deviceTools->selectProfile(device->profileId);
    deviceTools->setEnabled(deviceTools->selectedProfileId() == device->profileId);
    deviceTools->setDeviceKind(DeviceConnection::usesActiveSync(device->mode) ? "winmo" : "palm");
    if (tab == appsTab) deviceTools->showSection(2);
    else if (tab == backupsTab) deviceTools->showSection(1);
    else if (tab == logTab) deviceTools->showSection(3);
}

// A Palm goes by its user name, and Windows Mobile has none.
QHash<QString, QString> AppWindow::windowsMobileNames() const {
    QHash<QString, QString> names;
    const auto add = [&](const SavedDevice& device) {
        if (DeviceConnection::usesActiveSync(device.mode) && !device.handheld.key.isEmpty()) names.insert(device.handheld.key, device.name);
    };
    for (const auto& device : devices) add(device);
    // One handheld can be saved more than once.
    if (const auto* device = selectedDevice()) add(*device);
    return names;
}

void AppWindow::showProfileTool(int section, const QString& heading) {
    const auto id = profiles->selectedProfileId();
    if (profileInUse() || !id) return;
    QDialog dialog(this);
    dialog.setWindowTitle(heading);
    auto* layout = new QVBoxLayout(&dialog);
    auto* tools = new ProfileWindow(&dialog);
    tools->hideProfileBar();
    tools->setMainAction("installQueue");
    tools->machineNames = windowsMobileNames();
    tools->refresh();
    tools->selectProfile(id);
    if (tools->selectedProfileId() != id) return;
    tools->showSection(section);
    connect(tools, &SyncWindow::sectionRequested, &dialog, [this, &dialog, tools](int next) {
        if (next == 2) {
            dialog.setWindowTitle(tr("Apps"));
            tools->showSection(next);
        }
    });
    layout->addWidget(tools, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(680, 440);
    dialog.exec();
}

void AppWindow::updateSources() {
    const auto name = profiles->selectedProfile();
    const auto profile = library.FindProfile(name.toStdString());
    const auto id = profile ? profile->id : 0;
    bool hasHandheld = false;
    bool hasPalm = false;
    for (const auto& device : devices) {
        if (device.profileId != id || deviceProfileName(library, device).isEmpty()) continue;
        hasHandheld = true;
        hasPalm = !DeviceConnection::usesActiveSync(device.mode);
        if (hasPalm) break;
    }
    bool hasRetainedBackups = false;
    if (profile && hasHandheld && !hasPalm) {
        frondSync::SyncProfile store;
        std::string error;
        if (store.Open(library.ProfilePath(*profile), error)) hasRetainedBackups = !store.BackupDevices(true).empty();
    }
    profileTools->setVisible(id && (!hasHandheld || hasRetainedBackups));
    sources->setProfile({root, id, [syncRoot = root, id](uint32_t pcId) {
        bool windowsMobile = false;
        for (const auto& device : loadDevices(syncRoot)) {
            if (device.profileId != id || device.profilePcId != pcId) continue;
            if (!DeviceConnection::usesActiveSync(device.mode)) return false;
            windowsMobile = true;
        }
        return windowsMobile;
    }}, name);
}

void AppWindow::refreshDeviceLabels() {
    for (int row = 0; row < deviceList->count(); ++row) {
        const auto& device = devices.at(row);
        const auto profile = deviceProfileName(library, device);
        const auto state = connected && row == deviceList->currentRow()
            ? (DeviceConnection::usesActiveSync(device.mode) ? tr("ActiveSync open") : tr("HotSync open"))
            : device.lastSync.isValid() ? tr("Last sync %1").arg(QLocale().toString(device.lastSync.toLocalTime().date(), QLocale::ShortFormat))
            : tr("Never synced");
        deviceList->item(row)->setText(tr("%1\n%2\n%3").arg(device.name, profile.isEmpty() ? tr("Profile needed") : profile, state));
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
        item->setSizeHint(QSize(0, 74));
        if (device.id == select) row = deviceList->count() - 1;
    }
    if (!devices.isEmpty()) deviceList->setCurrentRow(row);
    if (const auto* device = selectedDevice(); device && !deviceProfileName(library, *device).isEmpty())
        profiles->selectProfile(device->profileId);
    showDevice();
    updateSources();
}

void AppWindow::showDevice() {
    refreshDeviceLabels();
    const auto* device = selectedDevice();
    deviceDetail->setCurrentIndex(device ? 1 : 0);
    deviceList->setVisible(device);
    add->setVisible(navigation->currentRow() == devicesPage && device);
    add->setEnabled(!connected && !stopping);
    deviceList->setEnabled(!connected);
    profiles->setEnabled(!profileInUse());
    profileTools->setEnabled(!profileInUse());
    if (!device) return updateNotice();
    const auto profile = deviceProfileName(library, *device);
    {
        const QSignalBlocker block(deviceTabs);
        const auto selected = DeviceTab(deviceTabs->tabData(deviceTabs->currentIndex()).toInt());
        const auto windowsMobile = DeviceConnection::usesActiveSync(device->mode);
        const auto tabs = profile.isEmpty() ? QList<DeviceTab>{overviewTab} : windowsMobile
            ? QList<DeviceTab>{overviewTab, filesTab, appsTab, logTab}
            : QList<DeviceTab>{overviewTab, appsTab, backupsTab, logTab};
        QList<DeviceTab> current;
        for (int i = 0; i < deviceTabs->count(); ++i) current.append(DeviceTab(deviceTabs->tabData(i).toInt()));
        if (tabs != current) {
            const QStringList labels{tr("Overview"), tr("Files"), tr("Apps"), tr("Backups"), tr("Sync log")};
            while (deviceTabs->count()) deviceTabs->removeTab(deviceTabs->count() - 1);
            for (const auto tab : tabs) deviceTabs->setTabData(deviceTabs->addTab(labels.at(tab)), int(tab));
            // A hidden tab bar doesn't tell its layout about new tabs.
            deviceTabs->updateGeometry();
        }
        // The engine can write to the profile while these two read it.
        const auto usable = [this](DeviceTab tab) { return !profileInUse() || tab == overviewTab || tab == backupsTab || tab == logTab; };
        for (int i = 0; i < tabs.size(); ++i) deviceTabs->setTabEnabled(i, usable(tabs.at(i)));
        deviceTabs->setCurrentIndex(tabs.contains(selected) && usable(selected) ? deviceTabIndex(selected) : 0);
    }
    deviceName->setText(device->name);
    const auto address = device->mode == Mode::palmSerial ? device->serialPort
        : !DeviceConnection::usesPocketPcCable(device->mode) ? device->peer
        : device->serialPort.isEmpty() ? QString{} : tr("port %1").arg(device->serialPort);
    const auto kind = deviceConnectionName(device->mode);
    deviceDetails->setText(tr("%1  ·  %2").arg(device->mode == Mode::palmUsb || address.isEmpty() ? kind : tr("%1 (%2)").arg(kind, address),
                            profile.isEmpty() ? tr("Profile needed") : profile));
    lastSync->setText(device->lastSync.isValid()
        ? tr("Last sync %1").arg(QLocale().toString(device->lastSync.toLocalTime(), QLocale::ShortFormat))
        : tr("Never synced"));
    connectDevice->setText(DeviceConnection::usesActiveSync(device->mode) ? tr("Connect") : tr("Listen for HotSync"));
    connectDevice->setVisible(!connected);
    connectDevice->setEnabled(!profile.isEmpty());
    disconnect->setVisible(connected);
    disconnect->setEnabled(true);
    edit->setEnabled(!connected);
    remove->setEnabled(!connected);
    if (device->id != resultDevice) result.clear();
    if (!connected)
        deviceStatus->setText(profile.isEmpty() ? tr("Choose a profile in Edit device.") : result.isEmpty() ? tr("Disconnected") : result);
    if (navigation->currentRow() == devicesPage) showDeviceTab(deviceTabs->currentIndex());
    else updateNotice();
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
        tr("Remove %1 from Devices? Its sync profile stays.").arg(device->name),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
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
    shownSyncCount = savedSyncCount = lastSyncCount = frondSync::SyncManager::Get().Status().syncs;
    const bool keepOpen = oneNotePage && oneNotePage->usesHandheld() &&
                          (device->mode == Mode::activeSync || device->mode == Mode::windowsMobileUsb);
    connection.setKeepOpen(keepOpen);
    deviceTabs->setCurrentIndex(0);
    const auto error = connection.start(device->mode,
                                        {deviceProfileName(library, *device), device->profileId, device->profilePcId,
                                         expectedHandheld(library, root, *device), device->sendMemos}, device->serialPort,
                                        QHostAddress(device->host), QHostAddress(device->peer));
    if (!error.isEmpty()) {
        showResult(error, error);
        return;
    }
    showResult({});
    connected = true;
    if (oneNotePage) oneNotePage->setHandheld({}, keepOpen);
    connectingFor.start();
    showDevice();
    updateStatus({});
}

// Ends the connection for Disconnect, which has set disconnecting.
void AppWindow::endConnection() {
    // A Pocket PC on a USB cable takes a few seconds to hang up. The rest follows in stopped.
    if (connection.hangsUp()) {
        disconnect->setEnabled(false);
        deviceStatus->setText(tr("Disconnecting…"));
        return connection.requestStop();
    }
    connection.stop();
    disconnecting = false;
}

// Only OneNote needs the link after a sync, and only while its page is set to the connected handheld.
void AppWindow::closeUnusedLink() {
    if (!connection.kept() || !oneNotePage || oneNotePage->busy() || stopping || !oneNotePage->usesEmulator()) return;
    disconnecting = true;
    if (connection.hangsUp()) return connection.requestStop();
    connection.stop();
    disconnecting = false;
}

void AppWindow::updateStatus(const QString& text) {
    if (!connected) {
        // Only a lost link reports anything after the connection has stopped. A sync that finished before it stays.
        const auto syncs = frondSync::SyncManager::Get().Status().syncs;
        if (!text.isEmpty() && (syncs == lastSyncCount || syncs != shownSyncCount)) showResult(text, text);
        return;
    }
    const auto* device = selectedDevice();
    if (!device) return;
    const auto status = frondSync::SyncManager::Get().Status();
    using State = frondSync::SyncStatus::State;
    const bool ended = status.syncs > lastSyncCount && (status.state == State::done || status.state == State::failed);
    if (ended) {
        rememberSync();
        if (shownSyncCount != status.syncs) {
            shownSyncCount = status.syncs;
            const bool cancelled = connection.passwordCancelled();
            const auto text = cancelled ? tr("Cancelled") : syncResult(status, connection.leftOut());
            showResult(text, cancelled ? QString{} : status.state == State::failed ? text : connection.leftOut());
            // A cradle or cable stays open after a sync, so an open Backups or Sync log needs the new entries.
            if (navigation->currentRow() == devicesPage) showDeviceTab(deviceTabs->currentIndex());
        }
    }
    QString message;
    if (disconnecting && oneNoteUsesLink()) {
        message = tr("Stopping the OneNote sync…");
    } else if (const auto problem = connection.usbProblem(); !problem.isEmpty()) {
        message = problem;
    } else if (ended) {
        message = connection.passwordCancelled() ? tr("Cancelled") : syncResult(status, connection.leftOut());
    } else if (handheldQuestion->isVisible() || passwordQuestion->isVisible()) {
        message = tr("Waiting for your answer");
    } else if (status.state == State::syncing && status.stage == "unlock") {
        message = tr("Waiting for the handheld to be unlocked");
    } else if (status.state == State::syncing && connection.checkingPassword()) {
        message = tr("Waiting for the handheld to check the password…");
    } else if (device->mode == Mode::pocketPc && status.state == State::syncing && status.stage == "waiting") {
        message = tr("%1 isn't ready to sync yet. Trying again…").arg(device->name);
        // The next try gets its own time to connect.
        connectingFor.start();
    } else if (status.state == State::syncing && status.stage != "connecting") {
        message = tr("Syncing %1…").arg(device->name);
        if (!status.item.empty()) message += QStringLiteral(" ") + QString::fromStdString(status.item);
        if (status.total > 0) message += tr(" (%1 of %2)").arg(status.done).arg(status.total);
    } else if (DeviceConnection::usesActiveSync(device->mode)) {
        message = tr("Connecting to %1…").arg(device->name);
        if (!connection.answered() && connectingFor.hasExpired(slowConnectionMs))
            message = DeviceConnection::usesPocketPcCable(device->mode)
                ? tr("%1 hasn't answered yet. Check that it's on, or unplug it and plug it in again.").arg(device->name)
                : tr("%1 hasn't answered yet. Check that it's connected and its address is %2.").arg(device->name, device->peer);
    } else {
        message = tr("Press HotSync on the handheld");
    }
    if (deviceStatus->text() != message) deviceStatus->setText(message);
}

void AppWindow::rememberSync() {
    const auto status = frondSync::SyncManager::Get().Status();
    if (status.syncs <= savedSyncCount || status.state != frondSync::SyncStatus::State::done ||
        deviceList->currentRow() < 0 || status.time <= 0) return;
    savedSyncCount = status.syncs;
    auto& device = devices[deviceList->currentRow()];
    if (const auto handheld = connection.handheld(); !handheld.key.isEmpty()) device.handheld = handheld;
    const bool whole = connection.upToDate();
    if (whole) device.lastSync = QDateTime::fromSecsSinceEpoch(status.time).toUTC();
    changeDevices(root, device, DeviceChange::rememberSync);
    if (!whole) return;
    refreshDeviceLabels();
    lastSync->setText(tr("Last sync %1").arg(QLocale().toString(device.lastSync.toLocalTime(), QLocale::ShortFormat)));
}

void AppWindow::rememberHandheld(const Handheld& handheld) {
    if (deviceList->currentRow() < 0) return;
    auto& device = devices[deviceList->currentRow()];
    device.handheld = handheld;
    changeDevices(root, device, DeviceChange::rememberSync);
}

void AppWindow::askHandheld(const Handheld& expected, const Handheld& connected) {
    const auto* device = selectedDevice();
    if (!device) return connection.answerHandheld(false);
    closeQuestion->hide();
    handheldQuestion->setWindowTitle(connected.key.isEmpty() ? tr("New or reset Palm")
                                     : expected.key.isEmpty() ? tr("New handheld") : tr("Different handheld"));
    handheldQuestion->setText(handheldQuestionText(device->name, deviceProfileName(library, *device), expected, connected));
    showQuestion(handheldQuestion);
}

void AppWindow::buildPasswordQuestion() {
    // Not modal, like handheldQuestion.
    passwordQuestion = new QDialog(this);
    passwordQuestion->installEventFilter(this);
    passwordQuestion->setObjectName("passwordQuestion");
    passwordQuestion->setWindowTitle(tr("Handheld password"));
    passwordQuestion->setMinimumWidth(360);
    auto* layout = new QVBoxLayout(passwordQuestion);
    passwordText = new QLabel(passwordQuestion);
    // The name comes from the handheld.
    passwordText->setTextFormat(Qt::PlainText);
    passwordText->setWordWrap(true);
    layout->addWidget(passwordText);
    passwordField = new QLineEdit(passwordQuestion);
    passwordField->setAccessibleName(tr("Password"));
    passwordField->setEchoMode(QLineEdit::Password);
    passwordField->setMaxLength(255);  // the longest Frond sends
    layout->addWidget(passwordField);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, passwordQuestion);
    layout->addWidget(buttons);
    auto* ok = buttons->button(QDialogButtonBox::Ok);
    ok->setEnabled(false);
    connect(passwordField, &QLineEdit::textChanged, ok, [ok](const QString& text) { ok->setEnabled(!text.isEmpty() && !text.contains(QChar(0))); });
    connect(buttons, &QDialogButtonBox::accepted, passwordQuestion, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, passwordQuestion, &QDialog::reject);
    connect(passwordQuestion, &QDialog::finished, this, [this](int result) {
        auto text = result == QDialog::Accepted ? passwordField->text() : QString{};
        // Cleared first, so the text is the only copy when it's wiped.
        passwordField->setText({});
        connection.answerPassword(text);
    });
    connect(&connection, &DeviceConnection::passwordQuestion, this, &AppWindow::askPassword);
    // Hiding it doesn't answer.
    connect(&connection, &DeviceConnection::passwordQuestionClosed, this, [this] {
        passwordQuestion->hide();
        passwordField->setText({});
    });
}

void AppWindow::askPassword(const QString& name, int wrongTries) {
    closeQuestion->hide();
    const auto handheld = name.isEmpty() ? tr("the handheld") : tr("“%1”").arg(name);
    passwordText->setText(wrongTries ? tr("That password was wrong. Enter the password for %1 again.").arg(handheld)
                                     : tr("Enter the password for %1.").arg(handheld));
    passwordField->setText({});
    showQuestion(passwordQuestion);
}

void AppWindow::buildUnlockMessage() {
    // Not modal, like handheldQuestion.
    unlockMessage = new QMessageBox(QMessageBox::Information, tr("Handheld locked"), tr("Unlock the handheld to continue."),
                                    QMessageBox::Cancel, this);
    unlockMessage->setObjectName("unlockMessage");
    unlockMessage->setWindowModality(Qt::NonModal);
    unlockMessage->installEventFilter(this);
    connect(unlockMessage, &QDialog::finished, this, [this] {
        disconnect->setEnabled(false);
        deviceStatus->setText(tr("Disconnecting…"));
        connection.cancelUnlock();
    });
    connect(&connection, &DeviceConnection::unlockWaitStarted, this, [this] {
        closeQuestion->hide();
        showQuestion(unlockMessage);
    });
    connect(&connection, &DeviceConnection::unlockWaitEnded, unlockMessage, &QWidget::hide);
}

// An open dialog blocks every window that doesn't belong to it, so the question goes with the top one.
void AppWindow::showQuestion(QDialog* question) {
    const auto* dialog = QApplication::activeModalWidget();
    auto* owner = dialog && dialog->windowHandle() ? dialog->windowHandle() : windowHandle();
    question->winId();
    auto* handle = question->windowHandle();
    if (question->isVisible() && handle->transientParent() == owner) return;
    // Qt only looks at the owner when the window is shown.
    question->hide();
    handle->setTransientParent(owner);
    if (dialog) dialog->window()->installEventFilter(this);
    if (question == handheldQuestion) {
        // The buttons keep their focus from the last question.
        handheldQuestion->setDefaultButton(QMessageBox::Cancel);
        handheldQuestion->button(QMessageBox::Cancel)->setFocus();
    } else if (question == passwordQuestion) {
        passwordField->setFocus();
    }
    question->show();
    question->raise();
    question->activateWindow();
}

bool AppWindow::eventFilter(QObject* object, QEvent* event) {
    // Another dialog opened over the question, or the one it belongs to closed.
    const bool question = object == handheldQuestion || object == passwordQuestion || object == unlockMessage;
    if (event->type() == (question ? QEvent::WindowBlocked : QEvent::Hide))
        QMetaObject::invokeMethod(this, [this] {
            for (auto* open : {static_cast<QDialog*>(handheldQuestion), passwordQuestion, static_cast<QDialog*>(unlockMessage)})
                if (open->isVisible()) showQuestion(open);
        }, Qt::QueuedConnection);
    return QWidget::eventFilter(object, event);
}

// The engine has finished with the profile once it only keeps the link open.
bool AppWindow::profileInUse() const { return connected && !connection.kept(); }

// A sync with the emulator leaves the link alone.
bool AppWindow::oneNoteUsesLink() const {
    return connection.kept() && oneNotePage && oneNotePage->busy() && !oneNotePage->usesEmulator();
}

bool AppWindow::busy() const {
    return connection.syncing() || sources->busy() || (oneNotePage && oneNotePage->busy());
}

void AppWindow::closeEvent(QCloseEvent* event) {
    if (!stopping && !busy() && !connection.hangsUp()) return QWidget::closeEvent(event);
    event->ignore();
    if (stopping) return;
    // Nothing is syncing, but the handheld needs a few seconds to hang up.
    if (!busy()) return stopAndClose();
    // One question at a time.
    auto* open = QApplication::activeModalWidget();
    if (!open && handheldQuestion->isVisible()) open = handheldQuestion;
    if (!open && passwordQuestion->isVisible()) open = passwordQuestion;
    if (!open && unlockMessage->isVisible()) open = unlockMessage;
    if (!open) return closeQuestion->open();
    open->raise();
    open->activateWindow();
}

// The window stays up while the work stops, so a write in progress can finish.
void AppWindow::stopAndClose() {
    stopping = disconnecting = true;
    navigation->setEnabled(false);
    pages->setEnabled(false);
    add->setEnabled(false);
    if (!oneNoteUsesLink()) connection.requestStop();
    updateNotice();
    closeTimer.start();
}

void AppWindow::finishClosing() {
    // Repeated, as a worker that is still starting misses a stop.
    sources->stop();
    if (oneNotePage) oneNotePage->stop();
    if (!oneNoteUsesLink()) connection.requestStop();
    if (busy() || connection.isOpen()) return;
    closeTimer.stop();
    stopping = false;
    close();
}
