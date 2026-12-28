#include "PalmExtras.h"
#include "sync/PimRecord.h"
#include <QDate>
#include <algorithm>
#include <QtEndian>

namespace palmExtras {
using namespace frondSync;
namespace {
QString text(const Bytes& bytes, size_t start, size_t end) {
    return QString::fromStdString(PalmPimText(Bytes(bytes.begin()+start, bytes.begin()+end)));
}
}

Expenses expenses(const PalmDb& db) {
    Expenses result;
    result.rows.append({"Date", "Category", "Type ID", "Payment ID", "Currency ID", "Amount",
                        "Vendor", "City", "Attendees", "Note", "Record ID"});
    for (const auto& record : db.records) {
        if (record.attributes & recDeleted) continue;
        const auto& b = record.data;
        if (b.size()<11 || (record.attributes & recSecret)) { ++result.skipped; continue; }
        const int packed = qFromBigEndian<quint16>(b.data());
        const QDate date(1904+(packed>>9), (packed>>5)&15, packed&31);
        const int category = record.attributes & recCategoryMask;
        const size_t offset = 2+16*category;
        QString label = QString::number(category);
        if (db.appInfo.size()>=offset+16) {
            size_t end = offset;
            while (end<offset+16 && db.appInfo[end]) ++end;
            if (end>offset) label = text(db.appInfo,offset,end);
        }
        QStringList row{date.toString(Qt::ISODate), label, QString::number(b[2]), QString::number(b[3]), QString::number(b[4])};
        size_t pos = 6;
        for (int i=0; i<5; ++i) {
            const auto start = pos;
            while (pos<b.size() && b[pos]) ++pos;
            if (pos==b.size()) break;
            row.append(text(b,start,pos));
            ++pos;
        }
        if (!date.isValid() || row.size()!=10 || pos!=b.size()) { ++result.skipped; continue; }
        row.append(QString::number(record.uid));
        result.rows.append(row);
    }
    return result;
}

QByteArray Expenses::csv() const {
    QByteArray out;
    for (auto row : rows) {
        for (auto& field : row) {
            const auto value = field.trimmed();
            if (!value.isEmpty() && QString("=+-@").contains(value.front())) field.prepend('\'');
            field = '"' + field.replace('"',"\"\"") + '"';
        }
        out += row.join(',').toUtf8() + "\r\n";
    }
    return out;
}

QImage drawing(const Bytes& b, QString& title) {
    if (b.size()<30) return {};
    const auto flags = qFromBigEndian<quint16>(b.data()+28);
    if (!(flags&1) || (flags & ~7)) return {};
    size_t pos = (flags&4) ? 44 : 30;
    if (flags&2) {
        const auto start = pos;
        while (pos<b.size() && b[pos]) ++pos;
        if (pos>=b.size()) return {};
        title = text(b,start,pos);
        pos = (pos+2)&~size_t(1);
    }
    if (pos+24>b.size()) return {};
    auto field = [&](int index) { return qFromBigEndian<quint32>(b.data()+pos+4*index); };
    const auto width = field(1), height = field(2), type = field(4), length = field(5);
    pos += 24;
    if (!width || !height || width>1024 || height>1024 || !length || length>b.size()-pos) return {};
    const auto* data = b.data()+pos;
    if (type==2) {
        if (length<24 || qFromBigEndian<quint32>(data+16)>1024 || qFromBigEndian<quint32>(data+20)>1024) return {};
        return QImage::fromData(data,length,"PNG");
    }
    // Each row is padded to a whole 16-bit word.
    const int stride = ((width+15)/16)*2;
    const int size = stride*height;
    QByteArray bitmap;
    if (type==0 && length==unsigned(size)) bitmap = QByteArray(reinterpret_cast<const char*>(data),size);
    else if (type==1 && length%2==0) {
        for (unsigned i=0; i<length; i+=2) {
            if (!data[i] || bitmap.size()+data[i]>size) return {};
            bitmap.append(data[i],char(data[i+1]));
        }
    }
    if (bitmap.size()!=size) return {};
    QImage image(width,height,QImage::Format_Grayscale8);
    if (image.isNull()) return {};
    for (unsigned y=0; y<height; ++y)
        for (unsigned x=0; x<width; ++x)
            image.scanLine(y)[x] = bitmap.at(y*stride+x/8)&(128>>(x%8)) ? 0 : 255;
    return image;
}
}

