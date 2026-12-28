#include "NotePreview.h"
#include <QBuffer>
#include <QComboBox>
#include <QDialog>
#include <QFileDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#ifdef QT_MULTIMEDIA_LIB
#include <QAudioSink>
#include <QMediaDevices>
#endif

#include "PalmExtras.h"
#include <QTableWidget>
#include <QHeaderView>

namespace notes {
void saveCopy(QWidget& dialog, const QString& name, const QString& fileName, const QByteArray& data) {
    const auto path = QFileDialog::getSaveFileName(&dialog, QObject::tr("Export a copy"), fileName);
    if (path.isEmpty()) return;
    QFile file(path);
    if (!notes::outsideBackup(path) || !file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        QMessageBox::warning(&dialog, name, QObject::tr("Cannot create this file. Choose a new name outside the backup."));
    } else if (file.write(data)!=data.size() || !file.flush()) {
        file.remove();
        QMessageBox::warning(&dialog, name, QObject::tr("Could not save the copy."));
    }
}
}

namespace notes {
void show(QWidget* parent, const QString& name, const QByteArray& original, const QByteArray& decoded) {
    const auto note = read(decoded.isNull() ? original : decoded);
    QDialog dialog(parent);
    dialog.setWindowTitle(name);
    QVBoxLayout layout(&dialog);
    QPlainTextEdit text;
    text.setReadOnly(true);
    text.setPlainText(note.text);
    if (!note.text.isEmpty()) layout.addWidget(&text);
    QLabel warning(QObject::tr("The preview may omit formatting or unsupported parts."));
    if (note.incomplete) layout.addWidget(&warning);
    QComboBox parts;
    for (const auto& part : note.parts) {
        const auto kind = part.wave.isEmpty() ? QObject::tr("Drawing") : QObject::tr("Recording");
        parts.addItem(part.paragraph ? QObject::tr("Paragraph %1   %2 %3").arg(part.paragraph).arg(kind).arg(part.id) : kind);
    }
    if (!note.parts.empty()) layout.addWidget(&parts);
    QScrollArea area;
    auto* picture = new QLabel;
    area.setWidget(picture);
    area.setAlignment(Qt::AlignCenter);
    layout.addWidget(&area, 2);
    QLabel sound;
    layout.addWidget(&sound);
    QHBoxLayout tools;
    layout.addLayout(&tools);
    QComboBox zoom;
    zoom.addItems({"50%", "100%", "150%", "200%", "300%", "400%"});
    zoom.setCurrentIndex(1);
    QPushButton play(QObject::tr("Play")), save(QObject::tr("Export part…")), copy(QObject::tr("Export original…"));
    tools.addWidget(&zoom);
    tools.addWidget(&play);
    tools.addStretch();
    tools.addWidget(&save);
    tools.addWidget(&copy);
    QPushButton bundle(QObject::tr("Export to folder…"));
    tools.addWidget(&bundle);
    QObject::connect(&bundle, &QPushButton::clicked, &dialog, [&] {
        const auto parentFolder = QFileDialog::getExistingDirectory(&dialog, QObject::tr("Save original and previews in a new folder"));
        if (parentFolder.isEmpty()) return;
        const auto result = exportFolder(parentFolder, name, original, note);
        if (result.folder.isEmpty()) {
            QMessageBox::warning(&dialog, name, QObject::tr("Cannot save the note. Choose a writable folder outside the backup."));
            return;
        }
        auto message = QObject::tr("Saved in %1").arg(result.folder);
        if (note.incomplete || result.skipped) message += QObject::tr("\nSome content may appear only in the original.");
        QMessageBox::information(&dialog, name, message);
    });
    QImage image;
    auto resize = [&] {
        if (image.isNull()) return;
        const int percent = zoom.currentText().chopped(1).toInt();
        picture->setPixmap(QPixmap::fromImage(image));
        picture->setScaledContents(true);
        picture->resize(image.size() * (percent / 100.0));
    };
#ifdef QT_MULTIMEDIA_LIB
    QBuffer pcm;
    std::unique_ptr<QAudioSink> sink;
    QObject::connect(&play, &QPushButton::clicked, &dialog, [&] {
        if (sink && sink->state()==QAudio::ActiveState) { sink->stop(); return; }
        sink.reset();
        auto a = audio(note.parts.at(parts.currentIndex()).wave);
        QAudioFormat format;
        format.setSampleRate(a.rate);
        format.setChannelCount(a.channels);
        format.setSampleFormat(a.bits == 8 ? QAudioFormat::UInt8 : QAudioFormat::Int16);
        const auto device = QMediaDevices::defaultAudioOutput();
        if (!device.isFormatSupported(format)) {
            QMessageBox::warning(&dialog, name, QObject::tr("This audio output cannot play the recording."));
            return;
        }
        pcm.close();
        pcm.setData(a.samples);
        pcm.open(QIODevice::ReadOnly);
        sink = std::make_unique<QAudioSink>(device, format);
        QObject::connect(sink.get(), &QAudioSink::stateChanged, &play, [&](QAudio::State state) {
            play.setText(state==QAudio::ActiveState ? QObject::tr("Stop") : QObject::tr("Play"));
        });
        sink->start(&pcm);
    });
#endif
    auto select = [&] {
#ifdef QT_MULTIMEDIA_LIB
        if (sink) sink->stop();
#endif
        const auto part = note.parts.value(parts.currentIndex());
        image = part.image();
        area.setVisible(!image.isNull());
        zoom.setVisible(!image.isNull());
        resize();
        const auto a = audio(part.wave);
        sound.setVisible(!part.wave.isEmpty() || (!note.parts.empty() && image.isNull()));
        sound.setText(a.rate ? QObject::tr("%1 seconds").arg(a.milliseconds()/1000.,0,'f',3)
                             : QObject::tr("Preview unavailable"));
        play.setVisible(false);
#ifdef QT_MULTIMEDIA_LIB
        play.setVisible(a.rate);
#endif
        save.setVisible(!image.isNull() || (!part.wave.isEmpty() && original != part.wave));
        save.setText(image.isNull() ? QObject::tr("Export recording…") : QObject::tr("Export PNG…"));
    };
    QObject::connect(&copy, &QPushButton::clicked, &dialog, [&] { saveCopy(dialog, name, name.section('\\',-1).section('/',-1),original); });
    QObject::connect(&save, &QPushButton::clicked, &dialog, [&] {
        if (image.isNull()) return saveCopy(dialog, name, "Recording.wav",note.parts.at(parts.currentIndex()).wave);
        QBuffer buffer;
        buffer.open(QIODevice::WriteOnly);
        if (image.save(&buffer,"PNG")) saveCopy(dialog, name, "Drawing.png",buffer.data());
        else QMessageBox::warning(&dialog, name, QObject::tr("Could not create the image."));
    });
    QObject::connect(&zoom, &QComboBox::currentIndexChanged, &dialog, resize);
    QObject::connect(&parts, &QComboBox::currentIndexChanged, &dialog, select);
    select();
    dialog.resize(620,480);
    dialog.exec();
}
}

