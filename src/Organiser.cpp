#include "Organiser.h"
#include "pim/PimRecordText.h"

#include <QAction>
#include <QCalendarWidget>
#include <QComboBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QShortcut>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace {
using namespace frondSync;

QString value(const PimRecord& record, const std::string& field) {
    auto it = record.fields.find(field);
    return it == record.fields.end() ? QString() : QString::fromStdString(it->second);
}

QString title(const PimRecord& r) {
    if (r.kind == PimKind::contacts) {
        const auto full = (value(r,"firstName") + ' ' + value(r,"lastName")).trimmed();
        return full.isEmpty() ? value(r,"company") : full;
    }
    if (r.kind == PimKind::memos) return value(r,"text").section('\n',0,0).left(160).trimmed();
    return value(r,"summary");
}

QString number(const PimRecord& r, bool email) {
    for (int i = 1; i <= 7; ++i) {
        const auto suffix = std::to_string(i);
        const auto field = value(r,"phone"+suffix);
        if (!field.isEmpty() && (value(r,"phoneLabel"+suffix) == "4") == email) return field;
    }
    return {};
}

enum View { agenda, month, week, day };

// The table has one row per series so editing or exporting a selection never duplicates it.
bool occurs(const PimRecord& r, QDate first, QDate date) {
    if (!first.isValid() || date < first) return false;
    const int repeat = value(r,"repeatType").toInt();
    if (!repeat) return date == first || date <= QDate::fromString(value(r,"endDate"), Qt::ISODate);
    const auto until = QDate::fromString(value(r,"repeatUntil"), Qt::ISODate);
    if (until.isValid() && date > until) return false;
    if (value(r,"exceptions").split(',').contains(date.toString(Qt::ISODate))) return false;
    if (date == first) return true;
    const int interval = std::max(1,value(r,"repeatInterval").toInt());
    const int on = value(r,"repeatOn").toInt();
    const int limit = until.isValid() ? 0 : value(r,"repeatOccurrences").toInt();
    const auto months = (date.year()-first.year())*12+date.month()-first.month();
    const auto days = first.daysTo(date);
    qint64 index = 0;
    switch (repeat) {
        case 1:
            if (days % interval) return false;
            index = days / interval;
            break;
        case 2: {
            const int start = std::clamp(value(r,"repeatWeekStart").toInt(),0,6);
            const int offset = (first.dayOfWeek()+7-start)%7;
            const int mask = on ? on : 1 << (first.dayOfWeek()%7);
            const auto weeks = (days+offset)/7;
            if (weeks % interval || !(mask & (1 << (date.dayOfWeek()%7)))) return false;
            for (int i=0; i<7; ++i) {
                if (!(mask & (1 << ((start+i)%7)))) continue;
                index += weeks/interval + (i < (days+offset)%7) - (i < offset);
            }
            break;
        }
        case 3:
            if (months % interval || on%7 != date.dayOfWeek()%7 ||
                (on/7 == 4 ? date.day()+7 <= date.daysInMonth() : on/7 != (date.day()-1)/7)) return false;
            index = months / interval;
            break;
        case 4:
            if (months % interval || date.day() != first.day()) return false;
            index = months / interval;
            break;
        case 5:
            if ((date.year()-first.year()) % interval || date.month()!=first.month() || date.day()!=first.day()) return false;
            index = (date.year()-first.year()) / interval;
            break;
        default: return false;
    }
    // Months without the requested day do not use up an occurrence.
    if (limit > 0 && index >= limit && ((repeat == 4 && first.day() > 28) ||
        (repeat == 5 && first.month() == 2 && first.day() == 29))) {
        int count = 0;
        for (int i = 0; i < index && count < limit; ++i) {
            const auto candidate = repeat == 4 ? first.addMonths(i * interval) : first.addYears(i * interval);
            if (candidate.day() == first.day()) ++count;
        }
        return count < limit;
    }
    return !limit || index < limit;
}
}

