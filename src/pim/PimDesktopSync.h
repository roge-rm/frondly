#pragma once

#include <QHash>
#include <QJsonObject>
#include <QStringList>

#include <functional>
#include <optional>

#include "PimProvider.h"

namespace frondly::pim {

struct Profile {
    QString root;
    qint64 id{};
    std::function<bool(uint32_t)> hasOnlyWindowsMobile;
};

struct Source {
    QString provider;
    QString account;
    Collection collection;
    QJsonObject settings;
};

// What to do with one record from the preview. A record without a choice stays as it is.
enum class Choice {
    keepFrondly,
    keepDesktop,
    link,      // Both sides are already the same.
    keepBoth,  // They are separate records.
    retry,     // Sends a discarded write again.
    discard    // Stops sending an unconfirmed write. Nothing is deleted.
};

struct Option {
    Choice choice;
    QString label;
    bool deletes{};
};

struct Item {
    enum class Action {
        addLocal, changeLocal, deleteLocal, addDesktop, changeDesktop, deleteDesktop, link, conflict, skip
    };
    Action action{Action::skip};
    QString key;  // Names the record in the choices for applySync().
    QString name;
    QString local;
    QString external;
    QString reason;
    QList<Option> options;
    bool otherSource{};  // Only waits because another source has it. addOtherSource() can choose for it.
};

struct Preview {
    QString ticket;
    int toFrondly{};
    int toDesktop{};
    int links{};
    int deletions{};
    int skipped{};
    int palmSkipped{};
    int otherSource{};  // Records last linked to another source.
    int relinked{};     // How many of those match a record here and will be linked.
    QList<Item> conflicts;
    QList<Item> items;  // Every other record that changes, is skipped or has a choice.

    bool hasChanges() const { return toFrondly || toDesktop || links || deletions; }
};

using Choices = QHash<QString, Choice>;

// Adds every record that only waits because another source has it to this one.
Choices addOtherSource(const Preview& preview);

struct Outcome {
    int completed{};
    QStringList skipped;  // One line for each record that couldn't be synced.
};

Error readSource(const Profile& selected, frondSync::PimKind kind, std::optional<Source>& result);
Error storeSource(const Profile& selected, frondSync::PimKind kind, const std::optional<Source>& source);
Error previewSync(const Profile& selected, const Source& source, Provider& provider, bool includeDeletions, Preview& result);
Error applySync(const Profile& selected, const Source& source, Provider& provider, bool includeDeletions,
                const QString& ticket, Outcome& result, const Choices& choices = {});

}  // namespace frondly::pim
