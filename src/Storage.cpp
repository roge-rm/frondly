#include "DeviceStorage.h"
#include "device/WindowsMobileDevice.h"
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStorageInfo>
#include <QUuid>
#include <QTemporaryDir>
#include <QTemporaryFile>

namespace storage {
void require(bool ok, QString reason) {
    if (!ok) throw std::runtime_error(reason.toStdString());
}
QString id() { return QUuid::createUuid().toString(QUuid::Id128); }
QString key(QString name) { return name.normalized(QString::NormalizationForm_C).toCaseFolded(); }
void validName(QString name) {
    static const QRegularExpression bad(R"re([\x00-\x1f<>:"/\\|?*]|[ .]$|^(con|prn|nul|aux|com[0-9]|lpt[0-9]) *(\.|$))re",
                                        QRegularExpression::CaseInsensitiveOption);
    require(!name.isEmpty() && name.isValidUtf16() && !bad.match(name).hasMatch() && name.toUtf8().size()<=255,
            "Unsupported name: "+name);
}
static void validPath(QString path) {
    require(path.startsWith('/') && path.size()<1024,"Invalid path");
    for (auto n : path.mid(1).split('/')) validName(n);
}
QList<Entry> listing(Store& s,QString dir) {
    if (!dir.isEmpty()) validPath(dir);
    auto entries=s.list(dir);
    QSet<QString> names;
    for (auto& e : entries) {
        if (!s.databases) validName(e.name);
        require(!names.contains(key(e.name)), "Two names match: "+dir+"/"+e.name);
        names.insert(key(e.name));
    }
    return entries;
}
static void pump(QIODevice& file,const Sink& sink) {
    char bytes[8192];
    for (;;) {
        const auto n=file.read(bytes,sizeof bytes);
        require(n>=0,file.errorString());
        if (!n) break;
        sink({bytes,n});
    }
}
static QString location(QString base,QString path) {
    require(QFileInfo(base).isDir() && QFileInfo(base).canonicalFilePath()==base,"Folder missing or replaced: "+base);
    if (path.isEmpty()) return base;
    validPath(path);
    for (auto n : path.mid(1).split('/')) {
        base+="/"+n;
        QFileInfo info(base);
        require(!info.isSymLink() && (!info.exists() || info.isDir() || info.isFile()),"Unsafe path: "+base);
    }
    return base;
}
Store local(QString base) {
    Store s;
    s.label=base;
    s.validate=[=](QString p){ location(base,p); };
    s.available=[=]{return QStorageInfo(base).bytesAvailable();};
    s.list=[=](QString p){
        QDir d(location(base,p));
        require(d.exists() && d.isReadable(),"Cannot list "+d.path());
        QList<Entry> result;
        for (auto f : d.entryInfoList(QDir::AllEntries|QDir::Hidden|QDir::System|QDir::NoDotAndDotDot)) {
            require(!f.isSymLink() && (f.isDir() || f.isFile()),"Link or special file: "+f.filePath());
            result.append({f.fileName(),f.size(),f.isDir(),!f.isWritable(),f.lastModified()});
        }
        return result;
    };
    s.read=[=](QString p,Sink out){
        QFile f(location(base,p));
        require(f.open(QIODevice::ReadOnly), "Cannot read "+p);
        pump(f,out);
    };
    s.create=[=](QString p,QIODevice& src,QDateTime date,const Progress& progress){
        QFile f(location(base,p));
        require(f.open(QIODevice::WriteOnly|QIODevice::NewOnly),"Cannot create "+p);
        pump(src,[&](auto b){
            if (progress) progress(src.pos(),src.size());
            require(f.write(b.data(),b.size())==b.size(),f.errorString());
        });
        require(f.flush(),f.errorString());
        if (date.isValid()) f.setFileTime(date,QFileDevice::FileModificationTime);
    };
    s.mkdir=[=](QString p){require(QDir().mkdir(location(base,p)),"Cannot create "+p);};
    s.rename=[=](QString a,QString b){require(QDir().rename(location(base,a),location(base,b)),"Cannot rename "+a);};
    s.remove=[=](QString p){require(QFile::remove(location(base,p)),"Cannot remove "+p);};
    return s;
}
Store deviceStore(Device session,frondDevice::Volume volume,bool mobile) {
    Store s;
    s.usable=[session]{return session->Usable();};
    s.locked=volume.locked || !volume.can.write;
    s.label=QString::fromStdString(volume.label);
    s.validate=[=](QString p) {
        validPath(p);
        if (mobile) require(p.size()<260,"Path too long: "+p);
        else require(p.size()<256 && QString::fromLatin1(p.toLatin1())==p,"Unsupported Palm card path: "+p);
    };
    // Keep Windows Mobile card paths rooted at /Card for existing folder pairs.
    auto mounts=std::make_shared<std::vector<frondDevice::Volume>>();
    if (mobile) *mounts=checked(session->Volumes());
    auto resolve=[=](QString p) {
        if (mobile && !p.isEmpty()) {
            for (auto& v:*mounts) {
                if (!v.removable || key(QString::fromStdString(v.label))!=key(p.section('/',1,1))) continue;
                int slash=p.indexOf('/',1);
                return frondDevice::Path{v.id,slash<0?"/":p.mid(slash).toStdString(),v.media};
            }
        }
        return frondDevice::Path{volume.id,p.isEmpty()?"/":p.toStdString(),volume.media};
    };
    s.spaceAt=[=](QString p)->qint64 {
        const auto path=resolve(p);
        for (auto& v:checked(session->Volumes()))
            if (v.id==path.volume && v.media==path.media) return v.free?qint64(*v.free):-1;
        throw std::runtime_error("Storage changed");
    };
    s.list=[=](QString p) {
        QList<Entry> out;
        for (const auto& e:checked(session->List(resolve(p)))) {
            Entry item{QString::fromStdString(e.name),e.size?qint64(*e.size):-1,e.folder,
                       bool(e.attributes.value_or(0)&frondDevice::Attribute::readOnly)};
            if (e.modified) {
                item.modified=QDateTime::fromMSecsSinceEpoch(*e.modified/1000,Qt::UTC);
                if (volume.localTimes) item.modified.setTimeSpec(Qt::LocalTime);
                else item.modified=item.modified.toLocalTime();
            }
            out.append(item);
        }
        if (mobile && p.isEmpty())
            for (const auto& v:*mounts)
                if (v.removable && v.present) out.append({QString::fromStdString(v.label),-1,true,true});
        return out;
    };
    s.read=[=](QString p,Sink sink) {
        std::exception_ptr failure;
        auto result=session->Read(resolve(p),[&](const uint8_t* data,size_t size) {
            try { sink({reinterpret_cast<const char*>(data),qsizetype(size)}); return true; }
            catch (...) { failure=std::current_exception(); return false; }
        });
        if (failure) std::rethrow_exception(failure);
        checked(result.error);
    };
    s.create=[=](QString p,QIODevice& src,QDateTime date,const Progress& progress) {
        auto path=resolve(p);
        std::exception_ptr failure;
        auto result=session->Write(path,frondDevice::WriteMode::create,[&](uint8_t* data,size_t max)->long {
            try {
                auto n=src.read(reinterpret_cast<char*>(data),max);
                require(n>=0,"Cannot read the source file");
                if (progress) progress(src.pos(),src.size());
                return n;
            } catch (...) { failure=std::current_exception(); return -1; }
        });
        if (failure) std::rethrow_exception(failure);
        checked(result.error);
        if (date.isValid() && volume.can.times) {
            if (volume.localTimes) {
                date=date.toLocalTime();
                date.setTimeSpec(Qt::UTC);
            }
            auto e=session->SetModified(path,date.toMSecsSinceEpoch()*1000);
            if (!e.ok() && !e.retrySafe) checked(e);
        }
    };
    s.mkdir=[=](QString p){checked(session->MakeFolder(resolve(p)));};
    s.remove=[=](QString p){checked(session->Remove(resolve(p)));};
    s.rename=[=](QString a,QString b){
        auto from=resolve(a),to=resolve(b);
        require(from.volume==to.volume,"Choose the same storage");
        checked(session->Rename(from,to.path));
    };
    return s;
}

