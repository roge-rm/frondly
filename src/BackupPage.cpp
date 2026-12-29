#include "AppWindow.h"
#include "BackupPolicy.h"
#include "Storage.h"
#include "Theme.h"

#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QUrl>
#include <QTimeZone>
#include <QKeySequence>
#include <QVBoxLayout>

namespace {
QLabel* caption(const QString& text, const char* style) {
    auto* label = new QLabel(text);
    label->setObjectName(style);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QVBoxLayout* panel() {
    auto* card = new QFrame;
    card->setObjectName("card");
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(20,20,20,20);
    layout->setSpacing(12);
    return layout;
}
}

QWidget* AppWindow::makeSettingsPage() {
    auto* layout = panel();
    auto* page = layout->parentWidget();
    layout->addWidget(caption(tr("Appearance"),"deviceTitle"));
    auto* appearance = new QComboBox;
    appearance->setAccessibleName(tr("Colour scheme"));
    appearance->setObjectName("colourScheme");
    appearance->addItems({tr("Follow system"),tr("Light"),tr("Dark")});
    appearance->setCurrentIndex(theme::preference());
    connect(appearance,&QComboBox::currentIndexChanged,this,theme::setPreference);
    layout->addWidget(appearance,0,Qt::AlignLeft);
    layout->addWidget(caption(tr("Sync folder"),"deviceTitle"));
    auto* path = caption(QDir::toNativeSeparators(root),"muted");
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(path);
    auto* open = new QPushButton(tr("Open folder"));
    connect(open,&QPushButton::clicked,this,[this]{ QDesktopServices::openUrl(QUrl::fromLocalFile(root)); });
    layout->addWidget(open,0,Qt::AlignLeft);
    layout->addWidget(caption(tr("Keyboard shortcuts"),"deviceTitle"));
    auto* shortcuts = new QGridLayout;
    for (int i=0;i<navigation->count();++i) {
        shortcuts->addWidget(caption(navigation->item(i)->text(),"muted"),i,0);
        shortcuts->addWidget(new QLabel(QKeySequence(QString("Ctrl+%1").arg(i+1)).toString(QKeySequence::NativeText)),i,1);
    }
    shortcuts->setColumnStretch(2,1);
    layout->addLayout(shortcuts);
    layout->addStretch();
    return page;
}

QWidget* AppWindow::makeBackupPage() {
    auto* layout = panel();
    auto* page = layout->parentWidget();
    auto* actions = new QHBoxLayout;
    layout->addLayout(actions);
    auto* target = new QComboBox;
    target->setAccessibleName(tr("Handheld to back up or compare"));
    actions->addWidget(target,1);
    auto* save = new QPushButton(tr("Back up handheld…"));
    theme::setMainAction(save);
    actions->addWidget(save);
    auto* automatic = new QPushButton(tr("Automatic backups…"));
    actions->addWidget(automatic);
    auto* opened = new QHBoxLayout;
    layout->addLayout(opened);
    auto* open = new QPushButton(tr("Open backup…"));
    opened->addWidget(open);
    auto* desktop = new QPushButton(tr("Recover desktop data…"));
    opened->addWidget(desktop);
    auto* importProfileButton = new QPushButton(tr("Import profile…"));
    opened->addWidget(importProfileButton);
    opened->addStretch();
    auto* refresh = new QPushButton(tr("Refresh"));
    opened->addWidget(refresh);
    auto* empty = caption(tr("No backups found"),"deviceTitle");
    layout->addWidget(empty);
    auto* table = new QTableWidget(0,5);
    table->setObjectName("backupLibrary");
    table->setAccessibleName(tr("Saved backups"));
    table->setHorizontalHeaderLabels({tr("Handheld"),tr("Date"),tr("Contents"),tr("Size"),tr("Status")});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table,1);
    auto* detail = caption({},"muted");
    detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(detail);
    auto* commands = new QHBoxLayout;
    layout->addLayout(commands);
    auto* browse = new QPushButton(tr("Browse and recover…"));
    auto* compare = new QPushButton(tr("Compare…"));
    auto* reveal = new QPushButton(tr("Show in folder"));
    for (auto* b : {browse,compare,reveal}) commands->addWidget(b);
    commands->addStretch();
    auto current = [table]{ return table->item(table->currentRow(),0); };
    auto update = [=] {
        auto* row = current();
        const bool folder = row && row->data(Qt::UserRole+1).toBool();
        browse->setEnabled(row);
        browse->setText(folder ? tr("Recover files…") : tr("Browse and recover…"));
        compare->setEnabled(row && !folder);
        reveal->setEnabled(row);
        detail->setText(row ? row->toolTip() : QString());
        empty->setVisible(!table->rowCount());
        save->setEnabled(selectedDevice());
        automatic->setEnabled(selectedDevice() && selectedDevice()->profileId);
    };
    connect(target,&QComboBox::activated,this,[=](int index){
        if (connected || run) return;
        deviceList->setCurrentRow(index);
        update();
    });
    connect(table,&QTableWidget::itemSelectionChanged,page,update);
    refreshBackups = [=]{
        const bool usable = !busy() && !connected && !run;
        page->setEnabled(usable);
        if (!usable) return;
        target->clear();
        table->clearContents();
        table->setRowCount(0);
        QHash<QString,QString> names;
        QStringList locations = journal->value("backupLocations").toStringList();
        QHash<QString,QString> storage;
        for (const auto& d : devices) {
            target->addItem(d.name);
            names.insert(d.id,d.name);
            const auto path = BackupPolicy::folder(root,d.id);
            if (!path.isEmpty()) locations << path;
            const auto hash = QCryptographicHash::hash(d.id.toUtf8(),QCryptographicHash::Sha256).toHex();
            storage.insert(root+"/Storage/"+hash+"/Backups", d.id);
        }
        target->setCurrentIndex(deviceList->currentRow());
        target->setPlaceholderText(tr("No handheld selected"));
        locations << storage.keys();
        locations.removeDuplicates();
        QMultiMap<QDateTime,QStringList> rows;
        for (const auto& path : locations) {
            if (path.isEmpty() || QFileInfo(path).isSymLink()) continue;
            const bool folder = storage.contains(path);
            const QStringList pattern{folder ? QString(8, u'?') + "-??????Z-*" : "Frondly-*"};
            for (const auto& dir : QDir(path).entryInfoList(pattern,QDir::Dirs|QDir::NoSymLinks)) {
                QFile f(dir.filePath() + (folder ? "/manifest.json" : "/Inventory.json"));
                if (!QFileInfo(f).isFile() || QFileInfo(f).isSymLink() || !f.open(QIODevice::ReadOnly) ||
                    f.size()>64*1024*1024) continue;
                const auto doc = QJsonDocument::fromJson(f.readAll()).object();
                auto date = folder ? QDateTime::fromString(doc["utc"].toString(),"yyyyMMdd-HHmmss'Z'") :
                                     QDateTime::fromString(doc["created"].toString(),Qt::ISODate);
                if (folder) date.setTimeZone(QTimeZone::UTC);
                if (!date.isValid()) continue;
                const auto id = folder ? storage.value(path) : doc["deviceId"].toString();
                const auto files = doc[folder?"entries":"files"].toArray();
                qint64 bytes=0;
                int count=0;
                for (const QJsonValue item: files) {
                    if (item["folder"].toBool()) continue;
                    const auto size = item[folder?"bytes":"size"].toInteger();
                    if (size>=0 && size<=INT64_MAX-bytes) bytes+=size;
                    ++count;
                }
                const QString state = doc["state"].toString();
                const auto status = folder ? tr("Folder copy") : state=="partial" ? tr("Partial") :
                    state=="complete" ? tr("Complete") : tr("Unfinished");
                const auto source = folder ? doc["store"].toString()+doc["folder"].toString() : doc["os"].toString();
                rows.insert(date,{names.value(id,doc["identity"].toString()),QLocale().toString(date.toLocalTime(),QLocale::ShortFormat),
                    count==1 ? tr("1 file") : tr("%1 files").arg(count),QLocale().formattedDataSize(bytes),status,dir.filePath(),source,
                    folder?"folder":"device",QString::number(doc["errors"].toArray().size())});
            }
        }
        for (auto it=rows.cend();it!=rows.cbegin();) {
            const auto& data=(--it).value();
            const int index=table->rowCount();
            table->insertRow(index);
            for (int i=0;i<5;++i) table->setItem(index,i,new QTableWidgetItem(data[i]));
            auto* item=table->item(index,0);
            item->setData(Qt::UserRole,data[5]);
            item->setData(Qt::UserRole+1,data[7]=="folder");
            item->setToolTip(data[6]+(data[8]=="0"?QString():tr(" · Skipped %1").arg(data[8]))+"\n"+data[5]);
        }
        if (table->rowCount()) table->setCurrentCell(0,0);
        update();
    };
    connect(refresh,&QPushButton::clicked,this,refreshBackups);
    connect(save,&QPushButton::clicked,this,[this]{navigation->setCurrentRow(devicesPage); startConnection(true);});
    connect(automatic,&QPushButton::clicked,this,[this]{schedule->trigger(); refreshBackups();});
    connect(desktop,&QPushButton::clicked,this,&AppWindow::importDesktop);
    connect(importProfileButton,&QPushButton::clicked,this,&AppWindow::importProfile);
    auto visit = [this](const QString& folder) {
        if (folder.isEmpty() || connected || busy() || run) return;
        if (QFileInfo::exists(folder+"/manifest.json") && !QFileInfo::exists(folder+"/Inventory.json"))
            storage::restoreDialog(this,root,folder);
        else browseBackup(folder);
    };
    connect(open,&QPushButton::clicked,this,[this,visit]{visit(QFileDialog::getExistingDirectory(this,tr("Open backup folder")));});
    connect(browse,&QPushButton::clicked,this,[current,visit]{if (auto* row=current()) visit(row->data(Qt::UserRole).toString());});
    connect(table,&QTableWidget::cellDoubleClicked,browse,&QPushButton::click);
    connect(compare,&QPushButton::clicked,this,[this,current]{
        const auto* row=current();
        if (!row) return;
        const auto source=row->data(Qt::UserRole).toString();
        const auto other=QFileDialog::getExistingDirectory(this,tr("Compare with dated backup"),QFileInfo(source).absolutePath());
        if (!other.isEmpty()) browseBackup(source,other);
    });
    connect(reveal,&QPushButton::clicked,this,[current]{
        if (auto* row=current()) QDesktopServices::openUrl(QUrl::fromLocalFile(row->data(Qt::UserRole).toString()));
    });
    return page;
}
