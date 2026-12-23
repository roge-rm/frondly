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
    bool busy() const { return worker; }
    void stop();  // Asks the work to stop without waiting.

private:
    void refreshSections();
    void syncNotes(const oneNote::Choices& picked = {});
    void setBusy(bool busy);
    void updateSection();
    void saveSettings();
    void showConflicts();
    void showInterrupted();

    QLineEdit* prefix{};
    QLineEdit* socket{};
    QComboBox* section{};
    QLabel* status{};
    QPushButton* browsePrefix{};
    QPushButton* browseSocket{};
    QPushButton* refresh{};
    QPushButton* sync{};
    QPushButton* conflicts{};
    QPushButton* interrupted{};
    QThread* worker{};
    QList<oneNote::Section> choices;
    QList<oneNote::Conflict> versions;
    QList<oneNote::Interrupted> undecided;
};
