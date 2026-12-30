#include <QCheckBox>
#include <QGroupBox>
#include <QFileSystemModel>
#include <QListView>
#include <QSplitter>
#include <QShortcut>
#include <QRegularExpression>
#include <QMenu>
#include <QStyle>
#include <QStyledItemDelegate>
#include "Storage.h"
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QProgressBar>
#include <QSaveFile>
#include <QTableWidget>
#include <QTimer>
#include <condition_variable>
#include <future>

namespace storage {
namespace {
// Only the connection thread may use the protocol clients.
struct Channel {
    std::mutex mutex;
    std::condition_variable wake;
    std::packaged_task<void(Stores&)> pending;
    std::atomic<bool> closed{false};

    void close() {
        std::lock_guard lock(mutex);
        closed=true;
        pending={};
        wake.notify_all();
    }
    void serve(Stores& stores,const Alive& alive) {
        std::unique_lock lock(mutex);
        while (!closed) {
            if (!wake.wait_for(lock,std::chrono::seconds(2),[&]{return closed || pending.valid();})) {
                lock.unlock();
                if (!alive()) break;
                lock.lock();
            } else if (!closed) {
                auto action=std::move(pending);
                lock.unlock();
                action(stores);
                for (const auto& store:stores)
                    if (store.usable && !store.usable()) return;
                lock.lock();
            }
        }
    }
    void call(std::function<void(Stores&)> fn,bool modalTransfer=false) {
        std::unique_lock lock(mutex);
        require(!closed && !pending.valid(),"Storage disconnected");
        pending=std::packaged_task<void(Stores&)>(std::move(fn));
        auto result=pending.get_future();
        wake.notify_one();
        lock.unlock();
        QApplication::setOverrideCursor(Qt::WaitCursor);
        while (result.wait_for(std::chrono::milliseconds(25))!=std::future_status::ready)
            QApplication::processEvents(modalTransfer?QEventLoop::AllEvents:QEventLoop::ExcludeUserInputEvents);
        QApplication::restoreOverrideCursor();
        result.get();
    }
};

// The worker reports bytes. Only the GUI timer touches the widgets.
struct Transfer : QDialog {
    QVBoxLayout layout{this};
    QLabel label;
    QProgressBar bar,bytes;
    QTimer timer;
    std::atomic<qint64> done{0},total{0};
    Progress progress() {
        return [this](qint64 n,qint64 size){
            require(!stopped,"Transfer stopped.");
            total=size;
            done=n;
        };
    }
    QPushButton stop{"Stop after this file"};
    std::atomic<bool> stopped{false};