Store mobile(FrondRapi* client,bool infrared) {
    Device session=frondDevice::BorrowWindowsMobile(client,infrared?1024:8192);
    for (const auto& volume:checked(session->Volumes())) if (!volume.removable) {
        auto store=deviceStore(session,volume,true);
        store.label="Windows Mobile";
        return store;
    }
    throw std::runtime_error("Cannot find internal storage");
}

QByteArray fetch(Store& s,QString p,QIODevice* dest,qint64 expected,const Progress& progress) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 count=0;
    s.read(p,[&](QByteArrayView b){
        count+=b.size();
        if (progress) progress(count,expected);
        require(count<=UINT32_MAX && (expected<0 || count<=expected),"File grew: "+p);
        hash.addData(b);
        if (dest) require(dest->write(b.data(),b.size())==b.size(),dest->errorString());
    });
    require(expected<0 || count==expected,"Incomplete file: "+p);
    return hash.result().toHex();
}
QString exportName(const Entry& e,bool databases) {
    require(!e.folder,"Choose files only.");
    auto name=e.name;
    if (databases) {
        name.replace(QRegularExpression(R"re([<>:"/\\|?*])re"),"_");
        name+=e.resource?".prc":".pdb";
    }
    validName(name);
    return name;
}

QByteArray download(Store& s,QString dir,const Entry& e,QString to,bool replace,const Progress& progress) {
    require(!e.folder && !QFileInfo(to).isSymLink(),"Choose a regular file.");
    QTemporaryFile batch(QFileInfo(to).absolutePath()+"/.transfer-XXXXXX");
    QSaveFile single(to);
    require(replace ? single.open(QIODevice::WriteOnly) : batch.open(),"Cannot open "+to);
    QFileDevice& output=replace?static_cast<QFileDevice&>(single):static_cast<QFileDevice&>(batch);
    const auto digest=fetch(s,dir+"/"+e.name,&output,s.databases?-1:e.size,progress);
    require(output.flush(),"Cannot finish "+to);
    if (e.modified.isValid()) output.setFileTime(e.modified,QFileDevice::FileModificationTime);
    require(!QFileInfo(to).isSymLink(),"Destination changed");
    if (replace) require(single.commit(),"Cannot save "+to);
    QFile saved(replace?to:batch.fileName());
    QCryptographicHash check(QCryptographicHash::Sha256);
    require(saved.open(QIODevice::ReadOnly) && check.addData(&saved) && check.result().toHex()==digest,
            "Cannot verify "+to);
    saved.close();
    if (!replace) {
        batch.close();
        require(batch.rename(to),"Cannot create "+to);
        batch.setAutoRemove(false);
    }
    return digest;
}

