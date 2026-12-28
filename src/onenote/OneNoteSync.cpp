#include "OneNoteLink.h"
#include "ConnectedHandheld.h"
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
#include <QScopedValueRollback>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QXmlStreamReader>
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
// The helper has the same limit.
constexpr quint32 maxNotes = 16384;
const auto temporaryPath = QStringLiteral("\\Temp\\frondly-note-");
const auto deviceIdPath = QStringLiteral("\\frondly-onenote-device.id");
const auto schema2007 = QStringLiteral("http://schemas.microsoft.com/office/onenote/2007/onenote");
const auto markerName = QStringLiteral("Frondly.MobileNote");

QString tr(const char* text) { return QCoreApplication::translate("OneNoteSync", text); }

[[noreturn]] void fail(const QString& text) { throw Failure{text}; }

QString helper(const QString& name) {
    return QDir(frondlyHelperDirectory("onenote-helpers")).filePath(name);
}

QString token() { return QUuid::createUuid().toString(QUuid::Id128); }

// A stop waits while this is set: for a note being written, as a page whose creation is cut off needs an answer from
// the user, and for clearing files off the handheld.
thread_local bool finishing = false;

void checkCancellation() {
    if (!finishing && QThread::currentThread()->isInterruptionRequested()) fail(tr("OneNote sync stopped."));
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

class Socket : public HandheldFiles {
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
            fail(connected() ? tr("Could not send a request to Frond.") : tr("The Frond emulator disconnected."));
        QJsonObject result;
        do {
            const auto reply = line(socket, buffer, timeout, [this](int ms) { socket.waitForReadyRead(ms); },
                [this] { return connected(); });
            if (reply.isEmpty()) fail(connected() ? tr("The Frond emulator did not reply.") : tr("The Frond emulator disconnected."));
            result = QJsonDocument::fromJson(reply).object();
            // A stop can leave the reply to an earlier request unread.
        } while (result.value("id").toInt() > 0 && result.value("id").toInt() < counter);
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

    std::optional<QByteArray> get(const QString& path) override {
        const auto reply = request("get", path);
        if (reply.value("kind") == "guest" && reply.value("code").toInt() == 2) return {};
        expect(reply);
        const auto data = QByteArray::fromBase64Encoding(reply.value("data").toString().toLatin1(),
                                                          QByteArray::AbortOnBase64DecodingErrors);
        if (!data) fail(tr("Frond returned invalid file data."));
        return *data;
    }

    void put(const QString& path, const QByteArray& bytes) override {
        expect(request("put", path, {{"data", QString::fromLatin1(bytes.toBase64())}}));
    }

    void run(const QString& path, const QString& args, bool& running) override {
        const auto reply = request("exec", path, {{"args", args}});
        running = reply.value("ok").toBool() && reply.value("launched").toBool();
        expect(reply);
        if (!running) fail(tr("Could not start the OneNote Mobile helper."));
    }

    // Windows CE keeps a program's file locked until it has closed, just after its reply appears.
    void remove(const QString& path) override {
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (attempt) QThread::msleep(200);
            const auto reply = request("remove", path);
            if (reply.value("ok").toBool() || reply.value("kind") == "disconnected" ||
                (reply.value("kind") == "guest" && reply.value("code").toInt() == 2)) return;
        }
    }

private:
    bool connected() const { return socket.state() == QLocalSocket::ConnectedState; }

    QLocalSocket socket;
    QByteArray buffer;
    int counter{0};
};

void appendWord(QByteArray& bytes, quint32 value) {
    const auto end = bytes.size();
    bytes.resize(end + 4);
    qToLittleEndian(value, bytes.data() + end);
}

class Mobile : public MobileLink {
public:
    Mobile(std::unique_ptr<HandheldFiles> handheld, const QByteArray& executable, int wait)
        : handheld(std::move(handheld)), executable(executable), wait(wait) {}

