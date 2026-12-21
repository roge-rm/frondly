#pragma once

#include <QWidget>

#include "DeviceSetup.h"
#include "sync/SyncStore.h"

class QLabel;
class QListWidget;
class QPushButton;
class QStackedWidget;
class SyncWindow;
class QMessageBox;

class AppWindow : public QWidget {
 public:
    AppWindow(quint16 activeSyncPort, const QString& syncRoot);
    ~AppWindow() override;

 private:
    enum Page { devicesPage, contactsPage, calendarPage, tasksPage, memosPage,
                filesPage, appsPage, backupsPage, logPage, sourcesPage };

    void showPage(int page);
    void refreshDevices(const QString& select);
    void showDevice();
    void refreshDeviceLabels();
    void editDevice(bool existing);
    void removeDevice();
    void startConnection();
    void updateStatus(const QString& text);
    void rememberSync();
    const SavedDevice* selectedDevice() const;

    QString root;
    QList<SavedDevice> devices;
    DeviceConnection connection;
    frondSync::SyncLibrary library;
    bool connected{false};
    uint64_t lastSyncCount{0}, savedSyncCount{0};

    QListWidget *navigation, *deviceList;
    QStackedWidget *pages, *deviceDetail;
    SyncWindow* profiles;
    QLabel *title, *deviceName, *deviceDetails, *deviceStatus, *lastSync, *filesInfo, *sourceProfile;
    QPushButton *add, *edit, *remove, *connectDevice, *disconnect, *openFolder;
    QMessageBox* partnership;
};
