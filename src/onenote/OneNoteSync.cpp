#include "OneNoteSync.h"
#include "HelperPaths.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QLocalSocket>
#include <QLockFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QtEndian>

#include <algorithm>

#ifdef Q_OS_LINUX
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace oneNote {
namespace {
constexpr int timeout = 10000;
constexpr int maxReply = 16 * 1024 * 1024;
const auto temporaryPath = QStringLiteral("\\Temp\\frondly-note-");
const auto deviceIdPath = QStringLiteral("\\frondly-onenote-device.id");
const auto xmlSchema = QStringLiteral("http://schemas.microsoft.com/office/onenote/2010/onenote");
const auto markerName = QStringLiteral("Frondly.MobileNote");

struct Failure { QString text; };

QString tr(const char* text) { return QCoreApplication::translate("OneNoteSync", text); }

[[noreturn]] void fail(const QString& text) { throw Failure{text}; }

QString helper(const QString& name) {
    return QDir(frondlyHelperDirectory("onenote-helpers")).filePath(name);
}

QString token() { return QUuid::createUuid().toString(QUuid::Id128); }

void checkCancellation() {
    if (QThread::currentThread()->isInterruptionRequested()) fail(tr("OneNote sync stopped."));
}

template<typename Device, typename Wait, typename Alive>
QByteArray line(Device& device, QByteArray& buffer, int remaining, Wait wait, Alive alive) {
    QElapsedTimer time;
    time.start();
    for (;;) {
        checkCancellation();
        const auto newline = buffer.indexOf('\n');
        if (newline >= 0) {
            auto result = buffer.left(newline);
            buffer.remove(0, newline + 1);
            if (result.endsWith('\r')) result.chop(1);
            return result;
        }
        buffer += device.readAll();
        if (buffer.size() > maxReply) fail(tr("The OneNote connection returned too much data."));
        if (buffer.contains('\n')) continue;
        if (time.elapsed() >= remaining || !alive()) return {};
        wait(std::min(200, remaining - int(time.elapsed())));
    }
}

class Socket {
public:
    explicit Socket(const QString& path) {
        if (!QDir::isAbsolutePath(path)) fail(tr("Enter the absolute path to the private Frond RAPI socket."));
#ifdef Q_OS_LINUX
        struct stat endpoint{}, directory{};
        const auto native = QFile::encodeName(path);
        const auto parent = QFile::encodeName(QFileInfo(path).absolutePath());
        const auto uid = geteuid();
        if (lstat(native.constData(), &endpoint) != 0 || !S_ISSOCK(endpoint.st_mode) ||
            endpoint.st_uid != uid || (endpoint.st_mode & 0077) ||
            stat(parent.constData(), &directory) != 0 || !S_ISDIR(directory.st_mode) ||
            directory.st_uid != uid || (directory.st_mode & 0077))
            fail(tr("Choose a Frond RAPI socket in a private folder owned by your user."));
#endif
        socket.connectToServer(path);
        if (!socket.waitForConnected(timeout)) fail(tr("Could not connect to the Frond RAPI socket."));
#ifdef Q_OS_LINUX
        struct ucred peer{};
        socklen_t size = sizeof(peer);
        if (getsockopt(socket.socketDescriptor(), SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 ||
            size != sizeof(peer) || peer.uid != uid)
            fail(tr("The Frond RAPI connection is from a different user."));
#endif
    }

    QJsonObject request(const QString& op, const QString& path, QJsonObject fields = {}) {
        checkCancellation();
        fields.insert("op", op);
        fields.insert("path", path);
        fields.insert("id", ++counter);
        const QByteArray bytes = QJsonDocument(fields).toJson(QJsonDocument::Compact) + '\n';
        if (socket.write(bytes) != bytes.size() ||
            (socket.bytesToWrite() && !socket.waitForBytesWritten(timeout)))
            fail(tr("Could not send a request to Frond."));
        const auto reply = line(socket, buffer, timeout, [this](int ms) { socket.waitForReadyRead(ms); },
            [this] { return socket.state() == QLocalSocket::ConnectedState; });
        const auto result = QJsonDocument::fromJson(reply).object();
        if (result.value("id").toInt() != counter || !result.value("ok").isBool())
            fail(tr("Frond did not return a valid RAPI reply."));
        return result;
    }

    void expect(const QJsonObject& result) {
        if (result.value("ok").toBool()) return;
        const auto kind = result.value("kind").toString();
        if (kind == "busy") fail(tr("Wait for the current ActiveSync operation to finish."));
        if (kind == "disconnected") fail(tr("Connect ActiveSync in the Windows Mobile emulator first."));
        fail(tr("Frond RAPI returned an error (%1).").arg(result.value("message").toString()));
    }

    std::optional<QByteArray> get(const QString& path) {
        const auto reply = request("get", path);
        if (reply.value("kind") == "guest" && reply.value("code").toInt() == 2) return {};
        expect(reply);
        const auto data = QByteArray::fromBase64Encoding(reply.value("data").toString().toLatin1(),
                                                          QByteArray::AbortOnBase64DecodingErrors);
        if (!data) fail(tr("Frond returned invalid file data."));
        return *data;
    }

    void put(const QString& path, const QByteArray& bytes) {
        expect(request("put", path, {{"data", QString::fromLatin1(bytes.toBase64())}}));
    }

    void removeQuietly(const QString& path) {
        try { request("remove", path); } catch (const Failure&) {}
    }

private:
    QLocalSocket socket;
    QByteArray buffer;
    int counter{0};
};

void appendWord(QByteArray& bytes, quint32 value) {
    const auto end = bytes.size();
    bytes.resize(end + 4);
    qToLittleEndian(value, bytes.data() + end);
}

class Mobile {
public:
    explicit Mobile(const QString& endpoint) : socket(endpoint) {
        QFile file(helper("mobile.exe"));
        if (!file.open(QIODevice::ReadOnly)) fail(tr("The Windows Mobile OneNote helper is missing."));
        executable = file.readAll();
    }

    QString identity() {
        const auto existing = socket.get(deviceIdPath);
        if (existing) {
            static const QRegularExpression idPattern(R"(\A[0-9a-f]{32}\z)");
            const auto id = QString::fromLatin1(*existing);
            if (idPattern.match(id).hasMatch()) return id;
            fail(tr("The Windows Mobile OneNote device identifier is invalid."));
        }
        const auto id = token();
        socket.put(deviceIdPath, id.toLatin1());
        if (socket.get(deviceIdPath) != id.toLatin1()) fail(tr("Could not save the mobile device identifier."));
        return id;
    }

    QList<quint32> list() {
        const auto result = call(1, 0);
        quint64 count = quint64(result.word(9)) + result.word(10);
        if (result.word(1) != 6 || result.word(47) || result.word(51) || count > 32)
            fail(tr("Could not list up to 32 OneNote Mobile notes."));
        QList<quint32> ids;
        QSet<quint32> seen;
        for (quint64 i = 0; i < count; ++i) {
            const auto id = result.word(11 + i);
            if (!id || seen.contains(id)) fail(tr("OneNote Mobile returned invalid note identifiers."));
            seen.insert(id);
            ids.append(id);
        }
        return ids;
    }

    QByteArray read(quint32 oid) {
        const auto result = call(2, oid);
        if (result.word(1) == 10 && !result.word(48) && result.word(49) == 0x80040002) return {};
        if (result.word(1) != 10 || result.word(48) || result.word(50) ||
            result.word(49) != 0x00140001 || !result.word(8))
            fail(tr("Could not read OneNote Mobile note %1.").arg(oid));
        return result.word(8) == 1 ? result.payload : QByteArray{};
    }

    bool write(quint32 oid, const QByteArray& expected, const QByteArray& contents) {
        const auto result = call(3, oid, expected + contents);
        if (result.word(48) == 0x80040001) return false;
        if (result.word(1) != 10 || result.word(48) || result.word(50) ||
            result.word(49) || result.word(8) != 1 ||
            (result.word(52) && result.word(52) != oid))
            fail(tr("Could not write OneNote Mobile note %1.").arg(oid));
        return true;
    }

private:
    struct Report {
        QByteArray payload;
        QByteArray report;
        quint32 word(qsizetype index) const { return qFromLittleEndian<quint32>(report.constData() + index * 4); }
    };

    Report call(quint32 action, quint32 oid, const QByteArray& packets = {}) {
        const auto unique = token();
        const auto path = temporaryPath + unique;
        QByteArray input;
        appendWord(input, action);
        appendWord(input, oid);
        appendWord(input, 1);
        input += QByteArray::fromHex("0e000000000000008e120000e8030000");
        input += packets;
        socket.put(path + ".exe", executable);
        socket.put(path + ".in", input);
        const auto launched = socket.request("exec", path + ".exe", {{"args", unique}});
        socket.expect(launched);
        if (!launched.value("launched").toBool()) fail(tr("Could not start the OneNote Mobile helper."));
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 25000) {
            if (auto output = socket.get(path + ".out")) {
                socket.removeQuietly(path + ".out");
                socket.removeQuietly(path + ".in");
                socket.removeQuietly(path + ".exe");
                constexpr qsizetype reportSize = 53 * 4;
                if (output->size() < reportSize) fail(tr("The OneNote Mobile helper returned an incomplete reply."));
                Report result{output->left(output->size() - reportSize), output->right(reportSize)};
                if (result.word(0) != 0x4f4e4652 || result.word(43) || result.word(44) || result.word(45))
                    fail(tr("The installed OneNote Mobile provider did not respond to the setup exchange."));
                return result;
            }
            QThread::msleep(400);
        }
        fail(tr("The OneNote Mobile helper did not reply. Check that Office Mobile 2010 is installed and the device is awake."));
    }

    Socket socket;
    QByteArray executable;
};

class Desktop {
public:
    explicit Desktop(const QString& prefix) {
        if (!QFileInfo(prefix + "/system.reg").isFile() || !QFileInfo(prefix + "/drive_c").isDir())
            fail(tr("Choose an existing Wine prefix with OneNote 2010 installed."));
        const auto wine = QStandardPaths::findExecutable("wine");
        if (wine.isEmpty()) fail(tr("Wine is required to open the selected OneNote installation."));
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("WINEPREFIX", prefix);
        process.setProcessEnvironment(environment);
        process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        process.start(wine, {helper("desktop.exe")});
        if (!process.waitForStarted(timeout)) fail(tr("Could not start the OneNote desktop helper."));
        const auto reply = read();
        if (reply != "frondly ready") fail(tr("Could not open OneNote 2010 (%1).").arg(QString::fromLatin1(reply)));
    }

    ~Desktop() {
        if (process.state() == QProcess::NotRunning) return;
        process.closeWriteChannel();
        if (!process.waitForFinished(1500)) {
            process.kill();
            process.waitForFinished(5000);
        }
    }

    QByteArray call(const QByteArray& op, const QString& text = {}) {
        QByteArray request = op;
        if (!text.isEmpty()) request += ' ' + text.toUtf8().toHex();
        return send(request, op);
    }

    bool write(const QString& id, const QString& changes, const QByteArray& expected, double date) {
        const auto reply = send("write " + changes.toUtf8().toHex() + ' ' +
            QByteArray::number(date, 'g', 17) + ' ' + id.toUtf8().toHex() + ' ' + expected.toHex(),
            "write", true);
        return reply != "retry";
    }

private:
    QByteArray send(QByteArray request, const QByteArray& op, bool allowRetry = false) {
        request += '\n';
        if (process.write(request) != request.size() ||
            (process.bytesToWrite() && !process.waitForBytesWritten(timeout)))
            fail(tr("Could not send a request to OneNote 2010."));
        const auto reply = read();
        if (allowRetry && reply == "frondly error 800704d5") return "retry";
        if (!reply.startsWith("frondly ok "))
            fail(tr("OneNote 2010 could not %1 (%2).").arg(QString::fromLatin1(op), QString::fromLatin1(reply)));
        return QByteArray::fromHex(reply.mid(11));
    }

    QByteArray read() {
        for (;;) {
            const auto reply = line(process, buffer, 45000, [this](int ms) { process.waitForReadyRead(ms); },
                [this] { return process.state() != QProcess::NotRunning; });
            if (reply.isEmpty()) fail(tr("OneNote did not answer. Check its window for a prompt."));
            if (reply.startsWith("frondly ")) return reply;
        }
    }

    QProcess process;
    QByteArray buffer;
};

QDomDocument xml(const QByteArray& bytes) {
    QDomDocument doc;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const auto parsed = doc.setContent(bytes, QDomDocument::ParseOption::UseNamespaceProcessing);
#else
    const auto parsed = doc.setContent(bytes, true);
#endif
    if (!parsed || !doc.doctype().name().isEmpty())
        fail(tr("OneNote returned an invalid notebook document."));
    return doc;
}

QList<QDomElement> children(const QDomElement& parent, const QString& name = {}) {
    QList<QDomElement> list;
    for (auto child = parent.firstChildElement(); !child.isNull(); child = child.nextSiblingElement()) {
        if (name.isEmpty() || child.localName() == name) list.append(child);
    }
    return list;
}

bool allowedAttributes(const QDomElement& element, const QSet<QString>& names) {
    const auto attributes = element.attributes();
    for (int i = 0; i < attributes.size(); ++i) {
        if (!names.contains(attributes.item(i).nodeName())) return false;
    }
    return true;
}

void collectSections(const QDomElement& parent, QStringList names, bool local, QList<Section>& result) {
    const auto kind = parent.localName();
    if (kind == "Notebook") {
        const auto path = parent.attribute("path");
        local = QRegularExpression("^[A-Za-z]:[\\\\/]").match(path).hasMatch() &&
            parent.attribute("isInRecycleBin") != "true";
        names.append(parent.attribute("name"));
    } else if (kind == "SectionGroup") {
        local = local && parent.attribute("isInRecycleBin") != "true";
        names.append(parent.attribute("name"));
    } else if (kind == "Section" && local && parent.attribute("locked") != "true") {
        const auto id = parent.attribute("ID");
        if (!id.isEmpty()) {
            names.append(parent.attribute("name"));
            result.append({id, names.join(" / "), parent.attribute("path")});
        }
        return;
    }
    for (const auto& child : children(parent)) collectSections(child, names, local, result);
}

QList<Section> localSections(Desktop& desktop) {
    QList<Section> result;
    collectSections(xml(desktop.call("hierarchy")).documentElement(), {}, false, result);
    return result;
}

std::optional<QString> plainHtml(QString html) {
    html.replace(QRegularExpression("<br\\s*/?>", QRegularExpression::CaseInsensitiveOption), "\n");
    html.remove(QRegularExpression("<span\\s*>", QRegularExpression::CaseInsensitiveOption));
    html.remove(QRegularExpression("</span\\s*>", QRegularExpression::CaseInsensitiveOption));
    html.replace("&nbsp;", " ");
    html.replace("&#160;", " ");
    QDomDocument text;
    if (!text.setContent(QString("<text>%1</text>").arg(html)) ||
        !text.documentElement().firstChildElement().isNull())
        return {};
    const auto value = text.documentElement().text();
    if (!isPlainText(value)) return {};
    return value;
}

struct Page {
    Text text;
    QString outlineId;
    QStringList paragraphIds;
    double date{0};
    QByteArray expected;
    QString marker;
};

QString mobileMarker(const QDomElement& root) {
    for (const auto& tag : children(root, "Meta")) {
        if (tag.attribute("name") == markerName) return tag.attribute("content");
    }
    return {};
}

std::optional<Page> readPage(Desktop& desktop, const QString& id, const QString& hierarchyTimestamp) {
    Page page;
    page.expected = desktop.call("read", id);
    if (page.expected.size() > 256 * 1024) return {};
    const auto root = xml(page.expected).documentElement();
    if (root.localName() != "Page" || root.attribute("ID") != id) return {};
    page.marker = mobileMarker(root);
    auto date = QDateTime::fromString(root.attribute("lastModifiedTime"), Qt::ISODateWithMs);
    if (!date.isValid()) date = QDateTime::fromString(hierarchyTimestamp, Qt::ISODateWithMs);
    if (date.isValid()) page.date = date.toMSecsSinceEpoch() / 86400000.0 + 25569;
    int outlineCount = 0;
    QMap<QString, QString> quickStyles;
    for (const auto& child : children(root)) {
        const auto kind = child.localName();
        if (kind == "QuickStyleDef") {
            static const QSet<QString> plainQuickStyle = {"index", "name", "fontColor", "highlightColor",
                "font", "fontSize", "spaceBefore", "spaceAfter"};
            const auto id = child.attribute("index");
            const auto name = child.attribute("name");
            if (!allowedAttributes(child, plainQuickStyle) ||
                id.isEmpty() || quickStyles.contains(id) || (name != "p" && name != "PageTitle") ||
                child.attribute("font", "Calibri") != "Calibri" ||
                child.attribute("fontSize", name == "p" ? "11.0" : "17.0").toDouble() != (name == "p" ? 11.0 : 17.0) ||
                child.attribute("fontColor", "automatic") != "automatic" ||
                child.attribute("highlightColor", "automatic") != "automatic" ||
                child.attribute("spaceBefore", "0.0").toDouble() != 0.0 ||
                child.attribute("spaceAfter", "0.0").toDouble() != 0.0) return {};
            quickStyles.insert(id, name);
            continue;
        }
        if (kind == "PageSettings" || kind == "Meta") continue;
        if (kind != "Title" && kind != "Outline") return {};
        QStringList values;
        const auto paragraphs = children(child, "OEChildren");
        const auto container = kind == "Title" ? child : paragraphs.value(0);
        if (kind == "Outline") {
            if (++outlineCount != 1 || paragraphs.size() != 1) return {};
            page.outlineId = child.attribute("objectID");
            for (const auto& option : children(child)) {
                if (option.localName() != "Position" && option.localName() != "Size" &&
                    option.localName() != "OEChildren") return {};
            }
        }
        for (const auto& item : children(container)) {
            static const QSet<QString> paragraphAttributes = {"creationTime", "lastModifiedTime", "objectID",
                "alignment", "quickStyleIndex", "style", "author", "authorInitials", "lastModifiedBy",
                "lastModifiedByInitials"};
            const auto quickStyle = item.attribute("quickStyleIndex");
            if (item.localName() != "OE" || !isPlainDesktopParagraph(kind == "Title",
                item.attribute("style"), quickStyles.value(quickStyle, quickStyle), item.attribute("alignment")) ||
                !allowedAttributes(item, paragraphAttributes)) return {};
            QString text;
            for (const auto& markup : children(item)) {
                if (markup.localName() != "T" || markup.hasAttributes()) return {};
                const auto parsed = plainHtml(markup.text());
                if (!parsed) return {};
                text += *parsed;
            }
            if (kind == "Outline") {
                const auto id = item.attribute("objectID");
                if (id.isEmpty() || page.paragraphIds.contains(id)) return {};
                page.paragraphIds.append(id);
            }
            values.append(text);
        }
        if (kind == "Title") {
            if (values.size() > 1 || values.join(u'\n').contains(u'\n')) return {};
            page.text.title = values.join(u'\n');
        } else {
            page.text.body = values.join(u'\n');
        }
    }
    return page;
}

QString pageXml(const QString& id, const Page& before, const Text& desired, const QString& marker) {
    const auto outline = before.outlineId.isEmpty() ? QString{} :
        QString(" objectID=\"%1\"").arg(before.outlineId.toHtmlEscaped());
    const auto title = before.text.title == desired.title ? QString{} :
        QString("<one:Title><one:OE><one:T>%1</one:T></one:OE></one:Title>")
            .arg(desired.title.toHtmlEscaped());
    QString content;
    if (before.text.body != desired.body) {
        QString body;
        const auto lines = desired.body.split(u'\n');
        for (int i = 0; i < lines.size(); ++i) {
            const auto id = before.paragraphIds.value(i);
            const auto paragraph = id.isEmpty() ? QString{} :
                QString(" objectID=\"%1\"").arg(id.toHtmlEscaped());
            // The OneNote T element contains HTML in a text node.
            body += QString("<one:OE%1><one:T>%2</one:T></one:OE>")
                .arg(paragraph, lines[i].toHtmlEscaped().toHtmlEscaped());
        }
        content = QString("<one:Outline%1><one:OEChildren>%2</one:OEChildren></one:Outline>").arg(outline, body);
    }
    const auto metadata = before.marker.isEmpty() ?
        QString("<one:Meta name=\"%1\" content=\"%2\"/>").arg(markerName, marker) : QString{};
    return QString("<one:Page xmlns:one=\"%1\" ID=\"%2\">%3%4%5</one:Page>")
        .arg(xmlSchema, id.toHtmlEscaped(), metadata, title, content);
}

QJsonObject pack(const Text& text) { return {{"title", text.title}, {"body", text.body}}; }

Text unpack(const QJsonValue& value) {
    const auto text = value.toObject();
    if (!text.value("title").isString() || !text.value("body").isString())
        fail(tr("The saved OneNote sync state is invalid."));
    return {text.value("title").toString(), text.value("body").toString()};
}

class Ledger {
public:
    explicit Ledger(const QString& path) : path(path) {
        QFile file(path);
        if (!file.exists()) return;
        if (!file.open(QIODevice::ReadOnly) || file.size() > maxReply)
            fail(tr("Could not read the saved OneNote sync state."));
        const auto document = QJsonDocument::fromJson(file.readAll());
        state = document.object();
        if (state.value("version").toInt() != 1 || !state.value("device").isString() ||
            !state.value("notes").isObject())
            fail(tr("The saved OneNote sync state is invalid."));
        notes = state.value("notes").toObject();
    }

    void bind(const QString& id) {
        if (!state.isEmpty() && state.value("device").toString() != id)
            fail(tr("This notebook section is paired with a different Windows Mobile device."));
        if (state.isEmpty()) {
            state = {{"version", 1}, {"device", id}};
            save();
        }
    }

    void put(const QString& oid, const QJsonObject& entry) {
        notes.insert(oid, entry);
        save();
    }

    QJsonObject notes;

private:
    void save() {
        state.insert("notes", notes);
        QSaveFile file(path);
        const auto data = QJsonDocument(state).toJson(QJsonDocument::Compact);
        if (!file.open(QIODevice::WriteOnly) ||
            !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
            file.write(data) != data.size() || !file.commit())
            fail(tr("Could not save the OneNote sync checkpoint."));
    }

    QString path;
    QJsonObject state;
};

QString lockKey(const QByteArray& value) {
    return QString::fromLatin1(QCryptographicHash::hash(value, QCryptographicHash::Sha256).toHex());
}

void acquire(QLockFile& lock) {
    lock.setStaleLockTime(0);
    if (!lock.tryLock()) fail(tr("Another Frondly process is using this OneNote connection."));
}

void checkpoint(Ledger& ledger, const QString& oid, QJsonObject& entry, const Text& text) {
    entry.insert("baseline", pack(text));
    entry.remove("pending");
    ledger.put(oid, entry);
}

void noteNotice(Result& result, quint32 oid, const QString& message, bool conflict) {
    if (conflict) ++result.conflicts;
    else ++result.skipped;
    result.notices.append(tr("Mobile note %1: %2").arg(oid).arg(message));
}

struct SectionPage {
    QString title;
    QString timestamp;
};

class SectionIndex {
public:
    SectionIndex(Desktop& desktop, const QString& section) : desktop(desktop) {
        const auto root = xml(desktop.call("pages", section)).documentElement();
        if (root.localName() != "Section" || root.attribute("ID") != section)
            fail(tr("Could not read the selected OneNote section."));
        for (const auto& page : children(root, "Page"))
            pages.insert(page.attribute("ID"), {page.attribute("name"), page.attribute("lastModifiedTime")});
    }

    bool collision(const QString& title, const QString& marker) {
        for (const auto& page : pages) {
            if (page.title.compare(title, Qt::CaseInsensitive) == 0) return true;
        }
        if (!scanned) {
            if (pages.size() > 256) fail(tr("Choose a section with fewer than 257 pages to add unpaired notes."));
            for (auto page = pages.cbegin(); page != pages.cend(); ++page) {
                const auto contents = desktop.call("read", page.key());
                const auto value = mobileMarker(xml(contents).documentElement());
                if (!value.isEmpty()) markers.insert(value);
            }
            scanned = true;
        }
        return markers.contains(marker);
    }

    void add(const QString& id, const QString& title, const QString& marker) {
        pages.insert(id, {title, {}});
        markers.insert(marker);
    }

    QMap<QString, SectionPage> pages;

private:
    Desktop& desktop;
    QSet<QString> markers;
    bool scanned{false};
};

void syncRecord(Ledger& ledger, Desktop& desktop, Mobile& mobile, quint32 oid, const QString& section,
                const QString& deviceId, SectionIndex& index, QSet<QString>& keys, Result& result) {
    const auto row = QString::number(oid);
    const auto packet = mobile.read(oid);
    const auto device = decodeMobile(packet);
    if (!device) {
        noteNotice(result, oid, tr("Unsupported note format."), false);
        return;
    }
    auto entry = ledger.notes.value(row).toObject();
    const bool known = ledger.notes.contains(row);
    if (!known && keys.contains(device->key)) {
        noteNotice(result, oid, tr("Its mobile note identity is already mapped."), true);
        return;
    }
    if (known && entry.value("key").toString() != device->key) {
        noteNotice(result, oid, tr("Its mobile note identity changed."), true);
        return;
    }

    const auto marker = lockKey(deviceId.toUtf8() + '\n' + row.toLatin1() + '\n' + device->key.toUtf8());
    QString pageId = entry.value("page").toString();
    if (!known) {
        if (index.collision(device->text.title, marker)) {
            noteNotice(result, oid, tr("An existing desktop page may belong to this note. Both were kept."), true);
            return;
        }
        entry = {{"key", device->key}, {"pending", QJsonObject{
            {"direction", "create"}, {"before", pack({})}, {"wanted", pack(device->text)}}}};
        ledger.put(row, entry);
        pageId = QString::fromUtf8(desktop.call("create", section));
        if (pageId.isEmpty()) fail(tr("OneNote did not return the new page identifier."));
        entry.insert("page", pageId);
        ledger.put(row, entry);
        keys.insert(device->key);
        index.add(pageId, device->text.title, marker);
    }
    if (pageId.isEmpty()) {
        noteNotice(result, oid, tr("A previous page creation was interrupted before OneNote returned its ID."), true);
        return;
    }
    if (!index.pages.contains(pageId)) {
        noteNotice(result, oid, tr("Its mapped desktop page is missing from the selected section."), true);
        return;
    }
    const auto page = readPage(desktop, pageId, index.pages.value(pageId).timestamp);
    if (!page) {
        noteNotice(result, oid, tr("The desktop page contains unsupported content."), false);
        return;
    }

    auto pending = entry.value("pending").toObject();
    const bool creating = pending.value("direction") == "create";
    if (page->marker != marker && (!creating || !page->marker.isEmpty())) {
        noteNotice(result, oid, tr("The mapped desktop page has a different mobile note marker."), true);
        return;
    }
    if (pending.isEmpty()) {
        const auto baseline = unpack(entry.value("baseline"));
        switch (decide(baseline, device->text, page->text)) {
        case Action::unchanged:
            if (baseline != device->text) checkpoint(ledger, row, entry, device->text);
            ++result.unchanged;
            return;
        case Action::conflict:
            noteNotice(result, oid, tr("Both versions changed. Both were kept."), true);
            result.versions.append({oid, device->text, page->text});
            return;
        case Action::sendToDesktop:
            pending = {{"direction", "desktop"}, {"before", pack(page->text)}, {"wanted", pack(device->text)}};
            break;
        case Action::sendToMobile:
            pending = {{"direction", "mobile"}, {"before", pack(device->text)}, {"wanted", pack(page->text)}};
            break;
        }
        if (device->text.title != page->text.title) {
            noteNotice(result, oid, tr("Title changes are outside this plain-text sync format."), false);
            return;
        }
        if (pending.value("direction") == "mobile" && replaceMobileText(packet, page->text).isEmpty()) {
            noteNotice(result, oid, tr("The desktop text is outside this plain-text sync format."), false);
            return;
        }
        if (pending.value("direction") == "desktop" &&
            device->text.body.count(u'\n') + 1 < page->paragraphIds.size()) {
            noteNotice(result, oid, tr("The mobile edit removes desktop paragraphs. The desktop page was kept."), false);
            return;
        }
        entry.insert("pending", pending);
        ledger.put(row, entry);
    }

    const auto direction = pending.value("direction").toString();
    if (direction != "mobile" && direction != "desktop" && direction != "create")
        fail(tr("The saved OneNote checkpoint is invalid."));
    const auto before = unpack(pending.value("before"));
    const auto wanted = unpack(pending.value("wanted"));
    const bool onMobile = direction == "mobile";
    const auto& source = onMobile ? page->text : device->text;
    const auto& target = onMobile ? device->text : page->text;
    if (device->text == page->text) {
        if (page->marker.isEmpty()) {
            result.usedDesktopPreflight |= page->date == 0;
            if (!desktop.write(pageId, pageXml(pageId, *page, page->text, marker), page->expected, page->date)) {
                noteNotice(result, oid, tr("The desktop page changed before the write. Both were kept."), true);
                return;
            }
            const auto actual = readPage(desktop, pageId, {});
            if (!actual || actual->marker != marker || actual->text != wanted)
                fail(tr("Could not confirm the mobile note marker in desktop OneNote."));
        }
        checkpoint(ledger, row, entry, source);
        ++result.unchanged;
        return;
    }
    if (source != wanted || target != before) {
        noteNotice(result, oid, tr("A version changed during the previous attempt. Both were kept."), true);
        result.versions.append({oid, device->text, page->text});
        return;
    }

    if (onMobile) {
        const auto output = replaceMobileText(packet, wanted);
        if (output.isEmpty() || !mobile.write(oid, packet, output)) {
            noteNotice(result, oid, tr("The mobile note changed before the write. Both were kept."), true);
            return;
        }
        const auto actual = decodeMobile(mobile.read(oid));
        if (!actual || actual->key != device->key || actual->text != wanted)
            fail(tr("Could not confirm the new text on OneNote Mobile."));
        ++result.mobile;
    } else {
        result.usedDesktopPreflight |= page->date == 0;
        if (!desktop.write(pageId, pageXml(pageId, *page, wanted, marker), page->expected, page->date)) {
            noteNotice(result, oid, tr("The desktop page changed before the write. Both were kept."), true);
            return;
        }
        const auto actual = readPage(desktop, pageId, {});
        if (!actual || actual->text != wanted || actual->marker != marker)
            fail(tr("Could not confirm the new text and mobile note marker in desktop OneNote."));
        ++result.desktop;
    }
    checkpoint(ledger, row, entry, wanted);
}
} // namespace

bool available() {
#ifdef FRONDLY_ONENOTE
    return QFileInfo(helper("desktop.exe")).isFile() && QFileInfo(helper("mobile.exe")).isFile();
#else
    return false;
#endif
}

QList<Section> sections(const QString& prefix, QString& error) {
    try {
        Desktop desktop(QFileInfo(prefix).canonicalFilePath());
        return localSections(desktop);
    } catch (const Failure& failure) {
        error = failure.text;
        return {};
    }
}

Result sync(const Target& target) {
    Result result;
    try {
        const auto prefix = QFileInfo(target.prefix).canonicalFilePath();
        const auto path = QFileInfo(target.socket).canonicalFilePath();
        if (prefix.isEmpty() || path.isEmpty() || target.section.id.isEmpty())
            fail(tr("Choose a Wine prefix, local notebook section and private Frond RAPI socket."));
        const auto dataRoot = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
        const auto library = dataRoot + "/onenote";
        const auto userRuntime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        const auto runtime = userRuntime + "/frondly";
        if (dataRoot.isEmpty() || userRuntime.isEmpty() || !QDir().mkpath(library) || !QDir().mkpath(runtime))
            fail(tr("Could not open Frondly’s OneNote sync state folder."));
        const auto key = lockKey(prefix.toUtf8() + '\n' + target.section.id.toUtf8());
        QLockFile desktopLock(runtime + "/onenote-" + key + ".lock");
        acquire(desktopLock);
        QLockFile deviceLock(runtime + "/rapi-" + lockKey(path.toUtf8()) + ".lock");
        acquire(deviceLock);
        Desktop desktop(prefix);
        const auto sections = localSections(desktop);
        const auto destination = std::find_if(sections.begin(), sections.end(),
            [&target](const Section& section) { return section.id == target.section.id; });
        if (destination == sections.end()) fail(tr("Open the selected local notebook in OneNote and try again."));
        SectionIndex index(desktop, destination->id);
        Mobile mobile(path);
        Ledger ledger(library + '/' + key + ".json");
        const auto deviceId = mobile.identity();
        ledger.bind(deviceId);
        const auto ids = mobile.list();
        QSet<QString> keys;
        for (const auto& value : ledger.notes) keys.insert(value.toObject().value("key").toString());
        for (const auto id : ids) {
            checkCancellation();
            syncRecord(ledger, desktop, mobile, id, destination->id, deviceId, index, keys, result);
        }
        for (auto entry = ledger.notes.begin(); entry != ledger.notes.end(); ++entry) {
            if (!ids.contains(entry.key().toUInt()))
                noteNotice(result, entry.key().toUInt(), tr("The mobile note is missing. The desktop page was kept."), false);
        }
    } catch (const Failure& failure) {
        result.error = failure.text;
    }
    return result;
}

} // namespace oneNote