    QString identity() override {
        const auto existing = handheld->get(deviceIdPath);
        // A link cut while saving a new identifier can leave the file empty.
        if (existing && !existing->isEmpty()) {
            static const QRegularExpression idPattern(R"(\A[0-9a-f]{32}\z)");
            const auto id = QString::fromLatin1(*existing);
            if (idPattern.match(id).hasMatch()) return id;
            fail(tr("The Windows Mobile OneNote device identifier is invalid."));
        }
        const auto id = token();
        handheld->put(deviceIdPath, id.toLatin1());
        if (handheld->get(deviceIdPath) != id.toLatin1()) fail(tr("Could not save the mobile device identifier."));
        return id;
    }

    MobileList list() override { return mobileList(call(1, 0)); }

    QByteArray read(quint32 oid) override {
        const auto result = call(2, oid);
        if (result.word(MobileReply::stage) == 10 && !result.word(MobileReply::setupResult) &&
            result.word(MobileReply::packetResult) == 0x80040002) return {};
        if (result.word(MobileReply::stage) != 10 || result.word(MobileReply::setupResult) ||
            result.word(MobileReply::resetResult) ||
            result.word(MobileReply::packetResult) != 0x00140001 || !result.word(MobileReply::count))
            fail(tr("Could not read OneNote Mobile note %1.").arg(oid));
        return result.word(MobileReply::count) == 1 ? result.payload : QByteArray{};
    }

    bool write(quint32 oid, const QByteArray& expected, const QByteArray& contents) override {
        const auto result = call(3, oid, expected + contents);
        if (result.word(MobileReply::setupResult) == 0x80040001) return false;
        if (result.word(MobileReply::stage) != 10 || result.word(MobileReply::setupResult) ||
            result.word(MobileReply::resetResult) ||
            result.word(MobileReply::packetResult) || result.word(MobileReply::count) != 1 ||
            (result.word(MobileReply::newOid) && result.word(MobileReply::newOid) != oid))
            fail(tr("Could not write OneNote Mobile note %1.").arg(oid));
        return true;
    }

private:
    // One helper run's files on the handheld. They hold note text, so they go however the run ends.
    struct HelperFiles {
        HandheldFiles& handheld;
        const QString path;
        bool running{false};

        ~HelperFiles() {
            const QScopedValueRollback finish(finishing, true);
            try {
                // The helper has its input open until it's done, and only then leaves its output.
                QElapsedTimer clock;
                clock.start();
                while (running && clock.elapsed() < 5000) {
                    if (handheld.get(path + ".out")) break;
                    QThread::msleep(200);
                }
                for (const auto* ending : {".out", ".in", ".tmp", ".exe"}) handheld.remove(path + ending);
            } catch (const Failure&) {
                // The next helper run clears what is left.
            }
        }
    };

    MobileReply call(quint32 action, quint32 oid, const QByteArray& packets = {}) {
        const auto unique = token();
        const auto path = temporaryPath + unique;
        QByteArray input;
        appendWord(input, action);
        appendWord(input, oid);
        appendWord(input, 0);  // The helper picks the partner number.
        input += QByteArray::fromHex("0e000000000000008e120000e8030000");
        input += packets;
        HelperFiles files{*handheld, path};
        handheld->put(path + ".exe", executable);
        handheld->put(path + ".in", input);
        checkCancellation();
        files.running = true;
        handheld->run(path + ".exe", unique, files.running);
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < wait) {
            checkCancellation();
            if (auto output = handheld->get(path + ".out")) {
                files.running = false;
                return parseMobileReply(*output);
            }
            QThread::msleep(400);
        }
        files.running = false;
        fail(tr("The OneNote Mobile helper did not reply. Check that OneNote Mobile is installed and the handheld is awake."));
    }

    const std::unique_ptr<HandheldFiles> handheld;
    const QByteArray executable;
    const int wait;
};

} // namespace

// The page changed before the write, found by the helper or by OneNote.
bool pageChanged(const QByteArray& reply) {
    return reply == "frondly error 800704d5" || reply == "frondly error 80042010";
}

