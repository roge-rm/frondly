#pragma once

#include <QHash>
#include <QWidget>

#include <functional>

#include "PimDesktopSync.h"
#ifdef FRONDLY_PIM_GOOGLE
#include "google/GoogleOAuth.h"
#endif

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QThread;

namespace frondly::pim {

class SourcesPage : public QWidget {
 public:
    explicit SourcesPage(QWidget* parent = nullptr);
    ~SourcesPage() override;

    void setProfile(const Profile& selected, const QString& name);
    std::function<void()> recordsChanged;
    std::function<void()> previewReady;  // Called just before the preview opens.
    bool busy() const { return worker; }
    // Asks the work to stop without waiting. A worker that hasn't started yet misses it, so repeat until busy() is false.
    void stop();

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
    void selectSource();
    void preview();
    void showPreview(const Preview& changes, const Source& source, const Credentials& credentials, bool deletions);
    void apply(const Preview& changes, const Source& source, const Credentials& credentials, bool deletions,
               const Choices& choices, bool allowLargeDeletion);
    std::optional<Credentials> credentials(const QString& provider, const QJsonObject& settings);
    // Drops a sign-in the server refused, so the next try asks again.
    void forget(const Credentials& refused);
    void setBusy(QThread* thread, const QString& text);
    void showStatus(const QString& text);
    void report(const Error& error);
#ifdef FRONDLY_PIM_GOOGLE
    QString authorizeGoogle(frondSync::PimKind kind);
    QString googleClientFile;
    QHash<int, google::Session> googleSessions;
    QPushButton* googleAccountButton{};
#endif

    Profile profile;
    std::optional<Source> activeSource;
    bool sourceRead{};  // False while the profile is in use somewhere else.
    Credentials discoveredWith;
    Discovery discovered;
    QHash<QString, QString> passwords;

    QLabel *profileLabel, *selectedLabel, *statusLabel, *endpointLabel, *usernameLabel;
    QLabel* evolutionNotice{};
    QComboBox *kindBox, *providerBox, *collectionBox;
    QLineEdit *endpointBox, *usernameBox;
    QPushButton *findButton, *selectButton, *previewButton;
    QCheckBox* deletionsBox;
    QThread* worker{};
    bool closing{};  // No preview opens after stop().
};

}  // namespace frondly::pim
