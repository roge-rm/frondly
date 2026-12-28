#include "NotePreview.h"
#include "PalmExtras.h"
#include "sync/PwiNote.h"
#include <QPainter>
#include <QDir>
#include <QTemporaryDir>
#include <QtEndian>

namespace notes {
namespace {
struct Invalid {};
void check(bool ok) { if (!ok) throw Invalid{}; }
int word(QByteArrayView d, int i) {
    check(i >= 0 && i + 2 <= d.size());
    return qFromLittleEndian<quint16>(d.data()+i);
}
int size32(QByteArrayView d, int i) {
    int high = word(d,i+2);
    check(high < 32768);
    return word(d,i) + (high << 16);
}
int byte(QByteArrayView d, int i) { return quint8(d[i]); }

// h4350 strokes start with a point and pack signed five-bit deltas low bit first.
QPolygon stroke(QByteArrayView d, int& pos, QPoint origin, int& budget) {
    check(pos + 4 <= d.size());
    bool wide = word(d,pos) == 0x40f0;
    int count = wide ? word(d,pos+4) : byte(d,pos);
    int length = wide ? word(d,pos+2) : byte(d,pos+1);
    int header = wide ? 10 : 4;
    check(count && (budget -= count) >= 0 && length == header + (count-1)*11/8+1 && pos+length <= d.size());
    QPoint point = origin + (wide ? QPoint(word(d,pos+6), qint16(word(d,pos+8)))
                                  : QPoint(byte(d,pos+2), qint8(d[pos+3])));
    QPolygon line;
    line << point;
    for (int i=0; i<count-1; ++i) {
        int pair = word(d,pos+header+i*10/8) >> (i*10%8);
        auto delta = [](int v) { int n = ((v+16)&31)-16; check(n != -16); return n; };
        point += QPoint(delta(pair),delta(pair>>5));
        line << point;
    }
    pos += length;
    return line;
}
}

bool outsideBackup(const QString& path) {
    auto parent = QFileInfo(path).dir().canonicalPath();
    if (parent.isEmpty()) return false;
    QDir dir(parent);
    do {
        if (dir.exists("Inventory.json")) return false;
        if (dir.isRoot()) return true;
    } while (dir.cdUp());
    return false;
}

Export exportFolder(const QString& parent, const QString& name, const QByteArray& original, const Preview& note) {
    const auto path = QDir(parent).canonicalPath();
    if (parent.isEmpty() || path.isEmpty() || !outsideBackup(QDir(path).filePath("Note-XXXXXX"))) return {};
    QTemporaryDir folder(QDir(path).filePath("Note-XXXXXX"));
    if (!folder.isValid()) return {};
    auto write = [&](const QString& file, const QByteArray& data) {
        QFile out(folder.filePath(file));
        return out.open(QIODevice::WriteOnly | QIODevice::NewOnly)
            && out.write(data)==data.size() && out.flush();
    };
    auto suffix = QFileInfo(name).suffix().toLower();
    if (suffix!="pwi" && suffix!="pdb" && suffix!="wav") suffix="bin";
    if (!write("Original."+suffix,original)) return {};
    if (!note.text.isEmpty() && !write("Text.txt",note.text.toUtf8())) return {};
    Export result{folder.path()};
    // Bound the total rendering work for notes with many large drawings.
    qint64 pixels = 64 * 1024 * 1024;
    int index = 0;
    for (const auto& part : note.parts) {
        const auto stem = QString("Part-%1").arg(++index,3,10,QChar('0'));
        if (!part.wave.isEmpty()) {
            if (part.wave==original) continue;
            if (!audio(part.wave).rate) { ++result.skipped; continue; }
            if (!write(stem+".wav",part.wave)) return {};
        } else {
            if (pixels<=0) { ++result.skipped; continue; }
            const auto image = part.image();
            pixels -= qint64(image.width())*image.height();
            if (image.isNull() || pixels<0) { ++result.skipped; continue; }
            QFile out(folder.filePath(stem+".png"));
            if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly) || !image.save(&out,"PNG") || !out.flush()) return {};
        }
    }
    folder.setAutoRemove(false);
    return result;
}

