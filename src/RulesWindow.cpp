#include <QJsonDocument>
#include "RulesWindow.h"
#include "SyncRules.h"
#include "pim/FieldComparison.h"
#include <QTabWidget>
#include <QLabel>
#include <QGridLayout>
#include <QDateTime>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QJsonObject>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>

using namespace frondSync;

void configureRules(QWidget* parent, SyncLibrary& library, const QString& root, SavedDevice device) {
    SyncProfile profile;
    ProfileSyncLock lock;
    std::string error;
    const auto info = library.FindProfile(device.profileId);
    if (!info || !lock.Acquire(library.Root(),device.profileId,error) ||
        !profile.Open(library.ProfilePath(*info),error) || profile.PcId() != device.profilePcId) {
        QMessageBox::warning(parent,"Sync rules",error.empty() ? QString("Check the profile in Edit device.") : QString::fromStdString(error));
        return;
    }
    SyncRules rules;
    rules.scope = "frondly-rules:" + device.id.toStdString();
    const bool mobile = DeviceConnection::usesActiveSync(device.mode);
    const auto key = expectedHandheld(library,root,device).key.toStdString();
    try {
        rules.load(profile,key,device.mode == DeviceConnection::Mode::pocketPc,device.sendMemos);
        QDialog dialog(parent);
        dialog.setWindowTitle("Sync rules for " + device.name);
        QVBoxLayout layout(&dialog);
        QTabWidget tabs;
        layout.addWidget(&tabs);
        auto* settings = new QWidget;
        auto* history = new QWidget;
        auto* recovery = new QWidget;
        tabs.addTab(settings,"Sync rules");
        tabs.addTab(history,"History");
        tabs.addTab(recovery,"Recovery");
        QGridLayout fields(settings);
        fields.setRowStretch(6,1);
        fields.setVerticalSpacing(12);
        fields.addWidget(new QLabel("Direction"),0,1);
        fields.addWidget(new QLabel("Sync deletions"),0,2);
        fields.addWidget(new QLabel("Preview"),0,3);
        const QStringList names{"Contacts","Calendar","Tasks","Memos","Frond Sync"};
        QComboBox directions[5];
        QCheckBox deletes[5], previews[5];
        const auto size = mobile ? 5 : 4;
        for (int i = 0; i < size; ++i) {
            auto& box = directions[i];
            box.setAccessibleName(names[i]+" direction");
            deletes[i].setAccessibleName(names[i]+" sync deletions");
            previews[i].setAccessibleName(names[i]+" preview changes");
            box.setObjectName("direction" + QString::number(i));
            box.addItems({"Both ways","Handheld to computer","Computer to handheld","Off"});
            box.setCurrentIndex(int(rules.items[i].direction));
            previews[i].setObjectName("preview" + QString::number(i));
            deletes[i].setChecked(rules.items[i].deletes);
            previews[i].setChecked(rules.items[i].preview);
            fields.addWidget(new QLabel(names[i]),i+1,0);
            fields.addWidget(&box,i+1,1);
            fields.addWidget(&deletes[i],i+1,2);
            fields.addWidget(&previews[i],i+1,3);
            const auto update = [&,i] {
                const bool on = directions[i].currentIndex() != int(Direction::off);
                const bool resume = rules.items[i].off() && on;
                if (resume) previews[i].setChecked(true);
                previews[i].setEnabled(on && !resume);
                deletes[i].setEnabled(on);
            };
            QObject::connect(&box,&QComboBox::currentIndexChanged,&dialog,update);
            update();
        }
        QVBoxLayout timeline(history), recoveryLayout(recovery);
        QHBoxLayout filters;
        QComboBox date, kind, action;
        date.setAccessibleName("Sync date");
        kind.setAccessibleName("Record type");
        action.setAccessibleName("Change");
        date.addItem("All dates");
        kind.addItem("All records");
        kind.addItems(names.mid(0,4));
        action.addItems({"All changes","Added","Deleted","Updated","Changed since"});
        for (auto* box : {&date,&kind,&action}) filters.addWidget(box);
        timeline.addLayout(&filters);
        QListWidget list, recoverable;
        list.setAccessibleName("Sync history");
        recoverable.setAccessibleName("Changes that can be undone");
        timeline.addWidget(&list);
        recoveryLayout.addWidget(&recoverable);
        QPushButton undo("Undo selected change on computer");
        recoveryLayout.addWidget(&undo,0,Qt::AlignLeft);
        undo.setEnabled(false);
        const auto refresh = [&] {
            list.clear();
            recoverable.clear();
            for (QJsonValue entry : rules.history(profile)) {
                const auto when = QDateTime::fromString(entry["date"].toString(),Qt::ISODate).toLocalTime();
                const auto day = when.date().toString(Qt::ISODate);
                const auto stamp = QLocale().toString(when,QLocale::ShortFormat);
                if (!day.isEmpty() && date.findText(day)<0) date.addItem(day);
                const bool match = !date.currentIndex() || date.currentText()==day;
                if (match && !kind.currentIndex() && !action.currentIndex()) {
                    const auto summary = QString("%1    To handheld %2    Deferred %3    Private %4    Installs %5%6")
                        .arg(stamp).arg(entry["sent"].toInt()).arg(entry["skipped"].toInt())
                        .arg(entry["private"].toInt()).arg(entry["installs"].toInt())
                        .arg(entry["files"].toBool() ? "    File exchange" : "");
                    auto* header = new QListWidgetItem(summary,&list);
                    auto font = header->font();
                    font.setBold(true);
                    header->setFont(font);
                }
                for (QJsonValue change : entry["records"].toArray()) {
                    const auto id = change["id"].toInteger();
                    auto now = profile.FindPimRecord(id);
                    const bool same = now && !now->secret && now->revision == change["revision"].toInteger();
                    const QString state = !same ? "Changed since" : !change.toObject().contains("before") ?
                                          "Added" : now->deleted ? "Deleted" : "Updated";
                    const auto type = names.value(change["kind"].toInt());
                    const auto line = QString("%1    %2 #%3    %4").arg(stamp,type).arg(id).arg(state);
                    if (match && (!kind.currentIndex() || type==kind.currentText()) &&
                        (!action.currentIndex() || state==action.currentText())) list.addItem(line);
                    if (same) (new QListWidgetItem(line,&recoverable))->setData(Qt::UserRole,change.toObject());
                }
            }
            if (!list.count()) list.addItem(date.currentIndex() || kind.currentIndex() || action.currentIndex()
                                            ? "No matching changes" : "No changes recorded yet");
            if (!recoverable.count()) recoverable.addItem("No changes available to undo");
        };
        QObject::connect(&recoverable,&QListWidget::currentItemChanged,&dialog,[&](QListWidgetItem* row) {
            undo.setEnabled(row && row->data(Qt::UserRole).isValid());
        });
        refresh();
        for (auto* box : {&date,&kind,&action}) QObject::connect(box,&QComboBox::currentIndexChanged,&dialog,refresh);
        QObject::connect(&undo,&QPushButton::clicked,&dialog,[&] {
            if (!recoverable.currentItem()) return;
            const auto change = recoverable.currentItem()->data(Qt::UserRole).toJsonObject();
            if (QMessageBox::question(&dialog,"Undo","Undo this change on the computer? It can sync next time.",
                QMessageBox::Yes | QMessageBox::Cancel,QMessageBox::Cancel) != QMessageBox::Yes) return;
            if (!rules.undo(profile,change)) QMessageBox::warning(&dialog,"Undo","Could not undo this change. Check the current record.");
            refresh();
        });
        QDialogButtonBox buttons(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
        layout.addWidget(&buttons);
        QObject::connect(&buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        QObject::connect(&buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        dialog.resize(690,520);
        if (dialog.exec() != QDialog::Accepted) return;
        for (int i = 0; i < size; ++i)
            rules.items[i] = {Direction(directions[i].currentIndex()),deletes[i].isChecked(),previews[i].isChecked()};
        rules.save(profile);
    } catch (const std::exception& e) {
        QMessageBox::warning(parent,"Sync rules",QString::fromUtf8(e.what()));
    }
}

void showRulePreview(QWidget* parent, DeviceConnection& connection, quint64 id, const QString& text, int choices) {
    QDialog dialog(parent);
    dialog.setWindowTitle("Preview handheld sync");
    QVBoxLayout layout(&dialog);
    const auto parts = QJsonDocument::fromJson(text.toUtf8()).array();
    auto* heading = new QLabel(parts.size() == 3 ? parts[0].toString() : text);
    heading->setTextFormat(Qt::PlainText);
    layout.addWidget(heading);
    if (parts.size() == 3) {
        layout.addWidget(fieldComparison(&dialog,"Computer","Handheld",parts[1].toString(),parts[2].toString()));
        dialog.resize(720,420);
    }
    QDialogButtonBox buttons;
    layout.addWidget(&buttons);
    QString answer;
    auto add = [&](QString label, QString value) {
        auto* button = buttons.addButton(label,QDialogButtonBox::ActionRole);
        QObject::connect(button,&QPushButton::clicked,&dialog,[&,value] { answer = value; dialog.accept(); });
        return button;
    };
    if (choices == 1) add("Apply","apply");
    else {
        add("Use computer","computer");
        add("Use handheld","handheld");
        if (choices == 3) add("Keep both","both");
    }
    add("Leave for now",{})->setDefault(true);
    QObject::connect(&connection,&DeviceConnection::stopped,&dialog,&QDialog::reject);
    dialog.exec();
    connection.answerRescue(id,answer);
}