namespace {
class Desktop : public DesktopLink {
public:
    explicit Desktop(const QString& prefix) {
        if (!QFileInfo(prefix + "/system.reg").isFile() || !QFileInfo(prefix + "/drive_c").isDir())
            fail(tr("Choose an existing Wine prefix with OneNote installed."));
        const auto wine = QStandardPaths::findExecutable("wine");
        if (wine.isEmpty()) fail(tr("Wine is required to open the selected OneNote installation."));
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("WINEPREFIX", prefix);
        process.setProcessEnvironment(environment);
        process.setProcessChannelMode(QProcess::ForwardedErrorChannel);
        process.start(wine, {helper("desktop.exe")});
        if (!process.waitForStarted(timeout)) fail(tr("Could not start the OneNote desktop helper."));
        const auto reply = read();
        if (reply != "frondly ready") fail(tr("Could not open OneNote (%1).").arg(QString::fromLatin1(reply)));
    }

    ~Desktop() override {
        if (process.state() == QProcess::NotRunning) return;
        process.closeWriteChannel();
        if (!process.waitForFinished(1500)) {
            process.kill();
            process.waitForFinished(5000);
        }
    }

    QByteArray call(const QByteArray& op, const QString& text = {}) override {
        QByteArray request = op;
        if (!text.isEmpty()) request += ' ' + text.toUtf8().toHex();
        return send(request, op);
    }

    // The helper marks the page as soon as it's made, so it can be found again if the reply is lost.
    QString create(const QString& section, const QString& marker, const QString& schema) override {
        const auto page = QString("<one:Page xmlns:one=\"%1\" ID=\"{page}\">"
            "<one:Meta name=\"%2\" content=\"%3\"/></one:Page>")
            .arg(schema, markerName, marker);
        return QString::fromUtf8(send("create " + section.toUtf8().toHex() + ' ' + page.toUtf8().toHex(), "create"));
    }

