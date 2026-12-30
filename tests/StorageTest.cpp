#include <QApplication>
#include <QLabel>
#include <QFileDialog>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <thread>
#include <QBuffer>
#include "DeviceStorage.h"
#include <QDir>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QDebug>
using namespace storage;
#define CHECK(x) do { if (!(x)) { qCritical()<<#x<<__LINE__;return 1; } } while(0)
template<class F> bool fails(F f) {
    try {f();} catch(const std::exception&) {return true;}
    return false;
}
class MobileFiles : public frondDevice::Session {
public:
    MobileFiles():Session(frondDevice::Access::readWrite) {}
    frondDevice::Volume internal{"\\"};
    bool truncated=false;
    void DoWake() override {}
    frondDevice::Error DoIdle(int) override {return {};}
    frondDevice::Result<std::vector<frondDevice::Volume>> DoVolumes() override {
        frondDevice::Volume card{"\\SD","SD"};
        card.removable=true;
        card.free=42;
        return {{},{internal,card}};
    }
    frondDevice::Result<std::vector<frondDevice::Entry>> DoList(const frondDevice::Path& p) override {
        if (p.volume=="\\") return {};
        if (p.volume!="\\SD" || p.path!="/notes") return {{frondDevice::ErrorCode::notFound},{}};
        return {{truncated?frondDevice::ErrorCode::incomplete:frondDevice::ErrorCode::none},
                {{"note",false,7,3000000,frondDevice::Attribute::readOnly}}};
    }
};

// Responses to one VFS directory walk, a two-packet read and one write.
class Card : public frondSync::PacketLink {
public:
    using Bytes=frondSync::Bytes;
    QList<Bytes> replies;
    Bytes written;
    bool created=false, writing=false, truncated=false, loseDate=false;
    std::string Name() const override {return "card";}
    bool Send(const Bytes& packet) override {
        using namespace frondSync;
        if (writing) {
            written=packet;
            writing=false;
            replies.append(DlpResponse(0x46,0,{}));
            return true;
        }
        uint8_t op;
        std::vector<DlpArg> args;
        if (!DlpParseRequest(packet,op,args)) return false;
        Bytes data;
        switch (op) {
        case dlpReadSysInfo:
            replies.append(DlpResponse(op,0,{{0x20,{5,4,0,0,0,0,0,0,0,0}},
                                            {0x21,{0,1,0,2,0,1,0,0,0,0,0,0}}}));
            return true;
        case dlpReadUserInfo: data.resize(30); break;
        case dlpOpenConduit: break;
        case dlpReadStorageInfo: data.resize(30); data[3]=1; data[4]=26; break;
        case 0x3c: data={0,0};break;
        case 0x3e: replies.append(DlpResponse(op,1,{}));return true;
        case 0x4c: data.resize(4);break;
        case 0x55: data={0,1,0,8};break;
        case 0x56: data.resize(28);break;
        case 0x57: data={'S','D',0};break;
        case 0x59: data={0,0,0,10,0,1,0,0};break;
        case 0x44: data={0,0,0,7};break;
        case 0x51:
            data={255,255,255,255,0,0,0,1,0,0,0,0,'T','X',0,0};
            if (truncated) {
                if (args.at(0).data.at(7)) data.clear();
                else data[0]=data[1]=data[2]=0,data[3]=1;
            }
            break;
        case 0x5c: data={0,0,0,uint8_t(created?written.size():4)};break;
        case 0x4e:
            if (loseDate) return true;  // no answer to the optional date request
            data={224,0,0,0};
            break;
        case 0x47:
            if (args.at(0).data!=Bytes{0,0,0,7,0,0,0,4}) return false;
            replies.append(DlpResponse(op,0,{{0x20,{0,0,0,4}}}));
            replies.append(Bytes{'a','b'});
            replies.append(Bytes{'c','d'});
            return true;
        case 0x43: created=true; if (args.at(0).data!=Bytes{0,8,'/','N',0}) return false;break;
        case 0x45: break;
        case 0x46: writing=true;break;
        default: return false;
        }
        replies.append(DlpResponse(op,0,{{0x20,data}}));
        return true;
    }
    bool Receive(Bytes& out,int) override {
        if (replies.isEmpty()) return false;
        out=replies.takeFirst();
        return true;
    }
};
bool browserWindow(QString base,QString card) {
    QWidget parent;
    QTemporaryDir destination;
    if (!destination.isValid()) return false;
    auto browser=window(&parent,base,"device","Test");
    int step=0;
    QTimer driver;
    QObject::connect(&driver,&QTimer::timeout,[&]{
        QWidget* active=QApplication::activeModalWidget();
        if (!active) return;
        if (auto* box=qobject_cast<QMessageBox*>(active)) {
            if (auto* yes=box->button(QMessageBox::Yes)) yes->click();
            else box->reject();
            return;
        }
        auto* table=active->findChild<QTableWidget*>();
        if (!table || !table->rowCount() || !table->item(0,0)) return;
        const auto name=table->item(0,0)->text();
        if (!step && name=="Files/" && table->rowCount()==2) {
            table->sortItems(0,Qt::DescendingOrder);
            if (table->item(1,0)->text()!="Files/") qFatal("Folder did not sort");
            ++step;
            table->cellDoubleClicked(1,0);
        } else if ((step==1 && name=="song") || (step==2 && name=="Zed")) {
            for (auto* b:active->findChildren<QPushButton*>()) {
                if (b->text()==(step==1?"Back":"Forward") && b->isEnabled()) {
                    ++step;
                    b->click();
                    return;
                }
            }
        } else if (step==3 && name=="song" && table->isSortingEnabled()) {
            table->sortItems(1,Qt::AscendingOrder);
            if (table->item(0,0)->text()!="song") qFatal("Size sort is not numeric");
            table->selectAll();
            if (table->selectionModel()->selectedRows().size()!=2) qFatal("Batch selection failed");
            auto* summary=active->findChild<QLabel*>("storageSelection");
            if (!summary || !summary->text().contains("2 selected") || !summary->text().contains("13")) qFatal("Missing selection total");
            ++step;
            auto find=[&](const QString& text) -> QPushButton* {
                for (auto* b:active->findChildren<QPushButton*>()) if (b->text()==text) return b;
                qFatal("Missing transfer control");
            };
            QTimer::singleShot(0,&parent,[&]{
                auto* pick=qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
                if (!pick) qFatal("Expected computer folder picker");
                pick->setDirectory(destination.path());
                QMetaObject::invokeMethod(pick,"accept",Qt::QueuedConnection);
            });
            find("Computer folder…")->click();
            auto* copy=find("Copy to computer →");
            if (!copy->isVisible() || !copy->isEnabled()) qFatal("Missing computer pane");
            copy->click();
            if (QFileInfo(destination.filePath("song")).size()!=3 || QFileInfo(destination.filePath("Long")).size()!=10)
                qFatal("Could not copy selected files");
            active->close();
        }
    });
    driver.start(100);
    std::thread worker([&]{
        browser->run({local(card)},[]{return true;},"Test");
        QMetaObject::invokeMethod(qApp,[]{QCoreApplication::quit();},Qt::QueuedConnection);
    });
    QTimer::singleShot(10000,&parent,[]{qFatal("Storage window timed out");});
    QApplication::exec();
    worker.join();
    return step==4;
}

