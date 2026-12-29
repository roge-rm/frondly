#pragma once

#include <QHash>
#include <QWidget>

#include <functional>

#include "PimDesktopSync.h"
#include "google/GoogleOAuth.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QThread;
class QTableWidget;
class QFormLayout;

namespace frondly::pim {

class SourcesPage : public QWidget {
 public:
    explicit SourcesPage(QWidget* parent = nullptr);
    ~SourcesPage() override;

    void setProfile(const Profile& selected, const QString& name);
    std::function<void()> chooseProfile;
    std::function<void()> recordsChanged;
    std::function<void()> previewReady;  // Called just before the preview opens.
    bool busy() const { return worker; }
    // Asks the work to stop without waiting. A worker that hasn't started yet misses it, so repeat until busy() is false.
    void stop();
    struct SourceResult {
        QString name;
        int completed{};
        qsizetype skipped{};
        QString problem;
        bool needsHandheld{};
    };
    using Finished = std::function<void(SourceResult)>;
    void syncKind(frondSync::PimKind kind, const QString& stamp, bool beforeHandheld, bool previewFirst, Finished done);

 private:
    struct Credentials {
        QString provider;
        QJsonObject settings;
        QString secret;
        frondSync::PimKind kind{frondSync::PimKind::memos};
    };
    struct Discovery {
        Error error;
        QString account;
        QList<Collection> collections;
    };

    frondSync::PimKind currentKind() const;
    void refresh();
    void refreshControls();
    void discover();
    void updateAccounts();
    void recordSync(const Profile&, const Source&, bool complete);
    QTableWidget* accounts{};
    QWidget* settingsPane{};
    QFormLayout* form{};
    QPushButton* profileButton{};
    QWidget* collectionRow{};
    void selectSource();
    void preview();
    bool confirm(const Source&, const Preview& changes, Choices& choices, bool& allowLargeDeletion);
    void showPreview(const Preview& changes, const Source& source, const Credentials& credentials, bool deletions);
    void apply(const Preview& changes, const Source& source, const Credentials& credentials, bool deletions,
               const Choices& choices, bool allowLargeDeletion);
    std::optional<Credentials> credentials(const QString& provider, const QJsonObject& settings, frondSync::PimKind kind);
    // Drops a sign-in the server refused, so the next try asks again.
    void forget(const Credentials& refused);
    void setBusy(QThread* thread, const QString& text);
    void showStatus(const QString& text);
    void report(const Error& error);
    QString authorizeCloud(frondSync::PimKind kind, bool microsoft);
    QString microsoftClient;
    QString googleClientFile;
    QHash<int, google::Session> cloudSessions;
    QPushButton* accountButton{};

    Profile profile;
    std::optional<Source> activeSource;
    bool sourceRead{};  // False while the profile is in use somewhere else.
    Credentials discoveredWith;
    Discovery discovered;
    QHash<QString, QString> passwords;
    QHash<QString, QString> sourceProblems;

    QLabel *profileLabel, *selectedLabel, *statusLabel, *endpointLabel, *usernameLabel;
    QLabel* evolutionNotice{};
    QComboBox *kindBox, *providerBox, *collectionBox;
    QLineEdit *endpointBox, *usernameBox;
    QPushButton *findButton, *selectButton, *previewButton, *reconnectButton;
    QCheckBox* deletionsBox;
    QThread* worker{};
    bool closing{};  // No preview opens after stop().
};

}  // namespace frondly::pim