QString snapshot(Store& s,QString root,QString base,const std::function<void(QString)>& progress,const Progress& bytes) {
    require(!s.databases && QDir().mkpath(base),"Cannot open backup folder.");
    QTemporaryDir stage(base+"/.partial-XXXXXX");
    require(stage.isValid(),"Cannot start backup.");
    const auto files=stage.path()+"/Files";
    require(QDir().mkdir(files),"Cannot create backup folder.");
    QJsonArray entries;
    std::function<void(QString,int)> walk=[&](QString path,int depth) {
        require(depth<=64,"Too many nested folders.");
        const auto rows=listing(s,root+path);
        for (const auto& e:rows) {
            const auto child=path+"/"+e.name;
            validPath(child);
            progress(child);
            require(entries.size()<100000,"Too many backup entries.");
            QJsonObject item{{"path",child},{"folder",e.folder}};
            if (e.folder) {
                require(QDir().mkdir(files+child),"Cannot create "+child);
                entries.append(item);
                walk(child,depth+1);
            } else {
                item["sha256"]=QString::fromLatin1(download(s,root+path,e,files+child,false,bytes));
                item["bytes"]=QFileInfo(files+child).size();
                entries.append(item);
            }
        }
        const auto after=listing(s,root+path);
        require(rows.size()==after.size(),"Folder changed during backup.");
        QHash<QString,Entry> index;
        for (const auto& e:after) index.insert(e.name,e);
        for (const auto& e:rows) {
            const auto it=index.constFind(e.name);
            require(it!=index.cend() && it->folder==e.folder && it->size==e.size && it->modified==e.modified,
                    "Folder changed during backup.");
        }
    };
    walk({},0);
    progress({});
    const auto stamp=QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss'Z'");
    const auto data=QJsonDocument(QJsonObject{{"store",s.label},{"folder",root},{"utc",stamp},{"entries",entries}}).toJson();
    require(data.size()<=64*1024*1024,"Backup manifest too large. Back up a smaller folder.");
    QSaveFile manifest(stage.path()+"/manifest.json");
    require(manifest.open(QIODevice::WriteOnly) && manifest.write(data)==data.size() && manifest.commit(),
            "Cannot save backup manifest.");
    const auto dest=base+"/"+stamp+"-"+id().left(8);
    require(QDir().rename(stage.path(),dest),"Cannot finish backup.");
    stage.setAutoRemove(false);
    return dest;
}
BackupFiles backupFiles(QString folder) {
    QFile f(location(folder,"/manifest.json"));
    require(f.open(QIODevice::ReadOnly) && f.size()<=64*1024*1024,"Cannot read the backup manifest.");
    const auto entries=QJsonDocument::fromJson(f.readAll()).object().value("entries");
    require(entries.isArray() && entries.toArray().size()<=100000,"Invalid folder backup.");
    BackupFiles files;
    QSet<QString> seen;
    for (const auto row:entries.toArray()) {
        const auto item=row.toObject();
        const auto path=item["path"].toString();
        validPath(path);
        require(!seen.contains(key(path)) && item["folder"].isBool(),"Invalid backup entry.");
        seen.insert(key(path));
        if (item["folder"].toBool()) continue;
        const auto size=item["bytes"].toInteger(-1);
        const auto digest=item["sha256"].toString().toLatin1();
        require(size>=0 && size<=UINT32_MAX && digest.size()==64 && QByteArray::fromHex(digest).toHex()==digest,
                "Invalid file details for "+path);
        files.insert(path,{size,digest});
    }
    return files;
}

