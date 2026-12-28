#include "LegacyImport.h"
#include "Recovery.h"
#include "PortableProfile.h"
#include "SyncFiles.h"
#include "sync/SyncStore.h"
#include "sync/PimSync.h"

#include <algorithm>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDataStream>
#include <QStringConverter>
#include <QSet>
#include <QProcess>
#ifdef Q_OS_LINUX
#include <sys/resource.h>
#include <unistd.h>
#endif
#include <QDirIterator>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtEndian>

namespace frondSyncFiles {
bool splitCsv(QStringView, QList<QStringList>&);
}
namespace legacy {
using namespace frondSync;
namespace {
void require(bool valid, QString message = "Damaged or unsupported file") {
    if (!valid) throw message;
}

QString western(QByteArray bytes) {
    static const QString special = QStringLiteral("€�‚ƒ„…†‡ˆ‰Š‹Œ�Ž��‘’“”•–—˜™š›œ�žŸ");
    auto text = QString::fromLatin1(bytes);
    for (auto& c : text)
        if (c.unicode() >= 128 && c.unicode() < 160) c = special[c.unicode() - 128];
    require(!text.contains(QChar::ReplacementCharacter) && !text.contains(QChar::Null), "Unknown encoding");
    return text;
}

using Records = std::vector<PimRecord>;

// Palm Desktop 1.0 tables use little-endian MFC strings and a typed row schema.
Records archive(const QByteArray& bytes, QString& format) {
    const auto tag = bytes.mid(2, 2);
    const QMap<QByteArray, QByteArray> schemas{
        {"PM","111561"}, {"DT","1115361615"}, {"BD","111315156616118"},
        {"BA","111555515151515155555556155551"}};
    const auto schema = schemas.value(tag);
    require(!schema.isEmpty(), "Unknown Palm Desktop version");
    format = "Palm Desktop " + QLatin1Char(tag[1]) + QLatin1Char(tag[0]) + "10, Windows-1252";
    qsizetype pos = 4;
    auto number = [&](int count = 4) {
        require(pos + count <= bytes.size());
        const auto* p = bytes.constData() + pos;
        pos += count;
        return count == 4 ? qFromLittleEndian<quint32>(p) :
               count == 2 ? quint32(qFromLittleEndian<quint16>(p)) : quint32(uchar(*p));
    };
    auto string = [&]() {
        auto n = number(1);
        if (n == 255) n = number(2);
        require(n < 65534 && pos + n <= bytes.size());
        pos += n;
        return bytes.mid(pos - n, n);
    };
    string();
    string();
    number();
    QMap<quint32, std::string> categories;
    auto count = number();
    require(count <= 256);
    while (count--) {
        const auto index = number();
        number();
        number();
        categories[index] = western(string()).toStdString();
        string();
    }
    number();
    require(number() == schema.size());
    for (int i = 0; i < 3; ++i) number();
    require(number(2) == schema.size());
    for (char type : schema) require(number(2) == unsigned(type - '0'));
    const auto entries = number();
    require(entries % schema.size() == 0 && entries / schema.size() <= 50000);
    Records out;
    for (qsizetype row = 0; row < entries / schema.size(); ++row) {
        quint32 n[30]{};
        std::string s[30];
        for (int i = 0; i < schema.size(); ++i) {
            const auto type = number();
            require(type == unsigned(schema[i] - '0'));
            if (type == 5) {
                require(number() == 0);
                s[i] = western(string()).toStdString();
            } else if (type == 8) {
                require(number(2) == 0 && number(2) == 0, "Repeating Palm Desktop events need an export");
            } else n[i] = number();
        }
        auto& r = out.emplace_back();
        r.deleted = n[1] & 4;
        r.archived = n[1] & 128;
        int privacy = 4;
        auto& f = r.fields;
        if (tag == "PM") f["text"] = s[3];
        if (tag == "BA") {
            r.kind = PimKind::contacts;
            privacy = 23;
            int i = 3;
            for (auto key : {"lastName","firstName","title","company"}) f[key] = s[i++];
            for (int j = 1; j <= 5; ++j) {
                f["phoneLabel" + std::to_string(j)] = std::to_string(n[i++]);
                f["phone" + std::to_string(j)] = s[i++];
            }
            for (auto key : {"street","city","state","postalCode","country","note"}) f[key] = s[i++];
            for (int j = 1; j <= 4; ++j) f["custom" + std::to_string(j)] = s[24+j];
            f["displayPhone"] = std::to_string(n[29]);
        }
        if (tag == "DT") {
            privacy = 7;
            r.kind = PimKind::tasks;
            f["summary"] = s[3];
            if (n[4] && n[4] != 0xffffffff && n[4] != 0x7fffffff)
                f["dueDate"] = QDateTime::fromSecsSinceEpoch(n[4]).date().toString(Qt::ISODate).toStdString();
            f["complete"] = n[5] ? "1" : "0";
            f["priority"] = std::to_string(n[6]);
            f["note"] = s[9];
        }
        if (tag == "BD") {
            privacy = 9;
            r.kind = PimKind::calendar;
            const auto start = QDateTime::fromSecsSinceEpoch(n[3]);
            const auto end = QDateTime::fromSecsSinceEpoch(n[4]);
            require(n[8] || n[4] >= n[3] || r.deleted || r.archived);
            f["date"] = start.date().toString(Qt::ISODate).toStdString();
            f["summary"] = s[5];
            f["note"] = s[7];
            if (!n[8]) {
                f["startTime"] = start.time().toString("HH:mm").toStdString();
                f["endTime"] = end.time().toString("HH:mm").toStdString();
                if (start.date() != end.date()) f["endDate"] = end.date().toString(Qt::ISODate).toStdString();
            }
            if (n[11]) {
                f["alarmAdvance"] = std::to_string(n[12]);
                f["alarmUnit"] = std::to_string(n[13]);
            }
        }
        r.secret = n[privacy];
        r.category = categories.value(n[privacy+1]);
        for (auto it = f.begin(); it != f.end();) {
            if (it->second.empty()) it = f.erase(it);
            else ++it;
        }
    }
    require(pos == bytes.size());
    return out;
}

Records interchange(QByteArray bytes, QString ext, QString& format) {
    QString text;
    if (bytes.startsWith("\xff\xfe") || bytes.startsWith("\xfe\xff")) {
        QStringDecoder decoder(QStringDecoder::Utf16, QStringConverter::Flag::Stateless);
        text = decoder(bytes);
        require(!decoder.hasError());
        format += " UTF-16";
    } else if (bytes.isValidUtf8()) {
        text = QString::fromUtf8(bytes);
        format += " UTF-8";
    } else {
        text = western(bytes);
        format += " Windows-1252";
    }
    require(!text.contains(QChar::Null));
    Records records;
    if (ext == "csv" && !text.startsWith("kind,category,private,archived,fields,extras")) {
        QList<QStringList> rows;
        require(text.count('\n') <= 50001 && text.count('\r') <= 50001);
        require(text.count(',') + text.count('\n') + text.count('\r') < 1000000);
        require(frondSyncFiles::splitCsv(text, rows) && !rows.empty());
        auto header = rows.takeFirst();
        for (auto& h : header) h = h.trimmed().toLower();
        const QMap<QString,QString> keys{{"first name","firstName"},{"last name","lastName"},
            {"company","company"},{"job title","title"},{"notes","note"},{"categories","category"},
            {"business street","street"},{"business city","city"},{"business state","state"},
            {"business postal code","postalCode"},{"business country/region","country"},{"web page","webpage"}};
        const QMap<QString,int> phones{{"e-mail address",4},{"business phone",0},{"home phone",1},{"mobile phone",7}};
        require(header.contains("first name") || header.contains("last name") || header.contains("e-mail address"),
                "Unknown CSV columns");
        require(QSet<QString>(header.begin(), header.end()).size() == header.size());
        QStringList omitted;
        for (const auto& row : rows) {
            require(row.size() == header.size());
            auto& r = records.emplace_back();
            r.kind = PimKind::contacts;
            int phone = 0;
            for (int i = 0; i < row.size(); ++i) {
                if (row[i].isEmpty()) continue;
                const auto h = header[i];
                const auto value = row[i].toStdString();
                if (h == "private") r.secret = row[i].toLower() != "false" && row[i] != "0";
                else if (h == "categories") r.category = value;
                else if (keys.contains(h)) r.fields[keys[h].toStdString()] = value;
                else if (phones.contains(h)) {
                    auto slot = std::to_string(++phone);
                    r.fields["phone"+slot] = value;
                    r.fields["phoneLabel"+slot] = std::to_string(phones[h]);
                } else if (!omitted.contains(h)) omitted << h;
            }
        }
        if (!omitted.empty()) format += " (skipped " + omitted.join(", ") + ")";
        return records;
    }
    require(text.count("\n") <= 500000);
    QTemporaryDir temp;
    require(temp.isValid());
    QFile file(temp.filePath("input." + ext));
    const auto data = text.toUtf8();
    require(file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.flush());
    file.close();
    QString error;
    for (auto kind : {PimKind::contacts,PimKind::calendar,PimKind::tasks,PimKind::memos}) {
        if (ext != "csv" && "." + ext != frondSyncFiles::extension(kind)) continue;
        if (ext == "ics" && !text.contains(kind == PimKind::tasks ? "BEGIN:VTODO" : "BEGIN:VEVENT", Qt::CaseInsensitive))
            continue;
        Records part;
        if (!frondSyncFiles::read(file.fileName(), kind, part, error)) {
            if (ext == "csv") continue;
            throw error;
        }
        records.insert(records.end(), part.begin(), part.end());
        if (ext == "csv") break;
    }
    require(!records.empty(), "No supported records");
    return records;
}

}

// readpst -r writes a contacts and a calendar file in each Outlook folder.
QList<Row> pstOutput(const QString& folder, const Row& source, qint64& budget, qsizetype remaining) {
    QList<Row> result;
    QDirIterator files(folder, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                       QDirIterator::Subdirectories);
    int entries = 0;
    while (files.hasNext()) {
        const auto info = files.nextFileInfo();
        require(++entries <= 10000 && !info.isSymLink(), "Unexpected readpst output");
        if (info.isDir()) continue;
        const auto name = info.fileName();
        if (name != "contacts" && name != "calendar") continue;
        require(info.isFile() && info.size() <= 32*1024*1024 && info.size() <= budget, "PST preview too large");
        if (!info.size()) continue;
        budget -= info.size();
        QFile file(info.absoluteFilePath());
        require(file.open(QIODevice::ReadOnly), "Cannot open readpst output");
        const auto data = file.read(info.size()+1);
        require(data.size() == info.size() && file.error() == QFile::NoError, "Incomplete readpst output");
        auto row = source;
        row.status = "Preview only: " + QDir(folder).relativeFilePath(info.filePath());
        Records records;
        try {
            QString format;
            records = interchange(data, name == "contacts" ? "vcf" : "ics", format);
        } catch (const QString& error) {
            require(result.size() < remaining, "Too many preview rows");
            row.status = "Skipped " + QDir(folder).relativeFilePath(info.filePath()) + ": " + error;
            result << row;
            continue;
        }
        for (auto& record : records) {
            require(result.size() < remaining, "Too many preview rows");
            row.preview = std::move(record);
            result << row;
        }
    }
    require(!result.isEmpty(), "No contacts or appointments found by readpst");
    return result;
}

namespace {
void readSource(Row& base, QList<Row>& rows, bool previewPst, qint64& budget) {
    QFileInfo info(base.path);
    require(!info.isSymLink(), "Skipped link");
    const auto ext = info.suffix().toLower();
    Records records;
    if (info.isDir()) {
        base.format = "Frondly portable profile";
        records = profileRecords(base.path,base.digest);
    } else {
        base.format = ext.toUpper();
        require(info.isFile(), "Unsupported file");
        if (ext == "stg")
            throw QString("Cannot read ActiveSync STG backups. Export the records from the original software.");
        if (ext == "ost")
            throw QString("Cannot read Outlook OST caches. Export contacts and appointments from Outlook.");
        if (ext == "pst") base.format = "Outlook PST";
        require(info.size() <= 32*1024*1024, "Over 32 MiB. Export smaller files first.");
        QFile file(base.path);
        require(file.open(QIODevice::ReadOnly), "Cannot read");
        const auto bytes = file.read(info.size()+1);
        require(bytes.size() == info.size() && file.error() == QFile::NoError);
        base.digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
        if (ext == "pwi" || ext == "pwd" || ext == "psw") {
            base.document = true;
            base.status = "Keep original offline";
            rows << base;
            return;
        }
        if (ext == "pc3") throw QString("J-Pilot changes need an export");
        if (bytes.startsWith("!BDN") && bytes.size() >= 12 && bytes.mid(8,2) == "SM") {
            const auto version = qFromLittleEndian<quint16>(bytes.constData()+10);
            base.format = "PST v" + QString::number(version);
            if (version == 14 || version == 15) base.format += " ANSI";
            if (version == 23 || version == 36) base.format += " Unicode";
            if (ext == "pst" && previewPst) {
                const QString tool = "/usr/bin/readpst";
                require(QFileInfo(tool).isExecutable(), "Install pst-utils for a PST preview");
                QTemporaryDir temp;
                require(temp.isValid() && QDir(temp.path()).mkdir("output"), "Cannot prepare PST preview");
                QFile copy(temp.filePath("source.pst"));
                require(copy.open(QIODevice::NewOnly | QIODevice::WriteOnly) &&
                        copy.write(bytes) == bytes.size() && copy.flush(), "Cannot copy PST");
                copy.close();
                QProcess process;
#ifdef Q_OS_LINUX
                process.setChildProcessModifier([] {
                    const rlimit memory{512*1024*1024,512*1024*1024}, file{32*1024*1024,32*1024*1024}, core{0,0};
                    if (setrlimit(RLIMIT_AS,&memory) || setrlimit(RLIMIT_FSIZE,&file) || setrlimit(RLIMIT_CORE,&core))
                        _exit(1);
                });
#endif
                process.setWorkingDirectory(temp.path());
                process.setStandardInputFile(QProcess::nullDevice());
                process.setStandardOutputFile(QProcess::nullDevice());
                process.setStandardErrorFile(QProcess::nullDevice());
                process.start(tool, {"-q","-j","0","-r","-t","ac","-cv","-o","output","source.pst"});
                require(process.waitForStarted(2000), "Cannot start readpst");
                if (!process.waitForFinished(15000)) {
                    process.kill();
                    process.waitForFinished();
                    throw QString("PST preview timed out");
                }
                require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0,
                        "readpst could not open this archive");
                rows += pstOutput(temp.filePath("output"), base, budget, 50000-rows.size());
                return;
            }
            if (ext != "pst") throw QString("Outlook archive. Export contacts and appointments from Outlook.");
            throw QString("Select the PST file directly for a Linux preview, or export from Outlook.");
        }
        if (ext == "pst" || bytes.startsWith("!BDN"))
            throw QString("Incomplete or unrecognised Outlook archive header");
        if (ext == "vcf" || ext == "ics" || ext == "csv" || ext == "txt")
            records = interchange(bytes, ext, base.format);
        else if (bytes.startsWith(QByteArray("\0\1",2)) && ext != "pdb")
            records = archive(bytes, base.format);
        else if (ext == "aba" || ext == "mpa" || ext == "tda" || ext == "dba")
            throw QString("Unrecognised Palm Desktop archive. Export as vCard, iCalendar or text.");
        else {
            PalmDb db;
            std::string error;
            require(PalmDb::Read(Bytes(bytes.begin(),bytes.end()),db,error) && !db.Resource());
            require(rows.size() + db.records.size() <= 50000,"Too many records");
            recovery::Copy copy;
            recovery::Item item;
            item.label = QString::fromLatin1(db.name.c_str());
            recovery::palmRecords(copy,item,db,true);
            require(item.unit == "Individual records", "Unsupported Palm database");
            DbInfo details;
            details.name = db.name;
            details.type = db.type;
            details.creator = db.creator;
            const auto kind = SelectPalmPimDatabases({details}).front();
            base.format = item.label + " v" + QString::number(db.version) +
                (kind.format == PalmPimFormat::garnet ? " Garnet" : " classic") + " Palm Western";
            const bool complete = std::all_of(copy.items.cbegin(),copy.items.cend(),
                                              [](const auto& item) { return item.record.has_value(); });
            if (complete && db.created && db.modified >= db.created) {
                base.series = info.absolutePath() + "/" + item.label + "/" + QString::number(db.created);
                base.modified = db.modified;
            }
            for (auto& label : copy.omissions) {
                auto row = base;
                row.status = label;
                rows << row;
            }
            for (auto it = copy.items.begin(); it != copy.items.end(); ++it) {
                auto row = base;
                row.status = it.key() + " " + it->unit;
                row.record = it->record;
                rows << row;
            }
            return;
        }
    }
    require(rows.size() + records.size() <= 50000,"Too many records");
    int index = 0;
    for (auto& record : records) {
        auto row = base;
        row.status = "#" + QString::number(++index);
        if (record.deleted || record.archived) row.status += " Deleted or archived";
        else if (record.fields.empty()) row.status += " No mapped fields";
        else {
            record.id = record.revision = 0;
            row.record = std::move(record);
        }
        rows << row;
    }
}
}

