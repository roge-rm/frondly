#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QIcon>
#include <QMessageBox>
#include <QStandardPaths>

#include "AppWindow.h"
#ifdef FRONDLY_HELPER_DIR
#include "HelperPaths.h"
#endif
#include "Theme.h"
#include "sync/SyncManager.h"

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName("frondly");
    app.setApplicationVersion(FRONDLY_VERSION);
    app.setOrganizationDomain("hunke.ws");
    app.setApplicationDisplayName("Frondly");
    app.setDesktopFileName("com.rm.frondly");
    app.setWindowIcon(QIcon(":/icons/frondly.png"));
    theme::apply(app);

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption syncRoot("sync-root", QObject::tr("Use this folder for sync profiles."), "folder",
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/sync");
    const QCommandLineOption controlPort("activesync-port", QObject::tr("Listen on this TCP port for ActiveSync."), "port", "990");
    parser.addOption(syncRoot);
    parser.addOption(controlPort);
    parser.process(app);
    bool validPort = false;
    const auto portNumber = parser.value(controlPort).toUShort(&validPort);
    if (!validPort || !portNumber || parser.value(syncRoot).isEmpty()) {
        QMessageBox::critical(nullptr, app.applicationDisplayName(), QObject::tr("Enter a sync folder and a TCP port from 1 to 65535."));
        return 1;
    }

#ifdef FRONDLY_HELPER_DIR
    findPalmConduitHost();
#endif
    frondSync::SyncOptions options;
    options.root = QDir(parser.value(syncRoot)).absolutePath().toStdString();
    frondSync::SyncManager::Get().Configure(options);

    AppWindow window(portNumber, QString::fromStdString(options.root));
    window.show();
    return app.exec();
}
