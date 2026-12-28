#include <QCheckBox>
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
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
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
                lock.lock();
            }
        }
    }
    void call(std::function<void(Stores&)> fn) {
        std::unique_lock lock(mutex);
        require(!closed && !pending.valid(),"Storage disconnected");
        pending=std::packaged_task<void(Stores&)>(std::move(fn));
        auto result=pending.get_future();
        wake.notify_one();
        lock.unlock();
        QApplication::setOverrideCursor(Qt::WaitCursor);
        while (result.wait_for(std::chrono::milliseconds(25))!=std::future_status::ready)
            QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        QApplication::restoreOverrideCursor();
        result.get();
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

void show(QWidget* parent,std::shared_ptr<Channel> channel,QString base,QString name) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Storage · "+name);
    dialog.resize(850,640);
    QVBoxLayout layout(&dialog);
    QComboBox volumes;
    QLabel path;
    path.setTextFormat(Qt::PlainText);
    layout.addWidget(&volumes);
    layout.addWidget(&path);
    Files table;
    table.setColumnCount(4);
    table.setHorizontalHeaderLabels({"Name","Bytes","Access","Creator / type / backup"});
    table.horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table.horizontalHeader()->setStretchLastSection(true);
    table.setSelectionBehavior(QAbstractItemView::SelectRows);
    table.setSelectionMode(QAbstractItemView::SingleSelection);
    table.setEditTriggers(QAbstractItemView::NoEditTriggers);
    table.setAcceptDrops(true);
    layout.addWidget(&table,1);
    QHBoxLayout actions,folders;
    layout.addLayout(&actions);
    layout.addLayout(&folders);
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
    auto run=[&](std::function<void(Store&)> fn){
        const int index=volumes.currentIndex();
        channel->call([&](Stores& stores){fn(stores[index]);});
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
    auto selected=[&](){
        const auto index=table.currentRow();
        require(index>=0 && index<rows.size(),"Choose a file or folder.");
        return rows.at(index);
    };
    std::function<void()> refresh;
    auto* up=button(actions,"Up",[&]{dir=dir.left(dir.lastIndexOf('/'));refresh();});
    button(actions,"Refresh",[&]{refresh();});
    auto* sendFiles=button(actions,"Send…",[&]{
        auto paths=QFileDialog::getOpenFileNames(&dialog,db?"Install databases":"Send files",{},db?"Palm (*.prc *.pdb)":"All files (*)");
        if (!paths.isEmpty()) table.add(paths);
    });
    button(actions,"Save as…",[&]{
        auto e=selected();
        require(!e.folder,"Choose a file.");
        auto suggested=e.name;
        if (db) suggested.replace('/','_').replace('\\','_')+=e.resource?".prc":".pdb";
        auto to=QFileDialog::getSaveFileName(&dialog,"Save a copy",suggested);
        if (to.isEmpty()) return;
        run([&](Store& s){
            QSaveFile f(to);
            require(f.open(QIODevice::WriteOnly),"Cannot open output");
            fetch(s,dir+"/"+e.name,&f);
            require((db || f.size()==e.size) && f.commit(),"Incomplete copy");
            if (e.modified.isValid()) {
                QFile saved(to);
                if (saved.open(QIODevice::ReadWrite)) saved.setFileTime(e.modified,QFileDevice::FileModificationTime);
            }
        });
        log.appendPlainText("Saved "+to);
    });
    EditMarker marker;
    int markedStore=-1;
    auto release=[&]{
        if (marker.path.isEmpty()) return;
        try { channel->call([&](Stores& stores){marker.finish(stores[markedStore]);}); }
        catch (const std::exception& e) { log.appendPlainText(QString::fromUtf8(e.what())); }
        marker={};
    };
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
    auto* add=button(folders,"Pair this folder…",[&]{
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
        QCheckBox deletes("Copy file deletions");
        deletes.setChecked(pair["deletes"].toBool());
        fields.addRow("Direction",&mode);
        fields.addRow(&deletes);
        QDialogButtonBox buttons(QDialogButtonBox::Save|QDialogButtonBox::Cancel);
        fields.addRow(&buttons);
        QObject::connect(&buttons,&QDialogButtonBox::accepted,&form,&QDialog::accept);
        QObject::connect(&buttons,&QDialogButtonBox::rejected,&form,&QDialog::reject);
        if (!form.exec() || mode.currentIndex()<0) return;
        pair["mode"]=values.at(mode.currentIndex());
        pair["deletes"]=deletes.isChecked();
        auto next=pairs;
        next[index]=pair;
        save(next);
        choice.setCurrentIndex(index);
    });
    auto* syncNow=button(folders,"Sync pair",[&]{
        int index=choice.currentIndex();
        require(index>=0,"Choose a folder pair.");
        auto pair=pairs[index].toObject();
        QString report;
        if (pair["mode"]=="off") return;
        FolderPreview plan;
        run([&](Store& s){report=sync(s,pair,base,&plan);});
        if (!plan.changes.empty()) {
            QMessageBox question(QMessageBox::Question,"Preview folder changes",
                QString("Apply these changes? Remove %1 of %2 linked files (%3%).").arg(plan.removed).arg(plan.linked)
                .arg(plan.linked ? 100LL*plan.removed/plan.linked : 0),QMessageBox::Yes|QMessageBox::Cancel,&dialog);
            question.setDefaultButton(QMessageBox::Cancel);
            question.setDetailedText(report);
            if (question.exec()!=QMessageBox::Yes) return;
        }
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
        table.setRowCount(0);
        rows.clear();
        qint64 free=-1;
        for (auto* b:{enable,sendFiles,create,rename,remove,add,syncNow}) b->setEnabled(false);
        table.setAcceptDrops(false);
        up->setEnabled(!dir.isEmpty());
        path.setText(dir+"/");
        markedStore=volumes.currentIndex();
        try {
            run([&](Store& s){
                db=s.databases;
                locked=s.locked;
                if (s.available) free=s.available();
                if (editing) marker.begin(s,dir);
                rows=listing(s,dir);
                if (editing) {
                    marker.check(s);
                    rows.removeIf([&](const Entry& e){return dir+"/"+e.name==marker.path;});
                }
            });
        } catch (const std::exception& e) { log.appendPlainText(QString::fromUtf8(e.what())); return; }
        path.setText(dir+"/   "+(locked?"Read-only   ":"")+(free<0?"Free space unknown":QLocale().formattedDataSize(free)+" free"));
        enable->setEnabled(!editing && !db && !locked);
        rename->setEnabled(editing);
        remove->setEnabled(editing);
        for (auto* b:{create,syncNow}) b->setEnabled(!db && !locked);
        add->setEnabled(!dir.isEmpty() && !locked && !db);
        sendFiles->setEnabled(!locked);
        table.setAcceptDrops(!locked);
        sendFiles->setText(db?"Install…":"Send…");
        table.setRowCount(rows.size());
        for (int i=0;i<rows.size();++i) {
            const auto& e=rows[i];
            const QStringList cells{e.name+(e.folder?"/":""),e.size<0?"":QString::number(e.size),
                                    e.locked||locked?"Read-only":"",e.description};
            for (int j=0;j<cells.size();++j) table.setItem(i,j,new QTableWidgetItem(cells[j]));
        }
    };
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
        for (const auto& source:paths) try {
            QString status;
            run([&](Store& s){
                QFileInfo f(source);
                require(f.isFile() && !f.isSymLink(),"Choose a regular file");
                if (db) {
                    QFile input(source);
                    require(input.open(QIODevice::ReadOnly) && input.size()<=64*1024*1024,"Cannot read database");
                    status=s.install(input.readAll());
                } else {
                    send(s,dir+"/"+f.fileName(),source,{},f.lastModified());
                    status="Confirmed";
                }
            });
            log.appendPlainText(status+": "+source);
        } catch (const std::exception& e) { log.appendPlainText(source+": "+e.what()); }
        refresh();
    };
    QObject::connect(&table,&QTableWidget::cellDoubleClicked,&dialog,[&](int row,int){
        if (rows.at(row).folder) {dir+="/"+rows.at(row).name;refresh();}
    });
    QObject::connect(&volumes,&QComboBox::currentIndexChanged,&dialog,[&]{dir.clear();refresh();});
    refresh();
    if (!channel->closed) dialog.exec();
    release();
}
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
