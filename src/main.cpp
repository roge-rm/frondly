#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QIcon>
#include <QMessageBox>
#include <QStandardPaths>

#include "AppWindow.h"
#include "PortableProfile.h"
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
    if (portable::needsUpgrade(QString::fromStdString(options.root))) {
        QMessageBox warning(QMessageBox::Warning, QObject::tr("Upgrade profiles?"),
            QObject::tr("Earlier versions of Frondly and Frond can’t open upgraded profiles."), QMessageBox::Cancel);
        warning.setInformativeText(QObject::tr("Frondly saves a copy of each older profile database beside it before upgrading it. "
                                              "To back up the whole sync folder first, cancel and copy the folder below."));
        warning.setDetailedText(QString::fromStdString(options.root));
        warning.addButton(QObject::tr("Allow upgrades"), QMessageBox::AcceptRole);
        warning.setDefaultButton(QMessageBox::Cancel);
        warning.exec();
        if (warning.buttonRole(warning.clickedButton()) != QMessageBox::AcceptRole) return 0;
    }
    frondSync::SyncManager::Get().Configure(options);

    AppWindow window(portNumber, QString::fromStdString(options.root));
    window.show();
    return app.exec();
}