int main(int argc,char** argv) try {
    qputenv("QT_QPA_PLATFORM","offscreen");
    QTemporaryDir home;
    CHECK(home.isValid());
    qputenv("HOME",QFile::encodeName(home.path()));
    qputenv("XDG_CONFIG_HOME",QFile::encodeName(home.path()));
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    frondSync::PalmDb db;
    db.name="Sample";
    db.records.resize(1);
    auto copy=db;
    CHECK(matches(db,copy));
    copy.records[0].attributes=frondSync::recSecret;
    CHECK(!matches(db,copy));
    copy.records[0].attributes=3;
    CHECK(!matches(db,copy));
    copy=db;
    copy.attributes=frondSync::dbResource;
    CHECK(!matches(db,copy));
    copy=db;
    copy.name="Other";
    CHECK(!matches(db,copy));
    auto phone=std::make_shared<MobileFiles>();
    auto files=deviceStore(phone,phone->internal,true);
    CHECK(listing(files,{}).at(0).name=="SD");
    CHECK(files.spaceAt("/SD/notes")==42);
    auto note=listing(files,"/SD/notes").at(0);
    CHECK(note.locked && note.size==7 && note.modified.toSecsSinceEpoch()==3);
    phone->truncated=true;
    CHECK(fails([&]{listing(files,"/SD/notes");}));
    Card wire;
    frondSync::DlpClient dlp(wire);
    frondSync::SysInfo sys;
    sys.dlpMinor=2;
    sys.romVersion=0x03050000;
    Alive idle;
    CHECK(palm(dlp,sys,{},idle).size()==1);
    idle={};
    sys.romVersion=0x05040000;
    auto stores=palm(dlp,sys,{},idle);
    CHECK(stores.size()==2 && stores[1].spaceAt({})==65526);
    auto entries=listing(stores[1],{});
    CHECK(entries.size()==1 && entries[0].name=="TX" && entries[0].size==4);
    wire.truncated=true;
    CHECK(fails([&]{listing(stores[1],{});}));
    wire.truncated=false;
    QBuffer buffer;
    buffer.open(QIODevice::ReadWrite);
    fetch(stores[1],"/TX",&buffer);
    CHECK(buffer.data()=="abcd" && buffer.seek(0));
    stores[1].create("/N",buffer,{},{});
    CHECK(wire.written==frondSync::Bytes({'a','b','c','d'}));
    wire.loseDate=true;
    CHECK(fails([&]{listing(stores[1],{});}));
    wire.loseDate=false;
    CHECK(!stores[1].usable());
    CHECK(fails([&]{listing(stores[1],{});}));
    QTemporaryDir tmp;
    auto base=tmp.path()+"/Frondly", pc=tmp.path()+"/Computer", card=tmp.path()+"/Card";
    CHECK(QDir().mkpath(base) && QDir().mkpath(pc+"/été") && QDir().mkpath(card+"/Files"));
    auto put=[](QString path,QByteArray data){
        QFile f(path);
        require(f.open(QIODevice::WriteOnly) && f.write(data)==data.size(),"write failed");
    };
    put(card+"/Files/song","123");
    put(card+"/Zed","root");
    put(card+"/Files/Long","0123456789");
    CHECK(browserWindow(base,card));
    CHECK(QFile::remove(card+"/Zed") && QFile::remove(card+"/Files/Long"));
    auto s=local(card);
    const auto backups=base+"/Backups";
    const auto saved=snapshot(s,{},backups,[](QString){});
    CHECK(QFileInfo(saved+"/manifest.json").size()>0);
    auto restored=local(saved+"/Files");
    CHECK(fetch(restored,"/Files/song")==fetch(s,"/Files/song"));
    const auto selected=backupFiles(saved);
    CHECK(selected.size()==1 && selected.contains("/Files/song"));
    const auto recovered=restoreFiles(saved,selected,base);
    auto recoveredStore=local(recovered);
    CHECK(fetch(recoveredStore,"/Files/song")==fetch(s,"/Files/song"));
    put(saved+"/Files/Files/song","321");
    CHECK(fails([&]{restoreFiles(saved,selected,base);}));
    CHECK(QDir(base).entryList({"Recovered-*",".recover-*"},QDir::Dirs|QDir::Hidden).size()==1);
    CHECK(fails([&]{restoreFiles(saved,{{"/../outside",{3,{}}}},base);}));
    CHECK(exportName({"A/B"},true)=="A_B.pdb");
    CHECK(fails([&]{exportName({".."},false);}));
    const auto target=base+"/copy";
    download(s,"/Files",{"song",3},target,false);
    put(target,"existing");
    CHECK(fails([&]{download(s,"/Files",{"song",3},target,false);}));
    CHECK(fails([&]{download(s,"/Files",{"song",4},target,true);}));
    CHECK(QFileInfo(target).size()==8);
    QTemporaryDir transfers;
    auto remote=local(transfers.path());
    put(base+"/large",QByteArray(65536,'a'));
    qint64 stopped=0;
    auto stop=[&](qint64 n,qint64 size){
        if (n>=16384 && n<size) { stopped=n; require(false,"Stop"); }
    };
    CHECK(fails([&]{send(remote,"/large",base+"/large",{},{},{},{},stop);}));
    CHECK(stopped==16384 && !QFileInfo::exists(transfers.path()+"/large"));
    send(remote,"/large",base+"/large");
    stopped=0;
    CHECK(fails([&]{download(remote,{},{"large",65536},target,true,stop);}));
    CHECK(stopped==16384 && QFileInfo(target).size()==8);
    CHECK(download(remote,{},{"large",65536},target,true)==fetch(remote,"/large"));
    CHECK(fails([&]{snapshot(s,{},backups,[](QString){ require(false,"Stop"); });}));
    CHECK(fails([&]{snapshot(s,{},backups,[&](QString path){
        if (path=="/Files/song") put(card+"/Files/other","x");
    });}));
    CHECK(QFile::remove(card+"/Files/other"));
    CHECK(QDir(backups).entryList(QDir::Dirs|QDir::Hidden|QDir::NoDotAndDotDot).size()==1);
    auto pair=pairFolders(s,base,pc,"/Files","both","*.bak",{});
    CHECK(fails([&]{checkPair(base,pc+"/été","/Other",{pair});}));
    CHECK(fails([&]{checkPair(base,base,"/Other",{});}));
    for (auto n:{"..","a/b","con.txt","x.","foo:bar","a\\b"}) CHECK(fails([&]{validName(n);}));
    put(pc+"/été/photo.jpg",QByteArray(17*1024*1024,'z'));
    put(pc+"/skip.bak","skip");
    put(card+"/Files/song","123");
    auto here=local(pc);
    CHECK(sync(s,pair,base).startsWith("Files copied: 2"));
    CHECK(!QFile::exists(card+"/Files/skip.bak"));
    CHECK(fetch(here,"/été/photo.jpg")==fetch(s,"/Files/été/photo.jpg"));
    CHECK(sync(s,pair,base)=="Files copied: 0");
    put(pc+"/song","456");
    auto low=s;
    low.available=[] {return 1;};
    CHECK(fails([&]{sync(low,pair,base);}));
    auto cut=s;
    cut.create=[&](QString path,QIODevice& input,QDateTime date,const Progress&){
        QBuffer prefix;
        prefix.setData(input.read(1));
        prefix.open(QIODevice::ReadOnly);
        s.create(path,prefix,date,{});
        throw std::runtime_error("Disconnected");
    };
    const auto original=fetch(s,"/Files/song");
    CHECK(fails([&]{sync(cut,pair,base);}));
    CHECK(fetch(s,"/Files/song")==original);
    auto broken=s;
    broken.rename=[&](QString a,QString b){
        if (a.endsWith(".part") && b.endsWith("song")) {
            static int attempts=0;
            require(attempts++>0,"cable cut");
        }
        s.rename(a,b);
    };
    CHECK(fails([&]{sync(broken,pair,base);}));
    CHECK(fetch(s,"/Files/song")!=fetch(here,"/song"));
    CHECK(sync(s,pair,base).startsWith("Files copied: 1"));
    CHECK(sync(s,pair,base)=="Files copied: 0");
    put(pc+"/song","789");
    put(card+"/Files/song","abc");
    const auto conflict=sync(s,pair,base);
    CHECK(conflict.contains("Conflict") && sync(s,pair,base)==conflict);
    auto second=tmp.path()+"/Music";
    CHECK(QDir().mkdir(second) && QDir().mkdir(card+"/Media"));
    auto music=pairFolders(s,base,second,"/Media","put","",{pair});
    music["include"]="*.mp3";
    put(second+"/track.MP3","audio");
    put(second+"/other.txt","other");
    put(card+"/Media/player.mp3","player");
    CHECK(sync(s,music,base).startsWith("Files copied: 1"));
    CHECK(QFile::remove(second+"/track.MP3") && QFile::remove(card+"/Media/track.MP3"));
    CHECK(sync(s,music,base).startsWith("Files copied: 0"));
    put(second+"/track.MP3","audio");
    CHECK(sync(s,music,base).startsWith("Files copied: 1"));
    CHECK(!QFile::exists(card+"/Media/other.txt") && !QFile::exists(second+"/player.mp3"));
    CHECK(fails([&]{checkPair(base,second,"/Files/Sub",{pair});}));
    music["mode"]="off";
    CHECK(sync(low,music,base)=="Sync off");
    music["mode"]="put";
    music["deletes"]=true;
    music["backup"]=true;
    CHECK(QFile::remove(second+"/track.MP3"));
    FolderPreview plan;
    CHECK(sync(s,music,base,&plan).contains("Remove on handheld") && plan.removed==1);
    CHECK(QDir(backups).entryList(QDir::Dirs|QDir::NoDotAndDotDot).size()==1);
    put(card+"/Media/track.MP3","edit");
    CHECK(fails([&]{sync(s,music,base,nullptr,&plan);}));
    CHECK(sync(s,music,base,&plan).contains("Edit and deletion") && !plan.removed);
    put(card+"/Media/track.MP3","audio");
    CHECK(sync(s,music,base,&plan).contains("Remove on handheld"));
    CHECK(sync(s,music,base,nullptr,&plan).contains("saved") && !QFile::exists(card+"/Media/track.MP3"));
    bool found=false;
    for (const auto& name:QDir(backups).entryList(QDir::Dirs|QDir::NoDotAndDotDot))
        if (backupFiles(backups+"/"+name).contains("/track.MP3")) found=true;
    CHECK(found);
    CHECK(fails([&]{sync(s,music,base,nullptr,&plan);}));
    CHECK(QFile::link(pc+"/song",second+"/linked"));
    CHECK(fails([&]{sync(s,music,base);}));
    put(pc+"/Song","collision");
    CHECK(fails([&]{sync(s,pair,base);}));
    CHECK(QFile::remove(pc+"/Song"));
    EditMarker marker;
    marker.begin(s,"/Files");
    marker.check(s);
    CHECK(QDir().rename(card+"/Files",card+"/Missing") && QDir().mkdir(card+"/Files"));
    CHECK(fails([&]{sync(s,pair,base);}));
    put(card+marker.path,QByteArray(32,'z'));
    CHECK(fails([&]{marker.check(s);}));
    CHECK(fails([&]{marker.finish(s);}));
    CHECK(QFile::exists(card+marker.path));
    put(card+"/Files/frondly-folder.id",QByteArray(32,'a'));
    CHECK(fails([&]{sync(s,pair,base);}));
    CHECK(QFile::exists(pc+"/song"));
    return 0;
} catch(const std::exception& e) {qCritical()<<e.what();return 1;}