Organiser::Organiser(QTableWidget* list, SyncProfile& profile, QPushButton* add, QPushButton* exportFile,
                     std::function<void()> reload)
    : QObject(list->parentWidget()), layout(new QVBoxLayout), table(list), create(add), save(exportFile) {
    auto* tools = new QHBoxLayout;
    layout->addLayout(tools);
    search = new QLineEdit;
    search->setObjectName("organiserSearch");
    search->setClearButtonEnabled(true);
    search->setAccessibleName(tr("Search records"));
    tools->addWidget(search,1);
    auto* find = new QShortcut(QKeySequence::Find,table->parentWidget());
    find->setContext(Qt::WidgetWithChildrenShortcut);
    connect(find,&QShortcut::activated,this,[this]{search->setFocus(); search->selectAll();});
    category = new QComboBox;
    category->setObjectName("recordCategory");
    category->setAccessibleName(tr("Category"));
    category->setMinimumContentsLength(13);
    category->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    tools->addWidget(category);
    tasks = new QComboBox;
    tasks->setObjectName("taskFilter");
    tasks->setAccessibleName(tr("Task filter"));
    tasks->addItems({tr("All tasks"), tr("Outstanding"), tr("Overdue"), tr("Due today"), tr("Upcoming"), tr("Completed")});
    tools->addWidget(tasks);
    columns = new QPushButton(tr("Columns"));
    auto* menu = new QMenu(columns);
    columns->setMenu(menu);
    int column=1;
    for (const auto& label : {tr("Company"), tr("Phone"), tr("Email"), tr("Category"), tr("State")}) {
        auto* action = menu->addAction(label);
        action->setCheckable(true);
        action->setChecked(true);
        connect(action,&QAction::toggled,this,[this,column](bool on){table->setColumnHidden(column,!on);});
        ++column;
    }
    tools->addWidget(columns);
    original = new QPushButton(tr("Open Pocket PC note…"));
    tools->addWidget(original);
    connect(original,&QPushButton::clicked,this,[this]{
        if (auto* action = table->window()->findChild<QAction*>("openPocketNote")) action->trigger();
    });
    dates = new QWidget;
    auto* bar = new QHBoxLayout(dates);
    bar->setContentsMargins(0,0,0,0);
    view = new QComboBox;
    view->setObjectName("calendarView");
    view->setAccessibleName(tr("Calendar view"));
    view->addItems({tr("Agenda"), tr("Month"), tr("Week"), tr("Day")});
    bar->addWidget(view);
    calendar = new QCalendarWidget;
    calendar->setMinimumWidth(295);
    calendar->setVerticalHeaderFormat(QCalendarWidget::NoVerticalHeader);
    for (int step : {-1,0,1}) {
        auto* button = new QPushButton(step < 0 ? tr("Previous") : step ? tr("Next") : tr("Today"));
        bar->addWidget(button);
        connect(button,&QPushButton::clicked,this,[this,step]{moveDate(step);});
    }
    range = new QLabel;
    range->setObjectName("muted");
    range->setTextFormat(Qt::PlainText);
    bar->addWidget(range);
    bar->addStretch();
    layout->addWidget(dates);
    auto* content = new QHBoxLayout;
    layout->addLayout(content,1);
    content->addWidget(calendar);
    auto* right = new QVBoxLayout;
    content->addLayout(right,1);
    empty = new QLabel;
    empty->setAlignment(Qt::AlignCenter);
    empty->setObjectName("muted");
    right->addWidget(empty,1);
    right->addWidget(table,2);
    pane = new QPlainTextEdit;
    pane->setReadOnly(true);
    pane->setAccessibleName(tr("Record details"));
    pane->setMinimumHeight(70);
    right->addWidget(pane,1);
    connect(search,&QLineEdit::textChanged,this,[this]{draw();});
    for (auto* box : {tasks,category,view}) connect(box,&QComboBox::currentIndexChanged,this,[this]{draw();});
    connect(calendar,&QCalendarWidget::selectionChanged,this,[this]{draw();});
    connect(calendar,&QCalendarWidget::currentPageChanged,this,[this](int year,int m){
        if (calendar->selectedDate().year()!=year || calendar->selectedDate().month()!=m)
            calendar->setSelectedDate(QDate(year,m,1));
    });
    connect(calendar,&QCalendarWidget::activated,this,[this]{create->click();});
    connect(table,&QTableWidget::itemSelectionChanged,this,[this]{details();});
    connect(table,&QTableWidget::itemChanged,this,[this,&profile,reload](QTableWidgetItem* cell){
        if (kind != PimKind::tasks || cell->column()!=0) return;
        const auto index = cell->data(Qt::UserRole+2).toInt();
        auto record = records.at(index);
        const bool completed = cell->checkState() == Qt::Checked;
        if (completed == (value(record,"complete")=="1")) return;
        record.fields["complete"] = completed ? "1" : "0";
        if (completed) record.fields["completionDate"] = QDate::currentDate().toString(Qt::ISODate).toStdString();
        else record.fields.erase("completionDate");
        std::string error;
        if (!profile.SavePimRecord(record,error)) QMessageBox::warning(table,tr("Task"),QString::fromStdString(error));
        // Let the check delegate finish before replacing its item.
        QTimer::singleShot(0,this,reload);
    });
}

