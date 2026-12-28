#include "LegacyImport.h"
#include "PortableProfile.h"
#include "SyncFiles.h"
#include "sync/SyncStore.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonArray>

#define CHECK(x) do { if (!(x)) { qCritical("%d %s",__LINE__,#x); return 1; } } while(false)

using namespace frondSync;

int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    QTemporaryDir input,root,output;
    CHECK(input.isValid() && root.isValid() && output.isValid());
    auto put = [&](QString path,QByteArray bytes) {
        QFile file(input.filePath(path));
        return QDir().mkpath(QFileInfo(file).absolutePath()) && file.open(QIODevice::WriteOnly) &&
               file.write(bytes) == bytes.size();
    };
    auto palm = [&](QString path, std::string text, unsigned modified) {
        PalmDb db;
        db.name = "MemoDB";
        db.creator = FourCc("memo");
        db.type = FourCc("DATA");
        db.created = 30;
        db.modified = modified;
        PimRecord r;
        r.fields["text"] = text;
        std::string error;
        PalmRecord entry;
        entry.uid = 1;
        if (!EncodePalmPim(r,PalmPimFormat::classic,entry.data,error)) return false;
        db.records.push_back(entry);
        entry.uid = 2;
        entry.attributes = recDeleted;
        db.records.push_back(entry);
        Bytes bytes;
        return db.Write(bytes) && put(path,QByteArray(reinterpret_cast<const char*>(bytes.data()),bytes.size()));
    };
    CHECK(palm("Alice/Backup/MemoDB.pdb","Bread",50));
    CHECK(palm("Alice/Backup/old.pdb","Old",40));
    CHECK(palm("Bob/.jpilot/MemoDB.pdb","Milk",40));
    CHECK(put("Bob/contacts.csv","First Name,Last Name,E-mail Address\r\nAndr\xe9,Test,a@example.org\r\n"));
    CHECK(put("Alice/test.vcf","BEGIN:VCARD\r\nVERSION:3.0\r\nN:Test;André;;;\r\nEMAIL:a@example.org\r\nEND:VCARD\r\n"));
    CHECK(put("Alice/calendar.ics","BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nDTSTART:20261226T100000\r\nDTEND:20261226T110000\r\nSUMMARY:Walk\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n"));
    CHECK(put("Alice/bad.pdb","broken"));
    CHECK(put("Bob/doc.pwi","original"));
    CHECK(put("Bob/data.stg","unverified"));
    CHECK(put("Bob/data.pst",QByteArray("!BDN0000SM\x17\0",12)));
    QByteArray archive;
    QDataStream s(&archive,QIODevice::WriteOnly);
    s.setByteOrder(QDataStream::LittleEndian);
    s.writeRawData("\0\1PM\0\0",6);
    s << 1 << 0 << 0 << 6 << 0 << 1 << 2 << quint16(6);
    for (int type : {1,1,1,5,6,1}) s << quint16(type);
    s << 6 << 1 << 1 << 1 << 0 << 1 << 0 << 5 << 0 << quint8(5);
    s.writeRawData("Bread",5);
    s << 6 << 0 << 1 << 0;
    CHECK(put("Alice/MemoPad.mpa",archive));
    auto rows = legacy::scan({input.path(),input.path()});
    int selected = 0, deleted = 0, duplicates = 0;
    for (const auto& row : rows) {
        selected += row.selected;
        deleted += row.status.contains("Deleted");
        duplicates += row.status.contains("duplicate");
        qInfo() << row.format << row.status << row.selected;
    }
    CHECK(rows.size() == 14 && selected == 5 && deleted == 3 && duplicates == 2);
    qint64 id{};
    CHECK(legacy::save(root.path(),"New",rows,id).isEmpty() && portable::paused(root.path(),id));
    CHECK(!legacy::save(root.path(),"New",rows,id).isEmpty());
    SyncLibrary library;
    std::string error;
    CHECK(library.Open(root.path().toStdString(),error));
    CHECK(library.Profiles().size() == 1);
    const auto path = library.ProfilePath(*library.FindProfile(id));
    QFile report(QString::fromStdString(path)+"/DesktopImport.json");
    CHECK(report.open(QIODevice::ReadOnly) && QJsonDocument::fromJson(report.readAll()).array().size() == rows.size());
    report.close();
    {
        SyncProfile p;
        CHECK(p.Open(path,error));
        const auto records = p.PimRecords(PimKind::memos);
        CHECK(records.size() == 2 && p.PimRecords(PimKind::contacts).size() == 1);
        QString problem;
        CHECK(frondSyncFiles::write(output.filePath("memo.csv"),PimKind::memos,records,problem));
    }
    QString bundle;
    CHECK(portable::exportProfile(root.path(),id,output.path(),false,bundle).isEmpty());
    auto merged = legacy::scan({bundle,input.path(),output.filePath("memo.csv")});
    selected = 0;
    for (const auto& row : merged) selected += row.selected;
    CHECK(selected == 5 && merged.size() == 20);
    CHECK(library.DeleteProfile(id,error) && library.Profiles().empty());
    CHECK(put("Bob/.jpilot/MemoDB.pc3","changes"));
    CHECK(put("Bob/log.txt","private"));
    for (const auto& row : legacy::scan({input.filePath("Bob")}))
        if (row.path.endsWith(".pdb") || row.path.endsWith(".txt")) CHECK(!row.selected);
    CHECK(legacy::scan({input.filePath("Bob/log.txt")}).first().selected);
    for (auto tag : {QByteArray("BA"),QByteArray("BD"),QByteArray("DT")}) {
        const QByteArray schema = tag == "BA" ? "111555515151515155555556155551" :
                                  tag == "BD" ? "111315156616118" : "1115361615";
        QByteArray table;
        QDataStream out(&table,QIODevice::WriteOnly);
        out.setByteOrder(QDataStream::LittleEndian);
        out.writeRawData("\0\1",2);
        out.writeRawData(tag.data(),2);
        out << quint16(0) << 1 << 0 << 0 << int(schema.size()) << 0 << 1 << 2 << quint16(schema.size());
        for (auto kind : schema) out << quint16(kind-'0');
        out << int(schema.size());
        for (int i = 0; i < schema.size(); ++i) {
            out << int(schema[i]-'0');
            if (schema[i] == '5') {
                out << 0 << quint8(4);
                out.writeRawData("Test",4);
            } else if (tag == "BD" && (i == 3 || i == 4)) out << (1700000000 + i*3600);
            else out << int(i == (tag == "BA" ? 23 : tag == "BD" ? 9 : 7));
        }
        CHECK(put("table.dat",table));
        const auto sample = legacy::scan({input.filePath("table.dat")});
        CHECK(sample.size() == 1 && sample.first().record && sample.first().record->secret);
        const auto& fields = sample.first().record->fields;
        CHECK(fields.at(tag == "BA" ? "lastName" : "summary") == "Test");
        if (tag == "BD") CHECK(fields.at("startTime") != fields.at("endTime"));
        CHECK(put("table.dat",table.chopped(1)));
        CHECK(!legacy::scan({input.filePath("table.dat")}).first().record);
    }
    CHECK(legacy::scan({input.filePath("Bob/data.pst")}).first().format == "PST v23 Unicode");
    CHECK(put("cache.OST",QByteArray("!BDN0000SM\x17\0",12)));
    CHECK(put("broken.PST","!BDN"));
    CHECK(put("unknown.dba","bad"));
    const auto skipped = legacy::scan({input.filePath("Bob/data.stg"),input.filePath("cache.OST"),
                                       input.filePath("broken.PST"),input.filePath("unknown.dba")});
    CHECK(skipped.size() == 4 && skipped[0].status.contains("ActiveSync") &&
          skipped[1].status.contains("OST") && skipped[2].status.contains("header") &&
          skipped[3].status.contains("Palm Desktop"));
    for (const auto& row : skipped) CHECK(!row.record && !row.selected && !row.preview && !row.document);
    const auto pst = legacy::scan({input.filePath("Bob/data.pst")}, true);
    CHECK(pst.size() == 1 && !pst.first().selected && !pst.first().preview && !pst.first().record);
    CHECK(QFile::copy(input.filePath("Alice/test.vcf"),output.filePath("contacts")));
    CHECK(QFile::copy(input.filePath("Alice/calendar.ics"),output.filePath("calendar")));
    qint64 budget = 10000;
    const auto view = legacy::pstOutput(output.path(), pst.first(), budget, 2);
    CHECK(view.size() == 2 && budget < 10000);
    CHECK(view.at(0).preview && view.at(1).preview && view.at(0).preview->kind != view.at(1).preview->kind);
    for (const auto& row : view) CHECK(!row.record && !row.selected && row.path == pst.first().path && row.format == pst.first().format);
    bool refused = false;
    try { legacy::pstOutput(output.path(), pst.first(), budget, 1); }
    catch (const QString&) { refused = true; }
    CHECK(refused);
    CHECK(put("Bob/doc.pwi","changed"));
    CHECK(!legacy::save(root.path(),"Retry",rows,id).isEmpty() && library.Profiles().empty());
}
