#pragma once

#include <QWidget>

#include "OneNoteSync.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QThread;

class OneNotePage : public QWidget {
public:
    explicit OneNotePage(QWidget* parent = nullptr);
    ~OneNotePage() override;

private:
    void refreshSections();
    void syncNotes();
    void setBusy(bool busy);
    void updateSection();
    void saveSettings();
    void showConflicts();

    QLineEdit* prefix{};
    QLineEdit* socket{};
    QComboBox* section{};
    QLabel* status{};
    QPushButton* browsePrefix{};
    QPushButton* browseSocket{};
    QPushButton* refresh{};
    QPushButton* sync{};
    QPushButton* conflicts{};
    QThread* worker{};
    QList<oneNote::Section> choices;
    QList<oneNote::Conflict> versions;
};