std::string Organiser::selectedDate() const {
    return (view->currentIndex()==agenda ? QDate::currentDate() : calendar->selectedDate()).toString(Qt::ISODate).toStdString();
}

void Organiser::moveDate(int step) {
    if (view->currentIndex()==agenda) view->setCurrentIndex(day);
    const auto date = calendar->selectedDate();
    calendar->setSelectedDate(!step ? QDate::currentDate() : view->currentIndex()==month ?
        date.addMonths(step) : date.addDays(view->currentIndex()==week ? 7*step : step));
}

void Organiser::load(int64_t id, PimKind type, std::vector<PimRecord> items) {
    const bool reset = kind!=type || profileId!=id;
    kind = type;
    profileId = id;
    records = std::move(items);
    const QSignalBlocker block(category);
    const auto old = category->currentData();
    const bool selected = !reset && category->currentIndex()>0;
    category->clear();
    category->addItem(tr("All categories"));
    QSet<QString> names;
    for (const auto& r : records) names.insert(QString::fromStdString(r.category));
    auto sorted = names.values();
    sorted.sort(Qt::CaseInsensitive);
    for (const auto& name : sorted) category->addItem(name.isEmpty() ? tr("Unfiled") : name,name);
    if (selected) {
        for (int i=1; i<category->count(); ++i)
            if (category->itemData(i)==old) { category->setCurrentIndex(i); break; }
    }
    if (reset) {
        const QSignalBlocker clear(search), filter(tasks);
        search->clear();
        tasks->setCurrentIndex(0);
    }
    const QStringList namesByKind{tr("Search contacts"),tr("Search appointments"),tr("Search tasks"),tr("Search memos")};
    const QStringList actions{tr("New contact…"),tr("New appointment…"),tr("New task…"),tr("New memo…")};
    search->setPlaceholderText(namesByKind.at(int(type)));
    create->setText(actions.at(int(type)));
    tasks->setVisible(type==PimKind::tasks);
    columns->setVisible(type==PimKind::contacts);
    original->setVisible(type==PimKind::memos);
    dates->setVisible(type==PimKind::calendar);
    draw();
}

void Organiser::details() {
    const auto selected = table->selectionModel()->selectedRows();
    pane->clear();
    if (selected.size()!=1) return;
    const auto& record = records.at(selected.first().data(Qt::UserRole+2).toInt());
    pane->setPlainText(kind==PimKind::memos ? value(record,"text") : frondly::pim::recordText(record));
}

