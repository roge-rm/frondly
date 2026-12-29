#pragma once

#include <QObject>
#include <functional>
#include "sync/SyncStore.h"

class QCalendarWidget;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;
class QVBoxLayout;

class Organiser : public QObject {
  public:
    Organiser(QTableWidget*, frondSync::SyncProfile&, QPushButton*, QPushButton*, std::function<void()>);
    QVBoxLayout* layout;
    void load(int64_t, frondSync::PimKind, std::vector<frondSync::PimRecord>);
    std::string selectedDate() const;

  private:
    void draw();
    void details();
    void moveDate(int);
    QTableWidget* table;
    QLineEdit* search;
    QComboBox *category, *tasks, *view;
    QPushButton *create, *save, *columns, *original;
    QLabel *empty, *range;
    QCalendarWidget* calendar;
    QWidget* dates;
    QPlainTextEdit* pane;
    frondSync::PimKind kind{};
    int64_t profileId{};
    std::vector<frondSync::PimRecord> records;
};