QList<Row> scan(const QStringList& paths, bool previewPst) {
    QList<Row> rows;
    QStringList pending = paths;
    QSet<QString> seen, explicitPaths;
    for (const auto& path : paths) explicitPaths.insert(QFileInfo(path).absoluteFilePath());
    QMap<QString,quint32> latest;
    qint64 budget = 128 * 1024 * 1024;
    while (!pending.empty()) {
        QFileInfo info(pending.takeFirst());
        if (info.isDir()) budget -= QFileInfo(info.filePath()+"/profile.db").size();
        else if (info.size() <= 32 * 1024 * 1024) budget -= info.size();
        if (rows.size() >= 50000 || seen.size() + pending.size() >= 10000 || budget < 0) {
            Row issue;
            issue.status = "Too much data. Choose a smaller folder.";
            return {issue};
        }
        Row base;
        base.path = info.absoluteFilePath();
        if (seen.contains(base.path)) continue;
        seen.insert(base.path);
        if (!info.isSymLink() && info.isDir() && !QFileInfo::exists(info.filePath()+"/Portable.json")) {
            const auto children = QDir(base.path).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
            for (const auto& child : children) pending << child.absoluteFilePath();
            if (!children.empty()) continue;
            base.status = "Empty or unreadable folder";
            rows << base;
            continue;
        }
        const auto before = rows.size();
        try {
            const bool pst = previewPst && explicitPaths.contains(base.path) &&
                             info.suffix().compare("pst",Qt::CaseInsensitive) == 0;
            if (pst) previewPst = false;
            readSource(base, rows, pst, budget);
            if (!base.series.isEmpty()) latest[base.series] = qMax(latest.value(base.series),base.modified);
            base.status = "No records";
        } catch (const QString& error) { base.status = error; }
          catch (const std::exception&) { base.status = "Cannot decode"; }
        if (rows.size() == before) rows << base;
    }
    QSet<QByteArray> unique;
    for (auto& row : rows) {
        if (!row.record && !row.document) continue;
        const QFileInfo info(row.path);
        if (info.suffix().compare("txt",Qt::CaseInsensitive) == 0 && !explicitPaths.contains(row.path)) {
            row.status += " (check text before importing)";
            continue;
        }
        if (info.suffix().compare("pdb",Qt::CaseInsensitive) == 0 &&
            QFileInfo(info.absolutePath()+"/"+info.completeBaseName()+".pc3").size() > 0) {
            row.status += " (J-Pilot changes missing)";
            continue;
        }
        if (row.modified < latest.value(row.series)) {
            row.status += " (older copy)";
            continue;
        }
        QByteArray key = row.digest;
        if (row.record) {
            const auto& r = *row.record;
            QDataStream stream(&key, QIODevice::WriteOnly | QIODevice::Truncate);
            stream << int(r.kind) << r.secret << QByteArray::fromStdString(r.category) << quint64(r.fields.size());
            for (const auto& [k,v] : r.fields) stream << QByteArray::fromStdString(k) << QByteArray::fromStdString(v);
            for (const auto& [k,v] : r.extras)
                stream << QByteArray::fromStdString(k) << QByteArray(reinterpret_cast<const char*>(v.data()),v.size());
            key = QCryptographicHash::hash(key,QCryptographicHash::Sha256);
        }
        if (unique.contains(key)) row.status += " (duplicate)";
        else row.selected = true;
        unique.insert(key);
    }
    return rows;
}
}