void Organiser::draw() {
    table->clearSelection();
    pane->clear();
    const QSignalBlocker block(table);
    table->setRowCount(0);
    const bool events = kind==PimKind::calendar;
    const bool dated = events && view->currentIndex()!=agenda;
    const bool todos = kind==PimKind::tasks;
    const bool people = kind==PimKind::contacts;
    calendar->setVisible(dated);
    const QDate today = QDate::currentDate();
    const auto selected = calendar->selectedDate();
    QDate first=selected, last=selected;
    if (dated && view->currentIndex()==month) {
        first = QDate(selected.year(),selected.month(),1);
        last = first.addMonths(1).addDays(-1);
    } else if (dated && view->currentIndex()==week) {
        first = selected.addDays(-((selected.dayOfWeek()-int(calendar->firstDayOfWeek())+7)%7));
        last = first.addDays(6);
    }
    range->setText(!dated ? QString{} : first==last ? first.toString(Qt::ISODate)
        : first.toString(Qt::ISODate)+" – "+last.toString(Qt::ISODate));
    const auto query = search->text().trimmed();
    const QStringList headers = people ? QStringList{tr("Name"),tr("Company"),tr("Phone"),tr("Email"),tr("Category"),tr("State")} :
        todos ? QStringList{tr("Task"),tr("Due"),tr("Priority"),tr("Category"),tr("State")} :
        events ? QStringList{tr("Appointment"),tr("Date"),tr("Time"),tr("State")} :
        QStringList{tr("Memo"),tr("Category"),tr("State")};
    table->setColumnCount(headers.size());
    table->setHorizontalHeaderLabels(headers);
    auto* header = table->horizontalHeader();
    header->setMinimumSectionSize(48);
    header->setSectionResizeMode(0,QHeaderView::Stretch);
    for (int i=1; i<headers.size(); ++i)
        table->setColumnHidden(i,people && !columns->menu()->actions().at(i-1)->isChecked());

    struct Row { int index; QDate date; int group; };
    QList<Row> rows;
    QSet<QDate> marked;
    for (int i=0; i<int(records.size()); ++i) {
        const auto& r = records[i];
        const auto name = QString::fromStdString(r.category);
        if (category->currentIndex()>0 && category->currentData().toString()!=name) continue;
        if (!query.isEmpty() && !name.contains(query,Qt::CaseInsensitive)) {
            bool matches = false;
            for (const auto& [key,field] : r.fields)
                if (QString::fromStdString(field).contains(query,Qt::CaseInsensitive)) { matches=true; break; }
            if (!matches) continue;
        }
        QDate date;
        int group=0;
        if (todos) {
            date = QDate::fromString(value(r,"dueDate"),Qt::ISODate);
            group = value(r,"complete")=="1" ? 4 : !date.isValid() ? 3 : date<today ? 0 : date==today ? 1 : 2;
            const int filter = tasks->currentIndex();
            if ((filter==1 && group==4) || (filter==5 && group!=4) ||
                (filter>=2 && filter<=4 && group!=filter-2)) continue;
        } else if (events) {
            date = QDate::fromString(value(r,"date"),Qt::ISODate);
            if (dated) {
                QDate occurrence;
                const auto end = QDate::fromString(value(r,"endDate"),Qt::ISODate);
                if (!date.isValid() || date>last || (!value(r,"repeatType").toInt() && std::max(end,date)<first))
                    continue;
                for (auto d=std::max(first,date); d<=last; d=d.addDays(1)) {
                    if (!occurs(r,date,d)) continue;
                    marked.insert(d);
                    if (!occurrence.isValid()) occurrence=d;
                }
                if (!occurrence.isValid()) continue;
                date = occurrence;
            }
        }
        rows.append({i,date,group});
    }
    calendar->setDateTextFormat({},{});
    if (dated) {
        QTextCharFormat format;
        format.setFontWeight(QFont::Bold);
        format.setFontUnderline(true);
        for (const auto date : marked) calendar->setDateTextFormat(date,format);
    }
    if (events || todos) std::stable_sort(rows.begin(),rows.end(),[&](const Row& a,const Row& b){
        if (a.group!=b.group) return a.group<b.group;
        if (a.date!=b.date) return a.date<b.date;
        const auto key = events ? "startTime" : "dueTime";
        return value(records[a.index],key)<value(records[b.index],key);
    });
    table->setRowCount(rows.size());
    int row=0;
    for (const auto& item : rows) {
        const auto& r = records[item.index];
        QStringList cells, state;
        auto name=title(r);
        cells << (name.isEmpty() ? tr("Untitled") : name);
        if (r.archived) state << tr("Archived");
        if (r.secret) state << tr("Private");
        if (people) cells << value(r,"company") << number(r,false) << number(r,true);
        if (todos) {
            cells << value(r,"dueDate") << value(r,"priority");
            state << QStringList{tr("Overdue"),tr("Today"),tr("Upcoming"),tr("No due date"),tr("Completed")}.at(item.group);
        }
        if (events) {
            const auto start = value(r,"startTime");
            cells << item.date.toString(Qt::ISODate) << (start.isEmpty() ? tr("All day") : start + " – " + value(r,"endTime"));
            if (value(r,"repeatType").toInt()) state << tr("Repeating");
            if (!value(r,"alarmAdvance").isEmpty() || !value(r,"alarmTime").isEmpty()) state << tr("Alarm");
        } else cells << QString::fromStdString(r.category);
        cells << state.join(", ");
        for (int c=0; c<cells.size(); ++c) {
            auto* cell = new QTableWidgetItem(cells[c]);
            cell->setToolTip("<qt>"+cells[c].toHtmlEscaped()+"</qt>");
            if (!c) {
                cell->setData(Qt::UserRole,qlonglong(r.id));
                cell->setData(Qt::UserRole+1,qlonglong(r.revision));
                cell->setData(Qt::UserRole+2,item.index);
                if (todos) cell->setCheckState(item.group==4 ? Qt::Checked : Qt::Unchecked);
            }
            table->setItem(row,c,cell);
        }
        ++row;
    }
    save->setEnabled(!rows.isEmpty());
    table->setVisible(!rows.isEmpty());
    pane->setVisible(!rows.isEmpty() && (!dated || view->currentIndex()==day));
    empty->setVisible(rows.isEmpty());
    const QStringList messages{tr("No contacts"),tr("No appointments"),tr("No tasks"),tr("No memos")};
    empty->setText(!profileId ? tr("Choose or create a profile") :
                   !query.isEmpty() || category->currentIndex()>0 ? tr("No matching records") : messages.at(int(kind)));
}