QString restoreFiles(QString folder,const BackupFiles& selected,QString dest,const Progress& progress) {
    require(!selected.isEmpty() && QFileInfo(dest).isDir(),"Choose files and a destination.");
    auto store=local(location(folder,"/Files"));
    QTemporaryDir stage(dest+"/.recover-XXXXXX");
    require(stage.isValid(),"Cannot create a recovery folder.");
    for (auto i=selected.cbegin();i!=selected.cend();++i) {
        const auto path=i.key();
        validPath(path);
        const auto parent=path.left(path.lastIndexOf('/'));
        const auto out=stage.path()+path;
        require(QDir().mkpath(stage.path()+parent),"Cannot create folder for "+path);
        const Entry e{path.section('/',-1),i->size};
        require(download(store,parent,e,out,false,progress)==i->digest,"Backup checksum failed for "+path);
    }
    const auto saved=dest+"/Recovered-"+id().left(8);
    require(QDir().rename(stage.path(),saved),"Cannot finish recovery.");
    stage.setAutoRemove(false);
    return saved;
}

static QString parent(QString p) { return p.left(p.lastIndexOf('/')); }
static QString temp(QString p) {
    // Exercise at least the destination name length before moving an existing file.
    const auto leaf=p.section('/',-1);
    auto name="frondly-"+id();
    while (name.size()+5<leaf.size()) name+='x';
    return parent(p)+"/"+name+".part";
}
void send(Store& s,QString path,QString source,const QByteArray& previous,QDateTime date,const std::function<void()>& guard,QByteArray expected,const Progress& progress) {
    require(!s.locked,"Read-only storage");
    validPath(path);
    const auto stage=temp(path), old=temp(path);
    s.validate(path);
    s.validate(stage);
    QFile f(source);
    require(f.open(QIODevice::ReadOnly) && !QFileInfo(source).isSymLink(),"Cannot read "+source);
    require(f.size()<=UINT32_MAX,"File exceeds the transfer limit: "+source);
    auto space=s.spaceAt?s.spaceAt(path):s.available?s.available():-1;
    require(space<0 || space>=f.size(),"Not enough room for "+path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    require(hash.addData(&f) && f.seek(0),"Cannot read "+source);
    const auto digest=hash.result().toHex();
    require(expected.isEmpty() || expected==digest,"Source changed: "+source);
    bool exists=false;
    for (const auto& e:listing(s,parent(path))) if (key(e.name)==key(path.section('/',-1))) {
        require(e.name==path.section('/',-1) && !previous.isEmpty() && !e.locked && !e.folder,"Already exists or locked: "+path);
        exists=true;
    }
    require(exists==!previous.isEmpty(),"Destination changed: "+path);
    if (guard) guard();
    // Cancellation is safe until the first rename. Leave an interrupted
    // stage alone if the card may have changed.
    s.create(stage,f,date,progress);
    bool complete=false;
    for (const auto& e:listing(s,parent(path))) {
        if (e.name==stage.section('/',-1)) complete=!e.folder && e.size==f.size();
        if (!exists) require(key(e.name)!=key(path.section('/',-1)),"Destination appeared: "+path);
    }
    require(complete && fetch(s,stage,nullptr,f.size(),progress)==digest,"Incomplete transfer: "+stage);
    if (guard) guard();
    if (exists) {
        require(fetch(s,path)==previous,"Destination changed: "+path);
        if (guard) guard();
        s.rename(path,old);
    }
    try {
        if (guard) guard();
        s.rename(stage,path);
        require(fetch(s,path)==hash.result().toHex(),"Cannot confirm "+path);
    } catch (...) {
        if (exists) {
            try {
                if (guard) guard();
                bool missing=true;
                for (auto e:listing(s,parent(path))) if (key(e.name)==key(path.section('/',-1))) missing=false;
                if (missing) s.rename(old,path);
            } catch (...) {}
            throw std::runtime_error(("Replacement interrupted. Check "+old+" and the recovery copies.").toStdString());
        }
        throw;
    }
    if (exists) {
        if (guard) guard();
        require(fetch(s,old)==previous,"Previous version changed: "+old);
        s.remove(old);
    }
}
void EditMarker::begin(Store& s,QString dir) {
    require(!s.locked && !s.databases,"Read-only storage");
    const auto file=temp(dir+"/marker");
    QBuffer bytes;
    bytes.setData(id().toLatin1());
    bytes.open(QIODevice::ReadOnly);
    s.create(file,bytes,{},{});
    path=file;
    digest=QCryptographicHash::hash(bytes.data(),QCryptographicHash::Sha256).toHex();
    check(s);
}
void EditMarker::check(Store& s) const {
    require(!path.isEmpty() && fetch(s,path,nullptr,32)==digest,"Storage changed. Refresh and enable changes again.");
}
void EditMarker::finish(Store& s) {
    check(s);
    s.remove(path);
    path.clear();
}

QString recover(Store& s,QString p,QString base,QByteArray expected) {
    const auto dir=base+"/Recovery/"+(expected.isEmpty()?id():QString::fromLatin1(expected));
    require(QDir().mkpath(dir),"Cannot create recovery folder");
    const auto path=dir+"/"+p.section('/',-1);
    auto saved=local(dir);
    const auto name="/"+QFileInfo(path).fileName();
    if (!expected.isEmpty() && QFileInfo::exists(path)) {
        require(fetch(saved,name)==expected,"Recovery copy changed: "+path);
        return path;
    }
    QSaveFile f(path);
    require(f.open(QIODevice::WriteOnly),"Cannot save "+path);
    auto hash=fetch(s,p,&f);
    require(expected.isEmpty() || hash==expected,"File changed: "+p);
    require(f.commit(),"Cannot save "+path);
    require(fetch(saved,name)==hash,"Recovery copy failed");
    return path;
}

static bool overlaps(QString a,QString b) {
    a=key(a)+"/"; b=key(b)+"/";
    return a.startsWith(b) || b.startsWith(a);
}
void checkPair(QString base,QString pc,QString remote,QJsonArray pairs) {
    validPath(remote);
    require(!remote.split('/').contains(".frond-recovery",Qt::CaseInsensitive),"Choose a folder outside recovery.");
    require(!remote.split('/').contains("Frond Sync",Qt::CaseInsensitive),"Frond Sync already has a folder pair.");
    auto protectedRoot=QFileInfo(base).canonicalFilePath();
    if (QFileInfo(protectedRoot).dir().dirName()=="Storage")
        protectedRoot=QFileInfo(protectedRoot).dir().absoluteFilePath("..");
    require(!protectedRoot.isEmpty() && QFileInfo(pc).isDir() && pc==QFileInfo(pc).canonicalFilePath() && !QDir(pc).isRoot() &&
            !overlaps(pc,QDir::cleanPath(protectedRoot)),"Choose a separate local folder outside Frondly.");
    for (auto v:pairs) {
        const auto p=v.toObject();
        require(!overlaps(pc,p["pc"].toString()) && !overlaps(remote,p["remote"].toString()),
                "This overlaps another folder pair.");
    }
}
static const QString marker="/frondly-folder.id";
static void verify(Store& s,QString dir,QString token) {
    QBuffer b;
    b.open(QIODevice::WriteOnly);
    bool found=false;
    for (const auto& e:listing(s,dir))
        if ("/"+e.name==marker && !e.folder && e.size==32) found=true;
    require(found && token.size()==32,"Folder or card missing: "+dir);
    s.read(dir+marker,[&](QByteArrayView bytes){
        require(bytes.size()<=32-b.size(),"Invalid folder marker");
        b.write(bytes.data(),bytes.size());
    });
    require(b.data()==token.toLatin1(),"Folder or card changed: "+dir);
}
QJsonObject pairFolders(Store& s,QString base,QString pc,QString dir,QString mode,QString exclude,QJsonArray pairs) {
    checkPair(base,pc,dir,pairs);
    require(!s.locked && !s.databases,"Choose writable storage");
    const auto token=id();
    auto here=local(pc);
    for (auto store:{&s,&here}) {
        const QString path=(store==&s?dir:QString{})+marker;
        for (const auto& e:listing(*store,parent(path)))
            require(key("/"+e.name)!=marker,"Already paired: "+path);
        store->validate(path);
    }
    for (auto store:{&s,&here}) {
        const QString root=store==&s?dir:QString{};
        QBuffer buf;
        buf.setData(token.toLatin1());
        buf.open(QIODevice::ReadOnly);
        store->create(root+marker,buf,{},{});
        verify(*store,root,token);
    }
    return {{"pc",pc},{"remote",dir},{"mode",mode},{"exclude",exclude},{"id",token},{"store",s.label}};
}

struct File {
    Entry entry;
    QString relative;
    QByteArray hash;
};
using Tree=QMap<QString,File>;
static void scan(Store& s,QString root,QString dir,Tree& tree,QStringList exclude,QStringList include) {
    require(dir.count('/')<64,"Too many nested folders");
    for (auto e:listing(s,root+dir)) {
        const auto path=dir+"/"+e.name;
        require(dir.isEmpty() || key("/"+e.name)!=marker,"Another folder pair inside "+root+dir);
        if (key("/"+e.name)==marker || key(e.name)==".frond-recovery" || key(e.name)=="frond sync" || (e.name.startsWith("frondly-") && e.name.endsWith(".part")) ||
            QDir::match(exclude,e.name) || (!e.folder && !include.isEmpty() && !QDir::match(include,e.name))) continue;
        require(tree.size()<50000,"Too many files");
        File item{e,path,{}};
        if (!e.folder) {
            require(e.size>=0 && e.size<=UINT32_MAX,"Unsupported size: "+path);
            item.hash=fetch(s,root+path,nullptr,e.size);
        }
        tree.insert(key(path),item);
        if (e.folder) scan(s,root,path,tree,exclude,include);
    }
}
QString sync(Store& s,QJsonObject pair,QString base,FolderPreview* preview,const FolderPreview* approved) {
    const auto pc=pair["pc"].toString(), root=pair["remote"].toString(), token=pair["id"].toString();
    const auto mode=pair["mode"].toString();
    if (mode=="off") return "Sync off";
    require(mode=="both" || mode=="get" || mode=="put","Invalid direction");
    require(s.label==pair["store"].toString() && !s.databases && !s.locked,"Select the original storage.");
    checkPair(base,pc,root,{});
    auto here=local(pc);
    auto guard=[&]{verify(here,{},token); verify(s,root,token);};
    guard();
    require(QRegularExpression("^[0-9a-f]{32}$").match(token).hasMatch(),"Invalid pair");
    const auto state=base+"/"+token+".json";
    QFile prev(state);
    QJsonObject hashes;
    if (prev.exists()) {
        require(prev.open(QIODevice::ReadOnly),"Cannot read folder history");
        auto doc=QJsonDocument::fromJson(prev.readAll());
        require(doc.isObject(),"Invalid folder history");
        hashes=doc.object();
        prev.close();
    }
    QString backup;
    if (!preview && approved && !approved->changes.isEmpty() && pair["backup"].toBool()) {
        backup=snapshot(s,root,base+"/Backups",[&](QString path){if (path.isEmpty()) guard();});
        guard();
    }
    Tree left,right;
    const auto patterns=pair["exclude"].toString().split(';',Qt::SkipEmptyParts);
    const auto include=pair["include"].toString().split(';',Qt::SkipEmptyParts);
    scan(here,{}, {},left,patterns,include);
    scan(s,root,{},right,patterns,include);
    Tree all=left;
    all.insert(right);
    for (auto it=all.cbegin();it!=all.cend();++it) {
        auto path=it->relative;
        if (left.contains(it.key()) && right.contains(it.key()))
            require(left[it.key()].relative==path && left[it.key()].entry.folder==it->entry.folder,"Name collision: "+path);
        here.validate(path);
        s.validate(root+path);
        if (!it->entry.folder) {
            require(it->entry.size>=0 && it->entry.size<=UINT32_MAX,"Unsupported size: "+path);
            s.validate(temp(root+path));
            here.validate(temp(path));
        }
    }
    QCryptographicHash digest(QCryptographicHash::Sha256);
    digest.addData(QJsonDocument(pair).toJson());
    digest.addData(QJsonDocument(hashes).toJson());
    for (const auto* tree : {&left,&right}) {
        for (const auto& file : *tree) {
            digest.addData(file.relative.toUtf8());
            digest.addData(QByteArray(1,0));
            digest.addData(file.entry.folder ? QByteArray("folder") : file.hash);
        }
        digest.addData(QByteArray(1,0));
    }
    if (preview) *preview={digest.result(),{},0,int(hashes.size())};
    if (approved) require(approved->fingerprint==digest.result(),"Folders changed. Preview again.");
    int count=0;
    QStringList report;
    if (!backup.isEmpty()) report<<"Verified backup: "+backup;
    for (auto it=all.cbegin();it!=all.cend();++it) {
        const auto k=it.key(), path=it->relative;
        const auto l=left.value(k),r=right.value(k);
        bool put=false;
        if (it->entry.folder) {
            if (preview) {
                if ((!left.contains(k) && mode!="put") || (!right.contains(k) && mode!="get"))
                    preview->changes<<"Create folder "+path;
                continue;
            }
            if (!left.contains(k) && mode!="put") { guard(); here.mkdir(path); }
            if (!right.contains(k) && mode!="get") { guard(); s.mkdir(root+path); }
            continue;
        }
        const auto old=hashes[k].toString().toLatin1();
        if (l.hash==r.hash) { hashes[k]=QString::fromLatin1(l.hash); continue; }
        if (!old.isEmpty() && (r.hash.isEmpty() || l.hash.isEmpty())) {
            const bool remoteGone=r.hash.isEmpty();
            const auto existing=remoteGone ? l.hash : r.hash;
            const bool allowed=pair["deletes"].toBool() && (remoteGone ? mode!="put" : mode!="get");
            if (existing!=old || !allowed) {
                auto line=(existing==old ? "Deletion skipped: " : "Edit and deletion, copy kept: ")+path;
                if (preview) preview->changes<<line;
                else report<<line;
                continue;
            }
            if (preview) {
                ++preview->removed;
                preview->changes<<(remoteGone ? "Remove on computer: " : "Remove on handheld: ")+path;
                continue;
            }
            require(approved,"Preview deletions first.");
            guard();
            auto& destination=remoteGone ? here : s;
            auto target=remoteGone ? path : root+path;
            auto saved=recover(destination,target,base,old);
            guard();
            require(fetch(destination,target)==old,"File changed: "+path);
            auto& source=remoteGone ? s : here;
            auto missing=remoteGone ? root+path : path;
            auto parent=missing.left(missing.lastIndexOf('/'));
            for (const auto& entry:listing(source,parent))
                require(key(parent+"/"+entry.name)!=key(missing),"File reappeared: "+path);
            destination.remove(target);
            hashes.remove(k);
            report<<"Removed "+path+", saved "+saved;
            continue;
        }
        if (r.hash.isEmpty()) put=true;
        else if (l.hash.isEmpty()) put=false;
        else if (old==r.hash) put=true;
        else if (old==l.hash) put=false;
        else {
            guard();
            if (preview) { preview->changes<<"Conflict, keep both: "+path; continue; }
            auto a=recover(here,path,base,l.hash);
            auto b=recover(s,root+path,base,r.hash);
            report<<"Conflict, both kept:\nComputer: "+a+"\nHandheld: "+b;
            continue;
        }
        if ((put && mode=="get") || (!put && mode=="put")) {
            if (preview) preview->changes<<"Left unchanged: "+path;
            else report<<"Left unchanged: "+path;
            continue;
        }
        guard();
        if (preview) {
            preview->changes<<(put ? "Computer → handheld: " : "Handheld → computer: ")+path;
            continue;
        }
        auto& dest=put?s:here;
        const auto target=put?root+path:path;
        const auto existing=put?r.hash:l.hash;
        if (!existing.isEmpty()) {
            const auto saved=recover(dest,target,base);
            auto copy=local(QFileInfo(saved).absolutePath());
            require(fetch(copy,"/"+QFileInfo(saved).fileName())==existing,"File changed: "+target);
            report<<"Previous copy: "+saved;
        }
        const auto source=put?location(pc,path):recover(s,root+path,base);
        auto src=local(QFileInfo(source).absolutePath());
        auto expected=put?l.hash:r.hash;
        require(fetch(src,"/"+QFileInfo(source).fileName())==expected,"Source changed: "+path);
        send(dest,target,source,existing,put?l.entry.modified:r.entry.modified,guard,expected);
        require(fetch(dest,target)==expected,"Check transfer: "+target);
        if (!put && QFile::remove(source)) QDir().rmdir(QFileInfo(source).absolutePath());
        hashes[k]=QString::fromLatin1(expected);
        ++count;
    }
    guard();
    if (preview) return preview->changes.join('\n');
    for (const auto& k:hashes.keys()) if (!all.contains(k)) hashes.remove(k);
    QSaveFile out(state);
    const auto bytes=QJsonDocument(hashes).toJson();
    require(out.open(QIODevice::WriteOnly) && out.write(bytes)==bytes.size() && out.commit(),"Cannot save folder history");
    report.prepend(QString("Files copied: %1").arg(count));
    return report.join('\n');
}
}
