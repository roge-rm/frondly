#pragma once

#include <QWidget>

#include <functional>

#include "OneNoteSync.h"

class QComboBox;
class QFormLayout;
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
    // Whether notes come from the connected handheld, so its link has to stay open after a sync.
    bool usesHandheld() const;
    bool usesEmulator() const;
    // The handheld on the open link, or nothing. Expected is while its first sync runs.
    void setHandheld(std::shared_ptr<frondSync::RapiAccess> connected, bool expected = false);
    std::function<void()> finished;
    std::function<void()> deviceChanged;  // The user picked where to sync notes from.

private:
    void refreshSections();
    void syncNotes(const oneNote::Choices& picked = {});
    void setBusy(bool busy);
    void updateSection();
    void saveSettings();
    void showConflicts();
    void showInterrupted();

    std::shared_ptr<frondSync::RapiAccess> handheld;
    bool handheldExpected{false};
    QFormLayout* form{};
    QComboBox* device{};
    QLabel* deviceHint{};
    QLineEdit* prefix{};
    QLineEdit* socket{};
    QComboBox* section{};
    QLabel* status{};
    QPushButton* browsePrefix{};
    QPushButton* browseSocket{};
    QWidget* socketRow{};
    QPushButton* refresh{};
    QPushButton* sync{};
    QPushButton* exportNote{};
    quint64 sourceGeneration{};
    QMap<quint32, QByteArray> originals;
    QPushButton* conflicts{};
    QPushButton* interrupted{};
    QThread* worker{};
    QList<oneNote::Section> choices;
    QList<oneNote::Conflict> versions;
    QList<oneNote::Interrupted> undecided;
};