void palmExtras::show(QWidget* parent, const QString& name, const QByteArray& bytes) {
    frondSync::PalmDb db;
    std::string error;
    if (!frondSync::PalmDb::Read(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), db, error) ||
        db.Resource() || QString::fromLatin1(db.name.c_str())!=name) return;
    QDialog dialog(parent);
    dialog.setWindowTitle(name);
    QVBoxLayout layout(&dialog);
    QLabel warning;
    QPushButton save;
    if (db.creator==frondSync::FourCc("Vpad") && db.type==frondSync::FourCc("strm")) {
        auto wave = voice(db);
        if (wave.isEmpty()) wave = QByteArray("");
        notes::show(parent,name+".pdb",bytes,wave);
    } else if (name=="ExpenseDB") {
        const auto data = expenses(db);
        QTableWidget table(data.rows.size()-1,data.rows.first().size());
        table.setHorizontalHeaderLabels(data.rows.first());
        table.setEditTriggers(QAbstractItemView::NoEditTriggers);
        for (int i=1; i<data.rows.size(); ++i)
            for (int j=0; j<data.rows[i].size(); ++j)
                table.setItem(i-1,j,new QTableWidgetItem(data.rows[i][j]));
        table.horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        layout.addWidget(&table);
        if (data.skipped) {
            warning.setText(QObject::tr("Private or unreadable expenses skipped   %1").arg(data.skipped));
            layout.addWidget(&warning);
        }
        save.setText(QObject::tr("Export CSV…"));
        layout.addWidget(&save);
        QObject::connect(&save,&QPushButton::clicked,&dialog,[&] { notes::saveCopy(dialog,name,"Expenses.csv",data.csv()); });
        dialog.resize(920,480);
        dialog.exec();
    } else if (name=="npadDB") {
        QComboBox records;
        for (size_t i=0; i<db.records.size(); ++i) {
            const auto& r = db.records[i];
            if (!(r.attributes & (frondSync::recDeleted|frondSync::recSecret)))
                records.addItem(QObject::tr("Note %1").arg(r.uid),int(i));
        }
        layout.addWidget(&records);
        QScrollArea area;
        auto* label = new QLabel;
        label->setTextFormat(Qt::PlainText);
        area.setWidget(label);
        area.setAlignment(Qt::AlignCenter);
        layout.addWidget(&area);
        save.setText(QObject::tr("Export PNG…"));
        layout.addWidget(&save);
        QImage image;
        auto select = [&] {
            QString title;
            if (records.count()) image = drawing(db.records[records.currentData().toInt()].data,title);
            dialog.setWindowTitle(title.isEmpty() ? name : title);
            save.setEnabled(!image.isNull());
            if (image.isNull()) label->setText(QObject::tr("No drawing available"));
            else label->setPixmap(QPixmap::fromImage(image));
            label->adjustSize();
        };
        QObject::connect(&records,&QComboBox::currentIndexChanged,&dialog,select);
        QObject::connect(&save,&QPushButton::clicked,&dialog,[&] {
            QBuffer buffer;
            buffer.open(QIODevice::WriteOnly);
            if (image.save(&buffer,"PNG")) notes::saveCopy(dialog,name,"Note.png",buffer.data());
        });
        select();
        dialog.resize(500,480);
        dialog.exec();
    }
}