    bool write(const QString& id, const QString& changes, const QByteArray& expected, double date) override {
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
            fail(tr("Could not send a request to OneNote."));
        const auto reply = read();
        if (allowRetry && pageChanged(reply)) return "retry";
        if (!reply.startsWith("frondly ok "))
            throw DesktopError{{tr("OneNote could not %1 (%2).").arg(QString::fromLatin1(op),
                                   QString::fromLatin1(reply))},
                               reply.mid(14).toUInt(nullptr, 16)};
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
    const auto parsed = doc.setContent(bytes,
        QDomDocument::ParseOptions(QDomDocument::ParseOption::UseNamespaceProcessing) |
        QDomDocument::ParseOption::PreserveSpacingOnlyNodes);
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

// The HTML in a T element. OneNote puts it in a CDATA section, so spacing around that is only layout.
QString markupText(const QDomElement& element) {
    QString text, sections;
    bool cdata = false;
    for (auto node = element.firstChild(); !node.isNull(); node = node.nextSibling()) {
        if (node.isCDATASection()) {
            cdata = true;
            sections += node.nodeValue();
        } else {
            if (!node.nodeValue().trimmed().isEmpty()) sections += node.nodeValue();
            text += node.nodeValue();
        }
    }
    return cdata ? sections : text;
}

// Text as HTML in an XML text node. OneNote folds spaces at the ends and in runs unless they're in a spacerun span.
// OneNote 2010 only keeps non-breaking spaces in one, and OneNote 2007 only keeps ordinary ones.
QString textXml(const QString& text, const QString& schema) {
    static const QRegularExpression spaces("^ +| +$|  +");
    const QString space = schema == schema2007 ? " " : "&nbsp;";
    QString html;
    qsizetype end = 0;
    for (auto matches = spaces.globalMatch(text); matches.hasNext();) {
        const auto match = matches.next();
        html += text.mid(end, match.capturedStart() - end).toHtmlEscaped() +
            QString("<span style='mso-spacerun:yes'>%1</span>").arg(space.repeated(match.capturedLength()));
        end = match.capturedEnd();
    }
    return (html + text.mid(end).toHtmlEscaped()).toHtmlEscaped();
}

std::optional<QString> plainHtml(QString html, bool lineEnds) {
    // OneNote ends the line after a break as well, 2010 twice.
    if (!lineEnds)
        html.replace(QRegularExpression("(<br\\s*/?>)\n+", QRegularExpression::CaseInsensitiveOption), "\\1");
    html.replace(QRegularExpression("<br\\s*/?>", QRegularExpression::CaseInsensitiveOption), "\n");
    html.remove(QRegularExpression("<span\\s*>", QRegularExpression::CaseInsensitiveOption));
    html.remove(QRegularExpression("</span\\s*>", QRegularExpression::CaseInsensitiveOption));
    html.replace("&nbsp;", "&#160;");
    QXmlStreamReader reader(QString("<text>%1</text>").arg(html));
    reader.readNextStartElement();
    const auto value = reader.readElementText();
    while (!reader.atEnd()) reader.readNext();
    if (reader.hasError()) return {};
    if (!isPlainText(value)) return {};
    return value;
}

struct Page {
    Text text;
    // The body as Frondly 0.6.0 read it, with the line ends OneNote puts after a line break.
    QString oldBody;
    QString outlineId;
    QStringList paragraphIds;
    double date{0};
    QByteArray expected;
    QString marker;
    QString schema;
};

QString mobileMarker(const QDomElement& root) {
    for (const auto& tag : children(root, "Meta")) {
        if (tag.attribute("name") == markerName) return tag.attribute("content");
    }
    return {};
}

std::optional<Page> readPage(DesktopLink& desktop, const QString& id, const QString& hierarchyTimestamp) {
    Page page;
    page.expected = desktop.call("read", id);
    if (page.expected.size() > 256 * 1024) return {};
    const auto root = xml(page.expected).documentElement();
    if (root.localName() != "Page" || root.attribute("ID") != id) return {};
    page.marker = mobileMarker(root);
    page.schema = root.namespaceURI();
    auto date = QDateTime::fromString(root.attribute("lastModifiedTime"), Qt::ISODateWithMs);
    if (!date.isValid()) date = QDateTime::fromString(hierarchyTimestamp, Qt::ISODateWithMs);
    if (date.isValid()) page.date = date.toMSecsSinceEpoch() / 86400000.0 + 25569;
    // OneNote 2007 puts what all the text has in common on the page, title or outline.
    if (!isPlainDesktopStyle(false, root.attribute("style"))) return {};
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
        if (!isPlainDesktopStyle(kind == "Title", child.attribute("style"))) return {};
        QStringList values, oldValues;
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
            QString text, oldText;
            for (const auto& markup : children(item)) {
                if (markup.localName() != "T" || markup.hasAttributes()) return {};
                if (!children(markup).isEmpty()) return {};
                const auto html = markupText(markup);
                const auto parsed = plainHtml(html, false), old = plainHtml(html, true);
                if (!parsed || !old) return {};
                text += *parsed;
                oldText += *old;
            }
            if (kind == "Outline") {
                const auto id = item.attribute("objectID");
                if (id.isEmpty() || page.paragraphIds.contains(id)) return {};
                page.paragraphIds.append(id);
            }
            values.append(text);
            oldValues.append(oldText);
        }
        if (kind == "Title") {
            if (values.size() > 1 || values.join(u'\n').contains(u'\n')) return {};
            page.text.title = values.join(u'\n');
        } else {
            page.text.body = values.join(u'\n');
            page.oldBody = oldValues.join(u'\n');
        }
    }
    return page;
}

QString pageXml(const QString& id, const Page& before, const Text& desired, const QString& marker) {
    const auto outline = before.outlineId.isEmpty() ? QString{} :
        QString(" objectID=\"%1\"").arg(before.outlineId.toHtmlEscaped());
    const auto title = before.text.title == desired.title ? QString{} :
        QString("<one:Title><one:OE><one:T>%1</one:T></one:OE></one:Title>")
            .arg(textXml(desired.title, before.schema));
    QString content;
    if (before.text.body != desired.body) {
        QString body;
        const auto lines = desired.body.split(u'\n');
        for (int i = 0; i < lines.size(); ++i) {
            const auto id = before.paragraphIds.value(i);
            const auto paragraph = id.isEmpty() ? QString{} :
                QString(" objectID=\"%1\"").arg(id.toHtmlEscaped());
            body += QString("<one:OE%1><one:T>%2</one:T></one:OE>")
                .arg(paragraph, textXml(lines[i], before.schema));
        }
        content = QString("<one:Outline%1><one:OEChildren>%2</one:OEChildren></one:Outline>").arg(outline, body);
    }
    const auto metadata = before.marker.isEmpty() ?
        QString("<one:Meta name=\"%1\" content=\"%2\"/>").arg(markerName, marker) : QString{};
    return QString("<one:Page xmlns:one=\"%1\" ID=\"%2\">%3%4%5</one:Page>")
        .arg(before.schema, id.toHtmlEscaped(), metadata, title, content);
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

    void remove(const QString& oid) {
        notes.remove(oid);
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
    SectionIndex(DesktopLink& desktop, const QString& section) : desktop(desktop) {
        const auto root = xml(desktop.call("pages", section)).documentElement();
        if (root.localName() != "Section" || root.attribute("ID") != section)
            fail(tr("Could not read the selected OneNote section."));
        schema = root.namespaceURI();
        for (const auto& page : children(root, "Page"))
            pages.insert(page.attribute("ID"), {page.attribute("name"), page.attribute("lastModifiedTime")});
    }

    bool collision(const QString& title, const QString& marker) {
        for (const auto& page : pages) {
            if (page.title.compare(title, Qt::CaseInsensitive) == 0) return true;
        }
        return !marked(marker).isEmpty();
    }

    QStringList marked(const QString& marker) {
        if (!scanned) {
            for (auto page = pages.cbegin(); page != pages.cend(); ++page) {
                const auto contents = desktop.call("read", page.key());
                const auto value = mobileMarker(xml(contents).documentElement());
                if (!value.isEmpty()) markers.insert(value, page.key());
            }
            scanned = true;
        }
        return markers.values(marker);
    }

    void add(const QString& id, const QString& title, const QString& marker) {
        pages.insert(id, {title, {}});
        markers.insert(marker, id);
    }

    QMap<QString, SectionPage> pages;
    // The XML namespace of the OneNote version that answered. Changes are sent back in it.
    QString schema;

private:
    DesktopLink& desktop;
    QMultiMap<QString, QString> markers;
    bool scanned{false};
};

QString markerFor(const QString& deviceId, const QString& row, const QString& key) {
    return lockKey(deviceId.toUtf8() + '\n' + row.toLatin1() + '\n' + key.toUtf8());
}

// OneNote's own codes for a request it turned down. Any other error can come after the page was made.
bool creationRefused(quint32 code) {
    return code == 0x80070057 || (code >= 0x80042000 && code <= 0x80042014) || code == 0x80042030;
}

void syncRecord(Ledger& ledger, DesktopLink& desktop, MobileLink& mobile, quint32 oid, const QString& section,
                const QString& deviceId, SectionIndex& index, QSet<QString>& keys, std::optional<Choice> choice,
                Result& result) {
    const auto row = QString::number(oid);
    QByteArray packet;
    try {
        packet = mobile.read(oid);
    } catch (const Failure&) {
        const auto now = mobile.list();
        if (!now.complete || now.ids.contains(oid)) throw;
        noteNotice(result, oid, tr("It was removed from the mobile during the sync."), false);
        return;
    }
    const auto keepOriginal = [&] {
        if (packet.isEmpty()) return;
        if (packet.size() > 32*1024*1024-result.originalBytes || result.originals.size()>=512) {
            result.notices.append(tr("Mobile note %1 is too large for the remaining export space.").arg(oid));
            return;
        }
        result.originals.insert(oid, packet);
        result.originalBytes += packet.size();
    };
    const auto device = decodeMobile(packet);
    if (!device) {
        keepOriginal();
        noteNotice(result, oid, tr("Unsupported note format."), false);
        return;
    }
    auto entry = ledger.notes.value(row).toObject();
    bool known = ledger.notes.contains(row);
    QString pageId = entry.value("page").toString();
    bool leftOut = entry.value("leftOut").toBool();
    if (leftOut && entry.value("key").toString() != device->key) {
        // The mobile gave the number to another note.
        ledger.remove(row);
        keys.remove(entry.value("key").toString());
        entry = {};
        known = leftOut = false;
    }
    if (leftOut || (entry.value("pending")["direction"] == "create" && !index.pages.contains(pageId))) {
        const auto found = leftOut ? QStringList{} :
            index.marked(markerFor(deviceId, row, entry.value("key").toString()));
        if (found.size() == 1) {
            pageId = found.first();
            entry.insert("page", pageId);
            ledger.put(row, entry);
        } else if (choice == Choice::tryAgain) {
            ledger.remove(row);
            keys.remove(entry.value("key").toString());
            known = false;
        } else {
            const bool out = leftOut || choice == Choice::leaveOut;
            if (out && !leftOut) ledger.put(row, {{"key", device->key}, {"leftOut", true}});
            noteNotice(result, oid, out ? tr("Left out.") :
                tr("Its desktop page may not have been created. Choose what to do with it."), !out);
            result.interrupted.append({oid, device->text, out});
            return;
        }
    }
    if (!known && keys.contains(device->key)) {
        noteNotice(result, oid, tr("Its mobile note identity is already mapped."), true);
        return;
    }
    if (known && entry.value("key").toString() != device->key) {
        noteNotice(result, oid, tr("Its mobile note identity changed."), true);
        return;
    }

    const auto marker = markerFor(deviceId, row, device->key);
    checkCancellation();
    const QScopedValueRollback finish(finishing, true);
    if (!known) {
        if (index.collision(device->text.title, marker)) {
            noteNotice(result, oid, tr("An existing desktop page may belong to this note. Both were kept."), true);
            return;
        }
        entry = {{"key", device->key}, {"pending", QJsonObject{
            {"direction", "create"}, {"before", pack({})}, {"wanted", pack(device->text)}}}};
        ledger.put(row, entry);
        try {
            pageId = desktop.create(section, marker, index.schema);
        } catch (const DesktopError& error) {
            if (creationRefused(error.code)) ledger.remove(row);
            throw;
        }
        if (pageId.isEmpty()) fail(tr("OneNote did not return the new page identifier."));
        entry.insert("page", pageId);
        ledger.put(row, entry);
        keys.insert(device->key);
        index.add(pageId, device->text.title, marker);
    }
    if (!index.pages.contains(pageId)) {
        noteNotice(result, oid, tr("Its mapped desktop page is missing from the selected section."), true);
        return;
    }
    auto page = readPage(desktop, pageId, index.pages.value(pageId).timestamp);
    if (!page) {
        keepOriginal();
        noteNotice(result, oid, tr("The desktop page contains unsupported content."), false);
        return;
    }

    auto pending = entry.value("pending").toObject();
    const bool creating = pending.value("direction") == "create";
    if (page->marker != marker && (!creating || !page->marker.isEmpty())) {
        noteNotice(result, oid, tr("The mapped desktop page has a different mobile note marker."), true);
        return;
    }
    auto baseline = unpack(creating ? pending.value("before") : entry.value("baseline"));
    if (!pending.isEmpty()) {
        // An interrupted write either reached its target or left it alone. Edits made since are compared as usual.
        const auto direction = pending.value("direction").toString();
        if (direction != "mobile" && direction != "desktop" && direction != "create")
            fail(tr("The saved OneNote checkpoint is invalid."));
        const auto wanted = unpack(pending.value("wanted"));
        if ((direction == "mobile" ? device->text : page->text) == wanted) baseline = wanted;
    }
    // Frondly 0.6.0 synced more line breaks than the page has. Without a new edit, the note and the page stay as they are.
    if (!entry.value("breaks").toBool() && page->oldBody == baseline.body) page->text.body = page->oldBody;
    else entry.insert("breaks", true);
    const auto action = decide(baseline, device->text, page->text);
    if (action == Action::conflict) {
        noteNotice(result, oid, tr("Both versions changed. Both were kept."), true);
        result.versions.append({oid, device->text, page->text});
        return;
    }
    if (action == Action::unchanged) {
        if (page->marker.isEmpty()) {
            result.usedDesktopPreflight |= page->date == 0;
            if (!desktop.write(pageId, pageXml(pageId, *page, page->text, marker), page->expected, page->date)) {
                noteNotice(result, oid, tr("The desktop page changed before the write. Both were kept."), true);
                return;
            }
            const auto actual = readPage(desktop, pageId, {});
            if (!actual || actual->marker != marker || actual->text != page->text) {
                noteNotice(result, oid, tr("Could not confirm the mobile note marker in desktop OneNote."), true);
                return;
            }
        }
        if (!pending.isEmpty() || baseline != device->text) checkpoint(ledger, row, entry, device->text);
        ++result.unchanged;
        return;
    }
    const bool onMobile = action == Action::sendToMobile;
    if (!creating && device->text.title != page->text.title) {
        noteNotice(result, oid, tr("Title changes are outside this plain-text sync format."), false);
        return;
    }
    if (onMobile && replaceMobileText(packet, page->text).isEmpty()) {
        noteNotice(result, oid, tr("The desktop text is outside this plain-text sync format."), false);
        return;
    }
    if (!onMobile && device->text.body.count(u'\n') + 1 < page->paragraphIds.size()) {
        noteNotice(result, oid, tr("The mobile edit removes desktop paragraphs. The desktop page was kept."), false);
        return;
    }
    const auto wanted = onMobile ? page->text : device->text;
    pending = {{"direction", onMobile ? "mobile" : creating ? "create" : "desktop"},
        {"before", pack(onMobile ? device->text : page->text)}, {"wanted", pack(wanted)}};
    if (onMobile || !creating) entry.insert("baseline", pack(baseline));
    if (entry.value("pending") != pending) {
        entry.insert("pending", pending);
        ledger.put(row, entry);
    }

    if (onMobile) {
        const auto output = replaceMobileText(packet, wanted);
        if (output.isEmpty() || !mobile.write(oid, packet, output)) {
            noteNotice(result, oid, tr("The mobile note changed before the write. Both were kept."), true);
            return;
        }
        const auto actual = decodeMobile(mobile.read(oid));
        if (!actual || actual->key != device->key || actual->text != wanted) {
            noteNotice(result, oid, tr("Could not confirm the new text on OneNote Mobile."), true);
            return;
        }
        ++result.mobile;
    } else {
        result.usedDesktopPreflight |= page->date == 0;
        if (!desktop.write(pageId, pageXml(pageId, *page, wanted, marker), page->expected, page->date)) {
            noteNotice(result, oid, tr("The desktop page changed before the write. Both were kept."), true);
            return;
        }
        const auto actual = readPage(desktop, pageId, {});
        if (!actual || actual->text != wanted || actual->marker != marker) {
            noteNotice(result, oid, tr("Could not confirm the new text in desktop OneNote."), true);
            return;
        }
        ++result.desktop;
    }
    entry.insert("breaks", true);
    checkpoint(ledger, row, entry, wanted);
}
} // namespace

QList<Section> localSections(DesktopLink& desktop) {
    QList<Section> result;
    collectSections(xml(desktop.call("hierarchy")).documentElement(), {}, false, result);
    return result;
}

std::unique_ptr<MobileLink> openMobile(std::unique_ptr<HandheldFiles> handheld, const QByteArray& helper, int wait) {
    return std::make_unique<Mobile>(std::move(handheld), helper, wait);
}

std::unique_ptr<MobileLink> openMobile(const QString& socket, const QByteArray& helper, int wait) {
    return openMobile(std::make_unique<Socket>(socket), helper, wait);
}

quint32 MobileReply::word(qsizetype index) const { return qFromLittleEndian<quint32>(report.constData() + index * 4); }

MobileReply parseMobileReply(const QByteArray& output) {
    constexpr qsizetype reportSize = MobileReply::words * 4;
    constexpr quint32 magic = 0x4f4e4652, version = 2;
    // Helpers before version 2 ended with a fixed report of 53 words.
    constexpr qsizetype oldReportSize = 53 * 4;
    const auto starts = [&output](qsizetype size) {
        return output.size() >= size && qFromLittleEndian<quint32>(output.constData() + output.size() - size) == magic;
    };
    if (!starts(reportSize)) {
        if (starts(oldReportSize)) fail(tr("The OneNote Mobile helper is from another Frondly version."));
        fail(tr("The OneNote Mobile helper returned an incomplete reply."));
    }
    const MobileReply result{output.left(output.size() - reportSize), output.right(reportSize)};
    if (result.word(MobileReply::version) != version)
        fail(tr("The OneNote Mobile helper is from another Frondly version."));
    if (result.word(MobileReply::setResult) || result.word(MobileReply::sizeResult) || result.word(MobileReply::getResult))
        fail(tr("The installed OneNote Mobile provider did not respond to the setup exchange."));
    return result;
}

MobileList mobileList(const MobileReply& reply) {
    const quint64 count = quint64(reply.word(MobileReply::unchanged)) + reply.word(MobileReply::changed);
    if (reply.word(MobileReply::stage) == 6 && count > maxNotes)
        fail(tr("OneNote Mobile has more than %1 notes.").arg(maxNotes));
    if (reply.word(MobileReply::stage) != 6 || reply.word(MobileReply::findResult) ||
        reply.word(MobileReply::cleanupResult) ||
        reply.word(MobileReply::count) != count || quint64(reply.payload.size()) != count * 4)
        fail(tr("Could not list the OneNote Mobile notes."));
    MobileList list;
    list.complete = !reply.word(MobileReply::more);
    QSet<quint32> seen;
    for (qsizetype i = 0; i < reply.payload.size(); i += 4) {
        const auto id = qFromLittleEndian<quint32>(reply.payload.constData() + i);
        if (!id || seen.contains(id)) fail(tr("OneNote Mobile returned invalid note identifiers."));
        seen.insert(id);
        list.ids.append(id);
    }
    return list;
}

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

void syncSection(DesktopLink& desktop, MobileLink& mobile, const QString& section, const QString& ledgerPath,
                 const Choices& choices, Result& result) {
    SectionIndex index(desktop, section);
    Ledger ledger(ledgerPath);
    const auto deviceId = mobile.identity();
    ledger.bind(deviceId);
    const auto list = mobile.list();
    QSet<QString> keys;
    for (const auto& value : ledger.notes) keys.insert(value.toObject().value("key").toString());
    for (const auto id : list.ids) {
        checkCancellation();
        const auto choice = choices.contains(id) ? std::optional(choices.value(id)) : std::nullopt;
        syncRecord(ledger, desktop, mobile, id, section, deviceId, index, keys, choice, result);
    }
    if (!list.complete) {
        result.notices.append(tr("OneNote Mobile didn't list every note."));
        return;
    }
    const QSet<quint32> listed(list.ids.cbegin(), list.ids.cend());
    QList<quint32> missing;
    for (const auto& row : ledger.notes.keys()) {
        if (!listed.contains(row.toUInt())) missing.append(row.toUInt());
    }
    if (missing.isEmpty()) return;
    // A note can be absent from one list while OneNote Mobile is saving it.
    const auto again = mobile.list();
    if (!again.complete) return;
    for (const auto id : missing) {
        if (again.ids.contains(id)) continue;
        const auto row = QString::number(id);
        if (ledger.notes.value(row)["leftOut"].toBool()) ledger.remove(row);
        else noteNotice(result, id, tr("The mobile note is missing. The desktop page was kept."), false);
    }
}

Result sync(const Target& target, const Choices& choices) {
    Result result;
    try {
        const auto prefix = QFileInfo(target.prefix).canonicalFilePath();
        const auto path = target.handheld ? QString{} : QFileInfo(target.socket).canonicalFilePath();
        if (prefix.isEmpty() || target.section.id.isEmpty()) fail(tr("Choose a Wine prefix and a local notebook section."));
        if (!target.handheld && path.isEmpty()) fail(tr("Choose a private Frond RAPI socket."));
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
        if (!target.handheld) acquire(deviceLock);
        Desktop desktop(prefix);
        const auto sections = localSections(desktop);
        const auto destination = std::find_if(sections.begin(), sections.end(),
            [&target](const Section& section) { return section.id == target.section.id; });
        if (destination == sections.end()) fail(tr("Open the selected local notebook in OneNote and try again."));
        QFile program(helper("mobile.exe"));
        if (!program.open(QIODevice::ReadOnly)) fail(tr("The Windows Mobile OneNote helper is missing."));
        const auto mobile = target.handheld ? openMobile(connectedHandheld(target.handheld), program.readAll())
                                            : openMobile(path, program.readAll());
        syncSection(desktop, *mobile, destination->id, library + '/' + key + ".json", choices, result);
    } catch (const Failure& failure) {
        result.error = failure.text;
    }
    return result;
}

} // namespace oneNote
