#include "DeviceStorage.h"
#include "PalmWrite.h"

#include "device/PalmDevice.h"

namespace storage {
using namespace frondSync;
bool matches(const PalmDb& db,const PalmDb& copy) {
    if (copy.name!=db.name || copy.Resource()!=db.Resource() || copy.type!=db.type ||
        copy.creator!=db.creator || copy.version!=db.version || db.appInfo!=copy.appInfo ||
        db.sortInfo!=copy.sortInfo || db.records.size()!=copy.records.size()) return false;
    for (size_t i=0;i<db.records.size();++i) {
        const auto& a=db.records[i];
        const auto& b=copy.records[i];
        if (a.data!=b.data) return false;
        if (db.Resource()) {
            if (a.type!=b.type || a.id!=b.id) return false;
        } else if (((a.attributes^b.attributes)&(recCategoryMask|recSecret|recDeleted)) ||
                   (a.uid && a.uid!=b.uid)) return false;
    }
    return true;
}

static Bytes exportDb(const Device& session,const QString& name) {
    Bytes bytes;
    checked(session->ExportDatabase(name.toStdString(),false,[&](const uint8_t* data,size_t size) {
        bytes.insert(bytes.end(),data,data+size);
        return true;
    }));
    return bytes;
}

Stores palm(DlpClient& dlp,const SysInfo& sys,std::vector<DbInfo> list,Alive& idle) {
    const bool large=dlp.LargeEntries();
    frondDevice::PalmOptions options;
    options.access=frondDevice::Access::readWrite;
    Device session=checked(frondDevice::BorrowPalm(dlp,options));
    idle=[session]{return session->Usable() && session->Idle(0).ok();};
    const bool modern=sys.dlpMajor>1 || sys.dlpMinor>=2;
    auto dbs=std::make_shared<std::vector<DbInfo>>(std::move(list));
    Store db;
    db.label="Internal databases";
    db.databases=true;
    db.usable=[session]{return session->Usable();};
    db.available=[session]() -> qint64 {
        for (const auto& v:checked(session->Volumes()))
            if (!v.removable && v.free) return *v.free;
        return -1;
    };
    db.list=[dbs,modern,session](QString){
        QList<Entry> entries;
        for (const auto& info:*dbs) {
            qint64 n=-1;
            if (modern) {
                auto result=session->FindDatabase(QString::fromLatin1(info.name.c_str()).toStdString());
                if (!session->Usable()) checked(result.error);
                if (result.ok() && result.value.size) n=*result.value.size;
            }
            auto text=QString::fromLatin1(FourCc(info.creator).c_str())+" / "+QString::fromLatin1(FourCc(info.type).c_str());
            text+=info.misc&128?" · Excluded":info.backedUp && info.backedUp>=info.modified?" · Backed up":" · Backup due";
            entries.append({QString::fromLatin1(info.name.c_str()),n,false,true,{},text,bool(info.attributes&dbResource)});
        }
        return entries;
    };
    db.read=[dbs,session](QString p,Sink sink){
        for (const auto& info:*dbs) if (QString::fromLatin1(info.name.c_str())==p.mid(1)) {
            require(!(info.attributes&dbCopyPrevention),"Copy protected");
            const auto bytes=exportDb(session,p.mid(1));
            sink({reinterpret_cast<const char*>(bytes.data()),qsizetype(bytes.size())});
            return;
        }
        throw std::runtime_error("Database missing");
    };
    db.install=[dbs,session,sys,large](QByteArray data){
        PalmDb db;
        std::string why;
        if (!PalmDb::Read(reinterpret_cast<const uint8_t*>(data.constData()),data.size(),db,why)) throw std::runtime_error(why);
        require(!db.name.empty() && db.name.size()<=31 && !(db.attributes&dbResetAfterInstall),"Use Apps for installs requiring a reset.");
        for (auto& e:*dbs) require(key(QString::fromLatin1(e.name.c_str()))!=key(QString::fromLatin1(db.name.c_str())),"Already installed");
        const auto problem=palmWriteProblem(db,sys.maxRecordSize,large);
        if (!problem.empty()) throw std::runtime_error(problem);
        const auto* start=reinterpret_cast<const uint8_t*>(data.constData());
        checked(session->InstallDatabase({Bytes(start,start+data.size()),frondDevice::WriteMode::create,false}));
        DbInfo installed;
        installed.name=db.name;
        installed.attributes=db.attributes;
        installed.type=db.type;
        installed.creator=db.creator;
        dbs->push_back(installed);
        PalmDb copy;
        const auto bytes=exportDb(session,QString::fromLatin1(db.name.c_str()));
        if (!PalmDb::Read(bytes,copy,why) || !matches(db,copy)) return QString("Sent, unconfirmed");
        return QString("Confirmed");
    };
    Stores out{db};
    if (!modern || (sys.romVersion && (sys.romVersion >> 24)<4)) return out;
    auto volumes=session->Volumes();
    if (volumes.error.native==dlpErrIllegalReq || volumes.error.native==dlpErrNotSupp) return out;
    for (const auto& v:checked(std::move(volumes))) {
        if (!v.removable || !v.present) continue;
        auto store=deviceStore(session,v,false);
        store.label=QString("Card %1  %2").arg(out.size()).arg(store.label);
        out.append(store);
    }
    return out;
}
}
