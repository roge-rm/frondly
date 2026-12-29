#pragma once
#include "Organiser.h"
#include <QApplication>
#include <QCalendarWidget>
#include <QComboBox>
#include <QDebug>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>

inline int organiserTest() {
    using namespace frondSync;
    QTemporaryDir root;
    SyncProfile profile;
    std::string error;
    if (!profile.Open(root.path().toStdString(),error)) return 1;
    QWidget panel;
    QVBoxLayout outer(&panel);
    auto* table = new QTableWidget(&panel);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    QPushButton add, save;
    bool reloaded = false;
    Organiser ui(table,profile,&add,&save,[&]{reloaded=true;});
    outer.addLayout(ui.layout);
    auto* query = panel.findChild<QLineEdit*>("organiserSearch");
    auto* details = panel.findChild<QPlainTextEdit*>();
    PimRecord contact;
    contact.kind = PimKind::contacts;
    contact.fields = {{"firstName","Pat"},{"company","Example"},{"phone1","a@b.example"},{"phoneLabel1","4"}};
    ui.load(1,contact.kind,{contact});
    if (table->rowCount()!=1 || table->item(0,3)->text()!="a@b.example") return 2;
    table->selectRow(0);
    if (!details->toPlainText().contains("Pat")) return 3;
    query->setText("absent");
    if (table->rowCount() || !details->toPlainText().isEmpty() || save.isEnabled()) return 4;
    PimRecord memo;
    memo.fields["text"]="Title\nSecond line";
    ui.load(1,memo.kind,{memo});
    query->setText("second");
    if (table->rowCount()!=1 || table->item(0,0)->text()!="Title") return 5;
    table->selectRow(0);
    if (!details->toPlainText().contains("Second line")) return 6;
    PimRecord task;
    task.kind=PimKind::tasks;
    task.fields={{"summary","Mail"},{"dueDate","2001-01-01"}};
    if (!profile.SavePimRecord(task,error)) return 7;
    ui.load(1,task.kind,{task});
    panel.findChild<QComboBox*>("taskFilter")->setCurrentIndex(2);
    if (table->rowCount()!=1 || table->item(0,4)->text()!="Overdue") return 8;
    table->item(0,0)->setCheckState(Qt::Checked);
    QApplication::processEvents();
    auto done=profile.FindPimRecord(task.id);
    if (!reloaded || !done || done->fields.at("complete")!="1") return 9;
    PimRecord event;
    event.kind=PimKind::calendar;
    event.fields={{"summary","Game"},{"date","2025-01-01"},{"repeatType","1"},{"repeatInterval","2"},
                  {"exceptions","2025-01-03"},{"alarmAdvance","0"},{"repeatUntil","2025-01-07"}};
    ui.load(1,event.kind,{event});
    auto* view = panel.findChild<QComboBox*>("calendarView");
    auto* calendar = panel.findChild<QCalendarWidget*>();
    calendar->setSelectedDate(QDate(2025,1,3));
    view->setCurrentIndex(1);
    if (table->rowCount()!=1 || table->item(0,2)->text()!="All day" || !table->item(0,3)->text().contains("Alarm")) return 10;
    view->setCurrentIndex(2);
    if (table->rowCount()!=1) return 11;
    view->setCurrentIndex(3);
    if (table->rowCount()) return 12;
    calendar->setSelectedDate(QDate(2025,1,5));
    if (table->rowCount()!=1 || ui.selectedDate()!="2025-01-05") return 13;
    calendar->setSelectedDate(QDate(2025,1,9));
    if (table->rowCount()) return 14;
    event.fields={{"date","2025-01-31"},{"repeatType","4"},{"repeatOccurrences","2"}};
    ui.load(1,event.kind,{event});
    calendar->setSelectedDate(QDate(2025,3,31));
    if (table->rowCount()!=1) return 15;
    calendar->setSelectedDate(QDate(2025,5,31));
    if (table->rowCount()) return 16;
    qInfo("Organiser checks passed");
    return 0;
}
