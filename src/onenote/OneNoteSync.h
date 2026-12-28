#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>

#include <memory>
#include <optional>

namespace frondSync { class RapiAccess; }

namespace oneNote {

struct Text {
    QString title;
    QString body;
    bool operator==(const Text& other) const { return title == other.title && body == other.body; }
    bool operator!=(const Text& other) const { return !(*this == other); }
};

struct MobileNote {
    QString key;
    Text text;
};

std::optional<MobileNote> decodeMobile(const QByteArray& packet);
QByteArray replaceMobileText(const QByteArray& packet, const Text& text);
bool isPlainText(QStringView text);
bool pageChanged(const QByteArray& reply);
bool isPlainDesktopStyle(bool title, const QString& style);
bool isPlainDesktopParagraph(bool title, const QString& style, const QString& quickStyle, const QString& alignment);

enum class Action { unchanged, sendToDesktop, sendToMobile, conflict };
Action decide(const Text& baseline, const Text& mobile, const Text& desktop);

struct Section {
    QString id;
    QString name;
    QString path;
};

struct Conflict {
    quint32 oid;
    Text mobile;
    Text desktop;
};

// A note whose desktop page may or may not have been created.
struct Interrupted {
    quint32 oid;
    Text text;
    bool leftOut;
};

enum class Choice { tryAgain, leaveOut };
using Choices = QMap<quint32, Choice>;

struct Result {
    QString error;
    QStringList notices;
    int desktop{0};
    int mobile{0};
    int unchanged{0};
    int conflicts{0};
    int skipped{0};
    bool usedDesktopPreflight{false};
    QMap<quint32, QByteArray> originals;
    qsizetype originalBytes{};
    QList<Conflict> versions;
    QList<Interrupted> interrupted;
};

struct Target {
    QString prefix;
    std::shared_ptr<frondSync::RapiAccess> handheld;  // the connected handheld, or nothing to use the socket
    QString socket;
    Section section;
};

bool available();
QList<Section> sections(const QString& prefix, QString& error);
Result sync(const Target& target, const Choices& choices = {});

} // namespace oneNote