QImage Part::image() const {
    QRect bounds;
    for (const auto& line : strokes) bounds |= line.boundingRect();
    if (bounds.isEmpty() || bounds.width()>4088 || bounds.height()>4088) return {};
    QImage out(bounds.size()+QSize(8,8), QImage::Format_RGB32);
    if (out.isNull()) return {};
    out.fill(Qt::white);
    QPainter painter(&out);
    painter.setRenderHint(QPainter::Antialiasing);
    // Pocket Notes measures height upwards from the bottom of the drawing.
    painter.translate(4.5-bounds.left(),4.5+bounds.bottom());
    painter.scale(1,-1);
    painter.setPen(QPen(Qt::black,2,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    for (const auto& line : strokes) {
        painter.drawPoint(line.first());
        painter.drawPolyline(line);
    }
    return out;
}

qint64 Audio::milliseconds() const {
    return rate ? samples.size()*8000LL/(rate*channels*bits) : 0;
}
Audio audio(QByteArrayView d) try {
    check(d.size()>=12 && d.first(4)=="RIFF" && d.sliced(8,4)=="WAVE" && size32(d,4)==d.size()-8);
    Audio a;
    for (qsizetype i=12; i<d.size();) {
        check(d.size()-i>=8);
        auto tag=d.sliced(i,4);
        int n=size32(d,i+4);
        i+=8;
        check(n<=d.size()-i && n+(n&1LL)<=d.size()-i);
        if (tag=="fmt ") {
            if (word(d,i)==17) {
                const auto pcm = palmExtras::decodeImaWave(d);
                return pcm.isEmpty() ? Audio{} : audio(pcm);
            }
            check(!a.rate && n>=16 && word(d,i)==1);
            a.channels=word(d,i+2);
            a.rate=size32(d,i+4);
            a.bits=word(d,i+14);
            check(a.rate>=4000 && a.rate<=192000 && (a.channels==1 || a.channels==2) &&
                  (a.bits==8 || a.bits==16) && word(d,i+12)==a.bits*a.channels/8 &&
                  size32(d,i+8)==a.rate*a.channels*a.bits/8);
        } else if (tag=="data") {
            check(a.rate && n && a.samples.isEmpty() && n%(a.channels*a.bits/8)==0);
            a.samples=d.sliced(i,n).toByteArray();
        }
        i+=n+(n&1);
    }
    check(!a.samples.isEmpty());
    return a;
} catch (Invalid&) { return {}; }

Preview read(const QByteArray& data) {
    Preview out;
    try {
        check(data.size()<=16*1024*1024);
        QByteArrayView d(data);
        if (d.startsWith("RIFF")) {
            out.parts.append(Part{0,0,{},data});
            out.incomplete=!audio(data).rate;
            return out;
        }
        check(d.startsWith("{\\pwi") && d.size()>=326);
        int count=word(d,302), pos=326+8*count, budget=250000;
        check(count && pos<=d.size());
        auto block = [&](int type, int id) {
            check(word(d,pos)==type && word(d,pos+2)==id);
            int n=word(d,pos+4);
            pos+=6;
            int length=type==0x55 ? n : n*4;
            check(length && pos+((length+3)&~3)<=d.size());
            auto bytes=d.sliced(pos,length);
            pos+=(length+3)&~3;
            return bytes;
        };
        auto add = [&](Part part) {
            check(out.parts.size()<512);
            out.parts.append(std::move(part));
        };
        for (int i=0; i<count; ++i) {
            int id=word(d,330+i*8);
            if (!id) continue;
            block(0x41,id);
            block(0x42,word(d,pos+2));
            while (word(d,pos)==0x43 || word(d,pos)==0x54) {
                int type=word(d,pos), key=word(d,pos+2);
                auto body=block(type,key);
                Part part{i+1,key,{},{}};
                if (type==0x43) {
                    try {
                        int start=10, lines=word(body,6);
                        check(lines && word(body,2)==64 && word(body,8)<=body.size()-10);
                        for (int j=0;j<lines;++j) part.strokes << stroke(body,start,{},budget);
                        check(start-10<=word(body,8));
                        QRect bounds;
                        for (const auto& line : part.strokes) bounds |= line.boundingRect();
                        check(bounds.left()==0 && bounds.right()==word(body,4));
                    } catch (Invalid&) { out.incomplete=true; continue; }
                } else {
                    int left=size32(body,8);
                    check(left>0);
                    while (left) {
                        auto chunk=block(0x55,0);
                        check(chunk.size()<=left);
                        part.wave.append(chunk);
                        left-=chunk.size();
                    }
                    if (!audio(part.wave).rate) out.incomplete=true;
                }
                add(std::move(part));
            }
        }
        auto end=block(0x82,9);
        // Check the paragraph stream separately. Draw mode can append a page after it.
        auto typed=frondSync::ReadTypedPwiNote({data.begin(),data.begin()+pos});
        if (typed) out.text=QString::fromStdString(typed->text);
        if (!typed || !typed->plain) out.incomplete=true;
        if (d.size()-pos>3) {
            int id=word(end,12);
            auto page=block(0x83,id);
            int lines=word(page,2);
            check(word(page,0)==0x83 && lines && page.size()>=28+lines*2);
            Part part{0,id,{},{}};
            for (int j=0;j<lines;++j) {
                auto item=block(0x67,word(page,28+j*2));
                check(word(item,0)==0x67 && word(item,10)==id);
                int start=40;
                // Each page stroke has its own block. Skip an unknown jump without joining its neighbours.
                try {
                    part.strokes << stroke(item,start,QPoint(word(item,12),word(item,14)),budget);
                } catch (Invalid&) { out.incomplete=true; }
            }
            if (!part.strokes.isEmpty()) add(std::move(part));
            check(d.size()-pos<=3);
        }
    } catch (Invalid&) { out.incomplete=true; }
    return out;
}
}
