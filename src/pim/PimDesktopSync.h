#pragma once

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

struct Conflict {
    QString local;
    QString external;
    QString reason;
};

struct Preview {
    QString ticket;
    int toFrondly{};
    int toDesktop{};
    int links{};
    int deletions{};
    int skipped{};
    int palmSkipped{};
    QList<Conflict> conflicts;

    bool hasChanges() const { return toFrondly || toDesktop || links || deletions; }
};

struct Outcome {
    int completed{};
    QStringList skipped;
};

Error readSource(const Profile& selected, frondSync::PimKind kind, std::optional<Source>& result);
Error storeSource(const Profile& selected, frondSync::PimKind kind, const std::optional<Source>& source);
Error previewSync(const Profile& selected, const Source& source, Provider& provider, bool includeDeletions, Preview& result);
Error applySync(const Profile& selected, const Source& source, Provider& provider, bool includeDeletions,
                const QString& ticket, Outcome& result);

}  // namespace frondly::pim
