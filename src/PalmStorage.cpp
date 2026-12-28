#include "Storage.h"
#include <QtEndian>

namespace storage {
using namespace frondSync;
namespace {
QByteArray word(quint16 n) {
    n=qToBigEndian(n);
    return QByteArray(reinterpret_cast<char*>(&n),2);
}
QByteArray number(quint32 n) {
    n=qToBigEndian(n);
    return QByteArray(reinterpret_cast<char*>(&n),4);
}
quint32 value(const QByteArray& data,int pos=0) {
    require(data.size()>=pos+4,"Short Palm storage reply");
    return qFromBigEndian<quint32>(data.constData()+pos);
}
QByteArray pathBytes(QString path) {
    require(path.startsWith('/') && path.size()<256 && QString::fromLatin1(path.toLatin1())==path,
            "Unsupported Palm card path: "+path);
    if (path!="/") for (auto part:path.mid(1).split('/')) validName(part);
    return path.toLatin1()+'\0';
}

struct Volume {
    DlpClient& dlp;
    PacketLink& link;
    QByteArray ref;

    QByteArray call(uint8_t op,QByteArray arg,bool optional=false) const {
        std::vector<DlpArg> args,reply;
        if (!arg.isEmpty()) args.push_back({0x20,Bytes(arg.begin(),arg.end())});
        const int rc=dlp.Call(op,args,reply);
        if (optional && rc>0) return {};
        require(!rc,rc<0?QString::fromStdString(link.error):QString("Palm card request %1 failed (%2)").arg(op).arg(rc));
        if (reply.empty()) return {};
        const auto& data=reply.front().data;
        return QByteArray(reinterpret_cast<const char*>(data.data()),data.size());
    }
    void opened(QString p,int mode,std::function<void(QByteArray)> work) const {
        const auto handle=number(value(call(0x44,ref+word(mode)+pathBytes(p))));
        try { work(handle); }
        catch (...) { if (link.error.empty()) call(0x45,handle,true); throw; }
        call(0x45,handle);
    }
    QList<Entry> list(QString p) const {
        QList<Entry> out;
        opened(p.isEmpty()?"/":p,2,[&](QByteArray h){
            quint32 cursor=0;
            QSet<quint32> visited;
            while (cursor!=UINT32_MAX) {
                require(!visited.contains(cursor) && visited.size()<50000,"Invalid Palm folder cursor");
                visited.insert(cursor);
                auto b=call(0x51,h+number(cursor)+number(8192));
                require(b.size()>=8,"Incomplete Palm folder listing");
                const auto next=value(b),count=value(b,4);
                require(next!=cursor && out.size()+count<=50000,"Invalid Palm folder listing");
                cursor=next;
                int pos=8;
                for (quint32 i=0;i<count;++i) {
                    auto flags=value(b,pos);
                    if (!(flags&65535)) flags>>=16;
                    pos+=4;
                    const int end=b.indexOf('\0',pos);
                    require(end>=pos,"Incomplete Palm filename");
                    const auto n=QString::fromLatin1(b.constData()+pos,end-pos);
                    pos=(end+2)&~1;
                    if (n=="." || n=="..") continue;
                    validName(n);
                    out.append({n,-1,bool(flags&16),bool(flags&1)});
                }
            }
        });
        for (auto& e:out) if (!e.folder) opened(p+"/"+e.name,2,[&](QByteArray h){
            e.size=value(call(0x5c,h));
            auto date=call(0x4e,h+word(2),true);
            if (date.size()==4 && value(date)) e.modified=QDateTime::fromSecsSinceEpoch(qint64(value(date))-2082844800LL);
        });
        return out;
    }
    void read(QString p,Sink sink) const {
        opened(p,2,[&](QByteArray h){
            auto left=value(call(0x5c,h));
            while (left) {
                auto n=std::min(left,8192u);
                call(0x47,h+number(n));
                QByteArray chunk;
                while (n) {
                    Bytes data;
                    require(link.Receive(data,20000) && !data.empty() && data.size()<=n,"Incomplete Palm card read");
                    chunk.append(reinterpret_cast<const char*>(data.data()),qsizetype(data.size()));
                    n-=data.size();
                    left-=data.size();
                }
                // Drain the full DLP reply before offering cancellation.
                sink(chunk);
            }
        });
    }
    void create(QString p,QIODevice& src,QDateTime date,const Progress& progress) const {
        call(0x43,ref+pathBytes(p));
        opened(p,5,[&](QByteArray h){
            while (!src.atEnd()) {
                const auto chunk=src.read(8192);
                require(!chunk.isEmpty(),"Cannot read source file");
                if (progress) progress(src.pos(),src.size());
                call(0x46,h+number(chunk.size()));
                Bytes reply;
                uint16_t error;
                std::vector<DlpArg> args;
                require(link.Send(Bytes(chunk.begin(),chunk.end())) && link.Receive(reply,20000) &&
                        DlpParseResponse(reply,0x46,error,args) && !error,"Palm card write failed");
            }
            const auto seconds=date.toSecsSinceEpoch()+2082844800LL;
            if (date.isValid() && seconds>0 && seconds<=UINT32_MAX)
                call(0x4f,h+word(2)+number(seconds),true);
        });
    }
};
}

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

Stores palm(DlpClient& dlp,PacketLink& link,const SysInfo& sys,std::vector<DbInfo> list,ReadPalm read,Install install) {
    const bool modern=sys.dlpMajor>1 || sys.dlpMinor>=2;
    auto dbs=std::make_shared<std::vector<DbInfo>>(std::move(list));
    Store db;
    db.label="Internal databases";
    db.databases=true;
    db.available=[&dlp]() -> qint64 {
        DlpCardInfo c;
        if (dlp.ReadCardInfo(0,c)) return -1;
        return c.freeRam;
    };
    db.list=[dbs,modern,&dlp](QString){
        QList<Entry> entries;
        for (auto& info:*dbs) {
            DlpFindInfo size;
            qint64 n=-1;
            if (modern && !dlp.FindByName(0x40,0,info.name,size) && size.totalBytes) n=size.totalBytes;
            auto text=QString::fromLatin1(FourCc(info.creator).c_str())+" / "+QString::fromLatin1(FourCc(info.type).c_str());
            text+=info.misc&128?" · Excluded":info.backedUp && info.backedUp>=info.modified?" · Backed up":" · Backup due";
            entries.append({QString::fromLatin1(info.name.c_str()),n,false,true,{},text,bool(info.attributes&dbResource)});
        }
        return entries;
    };
    db.read=[dbs,read](QString p,Sink sink){
        for (const auto& info:*dbs) if (QString::fromLatin1(info.name.c_str())==p.mid(1)) {
            Bytes bytes;
            PalmDb data;
            std::string why;
            require(!(info.attributes&dbCopyPrevention),"Copy protected");
            if (!read(info,data,why) || !data.Write(bytes,&why)) throw std::runtime_error(why);
            sink({reinterpret_cast<const char*>(bytes.data()),qsizetype(bytes.size())});
            return;
        }
        throw std::runtime_error("Database missing");
    };
    db.install=[dbs,install,read,&dlp](QByteArray data){
        PalmDb db;
        std::string why;
        if (!PalmDb::Read(reinterpret_cast<const uint8_t*>(data.constData()),data.size(),db,why)) throw std::runtime_error(why);
        require(!db.name.empty() && db.name.size()<=31 && !(db.attributes&dbResetAfterInstall),"Use Apps for installs requiring a reset.");
        for (auto& e:*dbs) require(key(QString::fromLatin1(e.name.c_str()))!=key(QString::fromLatin1(db.name.c_str())),"Already installed");
        if (!install(db,why)) throw std::runtime_error(why);
        DlpFindInfo found;
        if (dlp.FindByName(0x40,0,db.name,found)) return QString("Sent, unconfirmed");
        dbs->push_back(found.db);
        PalmDb copy;
        if (!read(found.db,copy,why) || !matches(db,copy)) return QString("Sent, unconfirmed");
        return QString("Confirmed");
    };
    Stores out{db};
    if (!modern) return out;
    auto refs=Volume{dlp,link,{}}.call(0x55,{},true);
    if (refs.size()<2) return out;
    auto count=qFromBigEndian<quint16>(refs.constData());
    require(count<=32 && refs.size()>=2+count*2,"Invalid Palm volumes");
    for (int i=0;i<count;++i) {
        Volume v{dlp,link,refs.mid(2+2*i,2)};
        auto info=v.call(0x56,v.ref,true);
        if (info.size()<4) continue;
        Store s;
        s.locked=value(info)&2;
        s.label=QString("Card %1  %2").arg(i+1).arg(QString::fromLatin1(v.call(0x57,v.ref,true).constData()));
        s.available=[v]() -> qint64 {
            auto b=v.call(0x59,v.ref,true);
            if (b.size()<8) return -1;
            return qint64(value(b,4))-value(b);
        };
        s.validate=pathBytes;
        s.list=[v](QString p){return v.list(p);};
        s.read=[v](QString p,Sink sink){v.read(p,sink);};
        s.create=[v](QString p,QIODevice& f,QDateTime date,const Progress& progress){v.create(p,f,date,progress);};
        s.mkdir=[v](QString p){v.call(0x50,v.ref+pathBytes(p));};
        s.remove=[v](QString p){v.call(0x48,v.ref+pathBytes(p));};
        s.rename=[v](QString a,QString b){
            require(a.section('/',0,-2)==b.section('/',0,-2),"Choose the same folder");
            v.call(0x49,v.ref+word(2)+pathBytes(a)+pathBytes("/"+b.section('/',-1)).mid(1));
        };
        out.append(s);
    }
    return out;
}
}