QByteArray palmExtras::voice(const frondSync::PalmDb& db) {
    if (db.Resource() || db.creator!=frondSync::FourCc("Vpad") || db.type!=frondSync::FourCc("strm")) return {};
    // File streams may pad the last record. Only the DBLK byte count belongs to the WAV.
    QByteArray stream;
    for (const auto& record : db.records) {
        const auto& data = record.data;
        if ((record.attributes & (frondSync::recDeleted|frondSync::recSecret)) || data.size()<8 ||
            !std::equal(data.begin(),data.begin()+4,"DBLK")) return {};
        const auto n = qFromBigEndian<quint32>(data.data()+4);
        if (n>data.size()-8 || n>4*1024*1024+4096-stream.size()) return {};
        stream.append(reinterpret_cast<const char*>(data.data()+8),n);
    }
    return decodeImaWave(stream);
}

QByteArray palmExtras::decodeImaWave(QByteArrayView stream) {
    if (stream.size()<12 || !stream.startsWith("RIFF") || stream.mid(8,4)!="WAVE" ||
        qFromLittleEndian<quint32>(stream.constData()+4)!=stream.size()-8) return {};
    QByteArrayView encoded;
    bool format = false;
    for (qsizetype pos=12; pos<stream.size();) {
        if (stream.size()-pos<8) return {};
        const auto* chunk = stream.constData()+pos;
        const qsizetype size = qFromLittleEndian<quint32>(chunk+4);
        pos += 8;
        if (size+(size&1)>stream.size()-pos) return {};
        const QByteArrayView tag(chunk,4);
        const auto* data = chunk+8;
        if (tag=="fmt ") {
            if (format || size<20 || qFromLittleEndian<quint16>(data)!=17 ||
                qFromLittleEndian<quint16>(data+2)!=1 || qFromLittleEndian<quint32>(data+4)!=8000 ||
                qFromLittleEndian<quint16>(data+12)!=256 || qFromLittleEndian<quint16>(data+14)!=4 ||
                qFromLittleEndian<quint16>(data+16)!=2 || qFromLittleEndian<quint16>(data+18)!=505) return {};
            format = true;
        } else if (tag=="data") {
            if (!format || !encoded.isEmpty() || !size || size>4*1024*1024 || size%256) return {};
            encoded = QByteArrayView(data,size);
        }
        pos += size+(size&1);
    }
    if (encoded.isEmpty()) return {};

    // Mono IMA ADPCM, 505 samples per 256-byte block at 8 kHz.
    constexpr int steps[] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,130,143,
        157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,
        1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,7845,8630,
        9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,27086,29794,32767
    };
    constexpr int adjust[] = {-1,-1,-1,-1,2,4,6,8};
    const int bytes = encoded.size()/256*1010;
    QByteArray wave = QByteArray::fromHex("524946460000000057415645666d74201000000001000100401f0000803e0000020010006461746100000000");
    wave.resize(44+bytes);
    qToLittleEndian<quint32>(36+bytes,wave.data()+4);
    qToLittleEndian<quint32>(bytes,wave.data()+40);
    char* dest = wave.data()+44;
    for (int i=0; i<encoded.size(); i+=256) {
        int sample = qFromLittleEndian<qint16>(encoded.constData()+i);
        int index = quint8(encoded[i+2]);
        if (index>88 || encoded[i+3]) return {};
        qToLittleEndian<qint16>(sample,dest);
        dest += 2;
        for (int n=0; n<504; ++n) {
            int code = (quint8(encoded[i+4+n/2]) >> (4*(n%2))) & 15;
            int delta = ((2*(code&7)+1)*steps[index]) >> 3;
            sample = std::clamp(sample + ((code&8) ? -delta : delta),-32768,32767);
            index = std::clamp(index+adjust[code&7],0,88);
            qToLittleEndian<qint16>(sample,dest);
            dest += 2;
        }
    }
    return wave;
}
