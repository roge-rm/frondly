#include "PalmExtras.h"
#include "NotePreview.h"
#include "sync/PwiNote.h"
#include <QBuffer>
#include <QtEndian>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#define CHECK(c) do { if (!(c)) { qCritical() << #c << __LINE__; return 1; } } while (0)

int main(int argc, char** argv) {
    frondSync::PalmDb db;
    frondSync::PalmRecord r;
    r.uid = 45;
    r.data = {0xf5,0x9a,1,2,3,0,'4','2',0,'=','A',0,'A',',','B',0,0,'"',0};
    db.records.push_back(r);
    r.attributes = frondSync::recSecret;
    db.records.push_back(r);
    r.attributes = 0;
    r.data.pop_back();
    db.records.push_back(r);
    const auto sheet = palmExtras::expenses(db);
    CHECK(sheet.skipped==2 && sheet.rows.size()==2);
    CHECK(sheet.csv().contains("2026-12-26") && sheet.csv().contains("\"'=A\",\"A,B\""));
    frondSync::Bytes pad(28,0);
    pad.insert(pad.end(), {0,3,'A',0,0,0,0,28,0,0,0,16,0,0,0,2,0,0,0,0,0,0,0,1,0,0,0,4,2,128,2,0});
    QString title;
    const auto sketch = palmExtras::drawing(pad,title);
    CHECK(title=="A" && sketch.size()==QSize(16,2) && sketch.pixelColor(0,0)==Qt::black && sketch.pixelColor(0,1)==Qt::white);
    pad.pop_back();
    CHECK(palmExtras::drawing(pad,title).isNull());
    frondSync::PalmDb voice;
    voice.creator = frondSync::FourCc("Vpad");
    voice.type = frondSync::FourCc("strm");
    frondSync::PalmRecord sound;
    auto stream = QByteArray::fromHex(
        "524946463e01000057415645666d74201400000011000100401f0000d70f0000000104000200f901"
        "6661637404000000f90100004a554e4b0100000000006461746100010000");
    stream.append(256,0);
    stream[74] = char(0x87);
    for (auto chunk : {stream.left(24),stream.mid(24)}) {
        sound.data = {'D','B','L','K',0,0,1,0};
        qToBigEndian<quint32>(chunk.size(),sound.data.data()+4);
        sound.data.insert(sound.data.end(),chunk.begin(),chunk.end());
        sound.data.resize(320);
        voice.records.push_back(sound);
    }
    const auto pcm = notes::audio(palmExtras::voice(voice));
    CHECK(notes::audio(stream).samples==pcm.samples);
    CHECK(!notes::audio(stream.chopped(1)).rate);
    CHECK(pcm.milliseconds()==63 && pcm.samples.size()==1010);
    CHECK(pcm.samples.left(6).toHex()=="00000d000b00");
    voice.records[1].data[56]=89;
    CHECK(palmExtras::voice(voice).isEmpty());
    voice.records[1].data[56]=0;
    voice.records[1].data[8]=0;
    CHECK(palmExtras::voice(voice).isEmpty());
    voice.records[1].data[8]=0x40;
    voice.records[0].data[0]='X';
    CHECK(palmExtras::voice(voice).isEmpty());
    voice.records[0].data[0]='D';
    voice.records[1].data.resize(309);
    CHECK(palmExtras::voice(voice).isEmpty());
    QTemporaryDir temp;
    CHECK(temp.isValid());
    QDir root(temp.path());
    CHECK(root.mkpath("dated/sub"));
    QFile marker(root.filePath("dated/Inventory.json"));
    CHECK(marker.open(QIODevice::WriteOnly));
    marker.close();
    CHECK(!notes::outsideBackup(root.filePath("dated/sub/image.png")));
    CHECK(notes::outsideBackup(root.filePath("image.png")));
#ifdef Q_OS_UNIX
    CHECK(QFile::link(root.filePath("dated"),root.filePath("alias")));
    CHECK(!notes::outsideBackup(root.filePath("alias/image.png")));
#endif
    CHECK(notes::read({}).incomplete);
    CHECK(notes::read(QByteArray(16*1024*1024+1,0)).incomplete);
    const auto typed = frondSync::WritePwiNote("Test");
    CHECK(typed);
    QByteArray plain(reinterpret_cast<const char*>(typed->data()),typed->size());
    CHECK(notes::read(plain).text=="Test" && !notes::read(plain).incomplete);
    // A page with one short pen stroke, starting at (8,5).
    auto page = plain.left(plain.lastIndexOf(QByteArray::fromHex("820009000300")));
    page += QByteArray::fromHex("820009000400820001000000000000000000dd000000");
    page += QByteArray::fromHex("8300dd00080083000100") + QByteArray(24,0) + QByteArray::fromHex("df000000");
    page += QByteArray::fromHex("6700df000c0067000100040000000000dd000800050003000300")
        + QByteArray(20,0) + QByteArray::fromHex("0206000063000000");
    const auto original = page;
    auto parsed = notes::read(page);
    CHECK(parsed.parts.size()==1 && parsed.parts.first().strokes.first().last()==QPoint(11,8));
    QBuffer png;
    CHECK(png.open(QIODevice::WriteOnly) && parsed.parts.first().image().save(&png,"PNG"));
    CHECK(QImage::fromData(png.data()).size()==QSize(12,12));
    const auto diagonal = QImage::fromData(png.data());
    CHECK(diagonal.pixelColor(4,7).red()<128 && diagonal.pixelColor(4,4)==Qt::white);
    CHECK(original==page);
    for (int i=0;i<page.size();++i) CHECK(notes::read(page.left(i)).parts.isEmpty());
    auto jumped = page;
    const int pageAt = jumped.lastIndexOf(QByteArray::fromHex("8300dd000800"));
    CHECK(pageAt>0);
    jumped[pageAt+8] = 2;
    jumped[pageAt+36] = char(0xe0);
    auto second = page.right(54);
    second[2] = char(0xe0);
    jumped[jumped.size()-4] = 0x10;
    jumped += second;
    const auto partial=notes::read(jumped);
    CHECK(partial.incomplete && partial.parts.size()==1 && partial.parts.first().strokes==parsed.parts.first().strokes);
    auto wave = QByteArray::fromHex("52494646641f000057415645666d74201000000001000100401f0000401f00000100080064617461401f0000")
        + QByteArray(8000,char(128));
    CHECK(notes::audio(wave).milliseconds()==1000);
    CHECK(!notes::audio(wave.chopped(1)).rate);
    auto mixed = plain.left(plain.lastIndexOf(QByteArray::fromHex("820009000300")));
    mixed += QByteArray::fromHex("54007a00030000000000000000006c1f0000550000001000") + wave.left(16)
        + QByteArray::fromHex("550000005c1f") + wave.mid(16) + QByteArray::fromHex("820009000300820000000000000000000000");
    auto recording = notes::read(mixed);
    CHECK(recording.incomplete && recording.parts.size()==1 && recording.parts.first().wave==wave);
    CHECK(notes::read(mixed.chopped(30)).parts.isEmpty());

    auto bundle = recording;
    bundle.text = QString::fromUtf8("Café");
    bundle.parts += parsed.parts;
    bundle.parts.append(notes::Part{});
    CHECK(notes::exportFolder(root.filePath("dated/sub"),"file.pwi",mixed,bundle).folder.isEmpty());
    auto saved = notes::exportFolder(root.path(),"../../file.PWI",mixed,bundle);
    CHECK(!saved.folder.isEmpty() && saved.skipped==1);
    auto readFile = [&](QString name) {
        QFile file(QDir(saved.folder).filePath(name));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    };
    CHECK(readFile("Original.pwi")==mixed && readFile("Text.txt")==bundle.text.toUtf8());
    CHECK(readFile("Part-001.wav")==wave);
    CHECK(QImage::fromData(readFile("Part-002.png"))==diagonal);
    auto again = notes::exportFolder(root.path(),"file.PWI",mixed,recording);
    CHECK(!again.folder.isEmpty() && again.folder!=saved.folder);
    CHECK(readFile("Original.pwi")==mixed);

    // Optional private h4350 examples in the order listed in the handoff.
    if (argc==2 && QDir(argv[1]).exists()) {
        QDir samples(argv[1]);
        for (const auto& name : {"np.pdb","ex.pdb","voice.pdb"}) {
            QFile file(samples.filePath(name));
            CHECK(file.open(QIODevice::ReadOnly));
            const auto data = file.readAll();
            frondSync::PalmDb sample;
            std::string error;
            CHECK(frondSync::PalmDb::Read(reinterpret_cast<const uint8_t*>(data.data()),data.size(),sample,error));
            if (sample.name=="npadDB") {
                CHECK(sample.records.size()==2);
                QString label;
                const auto note = palmExtras::drawing(sample.records.back().data,label);
                CHECK(note.size()==QSize(304,50));
                CHECK(note.pixelColor(50,47)!=note.pixelColor(0,0));
            } else if (sample.name=="ExpenseDB") {
                const auto report = palmExtras::expenses(sample);
                CHECK(report.skipped==0 && report.rows.size()==2);
                CHECK(report.rows.last()[0]=="2026-12-26" && report.rows.last()[2]=="2");
            } else {
                const auto tone = notes::audio(palmExtras::voice(sample));
                CHECK(tone.rate==8000 && tone.milliseconds()>0);
                QFile reference(samples.filePath("memo.s16"));
                CHECK(reference.open(QIODevice::ReadOnly));
                CHECK(tone.samples==reference.readAll());
                saved = notes::exportFolder(root.path(),name,data,notes::read(palmExtras::voice(sample)));
                CHECK(!saved.folder.isEmpty() && readFile("Original.pdb")==data);
                CHECK(readFile("Part-001.wav")==palmExtras::voice(sample));
            }
        }
        return 0;
    }
    for (int i=1;i<argc;++i) {
        QFile file(argv[i]);
        CHECK(file.open(QIODevice::ReadOnly));
        const auto bytes=file.readAll();
        auto p=notes::read(bytes);
        if (i==1) CHECK(p.text.size()==48 && p.parts.isEmpty());
        if (i==2) {
            CHECK(p.text.size()==12 && p.parts.size()==5);
            const int counts[]={6,9,2,2,10};
            for (int n=0;n<5;++n) {
                CHECK(p.parts[n].strokes.size()==counts[n]);
                const auto image=p.parts[n].image();
                CHECK(!image.isNull());
                if (qEnvironmentVariableIsSet("FRONDLY_NOTE_IMAGES"))
                    CHECK(image.save(QDir(qEnvironmentVariable("FRONDLY_NOTE_IMAGES")).filePath(QString::number(n+1)+".png")));
            }
            CHECK(p.parts.last().image().size()==QSize(426,238));
            saved = notes::exportFolder(root.path(),file.fileName(),bytes,p);
            CHECK(!saved.folder.isEmpty() && readFile("Original.pwi")==bytes);
            CHECK(QImage::fromData(readFile("Part-005.png")).size()==QSize(426,238));
        }
        if (i==3) CHECK(notes::audio(bytes).milliseconds()==3376);
        CHECK(file.seek(0) && file.readAll()==bytes);
    }
}
