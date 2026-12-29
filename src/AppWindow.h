#pragma once

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

#include "DeviceSetup.h"
#include "sync/SyncStore.h"

class QLabel;
class QCheckBox;
class QLockFile;
class QSettings;
class QListWidget;
class QPushButton;
class QStackedWidget;
class QTabBar;
class QToolButton;
class SyncWindow;
class QDialog;
class QLineEdit;
class QMessageBox;
class OneNotePage;
namespace frondly::pim { class SourcesPage; }

class AppWindow : public QWidget {
 public:
    AppWindow(quint16 activeSyncPort, const QString& syncRoot);
    ~AppWindow() override;
#ifdef FRONDLY_PALM_USB
    void setUsbPorts(std::function<QList<PalmUsbPort>()> ports) { connection.setUsbPorts(std::move(ports)); }
#endif
#ifdef FRONDLY_POCKET_PC
    void setPocketPcOpen(PocketPcOpen open) { connection.setPocketPcOpen(std::move(open)); }
    void setHandheldKind(HandheldKind kind) { connection.setHandheldKind(std::move(kind)); }
#endif

 protected:
    bool eventFilter(QObject* object, QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

 private:
    enum Page { devicesPage, personalPage, sourcesPage, backupsPage, settingsPage };
    enum DeviceTab { overviewTab, filesTab, appsTab, backupsTab, logTab };

    QWidget* makeBackupPage();
    QWidget* makeSettingsPage();
    std::function<void()> refreshBackups;
    QLabel *linkState, *outcome;
    class QProgressBar* transferProgress;
    QWidget* noProfile;
    QToolButton* deviceMenu;
    QAction *edit, *remove, *schedule, *withPrivate, *openNote;
    void showPage(int page);
    void showDeviceTab(int tab);
    int deviceTabIndex(DeviceTab tab) const;
    void showProfileTool(int section, const QString& heading);
    void refreshDevices(const QString& select);
    void showDevice();
    void refreshDeviceLabels();
    void editDevice(bool existing);
    void removeDevice();
    void browseBackup(QString folder = {}, QString other = {});
    void startConnection(bool readOnly, frondSync::RestorePlan restore = {}, QString compare = {}, bool storageMode = false, bool includePrivate = false);
    bool confirmBackup(const SavedDevice&);
    void saveBeforeSources(const SavedDevice&);
    void syncEverything(bool retry);
    void nextDestination();
    void finishRun(const QString& problem = {});
    void updateRunControls(const SavedDevice&);
    std::unique_ptr<QLockFile> run;
    std::unique_ptr<QSettings> journal;
    int phase{};
    QStringList totals;
    QCheckBox *automatic, *previewAll;
    QPushButton *syncAll, *retrySync;
    bool restoring{};
    QString compareSource, compareTarget;
    bool rescuing{};
    void updateStatus(const QString& text);
    void showResult(const QString& text, const QString& problem = {}, bool success = false);
    void closeUnusedLink();
    void endConnection();
    QHash<QString, QString> windowsMobileNames() const;
    void updateNotice();
    void rememberSync();
    void rememberHandheld(const Handheld& handheld);
    void askHandheld(const Handheld& expected, const Handheld& connected);
    void showQuestion(QDialog* question);
    void buildPasswordQuestion();
    void askPassword(const QString& name, int wrongTries);
    void buildUnlockMessage();
    void exportProfile();
    void importProfile();
    void importDesktop();
    void reviewProfile();
    void updateSources();
    bool busy() const;
    bool profileInUse() const;
    bool oneNoteUsesLink() const;
    void stopAndClose();
    void finishClosing();
    const SavedDevice* selectedDevice() const;

    QString root;
    QList<SavedDevice> devices;
    DeviceConnection connection;
    frondSync::SyncLibrary library;
    bool connected{false}, disconnecting{false}, stopping{false};
    bool linkWasKept{false};  // whether this connection's link stayed open after its sync
    QElapsedTimer connectingFor;
    QTimer closeTimer;
    uint64_t lastSyncCount{0}, savedSyncCount{0}, shownSyncCount{0};
    QString result, resultDevice;  // how the last connection ended, and the device's ID
    QString unseenProblem;         // what went wrong, until Overview has shown the result

    QListWidget *navigation, *deviceList;
    QStackedWidget *pages, *deviceDetail, *devicePanels;
    QTabBar* deviceTabs;
    SyncWindow *profiles, *deviceTools;
    frondly::pim::SourcesPage* sources;
    OneNotePage* oneNotePage{};
    QLabel *title, *notice, *deviceName, *deviceDetails, *deviceStatus, *lastSync, *filesInfo;
    QPushButton *add, *connectDevice, *rescue, *rulesButton, *disconnect, *openFolder, *browseFiles;
    QToolButton* profileTools;
    QAction *exportAction, *reviewAction;
    QMessageBox *partnership, *handheldQuestion, *closeQuestion, *unlockMessage;
    QDialog* passwordQuestion;
    QLabel* passwordText;
    QLineEdit* passwordField;
};