    Transfer(QWidget* parent,QString title,int count,bool database=false):QDialog(parent) {
        setWindowTitle(title);
        setWindowModality(Qt::ApplicationModal);
        label.setTextFormat(Qt::PlainText);
        bar.setRange(0,count);
        layout.addWidget(&label);
        layout.addWidget(&bar);
        if (!database) {
            stop.setText("Stop");
            bytes.setRange(0,1000);
            layout.addWidget(&bytes);
            connect(&timer,&QTimer::timeout,this,[this]{
                const auto n=done.load(), size=total.load();
                bytes.setValue(size>0?int(n*1000/size):0);
                bytes.setFormat(QLocale().formattedDataSize(n)+(size>0?" of "+QLocale().formattedDataSize(size):QString()));
            });
            timer.start(100);
        }
        layout.addWidget(&stop);
        connect(&stop,&QPushButton::clicked,this,&Transfer::reject);
        resize(420,sizeHint().height());
        show();
    }
    void reject() override {
        stopped=true;
        stop.setEnabled(false);
        stop.setText("Stopping…");
    }
    bool next(QString name,int index) {
        done=total=0;
        label.setText(name);
        bar.setValue(index);
        QApplication::processEvents();
        return !stopped;
    }
};

struct Files : QTableWidget {
    std::function<void(QStringList)> add;
    void dragEnterEvent(QDragEnterEvent* e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
    }
    void dragMoveEvent(QDragMoveEvent* e) override {
        if (e->mimeData()->hasUrls()) e->acceptProposedAction();
    }
    void dropEvent(QDropEvent* e) override {
        QStringList paths;
        for (auto url:e->mimeData()->urls()) if (url.isLocalFile()) paths<<url.toLocalFile();
        e->setDropAction(Qt::CopyAction);
        e->accept();
        add(paths);
    }
};

// Keep the numeric value for sorting and format only the displayed size.
class FileSize : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QString displayText(const QVariant& value,const QLocale& locale) const override {
        return value.isValid() ? locale.formattedDataSize(value.toLongLong()) : QString{};
    }
};

bool approveFolders(QWidget* parent,const FolderPreview& plan) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Preview folder changes");
    dialog.resize(620,420);
    QVBoxLayout layout(&dialog);
    QLabel summary(QString("%1 entries · %2 of %3 linked files to remove").arg(plan.changes.size()).arg(plan.removed).arg(plan.linked));
    if (plan.removed) summary.setObjectName("warning");
    layout.addWidget(&summary);
    QComboBox filter;
    filter.setAccessibleName("Show changes");
    filter.addItems({"All entries","Conflicts","Deletions"});
    layout.addWidget(&filter);
    QListWidget changes;
    changes.addItems(plan.changes);
    changes.setWordWrap(true);
    layout.addWidget(&changes);
    QObject::connect(&filter,&QComboBox::currentIndexChanged,&dialog,[&](int index) {
        for (int i=0;i<changes.count();++i) {
            auto* item=changes.item(i);
            const auto text=item->text();
            item->setHidden(index==1 ? !(text.startsWith("Conflict,") || text.startsWith("Edit and deletion,"))
                                      : index==2 && !text.startsWith("Remove on "));
        }
    });
    QLabel warning("Both versions of conflicting files will be kept.");
    layout.addWidget(&warning);
    warning.setVisible(!plan.changes.filter(QRegularExpression("^Conflict,")).isEmpty());
    QDialogButtonBox buttons(QDialogButtonBox::Apply|QDialogButtonBox::Cancel);
    auto* apply=buttons.button(QDialogButtonBox::Apply);
    apply->setText(plan.removed ? QString("Apply and remove %1").arg(plan.removed) : "Apply all changes");
    buttons.button(QDialogButtonBox::Cancel)->setDefault(true);
    QObject::connect(apply,&QPushButton::clicked,&dialog,&QDialog::accept);
    QObject::connect(&buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    layout.addWidget(&buttons);
    return dialog.exec()==QDialog::Accepted;
}

void show(QWidget* parent,std::shared_ptr<Channel> channel,QString base,QString name) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Storage · "+name);
    dialog.resize(850,640);
    QVBoxLayout layout(&dialog);
    QComboBox volumes;
    QLabel path;
    path.setTextFormat(Qt::RichText);
    path.setTextInteractionFlags(Qt::LinksAccessibleByMouse|Qt::LinksAccessibleByKeyboard);
    path.setWordWrap(true);
    volumes.setAccessibleName("Handheld storage");
    QHBoxLayout top;
    layout.addLayout(&top);
    top.addWidget(&volumes,1);
    QLabel capacity;
    top.addWidget(&capacity);
    layout.addWidget(&path);
    QSplitter panes;
    Files table;
    table.setColumnCount(5);
    table.setAccessibleName("Files on handheld");
    table.setItemDelegateForColumn(1,new FileSize(&table));
    table.setHorizontalHeaderLabels({"Name","Size","Modified","Access","Creator / type / backup"});
    table.horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table.horizontalHeader()->setStretchLastSection(true);
    table.setSelectionBehavior(QAbstractItemView::SelectRows);
    table.setSelectionMode(QAbstractItemView::ExtendedSelection);
    table.setEditTriggers(QAbstractItemView::NoEditTriggers);
    table.setAcceptDrops(true);
    panes.addWidget(&table);
    QGroupBox computer("Computer");
    QVBoxLayout computerLayout(&computer);
    QLabel localPath;
    localPath.setTextFormat(Qt::PlainText);
    localPath.setWordWrap(true);
    computerLayout.addWidget(&localPath);
    QFileSystemModel localFiles;
    localFiles.setReadOnly(true);
    localFiles.setFilter(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    QListView localView;
    localView.setModel(&localFiles);
    localView.setAccessibleName("Files on computer");
    localView.setEditTriggers(QAbstractItemView::NoEditTriggers);
    localView.setSelectionMode(QAbstractItemView::ExtendedSelection);
    localView.setDragDropMode(QAbstractItemView::DragOnly);
    localView.setDefaultDropAction(Qt::CopyAction);
    computerLayout.addWidget(&localView);
    panes.addWidget(&computer);
    computer.hide();
    layout.addWidget(&panes,1);
    QLabel selection;
    selection.setObjectName("storageSelection");
    layout.addWidget(&selection);
    QGroupBox pairPanel("Folder sync");
    QHBoxLayout navigation,actions,folders;
    layout.insertLayout(1,&navigation);
    layout.addLayout(&actions);
    pairPanel.setLayout(&folders);
    layout.addWidget(&pairPanel);
    QPlainTextEdit log;
    log.setReadOnly(true);
    log.setMaximumHeight(140);
    layout.addWidget(&log);
    QDialogButtonBox done(QDialogButtonBox::Close);
    layout.addWidget(&done);
    QObject::connect(&done,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QTimer timer;
    QObject::connect(&timer,&QTimer::timeout,&dialog,[&]{if (channel->closed) dialog.reject();});
    timer.start(300);
    QStringList labels;
    channel->call([&](Stores& stores){for (auto& s:stores) labels<<s.label;});
    volumes.addItems(labels);
    QString dir;
    QList<Entry> rows;
    bool db=false,locked=false;
    auto run=[&](std::function<void(Store&)> fn,bool transfer=false){
        const int index=volumes.currentIndex();
        channel->call([&](Stores& stores){fn(stores[index]);},transfer);
    };
    auto button=[&](QHBoxLayout& bar,QString label,std::function<void()> fn){
        auto* b=new QPushButton(label);
        b->setAutoDefault(false);
        bar.addWidget(b);
        QObject::connect(b,&QPushButton::clicked,&dialog,[&,fn]{
            try { fn(); } catch (const std::exception& e) {log.appendPlainText(QString::fromUtf8(e.what()));}
        });
        return b;
    };
    auto entryAt=[&](int row){
        auto* cell=table.item(row,0);
        require(cell,"Choose a file or folder.");
        return rows.at(cell->data(Qt::UserRole).toInt());
    };
    auto selected=[&]{
        const auto selection=table.selectionModel()->selectedRows();
        require(selection.size()==1,"Choose one file or folder.");
        return entryAt(selection.first().row());
    };
    std::function<void()> refresh;
    QStringList past,future;
    auto visit=[&](QString next) {
        past.append(dir);
        future.clear();
        dir=next;
        refresh();
    };
    QObject::connect(&path,&QLabel::linkActivated,&dialog,[&](const QString& depth){
        visit(dir.section('/',0,depth.toInt()));
    });
    auto* back=button(navigation,"Back",[&]{
        if (!past.isEmpty()) { future.append(dir); dir=past.takeLast(); refresh(); }
    });
    auto* forward=button(navigation,"Forward",[&]{
        if (!future.isEmpty()) { past.append(dir); dir=future.takeLast(); refresh(); }
    });
    auto* up=button(navigation,"Up",[&]{visit(dir.left(dir.lastIndexOf('/')));});
    auto* reload=button(navigation,"Refresh",[&]{refresh();});
    back->setShortcut(QKeySequence::Back);
    forward->setShortcut(QKeySequence::Forward);
    up->setShortcut(QKeySequence("Alt+Up"));
    reload->setShortcut(QKeySequence::Refresh);
    EditMarker marker;
    int markedStore=-1;
    auto release=[&]{
        if (marker.path.isEmpty()) return;
        try { channel->call([&](Stores& stores){marker.finish(stores[markedStore]);}); }
        catch (const std::exception& e) { log.appendPlainText(QString::fromUtf8(e.what())); }
        marker={};
    };
    auto* backup=button(navigation,"Back up folder…",[&]{
        const auto source=volumes.currentText()+" "+dir+"/";
        if (QMessageBox::question(&dialog,"Back up folder","Copy all files and subfolders from "+source+"?",
             QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        if (!marker.path.isEmpty()) refresh();
        QString saved;
        Transfer transfer(&dialog,"Back up folder",0);
        run([&](Store& s){
            saved=snapshot(s,dir,base+"/Backups",[&](QString item){
                require(!transfer.stopped,"Backup cancelled.");
                QMetaObject::invokeMethod(&transfer,[&,item]{transfer.label.setText(item);},Qt::QueuedConnection);
            },transfer.progress());
        },true);
        log.appendPlainText("Verified backup: "+saved);
    });
    navigation.addStretch();
    auto* sendFiles=button(actions,"Send…",[&]{
        auto paths=QFileDialog::getOpenFileNames(&dialog,db?"Install databases":"Send files",{},db?"Palm (*.prc *.pdb)":"All files (*)");
        if (!paths.isEmpty()) table.add(paths);
    });
    auto saveTo=[&](QString dest){
        const auto selection=table.selectionModel()->selectedRows();
        require(!selection.isEmpty(),"Choose files to save.");
        const bool single=selection.size()==1 && dest.isEmpty();
        QList<Entry> items;
        QStringList paths;
        QSet<QString> used;
        for (const auto& index:selection) {
            auto e=entryAt(index.row());
            const auto file=exportName(e,db);
            require(!used.contains(key(file)),"Two files have the same export name.");
            used.insert(key(file));
            items.append(e);
            paths.append(file);
        }
        if (single) {
            paths[0]=QFileDialog::getSaveFileName(&dialog,"Save a copy",paths.first());
            if (paths.first().isEmpty()) return;
        } else {
            if (dest.isEmpty()) dest=QFileDialog::getExistingDirectory(&dialog,"Save copies in");
            if (dest.isEmpty()) return;
            for (auto& file:paths) {
                file=QDir(dest).filePath(file);
                require(!QFileInfo::exists(file) && !QFileInfo(file).isSymLink(),"Already exists: "+file);
            }
        }
        Transfer transfer(&dialog,"Save files",items.size(),db);
        for (int i=0;i<items.size();++i) {
            if (!transfer.next(items[i].name,i)) { log.appendPlainText("Stopped."); break; }
            run([&](Store& s){download(s,dir,items.at(i),paths.at(i),single,db?Progress{}:transfer.progress());},true);
            log.appendPlainText("Saved "+paths.at(i));
        }
    };
    auto* saveFiles=button(actions,"Save as…",[&]{saveTo({});});
    auto openLocal=[&](QString folder) {
        if (folder.isEmpty()) return;
        localView.clearSelection();
        localView.setRootIndex(localFiles.setRootPath(folder));
        localPath.setText(folder);
        computer.show();
    };
    button(navigation,"Computer folder…",[&]{
        openLocal(QFileDialog::getExistingDirectory(&dialog,"Choose computer folder",localPath.text()));
    });
    QObject::connect(&localView,&QListView::doubleClicked,&dialog,[&](const QModelIndex& index) {
        if (localFiles.isDir(index)) openLocal(localFiles.filePath(index));
    });
    QPushButton fromDevice("Copy to computer →"), toDevice("← Send to handheld"), closeLocal("Hide computer folder");
    computerLayout.addWidget(&fromDevice);
    computerLayout.addWidget(&toDevice);
    computerLayout.addWidget(&closeLocal);
    QObject::connect(&closeLocal,&QPushButton::clicked,&computer,&QGroupBox::hide);
    QObject::connect(&fromDevice,&QPushButton::clicked,&dialog,[&]{
        try {
            require(QFileInfo(localPath.text()).canonicalFilePath()==localPath.text(),"Choose the computer folder again.");
            saveTo(localPath.text());
        } catch (const std::exception& e) { log.appendPlainText(QString::fromUtf8(e.what())); }
    });
    QObject::connect(&toDevice,&QPushButton::clicked,&dialog,[&]{
        QStringList paths;
        for (const auto& index:localView.selectionModel()->selectedIndexes()) {
            if (localFiles.isDir(index)) {
                log.appendPlainText("Choose files only.");
                return;
            }
            paths<<localFiles.filePath(index);
        }
        if (paths.isEmpty()) log.appendPlainText("Select files on the computer.");
        else table.add(paths);
    });
    auto updateSelection=[&]{
        const auto selectedRows=table.selectionModel()->selectedRows();
        bool downloadable=!selectedRows.isEmpty(), known=true;
        qint64 total=0;
        for (const auto& index:selectedRows) {
            const auto entry=entryAt(index.row());
            if (entry.folder) downloadable=false;
            else if (entry.size<0) known=false;
            else total+=entry.size;
        }
        selection.setText(QString("%1 items · %2 selected").arg(table.rowCount()).arg(selectedRows.size())+
                          (downloadable && known ? " · "+QLocale().formattedDataSize(total) : QString{}));
        saveFiles->setText(selectedRows.size()>1?"Save copies…":"Save as…");
        saveFiles->setEnabled(downloadable);
        fromDevice.setEnabled(downloadable);

    };
    QObject::connect(&table,&QTableWidget::itemSelectionChanged,&dialog,updateSelection);
    bool enabling=false;
    auto* enable=button(actions,"Enable edits…",[&]{
        if (QMessageBox::question(&dialog,"Rename and delete",
            "Create a temporary file here to check for a card swap?",
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        enabling=true;
        refresh();
    });
    auto change=[&](bool rename){
        const auto old=rename?selected().name:QString{};
        QByteArray content;
        if (rename) {
            auto e=selected();
            require(!e.locked && !(dir.isEmpty() && e.folder),"Choose a writable item inside a folder.");
            run([&](Store& s){
                marker.check(s);
                if (!e.folder) content=fetch(s,dir+"/"+old,nullptr,e.size);
            });
        }
        auto n=QInputDialog::getText(&dialog,rename?"Rename":"New folder","Name",QLineEdit::Normal,old);
        if (n.isEmpty() || n==old) return;
        validName(n);
        run([&](Store& s){
            for (auto e:listing(s,dir)) require(key(n)!=key(e.name),"Name already in use");
            if (rename) {
                if (!content.isEmpty()) require(fetch(s,dir+"/"+old)==content,"File changed");
                marker.check(s);
                s.rename(dir+"/"+old,dir+"/"+n);
            }
            else s.mkdir(dir+"/"+n);
        });
        refresh();
    };
    auto* create=button(actions,"New folder…",[&]{change(false);});
    auto* rename=button(actions,"Rename…",[&]{change(true);});
    auto* remove=button(actions,"Delete file…",[&]{
        auto e=selected();
        require(!e.folder && !e.locked,"Choose a writable file.");
        const auto p=dir+"/"+e.name;
        QByteArray selectedHash;
        run([&](Store& s){
            marker.check(s);
            selectedHash=fetch(s,p,nullptr,e.size);
        });
        if (QMessageBox::warning(&dialog,"Delete file","Keep a recovery copy and delete "+p+"?",
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        QString saved;
        run([&](Store& s){
            marker.check(s);
            saved=recover(s,p,base,selectedHash);
            auto copy=local(QFileInfo(saved).absolutePath());
            require(QFileInfo(saved).size()==e.size && fetch(s,p)==fetch(copy,"/"+e.name),"File changed");
            marker.check(s);
            s.remove(p);
        });
        log.appendPlainText("Recovery copy: "+saved);
        refresh();
    });

    // A shortcut in the computer pane must never act on the handheld selection.
    const auto bind=[&](QPushButton* button,QKeySequence keys) {
        auto* shortcut=new QShortcut(keys,&table);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(shortcut,&QShortcut::activated,button,&QPushButton::click);
        button->setProperty("tableShortcut",keys.toString(QKeySequence::NativeText));
    };
    bind(saveFiles,QKeySequence::Save);
    bind(rename,QKeySequence("F2"));
    bind(remove,QKeySequence::Delete);
    bind(create,QKeySequence("Ctrl+Shift+N"));
    table.setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(&table,&QWidget::customContextMenuRequested,&dialog,[&](QPoint at){
        QMenu menu(&table);
        for (auto* b : {saveFiles,sendFiles,backup,create,enable,rename,remove}) {
            auto* action=menu.addAction(b->text(),b,&QPushButton::click);
            action->setEnabled(b->isEnabled());
            action->setShortcut(QKeySequence(b->property("tableShortcut").toString(),QKeySequence::NativeText));
        }
        menu.exec(table.viewport()->mapToGlobal(at));
    });
    const auto config=base+"/Folders.json";
    QJsonArray pairs;
    QFile file(config);
    if (file.exists()) {
        require(file.open(QIODevice::ReadOnly),"Cannot open folder pairs");
        auto doc=QJsonDocument::fromJson(file.readAll());
        require(doc.isArray(),"Invalid folder pairs");
        pairs=doc.array();
        file.close();
    }
    QComboBox choice;
    folders.addWidget(&choice,1);
    auto populate=[&]{
        choice.clear();
        for (auto v:pairs) {
            auto p=v.toObject();
            choice.addItem(p["pc"].toString()+" "+(p["mode"]=="off"?"Off":p["mode"]=="both"?"↔":p["mode"]=="get"?"←":"→")+
                           " "+p["store"].toString()+p["remote"].toString());
        }
    };
    populate();
    auto save=[&](QJsonArray next){
        QSaveFile f(config);
        auto data=QJsonDocument(next).toJson();
        require(f.open(QIODevice::WriteOnly) && f.write(data)==data.size() && f.commit(),"Cannot save folder pairs");
        pairs=next;
        populate();
    };
    auto* add=button(folders,"Set up folder sync…",[&]{
        auto pc=QFileDialog::getExistingDirectory(&dialog,"Computer folder");
        if (pc.isEmpty()) return;
        pc=QFileInfo(pc).canonicalFilePath();
        QDialog form(&dialog);
        form.setWindowTitle("Pair folders");
        QFormLayout fields(&form);
        QComboBox mode,preset;
        mode.addItems({"Both ways","To computer","To handheld"});
        preset.addItems({"All files","Photos","Recordings","Music"});
        QLineEdit exclude;
        fields.addRow("Computer",new QLabel(pc));
        fields.addRow("Handheld",new QLabel(dir));
        fields.addRow("Copy", &preset);
        fields.addRow("Direction",&mode);
        fields.addRow("Exclude (*.tmp;*.bak)",&exclude);
        fields.addRow(new QLabel("Creates frondly-folder.id in both folders."));
        QDialogButtonBox confirm(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        fields.addRow(&confirm);
        QObject::connect(&confirm,&QDialogButtonBox::accepted,&form,&QDialog::accept);
        QObject::connect(&confirm,&QDialogButtonBox::rejected,&form,&QDialog::reject);
        QObject::connect(&preset,&QComboBox::currentIndexChanged,&form,[&](int i){mode.setCurrentIndex(i==3?2:i?1:0);});
        if (!form.exec()) return;
        const auto direction=QStringList{"both","get","put"}[mode.currentIndex()];
        const auto omit=exclude.text();
        QJsonObject pair;
        run([&](Store& s){pair=pairFolders(s,base,pc,dir,direction,omit,pairs);});
        pair["include"]=QStringList{"","*.jpg;*.jpeg;*.png;*.bmp;*.gif;*.heic","*.wav;*.amr;*.pwi;*.m4a","*.mp3;*.wma;*.ogg;*.flac;*.aac;*.m4a"}[preset.currentIndex()];
        auto next=pairs;
        next.append(pair);
        save(next);
        choice.setCurrentIndex(pairs.size()-1);
        refresh();
    });
    button(folders,"Rules…",[&]{
        const int index=choice.currentIndex();
        require(index>=0,"Choose a folder pair.");
        auto pair=pairs[index].toObject();
        QDialog form(&dialog);
        form.setWindowTitle("Folder rules");
        QFormLayout fields(&form);
        QComboBox mode;
        const QStringList values{"both","get","put","off"};
        mode.addItems({"Both ways","To computer","To handheld","Off"});
        mode.setCurrentIndex(values.indexOf(pair["mode"].toString()));
        QCheckBox deletes("Sync file deletions");
        deletes.setChecked(pair["deletes"].toBool());
        fields.addRow("Direction",&mode);
        fields.addRow(&deletes);
        QCheckBox dated("Back up the whole handheld folder before applying changes");
        dated.setChecked(pair["backup"].toBool());
        fields.addRow(&dated);
        QDialogButtonBox buttons(QDialogButtonBox::Save|QDialogButtonBox::Cancel);
        fields.addRow(&buttons);
        QObject::connect(&buttons,&QDialogButtonBox::accepted,&form,&QDialog::accept);
        QObject::connect(&buttons,&QDialogButtonBox::rejected,&form,&QDialog::reject);
        if (!form.exec() || mode.currentIndex()<0) return;
        pair["mode"]=values.at(mode.currentIndex());
        pair["deletes"]=deletes.isChecked();
        pair["backup"]=dated.isChecked();
        auto next=pairs;
        next[index]=pair;
        save(next);
        choice.setCurrentIndex(index);
    });
    auto* syncNow=button(folders,"Sync folders",[&]{
        int index=choice.currentIndex();
        require(index>=0,"Choose a folder pair.");
        auto pair=pairs[index].toObject();
        QString report;
        if (pair["mode"]=="off") return;
        FolderPreview plan;
        run([&](Store& s){report=sync(s,pair,base,&plan);});
        if (!plan.changes.empty() && !approveFolders(&dialog,plan)) return;
        run([&](Store& s){report=sync(s,pair,base,nullptr,&plan);});
        log.appendPlainText(report);
        refresh();
    });
    button(folders,"Forget pair…",[&]{
        int index=choice.currentIndex();
        if (index<0 || QMessageBox::question(&dialog,"Forget pair","Stop syncing these folders? Both marker files will remain.",
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        auto next=pairs;
        next.removeAt(index);
        save(next);
    });
    refresh=[&]{
        release();
        const bool editing=std::exchange(enabling,false);
        table.setSortingEnabled(false);
        table.setRowCount(0);
        rows.clear();
        qint64 free=-1;
        for (auto* b:{backup,enable,sendFiles,create,rename,remove,add,syncNow}) b->setEnabled(false);
        table.setAcceptDrops(false);
        toDevice.setEnabled(false);
        back->setEnabled(!past.isEmpty());
        forward->setEnabled(!future.isEmpty());
        up->setEnabled(!dir.isEmpty());
        capacity.clear();
        updateSelection();
        QStringList crumbs;
        const auto levels=dir.split('/',Qt::SkipEmptyParts);
        for (int i=0;i<=levels.size();++i) {
            const QString part=i ? levels.at(i-1).toHtmlEscaped() : QString("Root");
            crumbs << (i==levels.size() ? part : QString("<a href='%1'>%2</a>").arg(i).arg(part));
        }
        path.setText(crumbs.join("  ›  "));
        markedStore=volumes.currentIndex();
        try {
            run([&](Store& s){
                db=s.databases;
                locked=s.locked;
                if (s.spaceAt) free=s.spaceAt(dir);
                else if (s.available) free=s.available();
                if (editing) marker.begin(s,dir);
                rows=listing(s,dir);
                if (editing) {
                    marker.check(s);
                    rows.removeIf([&](const Entry& e){return dir+"/"+e.name==marker.path;});
                }
            });
        } catch (const std::exception& e) { log.appendPlainText(QString::fromUtf8(e.what())); return; }
        capacity.setText((locked?"Read-only   ":"")+(free<0?"Free space unknown":QLocale().formattedDataSize(free)+" free"));
        pairPanel.setVisible(!db);
        backup->setEnabled(!db);
        enable->setEnabled(!editing && !db && !locked);
        rename->setEnabled(editing);
        remove->setEnabled(editing);
        for (auto* b:{create,syncNow}) b->setEnabled(!db && !locked);
        add->setEnabled(!dir.isEmpty() && !locked && !db);
        sendFiles->setEnabled(!locked);
        toDevice.setEnabled(!locked);
        toDevice.setText(db?"← Install databases":"← Send to handheld");
        table.setAcceptDrops(!locked);
        sendFiles->setText(db?"Install…":"Send…");
        table.setRowCount(rows.size());
        table.setColumnHidden(4,!db);
        for (int i=0;i<rows.size();++i) {
            const auto& e=rows[i];
            auto* nameCell=new QTableWidgetItem(e.name+(e.folder?"/":""));
            nameCell->setIcon(table.style()->standardIcon(e.folder?QStyle::SP_DirIcon:QStyle::SP_FileIcon));
            nameCell->setData(Qt::UserRole,i);
            table.setItem(i,0,nameCell);
            auto* bytes=new QTableWidgetItem;
            if (!e.folder && e.size>=0) bytes->setData(Qt::DisplayRole,e.size);
            table.setItem(i,1,bytes);
            table.setItem(i,2,new QTableWidgetItem(e.modified.toLocalTime().toString("yyyy-MM-dd HH:mm:ss")));
            table.setItem(i,3,new QTableWidgetItem(e.locked||locked?"Read-only":""));
            table.setItem(i,4,new QTableWidgetItem(e.description));
        }
        table.setSortingEnabled(true);
        updateSelection();
    };
    table.horizontalHeader()->setSortIndicator(0,Qt::AscendingOrder);
    table.add=[&](QStringList paths){
        if (locked || paths.isEmpty()) return;
        if (QMessageBox::question(&dialog,db?"Install":"Send files",
            QString(db?"Install %1 databases on %2?":"Copy %1 files to %2?").arg(paths.size()).arg(name+" "+dir+"/"),
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes) return;
        if (!db) try {
            run([&](Store& s){
                QSet<QString> names;
                for (auto e:listing(s,dir)) names.insert(key(e.name));
                for (const auto& source:paths) {
                    QFileInfo f(source);
                    require(f.isFile() && !f.isSymLink() && f.size()<=UINT32_MAX,"Unsupported file: "+source);
                    validName(f.fileName());
                    s.validate(dir+"/"+f.fileName());
                    require(!names.contains(key(f.fileName())),"Name already in use: "+f.fileName());
                    names.insert(key(f.fileName()));
                }
            });
        } catch (const std::exception& e) {log.appendPlainText(QString::fromUtf8(e.what()));return;}
        for (const auto& source:paths) log.appendPlainText("Queued: "+source);
        Transfer transfer(&dialog,db?"Install databases":"Send files",paths.size(),db);
        int index=0;
        for (const auto& source:paths) try {
            if (!transfer.next(source,index++)) { log.appendPlainText("Stopped."); break; }
            QString status;
            run([&](Store& s){
                QFileInfo f(source);
                require(f.isFile() && !f.isSymLink(),"Choose a regular file");
                if (db) {
                    QFile input(source);
                    require(input.open(QIODevice::ReadOnly) && input.size()<=64*1024*1024,"Cannot read database");
                    status=s.install(input.readAll());
                } else {
                    send(s,dir+"/"+f.fileName(),source,{},f.lastModified(),{},{},transfer.progress());
                    status="Confirmed";
                }
            },true);
            log.appendPlainText(status+": "+source);
        } catch (const std::exception& e) { log.appendPlainText(source+": "+e.what()); }
        refresh();
    };
    QObject::connect(&table,&QTableWidget::cellDoubleClicked,&dialog,[&](int row,int){
        const auto e=entryAt(row);
        if (e.folder) visit(dir+"/"+e.name);
    });
    QObject::connect(&volumes,&QComboBox::currentIndexChanged,&dialog,[&]{past.clear();future.clear();dir.clear();refresh();});
    refresh();
    if (db && volumes.count()==1) log.appendPlainText("No card reported over HotSync. Card access requires VFS.");
    if (!channel->closed) dialog.exec();
    release();
}
}
void restoreDialog(QWidget* parent,QString root,QString selectedFolder) {
    try {
        const auto manifest=selectedFolder.isEmpty() ? QFileDialog::getOpenFileName(parent,"Open folder backup",root+"/Storage","Backup (manifest.json)") : selectedFolder+"/manifest.json";
        if (manifest.isEmpty()) return;
        const auto folder=QFileInfo(manifest).canonicalPath();
        require(QFileInfo(manifest).fileName()=="manifest.json" && !folder.isEmpty(),"Choose manifest.json.");
        const auto files=backupFiles(folder);
        require(!files.isEmpty(),"There are no files in this backup.");
        QDialog dialog(parent);
        dialog.setWindowTitle("Recover files to the computer");
        QVBoxLayout layout(&dialog);
        QListWidget list;
        list.setSelectionMode(QAbstractItemView::ExtendedSelection);
        list.addItems(files.keys());
        layout.addWidget(&list);
        QDialogButtonBox buttons(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        buttons.button(QDialogButtonBox::Ok)->setText("Copy selected…");
        QObject::connect(&buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        QObject::connect(&buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        layout.addWidget(&buttons);
        dialog.resize(600,420);
        if (!dialog.exec()) return;
        BackupFiles selected;
        for (auto* item:list.selectedItems()) selected.insert(item->text(),files.value(item->text()));
        require(!selected.isEmpty(),"Choose files to copy.");
        const auto dest=QFileDialog::getExistingDirectory(parent,"Recover files in");
        if (dest.isEmpty()) return;
        Transfer transfer(parent,"Recover files",0);
        auto result=std::async(std::launch::async,[&]{return restoreFiles(folder,selected,dest,transfer.progress());});
        while (result.wait_for(std::chrono::milliseconds(25))!=std::future_status::ready) QApplication::processEvents();
        const auto saved=result.get();
        transfer.hide();
        QMessageBox::information(parent,"Recovered files","Verified copies saved in "+saved);
    } catch (const std::exception& e) { QMessageBox::warning(parent,"Recover files",QString::fromUtf8(e.what())); }
}

std::shared_ptr<Browser> window(QWidget* parent,QString root,QString device,QString name) {
    auto browser=std::make_shared<Browser>();
    const auto base=root+"/Storage/"+QCryptographicHash::hash(device.toUtf8(),QCryptographicHash::Sha256).toHex();
    browser->run=[=](Stores stores,const Alive& alive,QString actual){
        auto channel=std::make_shared<Channel>();
        QMetaObject::invokeMethod(parent,[=]{
            try {
                require(QDir().mkpath(base),"Cannot open storage settings");
                const auto label=actual.isEmpty()?QString("Unnamed handheld"):actual;
                if (!channel->closed && QMessageBox::question(parent,"Storage",
                    "Open storage on "+label+" using the folder pairs for "+name+"?",
                    QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)==QMessageBox::Yes && !channel->closed)
                    show(parent,channel,base,label);
            } catch (const std::exception& e) { QMessageBox::warning(parent,"Storage",QString::fromUtf8(e.what())); }
            channel->close();
        },Qt::QueuedConnection);
        try {channel->serve(stores,alive);} catch (...) {channel->close();throw;}
        channel->close();
    };
    return browser;
}
}
