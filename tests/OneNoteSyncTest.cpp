#include "onenote/ConnectedHandheld.h"
#include "sync/RapiAccess.h"

#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QThread>
#include <QXmlStreamReader>
#include <QtEndian>

#include <atomic>
#include <initializer_list>

namespace {
QByteArray wrap(const QByteArray& name, const QByteArray& rtf) {
    QByteArray packet(7 + name.size() * 2 + 4, '\0');
    packet[4] = 1;
    qToLittleEndian<quint16>(name.size(), packet.data() + 5);
    for (int i = 0; i < name.size(); ++i)
        qToLittleEndian<quint16>(name[i], packet.data() + 7 + 2 * i);
    qToLittleEndian<quint32>(rtf.size(), packet.data() + packet.size() - 4);
    packet += rtf;
    qToLittleEndian<quint32>(packet.size() - 4, packet.data());
    return packet;
}

QByteArray sample(const QByteArray& body = "First line.", const QByteArray& title = "A mobile note") {
    const QByteArray rtf = "{\\urtf1\\ansi\\ansicpg1252\\deff0\\deflang1033"
        "{\\fonttbl{\\f0\\fswiss\\fcharset0 Tahoma;}}\r\n"
        "{\\*\\generator msftedit 5.50.30.2001;}\\viewkind4\\uc1\\pard\\f0\\fs18 "
        + title + "\\par\r\n" + body + "\\par\r\n}\r\n" + QByteArray(1, '\0');
    return wrap(title + ".00000001.1sp", rtf);
}

int failed = 0;
void check(bool actual, const char* message) {
    if (actual) return;
    ++failed;
    qCritical() << message;
}

using namespace oneNote;

// Just enough of a COM type library for the helper's argument choice, which is built for Windows.
using HRESULT = long;
using UINT = unsigned;
using DISPID = long;
using VARIANT = int;
struct TYPEATTR { UINT cFuncs; };
struct FUNCDESC { DISPID memid; short cParams; };
constexpr bool FAILED(HRESULT result) { return result < 0; }
#include "Arguments.h"

struct TypeInfo {
    TYPEATTR attributes;
    QList<FUNCDESC> functions;
    int held{0};

    explicit TypeInfo(const QList<FUNCDESC>& functions) : attributes{UINT(functions.size())}, functions(functions) {}
    HRESULT GetTypeAttr(TYPEATTR** type) { ++held; *type = &attributes; return 0; }
    void ReleaseTypeAttr(TYPEATTR*) { --held; }
    HRESULT GetFuncDesc(UINT i, FUNCDESC** function) { ++held; *function = &functions[i]; return 0; }
    void ReleaseFuncDesc(FUNCDESC*) { --held; }
};

void checkHelperCalls() {
    const struct { DISPID method; short in2007, in2010; } methods[] = {{0, 3, 4}, {7, 3, 4}, {8, 2, 4}, {4, 3, 3}};
    QList<FUNCDESC> functions2007, functions2010;
    for (const auto& method : methods) {
        functions2007.append({method.method, method.in2007});
        functions2010.append({method.method, method.in2010});
    }
    // Get hierarchy, get page, update page and create page, with the arguments last to first.
    for (const auto& method : methods) {
        for (const bool office2007 : {true, false}) {
            const int wanted = office2007 ? method.in2007 : method.in2010;
            TypeInfo info(office2007 ? functions2007 : functions2010);
            VARIANT values[] = {4, 3, 2, 1};
            VARIANT* arguments = values + 4 - method.in2010;
            UINT count = method.in2010;
            dropExtraArguments(info, method.method, arguments, count);
            check(count == UINT(wanted) && arguments[0] == wanted && arguments[count - 1] == 1 && !info.held,
                  "OneNote gets only the arguments its version has");
        }
    }
    TypeInfo info(functions2007);
    VARIANT value = 1;
    VARIANT* arguments = &value;
    UINT count = 1;
    dropExtraArguments(info, 99, arguments, count);
    check(count == 1 && arguments == &value, "An unknown method keeps its arguments");

    check(pageChanged("frondly error 80042010") && pageChanged("frondly error 800704d5"),
          "A page changed before the write isn't a failure");
    check(!pageChanged("frondly error 80042001") && !pageChanged("frondly ok "), "Other replies aren't a changed page");
}

QByteArray note(const Text& text) {
    auto body = text.body.toUtf8();
    body.replace("\n", "\\par\r\n");
    return sample(body, text.title.toUtf8());
}

const QChar kept(0xE000);
const QChar noBreak(0x00A0);

// What OneNote 2010 did with the HTML in a page update: it folds spaces, except in a spacerun span.
// OneNote 2007 keeps runs of spaces, drops hard spaces from the span and folds the ends.
QString stored(QString html, bool office2007) {
    if (office2007) {
        static const QRegularExpression run2007("<span style='mso-spacerun:yes'>(?:&nbsp;)*( *)</span>");
        for (auto match = run2007.match(html); match.hasMatch(); match = run2007.match(html))
            html.replace(match.capturedStart(), match.capturedLength(), QString(match.capturedLength(1), kept));
        while (html.startsWith(u' ')) html.remove(0, 1);
        while (html.endsWith(u' ')) html.chop(1);
        return html.replace(kept, u' ').replace(noBreak, "&nbsp;");
    }
    static const QRegularExpression run("<span style='mso-spacerun:yes'>((?:&nbsp;)+)</span>");
    for (auto match = run.match(html); match.hasMatch(); match = run.match(html))
        html.replace(match.capturedStart(), match.capturedLength(), QString(match.capturedLength(1) / 6, kept));
    html.replace(QRegularExpression("[ \t\r\n]+"), " ");
    if (html.startsWith(u' ')) html.remove(0, 1);
    if (html.endsWith(u' ')) html.chop(1);
    return html.replace(kept, u' ').replace(noBreak, "&nbsp;");
}

struct FakeDesktop : DesktopLink {
    struct Page { QString title; QStringList lines; QString marker; };
    enum Fault { none, refused, lostBefore, lostAfter, lostUnmarked, unmarked };
    QMap<QString, Page> pages;
    Fault onCreate{none}, onWrite{none};
    int created{0}, writes{0};
    bool office2007{false};
    // A page's exact XML, to use in place of the one made from pages. {id} and {marker} are filled in.
    QString raw;
    QByteArray hierarchy;

    QString schema() const {
        return QString("http://schemas.microsoft.com/office/onenote/%1/onenote").arg(office2007 ? "2007" : "2010");
    }

    QByteArray call(const QByteArray& op, const QString& id) override {
        if (op == "hierarchy") return hierarchy;
        if (op == "read" && !raw.isEmpty())
            return QString(raw).replace("{id}", id).replace("{marker}", pages[id].marker).toUtf8();
        const auto space = QString("xmlns:one=\"%1\"").arg(schema());
        QString xml;
        if (op == "pages") {
            for (auto page = pages.cbegin(); page != pages.cend(); ++page)
                xml += QString("\n\t<one:Page ID=\"%1\" name=\"%2\"/>").arg(page.key(), page->title.toHtmlEscaped());
            return QString("<one:Section %1 ID=\"%2\">%3\n</one:Section>").arg(space, id, xml).toUtf8();
        }
        const auto& page = pages[id];
        if (!page.marker.isEmpty())
            xml += QString("\n\t<one:Meta name=\"Frondly.MobileNote\" content=\"%1\"/>").arg(page.marker);
        xml += QString("\n\t<one:Title>\n\t\t<one:OE>\n\t\t\t<one:T><![CDATA[%1]]></one:T>\n\t\t</one:OE>\n\t</one:Title>")
            .arg(page.title);
        if (!page.lines.isEmpty()) {
            xml += "\n\t<one:Outline objectID=\"o\">\n\t\t<one:OEChildren>";
            for (int i = 0; i < page.lines.size(); ++i)
                xml += QString("\n\t\t\t<one:OE objectID=\"p%1\">\n\t\t\t\t").arg(i) +
                    (plainText ? "<one:T>" + page.lines[i].toHtmlEscaped() + "</one:T>" :
                     "<one:T>\n<![CDATA[" + page.lines[i] + "]]>\n</one:T>") + "\n\t\t\t</one:OE>";
            xml += "\n\t\t</one:OEChildren>\n\t</one:Outline>";
        }
        return QString("<one:Page %1 ID=\"%2\">%3\n</one:Page>").arg(space, id, xml).toUtf8();
    }

    QString create(const QString&, const QString& marker, const QString& used) override {
        check(used == schema(), "A page is created in the schema OneNote answers in");
        if (onCreate == refused) throw DesktopError{{"refused"}, 0x8004200b};
        if (onCreate == lostBefore) throw Failure{"lost"};
        const auto id = QString("page-%1").arg(++created);
        pages[id].marker = onCreate == lostUnmarked || onCreate == unmarked ? QString{} : marker;
        if (onCreate != none && onCreate != unmarked) throw Failure{"lost"};
        return id;
    }

    bool write(const QString& id, const QString& changes, const QByteArray& expected, double) override {
        if (onWrite == lostBefore) throw Failure{"lost"};
        if (expected != call("read", id)) return false;
        auto& page = pages[id];
        QString container;
        for (QXmlStreamReader xml(changes); !xml.atEnd();) {
            if (xml.readNext() != QXmlStreamReader::StartElement) continue;
            const auto name = xml.name().toString();
            check(xml.namespaceUri() == schema(), "A page is changed in the schema OneNote answers in");
            if (name == "Meta") page.marker = xml.attributes().value("content").toString();
            if (name == "Title" || name == "Outline") container = name;
            if (name == "Outline") page.lines.clear();
            if (name != "T") continue;
            const auto text = stored(xml.readElementText(), office2007);
            if (container == "Title") page.title = text;
            else page.lines.append(text);
        }
        ++writes;
        if (onWrite != none) throw Failure{"lost"};
        return true;
    }

    bool plainText{false};
};

struct FakeMobile : MobileLink {
    QMap<quint32, QByteArray> notes;
    QList<MobileList> lists;
    FakeDesktop::Fault onWrite{FakeDesktop::none};
    quint32 gone{0};
    int writes{0};

    QString device{"device"};
    QString identity() override { return device; }
    MobileList list() override {
        return lists.isEmpty() ? MobileList{notes.keys(), true} : lists.takeFirst();
    }
    QByteArray read(quint32 oid) override {
        if (oid == gone) notes.remove(oid);
        if (!notes.contains(oid)) throw Failure{"could not read"};
        return notes[oid];
    }
    bool write(quint32 oid, const QByteArray& expected, const QByteArray& contents) override {
        if (onWrite == FakeDesktop::lostBefore) throw Failure{"lost"};
        if (notes[oid] != expected) return false;
        notes[oid] = contents;
        ++writes;
        if (onWrite != FakeDesktop::none) throw Failure{"lost"};
        return true;
    }
};

struct Bench {
    QTemporaryDir folder;
    FakeDesktop desktop;
    FakeMobile mobile;

    QString ledger() const { return folder.filePath("ledger.json"); }
    Result run(const Choices& choices = {}) {
        Result result;
        try {
            syncSection(desktop, mobile, "section", ledger(), choices, result);
        } catch (const Failure& failure) {
            result.error = failure.text;
        }
        desktop.onCreate = desktop.onWrite = mobile.onWrite = FakeDesktop::none;
        return result;
    }
    QJsonObject entry(int oid) const {
        QFile file(ledger());
        if (!file.open(QIODevice::ReadOnly)) return {};
        return QJsonDocument::fromJson(file.readAll())["notes"][QString::number(oid)].toObject();
    }
};

void checkInterruptedCreation() {
    const Text first{"First", "One."}, edited{"First", "Edited."};
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onCreate = FakeDesktop::refused;
        check(!bench.run().error.isEmpty() && bench.entry(1).isEmpty(), "A refused creation leaves no ledger entry");
        check(bench.run().desktop == 1 && bench.desktop.pages.size() == 1, "A refused creation is repeated by the next sync");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onCreate = FakeDesktop::lostAfter;
        bench.run();
        check(bench.entry(1).contains("pending"), "The attempt is saved before the page is created");
        const auto result = bench.run();
        check(result.desktop == 1 && result.conflicts == 0 && bench.desktop.pages.size() == 1 &&
              bench.desktop.pages["page-1"].lines == QStringList{"One."}, "A marked page is linked after an interruption");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onCreate = FakeDesktop::unmarked;
        const auto result = bench.run();
        check(result.desktop == 1 && !bench.desktop.pages["page-1"].marker.isEmpty() && bench.run().unchanged == 1,
              "A page that couldn't be marked when it was made is marked with its text");
    }
    for (const auto fault : {FakeDesktop::lostBefore, FakeDesktop::lostUnmarked}) {
        const int blank = fault == FakeDesktop::lostUnmarked;
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.mobile.notes[2] = note({"Second", "Two."});
        bench.desktop.onCreate = fault;
        bench.run();
        auto result = bench.run();
        check(result.error.isEmpty() && bench.desktop.pages.size() == 1 + blank,
              "An uncertain creation never makes a second page, and other notes continue");
        check(result.interrupted.size() == 1 && result.interrupted[0].oid == 1 && result.interrupted[0].text == first,
              "An uncertain creation is offered as a choice");
        result = bench.run({{1, Choice::leaveOut}});
        check(result.interrupted.size() == 1 && result.interrupted[0].leftOut && result.conflicts == 0,
              "A note can be left out");
        result = bench.run();
        check(result.interrupted.size() == 1 && result.conflicts == 0 && bench.desktop.pages.size() == 1 + blank,
              "A left-out note stays out");
        result = bench.run({{1, Choice::tryAgain}});
        check(result.desktop == 1 && result.interrupted.isEmpty() && bench.desktop.pages.size() == 2 + blank,
              "Trying again makes one page");
        check(bench.run().unchanged == 2, "The retried note is synced");
        bench.run({{1, Choice::tryAgain}, {2, Choice::leaveOut}});
        check(bench.desktop.pages.size() == 2 + blank && bench.run().unchanged == 2, "A choice doesn't touch a synced note");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onWrite = FakeDesktop::lostBefore;
        bench.run();
        bench.mobile.notes[1] = note(edited);
        const auto result = bench.run();
        check(result.desktop == 1 && result.conflicts == 0 && bench.desktop.pages["page-1"].lines == QStringList{"Edited."},
              "A note edited after its blank page was made is still filled in");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onWrite = FakeDesktop::lostAfter;
        bench.run();
        bench.mobile.notes[1] = note(edited);
        const auto result = bench.run();
        check(result.desktop == 1 && bench.desktop.pages["page-1"].lines == QStringList{"Edited."} && bench.run().unchanged == 1,
              "A note edited after its page was filled goes to the desktop");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onWrite = FakeDesktop::lostAfter;
        bench.run();
        bench.mobile.notes[1] = note(edited);
        bench.desktop.onWrite = FakeDesktop::lostBefore;
        bench.run();
        bench.mobile.notes[1] = note(first);
        bench.desktop.pages["page-1"].lines = {"Desktop edit."};
        bench.mobile.onWrite = FakeDesktop::lostBefore;
        bench.run();
        bench.run();
        check(bench.desktop.pages["page-1"].lines == QStringList{"Desktop edit."} &&
              decodeMobile(bench.mobile.notes[1])->text.body == "Desktop edit.",
              "A desktop edit survives several interruptions of a new note");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onWrite = FakeDesktop::lostBefore;
        bench.run();
        bench.desktop.pages.clear();
        check(bench.run().interrupted.size() == 1 && bench.desktop.pages.isEmpty(), "Deleting the blank page gives a choice");
        check(bench.run({{1, Choice::tryAgain}}).desktop == 1, "The deleted blank page can be made again");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onCreate = FakeDesktop::lostAfter;
        bench.run();
        bench.desktop.pages["copy"] = bench.desktop.pages["page-1"];
        check(bench.run().interrupted.size() == 1 && bench.desktop.writes == 0, "Two marked pages are never guessed between");
    }
    for (const bool reused : {false, true}) {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.mobile.notes[2] = note({"Second", "Two."});
        bench.desktop.onCreate = FakeDesktop::lostBefore;
        bench.run();
        bench.run({{1, Choice::leaveOut}});
        if (reused) {
            bench.mobile.notes[1] = note({"Other", "New."});
            const auto result = bench.run();
            check(result.desktop == 1 && result.interrupted.isEmpty() && result.notices.isEmpty() && bench.desktop.pages.size() == 2 &&
                  bench.run().unchanged == 2, "A new note with a left-out note's number is synced");
            continue;
        }
        bench.mobile.notes.remove(1);
        bench.mobile.lists = {MobileList{{2}, false}};
        bench.run();
        bench.mobile.lists = {MobileList{{2}, true}, MobileList{{1, 2}, true}};
        bench.run();
        bench.mobile.lists = {MobileList{{2}, true}, MobileList{{2}, false}};
        bench.run();
        check(bench.entry(1).value("leftOut").toBool(), "A left-out note that may still be there stays out");
        const auto result = bench.run();
        check(result.notices.isEmpty() && result.skipped == 0 && result.unchanged == 1 && bench.entry(1).isEmpty(),
              "A left-out note deleted on the mobile is forgotten");
    }
    {
        // The page may have been made for the old note, so another one still waits for a choice.
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.desktop.onCreate = FakeDesktop::lostUnmarked;
        bench.run();
        bench.mobile.notes[1] = note({"Other", "New."});
        check(bench.run().interrupted.size() == 1 && bench.desktop.pages.size() == 1, "A changed interrupted note gives a choice");
        bench.run({{1, Choice::leaveOut}});
        const auto result = bench.run();
        check(result.interrupted.size() == 1 && result.interrupted[0].leftOut && bench.desktop.pages.size() == 1,
              "A changed interrupted note can be left out");
    }
    {
        // Saved by 0.5.0, before pages were marked as they were made.
        Bench bench;
        bench.mobile.notes[1] = note(first);
        QFile file(bench.ledger());
        check(file.open(QIODevice::WriteOnly), "The old ledger can be written");
        file.write(R"({"version":1,"device":"device","notes":{"1":{"key":"First.00000001.1sp","pending":)"
            R"({"direction":"create","before":{"title":"","body":""},"wanted":{"title":"First","body":"One."}}}}})");
        file.close();
        check(bench.run().interrupted.size() == 1, "An interrupted note in an old ledger gives a choice");
        check(bench.run({{1, Choice::tryAgain}}).desktop == 1, "An interrupted note in an old ledger can be retried");
    }
}

void checkInterruptedUpdates() {
    const Text first{"First", "One."};
    for (const auto fault : {FakeDesktop::lostBefore, FakeDesktop::lostAfter}) {
        for (const bool again : {false, true}) {
            Bench bench;
            bench.mobile.notes[1] = note(first);
            bench.run();
            bench.mobile.notes[1] = note({"First", "Mobile edit."});
            bench.desktop.onWrite = fault;
            bench.run();
            if (again) bench.mobile.notes[1] = note({"First", "Second mobile edit."});
            auto result = bench.run();
            const auto page = bench.desktop.pages["page-1"].lines;
            check(result.conflicts == 0 && page == QStringList{again ? "Second mobile edit." : "Mobile edit."} &&
                  bench.run().unchanged == 1, "An interrupted desktop update recovers");

            bench.desktop.pages["page-1"].lines = {"Desktop edit."};
            bench.mobile.onWrite = fault;
            bench.run();
            if (again) bench.desktop.pages["page-1"].lines = {"Second desktop edit."};
            result = bench.run();
            check(result.conflicts == 0 && decodeMobile(bench.mobile.notes[1])->text.body ==
                  (again ? "Second desktop edit." : "Desktop edit.") && bench.run().unchanged == 1,
                  "An interrupted mobile update recovers");
        }
    }
    Bench bench;
    bench.mobile.notes[1] = note(first);
    bench.run();
    bench.mobile.notes[1] = note({"First", "Mobile edit."});
    bench.desktop.onWrite = FakeDesktop::lostBefore;
    bench.run();
    bench.desktop.pages["page-1"].lines = {"Desktop edit."};
    const auto result = bench.run();
    check(result.conflicts == 1 && result.versions.size() == 1 && bench.desktop.writes == 1,
          "Edits on both sides after an interruption are kept as a conflict");
}

void checkLineBreaks() {
    // OneNote 2010 answers with two line ends after a Shift+Enter, and Frondly 0.6.0 kept them.
    const QString page = "a<br>\r\r\nb<br>\r\r\n<br>\r\r\nc", oldText = "a\n\n\nb\n\n\n\n\n\nc";
    {
        Bench bench;
        bench.mobile.notes[1] = note({"First", "One."});
        bench.run();
        bench.desktop.pages["page-1"].lines = {page};
        check(bench.run().mobile == 1 && decodeMobile(bench.mobile.notes[1])->text.body == "a\nb\n\nc",
              "A OneNote 2010 line break is one line break on the mobile");
        check(bench.run().unchanged == 1, "Line breaks are unchanged by a second sync");
        // The same text as Frondly 0.6.0 would have read, typed as a real edit.
        bench.mobile.notes[1] = note({"First", "a\n\n\nb"});
        bench.run();
        bench.desktop.pages["page-1"].lines = {"a<br>\r\r\nb"};
        check(bench.run().mobile == 1 && decodeMobile(bench.mobile.notes[1])->text.body == "a\nb",
              "Blank lines removed on the desktop are removed on the mobile");
    }
    const auto synced = [&](Bench& bench) {
        bench.mobile.notes[1] = note({"First", "One."});
        bench.run();
        bench.desktop.pages["page-1"].lines = {page};
        bench.mobile.notes[1] = note({"First", oldText});
        QFile file(bench.ledger());
        check(file.open(QIODevice::ReadOnly), "The ledger can be read");
        auto state = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        auto notes = state["notes"].toObject();
        auto entry = notes["1"].toObject();
        entry.remove("breaks");
        entry["baseline"] = QJsonObject{{"title", "First"}, {"body", oldText}};
        notes["1"] = entry;
        state["notes"] = notes;
        check(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(state).toJson()) > 0, "The ledger can be written");
        file.close();
    };
    {
        Bench bench;
        synced(bench);
        const auto before = bench.mobile.notes[1];
        const int writes = bench.desktop.writes;
        for (int i = 0; i < 2; ++i)
            check(bench.run().unchanged == 1 && bench.mobile.notes[1] == before && bench.desktop.writes == writes,
                  "A note synced by Frondly 0.6.0 isn't rewritten");
        bench.desktop.pages["page-1"].lines = {page, "desktop"};
        check(bench.run().mobile == 1 && decodeMobile(bench.mobile.notes[1])->text.body == "a\nb\n\nc\ndesktop",
              "The next desktop edit has the right line breaks");
        check(bench.run().unchanged == 1, "The corrected line breaks are unchanged by a second sync");
    }
    {
        Bench bench;
        synced(bench);
        bench.mobile.notes[1] = note({"First", oldText + "\nmobile"});
        const auto before = bench.mobile.notes[1];
        const auto result = bench.run();
        check(result.desktop == 1 && result.conflicts == 0 && bench.mobile.notes[1] == before &&
              bench.desktop.pages["page-1"].lines.join(u'\n') == oldText + "\nmobile" && bench.run().unchanged == 1,
              "A mobile edit of a note synced by Frondly 0.6.0 reaches the desktop");
    }
    {
        Bench bench;
        synced(bench);
        bench.mobile.notes[1] = note({"First", oldText + "\nmobile"});
        bench.desktop.pages["page-1"].lines = {page, "desktop"};
        check(bench.run().conflicts == 1, "Edits on both sides since Frondly 0.6.0 are still a conflict");
    }
}

void checkSpacing() {
    const QString body = "   \n\n  lead\ntrail  \na  b   c\n \n x\none \nend\n";
    const struct { bool plainText, office2007; } desktops[] = {{false, false}, {true, false}, {false, true}};
    for (const auto& kind : desktops) {
        Bench bench;
        bench.desktop.plainText = kind.plainText;
        bench.desktop.office2007 = kind.office2007;
        bench.mobile.notes[1] = note({"First", body});
        const auto original = bench.mobile.notes[1];
        auto result = bench.run();
        check(result.error.isEmpty() && result.desktop == 1, "Spacing doesn't stop the sync");
        check(bench.desktop.pages["page-1"].lines.join(u'\n') == body, "Spacing reaches the desktop exactly");
        result = bench.run();
        check(result.unchanged == 1 && bench.mobile.notes[1] == original, "Spacing is unchanged by a second sync");

        const QString edit = "\n    \ndesktop  edit\n ";
        bench.desktop.pages["page-1"].lines = edit.split(u'\n');
        check(bench.run().mobile == 1 && decodeMobile(bench.mobile.notes[1])->text.body == edit,
              "Spacing reaches the mobile exactly");
        check(bench.run().unchanged == 1, "Spacing from the desktop is unchanged by a second sync");
    }
    for (const QString& line : {QString("tab\there"), QString("\t"), QString("no&nbsp;break"), QString("&nbsp;"),
                                QString("<span style='font-weight:bold'>bold</span>")}) {
        Bench bench;
        bench.mobile.notes[1] = note({"First", "One."});
        bench.run();
        const auto before = bench.mobile.notes[1];
        bench.desktop.pages["page-1"].lines = {line};
        const auto result = bench.run();
        check(result.error.isEmpty() && result.skipped == 1 && result.notices.size() == 1 && bench.mobile.notes[1] == before &&
              bench.desktop.pages["page-1"].lines == QStringList{line}, "Unsupported desktop text is skipped with a reason");
    }
    for (const bool office2007 : {false, true}) {
        Bench bench;
        bench.desktop.office2007 = office2007;
        bench.mobile.notes[1] = sample({}, "Only a title");
        bench.mobile.notes[1].replace("Only a title\\par\r\n\\par\r\n", "Only a title\\par\r\n");
        bench.mobile.notes[1] = wrap("Only a title.00000001.1sp", bench.mobile.notes[1].mid(bench.mobile.notes[1].indexOf("{\\urtf")));
        check(bench.run().desktop == 1 && bench.run().unchanged == 1 && bench.desktop.pages["page-1"].title == "Only a title",
              "A note with only a title syncs");
        bench.desktop.pages["page-1"].lines = {"Added."};
        check(bench.run().mobile == 1 && decodeMobile(bench.mobile.notes[1])->text.body == "Added.",
              "Text added to a title reaches the mobile");
    }
    Bench bench;
    bench.mobile.notes[1] = note({"Tab", "a\tb"});
    bench.mobile.notes[2] = note({"Break", QString("a") + noBreak + "b"});
    bench.mobile.notes[3] = note({"R&D &amp;", "a < b && c"});
    const auto result = bench.run();
    check(result.skipped == 2 && result.desktop == 1 && bench.desktop.pages.size() == 1, "Tabs and hard spaces are never flattened");
    check(bench.desktop.pages["page-1"].title == "R&amp;D &amp;amp;", "A title isn't read as HTML");
}

QByteArray listing(quint32 unchanged, quint32 changed, const QList<quint32>& ids, quint32 more = 0) {
    using Word = MobileReply;
    QByteArray output((ids.size() + Word::words) * 4, '\0');
    const auto put = [&output](qsizetype index, quint32 value) { qToLittleEndian(value, output.data() + index * 4); };
    for (int i = 0; i < ids.size(); ++i) put(i, ids[i]);
    const auto report = ids.size();
    put(report + Word::magic, 0x4f4e4652);
    put(report + Word::version, 2);
    put(report + Word::stage, 6);
    put(report + Word::count, ids.size());
    put(report + Word::unchanged, unchanged);
    put(report + Word::changed, changed);
    put(report + Word::more, more);
    return output;
}

QString listError(const QByteArray& output) {
    try {
        mobileList(parseMobileReply(output));
    } catch (const Failure& failure) {
        return failure.text;
    }
    return {};
}

void checkLists() {
    QList<quint32> ids;
    for (quint32 id = 1; id <= 1000; ++id) ids.append(id * 3);
    const auto reply = listing(990, 10, ids);
    check(listError(reply).isEmpty() && mobileList(parseMobileReply(reply)).ids == ids, "A long note list is read in full");
    check(listError(listing(0, 0, {})).isEmpty(), "An empty note list is read");
    check(!listError(reply.mid(4)).isEmpty(), "A list with a missing entry is rejected");
    check(!listError(reply.left(reply.size() - 4)).isEmpty() && !listError(reply.left(50)).isEmpty(), "A cut-off reply is rejected");
    check(!listError(listing(990, 11, ids)).isEmpty(), "A list that differs from its counts is rejected");
    check(!listError(listing(0xffffffff, 1001, ids)).isEmpty(), "Counts that wrap around are rejected");
    check(!listError(listing(0, 2, {4, 4})).isEmpty() && !listError(listing(0, 1, {0})).isEmpty(), "Invalid identifiers are rejected");
    check(!mobileList(parseMobileReply(listing(0, 1, {4}, 1))).complete, "A list with more volumes is incomplete");
    QByteArray old(53 * 4, '\0');
    qToLittleEndian<quint32>(0x4f4e4652, old.data());
    check(listError(old).contains("version"), "An old helper's reply is recognised");

    Bench bench;
    for (quint32 id = 1; id <= 300; ++id) bench.mobile.notes[id] = note({QString("Note %1").arg(id), "Text."});
    check(bench.run().desktop == 300, "300 new notes are synced");
    bench.mobile.notes[301] = note({"Note 301", "Text."});
    const auto more = bench.run();
    check(more.error.isEmpty() && more.desktop == 1 && more.unchanged == 300, "A large section still takes new notes");
    bench.mobile.lists = {MobileList{{1, 2}, false}};
    const auto partial = bench.run();
    check(partial.unchanged == 2 && partial.skipped == 0 && partial.notices.size() == 1 && bench.desktop.pages.size() == 301,
          "An incomplete list never reports a missing note");
    bench.mobile.lists = {MobileList{{1, 2}, true}};
    check(bench.run().skipped == 0, "A note that comes back into the list isn't missing");
    bench.mobile.gone = 5;
    const auto removed = bench.run();
    check(removed.error.isEmpty() && removed.skipped == 1 && removed.unchanged == 300 && bench.desktop.pages.size() == 301,
          "A note removed during a sync doesn't stop the others");
}

const QString pageStart = "<one:Page xmlns:one=\"http://schemas.microsoft.com/office/onenote/2010/onenote\" ID=\"{id}\">"
    "<one:Meta name=\"Frondly.MobileNote\" content=\"{marker}\"/>";
const QString pageTitle = "<one:Title><one:OE><one:T><![CDATA[First]]></one:T></one:OE></one:Title>";

QString in2007(QString page) { return page.replace("/2010/", "/2007/"); }

QString outline(const QString& paragraphs, const QString& before = {}) {
    return "<one:Outline objectID=\"o\">" + before + "<one:OEChildren>" + paragraphs + "</one:OEChildren></one:Outline>";
}

QString paragraph(const QString& html, const QString& attributes = "objectID=\"p0\"") {
    return "<one:OE " + attributes + "><one:T><![CDATA[" + html + "]]></one:T></one:OE>";
}

// Syncs a note, then gives OneNote's page these contents and syncs again.
Result syncPage(Bench& bench, const QString& contents) {
    bench.mobile.notes[1] = note({"First", "One."});
    bench.run();
    bench.desktop.raw = contents;
    return bench.run();
}

void checkPages() {
    const auto style = [](const QString& attributes) { return "<one:QuickStyleDef index=\"1\" " + attributes + "/>"; };
    const QString plainStyle = style("name=\"p\" fontColor=\"automatic\" highlightColor=\"automatic\" font=\"Calibri\" "
        "fontSize=\"11.0\" spaceBefore=\"0.0\" spaceAfter=\"0.0\"");
    const QString one = outline(paragraph("One."));
    const struct { const char* name; QString contents; } plain[] = {
        {"A bare page", pageTitle + one},
        {"Page settings and other metadata", "<one:Meta name=\"Other\" content=\"x\"/><one:PageSettings/>" + pageTitle + one},
        {"The default styles", plainStyle + pageTitle + outline(paragraph("One.", "objectID=\"p0\" quickStyleIndex=\"1\" alignment=\"left\""))},
        {"A placed outline", pageTitle + outline(paragraph("One."), "<one:Position x=\"1\" y=\"2\"/><one:Size width=\"3\" height=\"4\"/>")},
        {"Author details", pageTitle + outline(paragraph("One.", "objectID=\"p0\" author=\"A\" lastModifiedBy=\"B\" creationTime=\"x\""))},
        {"Empty spans", pageTitle + outline(paragraph("<span>One.</span>"))},
        {"Text in pieces", pageTitle + outline("<one:OE objectID=\"p0\"><one:T><![CDATA[On]]></one:T><one:T><![CDATA[e.]]></one:T></one:OE>")},
    };
    for (const auto& page : plain) {
        Bench bench;
        const auto result = syncPage(bench, pageStart + page.contents + "</one:Page>");
        check(result.error.isEmpty() && result.unchanged == 1 && result.notices.isEmpty(), page.name);
    }
    {
        Bench bench;
        const auto result = syncPage(bench, pageStart + pageTitle + outline(paragraph("One &amp; &lt;two&gt;<br>more<br/>text") +
            paragraph("", "objectID=\"p1\"") + paragraph("End", "objectID=\"p2\"")) + "</one:Page>");
        check(result.mobile == 1 && decodeMobile(bench.mobile.notes[1])->text.body == "One & <two>\nmore\ntext\n\nEnd",
              "Entities, line breaks and empty paragraphs reach the mobile");
    }

    const struct { const char* name; QString contents; } unsupported[] = {
        {"A picture", pageTitle + one + "<one:Image/>"},
        {"A file", pageTitle + one + "<one:InsertedFile/>"},
        {"Ink", pageTitle + one + "<one:InkDrawing/>"},
        {"A tag definition", "<one:TagDef index=\"0\"/>" + pageTitle + one},
        {"Two outlines", pageTitle + one + one},
        {"A heading style", style("name=\"h1\"") + pageTitle + one},
        {"A changed font", style("name=\"p\" font=\"Arial\"") + pageTitle + one},
        {"A changed size", style("name=\"p\" fontSize=\"12.0\"") + pageTitle + one},
        {"A coloured style", style("name=\"p\" fontColor=\"#FF0000\"") + pageTitle + one},
        {"A bold style", style("name=\"p\" bold=\"true\"") + pageTitle + one},
        {"A repeated style", plainStyle + plainStyle + pageTitle + one},
        {"An outline with an indent list", pageTitle + outline(paragraph("One."), "<one:Indents/>")},
        {"A bullet", pageTitle + outline("<one:OE objectID=\"p0\"><one:List><one:Bullet/></one:List><one:T><![CDATA[One.]]></one:T></one:OE>")},
        {"An indented paragraph", pageTitle + outline("<one:OE objectID=\"p0\"><one:T><![CDATA[One.]]></one:T><one:OEChildren>" +
            paragraph("In", "objectID=\"p1\"") + "</one:OEChildren></one:OE>")},
        {"A table", pageTitle + outline("<one:OE objectID=\"p0\"><one:Table/></one:OE>")},
        {"A tagged paragraph", pageTitle + outline(paragraph("One.", "objectID=\"p0\" selected=\"all\""))},
        {"A styled paragraph", pageTitle + outline(paragraph("One.", "objectID=\"p0\" style=\"color:red\""))},
        {"A centred paragraph", pageTitle + outline(paragraph("One.", "objectID=\"p0\" alignment=\"center\""))},
        {"A paragraph with no identifier", pageTitle + outline(paragraph("One.", ""))},
        {"A repeated paragraph identifier", pageTitle + outline(paragraph("One.") + paragraph("Two."))},
        {"Text in another language", pageTitle + outline("<one:OE objectID=\"p0\"><one:T lang=\"ja\"><![CDATA[One.]]></one:T></one:OE>")},
        {"A link", pageTitle + outline(paragraph("<a href=\"http://example.com\">One.</a>"))},
        {"Broken HTML", pageTitle + outline(paragraph("One. <b"))},
        {"An unknown entity", pageTitle + outline(paragraph("One. &copy;"))},
        {"A title over two paragraphs", "<one:Title><one:OE><one:T>First</one:T></one:OE><one:OE><one:T>More</one:T></one:OE></one:Title>" + one},
        {"A title over two lines", "<one:Title><one:OE><one:T><![CDATA[First<br/>More]]></one:T></one:OE></one:Title>" + one},
        {"A very large page", pageTitle + one + "<one:Meta name=\"Other\" content=\"" + QString(256 * 1024, u'x') + "\"/>"},
    };
    for (const auto& page : unsupported) {
        Bench bench;
        const auto before = note({"First", "One."});
        const auto result = syncPage(bench, pageStart + page.contents + "</one:Page>");
        check(result.error.isEmpty() && result.skipped == 1 && result.notices.size() == 1 && bench.desktop.writes == 1 &&
              bench.mobile.notes[1] == before && result.originals.value(1)==before, page.name);
    }
    // OneNote 2007 has no quick styles, and puts what all the text has in common on the page or title.
    const auto page2007 = [](const QString& page, const QString& title, const QString& outlineStyle, const QString& html) {
        return in2007(QString(pageStart).replace(" ID=", " style=\"" + page + "\" lang=\"en-US\" ID=")) +
            "<one:Title style=\"" + title + "\" lang=\"en-US\"><one:OE alignment=\"left\"><one:T><![CDATA[First]]></one:T></one:OE></one:Title>" +
            outline(paragraph(html)).replace("objectID=\"o\"", "objectID=\"o\"" + outlineStyle) + "</one:Page>";
    };
    const QString bodyFont = "font-family:Calibri;font-size:11.0pt", titleFont = "font-family:Calibri;font-size:17.0pt";
    {
        Bench bench;
        bench.desktop.office2007 = true;
        const auto result = syncPage(bench, page2007(bodyFont, titleFont, {}, "One.<br>\r\nTwo  &amp; three"));
        check(result.mobile == 1 && decodeMobile(bench.mobile.notes[1])->text.body == "One.\nTwo  & three",
              "A plain OneNote 2007 page reaches the mobile");
    }
    const struct { const char* name; QString contents; } unsupported2007[] = {
        {"A OneNote 2007 page all in bold", page2007("font-weight:bold;" + bodyFont, titleFont, {}, "One.")},
        {"A OneNote 2007 page all in one colour", page2007(bodyFont + ";color:red", titleFont, {}, "One.")},
        {"A OneNote 2007 page all in another size", page2007("font-family:Calibri;font-size:14.0pt", titleFont, {}, "One.")},
        {"A OneNote 2007 title in italics", page2007(bodyFont, "font-style:italic;" + titleFont, {}, "One.")},
        {"A OneNote 2007 page aligned right", page2007(bodyFont + ";text-align:right", titleFont, {}, "One.")},
        {"A OneNote 2007 paragraph aligned right", page2007(bodyFont, titleFont, {}, "One.")
            .replace("objectID=\"p0\"", "objectID=\"p0\" alignment=\"right\" style=\"" + bodyFont + ";text-align:right\"")},
        {"A OneNote 2007 outline in bold", page2007(bodyFont, titleFont, " style=\"font-weight:bold\"", "One.")},
    };
    for (const auto& page : unsupported2007) {
        Bench bench;
        bench.desktop.office2007 = true;
        const auto before = note({"First", "One."});
        const auto result = syncPage(bench, page.contents);
        check(result.error.isEmpty() && result.skipped == 1 && bench.desktop.writes == 1 && bench.mobile.notes[1] == before, page.name);
    }
    for (const QString& broken : {pageStart, QString("not xml"), "<!DOCTYPE x [<!ENTITY e \"One.\">]>" + pageStart + "</one:Page>"}) {
        Bench bench;
        const auto result = syncPage(bench, broken);
        check(!result.error.isEmpty() && bench.desktop.writes == 1 && bench.mobile.writes == 0, "A damaged page stops the sync");
    }
    for (const QString& marker : {QString("other"), QString()}) {
        Bench bench;
        const auto result = syncPage(bench, QString(pageStart).replace("{marker}", marker) + pageTitle +
            outline(paragraph("Changed.")) + "</one:Page>");
        check(result.conflicts == 1 && bench.mobile.writes == 0, "A page with another marker is left alone");
    }

    FakeDesktop desktop;
    desktop.hierarchy = R"(<one:Notebooks xmlns:one="http://schemas.microsoft.com/office/onenote/2010/onenote">
        <one:Notebook name="Home" path="C:\Notes\Home">
            <one:Section name="Inbox" ID="s1" path="C:\Notes\Home\Inbox.one"/>
            <one:Section name="Secret" ID="s2" locked="true"/>
            <one:Section name="No identifier"/>
            <one:SectionGroup name="Work"><one:Section name="Plans" ID="s3"/></one:SectionGroup>
            <one:SectionGroup name="Bin" isInRecycleBin="true"><one:Section name="Old" ID="s4"/></one:SectionGroup>
        </one:Notebook>
        <one:Notebook name="Shared" path="https://example.com/Shared"><one:Section name="Inbox" ID="s5"/></one:Notebook>
        <one:Notebook name="Server" path="\\server\Notes"><one:Section name="Inbox" ID="s6"/></one:Notebook>
        </one:Notebooks>)";
    const auto sections = localSections(desktop);
    check(sections.size() == 2 && sections[0].id == "s1" && sections[0].name == "Home / Inbox" &&
          sections[1].id == "s3" && sections[1].name == "Home / Work / Plans", "Only unlocked local sections are listed");
}

void checkLedger() {
    const Text first{"First", "One."};
    const auto writeLedger = [](const Bench& bench, const QByteArray& data) {
        QFile file(bench.ledger());
        check(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(), "The ledger can be written");
    };
    const auto readLedger = [](const Bench& bench) {
        QFile file(bench.ledger());
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
    };
    for (const QByteArray& damaged : {QByteArray("{\"version\":1,\"dev"), QByteArray(), QByteArray("[]"),
            QByteArray(R"({"version":2,"device":"device","notes":{}})"), QByteArray(R"({"version":1,"device":"device"})")}) {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        writeLedger(bench, damaged);
        const auto result = bench.run();
        check(!result.error.isEmpty() && bench.desktop.pages.isEmpty() && readLedger(bench) == damaged,
              "A damaged ledger stops the sync and is kept");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.run();
        check(QFile::permissions(bench.ledger()) == (QFileDevice::ReadOwner | QFileDevice::WriteOwner |
              QFileDevice::ReadUser | QFileDevice::WriteUser), "Only the user can read the ledger");
        const auto entry = bench.entry(1);
        check(entry["baseline"]["body"] == "One." && entry["page"] == "page-1" && !entry.contains("pending"),
              "A finished note keeps its page and text");
        const auto saved = readLedger(bench);
        bench.run();
        check(readLedger(bench) == saved, "An unchanged sync leaves the ledger alone");
        bench.mobile.device = "another";
        bench.mobile.notes[1] = note({"First", "Other handheld."});
        check(!bench.run().error.isEmpty() && readLedger(bench) == saved && bench.desktop.pages["page-1"].lines == QStringList{"One."},
              "Another handheld can't use the section's ledger");
    }
    {
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.run();
        auto data = readLedger(bench);
        data.replace("\"key\"", "\"pending\":{\"direction\":\"sideways\",\"before\":{\"title\":\"\",\"body\":\"\"},"
            "\"wanted\":{\"title\":\"\",\"body\":\"\"}},\"key\"");
        writeLedger(bench, data);
        check(!bench.run().error.isEmpty() && readLedger(bench) == data, "An unknown checkpoint stops the sync");
    }
    {
        // The pending write is on disk by the time either side is changed.
        Bench bench;
        bench.mobile.notes[1] = note(first);
        bench.run();
        bench.mobile.notes[1] = note({"First", "Two."});
        bench.desktop.onWrite = FakeDesktop::lostAfter;
        bench.run();
        const QJsonObject desktopWrite = bench.entry(1)["pending"].toObject();
        check(desktopWrite["direction"] == "desktop" && desktopWrite["before"]["body"] == "One." && desktopWrite["wanted"]["body"] == "Two.",
              "A desktop write is saved before it's sent");
        bench.run();
        bench.desktop.pages["page-1"].lines = {"Three."};
        bench.mobile.onWrite = FakeDesktop::lostAfter;
        bench.run();
        const QJsonObject mobileWrite = bench.entry(1)["pending"].toObject();
        check(mobileWrite["direction"] == "mobile" && mobileWrite["before"]["body"] == "Two." && mobileWrite["wanted"]["body"] == "Three.",
              "A mobile write is saved before it's sent");
        const auto result = bench.run();
        check(result.unchanged == 1 && !bench.entry(1).contains("pending"), "A write that arrived is only checked off");
    }
}

// Frond's RAPI socket with a handheld behind it. The helper leaves its reply in \Temp some time after it starts.
class Handheld : public QThread {
public:
    enum Helper { replies, refuses, silent, disconnects };

    explicit Handheld(Helper helper, int delay = 0) : helper(helper), delay(delay) {
        start();
        while (!listening) msleep(1);
    }
    ~Handheld() override { finish(); }

    QString path() const { return folder.filePath("rapi.sock"); }
    QMap<QString, QByteArray> finish() {
        done = true;
        wait();
        return files;
    }

    std::atomic<bool> launched{false};
    QMap<QString, QByteArray> files{{"\\Temp\\frondly-note-list.txt", "Someone else's"}};

private:
    void run() override {
        QLocalServer server;
        server.setSocketOptions(QLocalServer::UserAccessOption);
        check(server.listen(path()), "The test socket opens");
        listening = true;
        std::unique_ptr<QLocalSocket> client;
        while (!done) {
            if (!client) {
                if (server.waitForNewConnection(20)) client.reset(server.nextPendingConnection());
                continue;
            }
            if (!client->canReadLine()) client->waitForReadyRead(20);
            while (client->canReadLine()) {
                const auto reply = answer(QJsonDocument::fromJson(client->readLine()).object());
                if (reply.isEmpty()) return;
                client->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
                client->waitForBytesWritten(1000);
            }
        }
    }

    QJsonObject answer(const QJsonObject& request) {
        const auto op = request["op"].toString(), path = request["path"].toString();
        QJsonObject reply{{"id", request["id"]}, {"ok", true}};
        const auto guestError = [&reply](int code) {
            reply["ok"] = false;
            reply["kind"] = "guest";
            reply["code"] = code;
        };
        const bool running = launched && helper == replies && clock.elapsed() < delay;
        if (launched && helper == replies && !running && !answered) {
            answered = true;
            // One note, as the helper returns it for a read.
            QByteArray report(MobileReply::words * 4, '\0');
            const auto put = [&report](int index, quint32 value) { qToLittleEndian(value, report.data() + index * 4); };
            put(MobileReply::magic, 0x4f4e4652);
            put(MobileReply::version, 2);
            put(MobileReply::stage, 10);
            put(MobileReply::count, 1);
            put(MobileReply::packetResult, 0x00140001);
            files[program.chopped(4) + ".out"] = note({"First", "Private text."}) + report;
        }
        if (op == "put") files[path] = QByteArray::fromBase64(request["data"].toString().toLatin1());
        else if (op == "get") {
            if (files.contains(path)) reply["data"] = QString::fromLatin1(files[path].toBase64());
            else guestError(2);
        } else if (op == "remove") {
            // The program stays locked while it runs and for a moment after its reply.
            if (!files.contains(path)) guestError(2);
            else if (running || (path == program && ++attempts < 3)) guestError(32);
            else files.remove(path);
        } else if (op == "exec") {
            check(files.contains(path) && files.contains(path.chopped(4) + ".in"), "The helper starts with its files in place");
            if (helper == refuses) {
                reply["launched"] = false;
                return reply;
            }
            program = path;
            clock.start();
            launched = true;
            if (helper == disconnects) return {};
            reply["launched"] = true;
        }
        return reply;
    }

    QTemporaryDir folder;
    const Helper helper;
    const int delay;
    std::atomic<bool> listening{false}, done{false};
    bool answered{false};
    int attempts{0};
    QString program;
    QElapsedTimer clock;
};

void checkHelperFiles() {
    const auto read = [](Handheld& handheld, QByteArray& packet, bool stop = false) {
        QString error;
        const std::unique_ptr<QThread> worker(QThread::create([&] {
            try {
                packet = openMobile(handheld.path(), "program", 1000)->read(1);
            } catch (const Failure& failure) {
                error = failure.text;
            }
        }));
        worker->start();
        if (stop) {
            while (!handheld.launched) QThread::msleep(1);
            worker->requestInterruption();
        }
        worker->wait();
        return error;
    };
    const auto clean = [](Handheld& handheld) { return handheld.finish().keys() == QStringList{"\\Temp\\frondly-note-list.txt"}; };
    QByteArray packet;
    {
        Handheld handheld(Handheld::replies, 300);
        check(read(handheld, packet).isEmpty() && packet == note({"First", "Private text."}), "A note is read through the helper");
        check(clean(handheld), "A finished read leaves no files on the handheld");
    }
    {
        Handheld handheld(Handheld::refuses);
        check(!read(handheld, packet).isEmpty() && clean(handheld), "A helper that can't start leaves no files on the handheld");
    }
    {
        Handheld handheld(Handheld::silent);
        check(!read(handheld, packet).isEmpty() && clean(handheld), "A helper that never replies leaves no files on the handheld");
    }
    {
        Handheld handheld(Handheld::replies, 700);
        check(read(handheld, packet, true).contains("stopped") && clean(handheld), "A stop waits for the helper and removes its files");
    }
    {
        Handheld handheld(Handheld::disconnects);
        QElapsedTimer time;
        time.start();
        check(read(handheld, packet) == "The Frond emulator disconnected." && time.elapsed() < 5000,
              "A lost connection says so and ends the cleanup");
    }
}

// Packets with the structure OneNote Mobile 2007 gave, and made-up text.
QByteArray plain2007() {
    return wrap("Trail day.00000002.1sp", "{\\urtf1\\ansi\\ansicpg1252\\deff0\\deflang4105{\\fonttbl{\\f0\\fswiss\\fcharset0 Tahoma;}}\r\n"
        "{\\*\\generator msftedit 5.50.30.2001;}\\viewkind4\\uc1\\pard\\f0\\fs18 Trail day\\par\r\n\\par\r\nBring two maps\\par\r\n}\r\n"
        + QByteArray(1, '\0'));
}

QByteArray formatted2007() {
    return wrap("Packing list.00000001.1sp", "{\\urtf1\\ansi\\ansicpg0\\deff0{\\fonttbl{\\f0\\fswiss\\fprq2\\fcharset0 System;}{\\f1\\fnil\\fcharset2 Symbol;}}\r\n"
        "{\\*\\listtable\r\n{\\list\\listhybrid\r\n"
        "{\\listlevel\\levelnfc0\\leveljc0\\levelstartat1{\\leveltext\\'02\\'00.;}{\\levelnumbers\\'01;}\\jclisttab\\tx0}\r\n"
        "{\\listlevel\\levelnfc23\\leveljc0\\levelstartat0{\\leveltext\\'01\\'B7;}{\\levelnumbers;}\\f1\\jclisttab\\tx0}\\listid1}}\r\n"
        "{\\*\\listoverridetable{\\listoverride\\listid1\\listoverridecount0\\ls1}}\r\n"
        "{\\*\\generator Riched20 12.0.3417.1003;}\\viewkind4\\uc1\\pard\\tx720\\b\\f0\\fs20\\lang1033 Packing list\\par\r\n"
        "\\b0 Pack the \\b tent\\b0 , the \\i stove\\i0  and the \\ul rope\\ulnone .\\par\r\n\\par\r\n\\pard\r\n"
        "{\\listtext\\f0 \\'c2\\'b7\\tab}\\ls1\\ilvl1\\fi-300\\li300\\tx720 Two maps\\par\r\n{\\listtext\\f0 0)\\tab}Lunch\\par\r\n"
        "\\pard\\tx720\\par\r\nCaf\xc3\xa9 at noon.\\par\r\n}\r\n" + QByteArray(1, '\0'));
}

void checkMobile2007() {
    const auto plain = decodeMobile(plain2007());
    check(plain && plain->text == Text{"Trail day", "\nBring two maps"}, "A plain note from OneNote Mobile 2007 decodes");
    check(!decodeMobile(formatted2007()) && replaceMobileText(formatted2007(), {"Packing list", "Lunch"}).isEmpty(),
          "A formatted note from OneNote Mobile 2007 is left alone");
    Bench bench;
    bench.mobile.notes = {{1, formatted2007()}, {2, plain2007()}};
    auto result = bench.run();
    check(result.error.isEmpty() && result.skipped == 1 && result.desktop == 1 && bench.desktop.pages.size() == 1 && bench.entry(1).isEmpty(),
          "The sync goes on after a formatted note");
    bench.desktop.pages["page-1"].lines = {"", "Bring one map"};
    result = bench.run();
    check(result.skipped == 1 && result.mobile == 1 && bench.mobile.notes[1] == formatted2007() &&
          decodeMobile(bench.mobile.notes[2])->text.body == "\nBring one map", "The plain note syncs both ways beside it");
}
}

// A RAPI client whose handheld has OneNote Mobile and our helper.
struct FrondRapi {
    QMap<QString, QByteArray> files{{"\\Temp\\other.txt", "Someone else's"}};
    QMap<quint32, QByteArray> notes;
    QMap<uint32_t, QString> handles;
    QMap<uint32_t, qsizetype> offsets;
    uint32_t lastHandle{0}, error{0};
    std::atomic<bool> launched{false};
    int calls{0}, cutAt{-1};  // the call the link drops in
    int delay{0};             // before the helper's reply, in milliseconds
    bool connected{true}, partnerGiven{false};
    QElapsedTimer started;
    QString resultPath;
    QByteArray result;

    bool call() {
        if (calls++ == cutAt) connected = false;
        error = 0;
        if (connected && !resultPath.isEmpty() && started.elapsed() >= delay) {
            files[resultPath] = result;
            resultPath.clear();
        }
        return connected;
    }
    bool answer(uint32_t code) { return !(error = code); }

    void help(const QByteArray& input) {
        const auto word = [&input](int index) { return qFromLittleEndian<quint32>(input.constData() + index * 4); };
        QByteArray report(MobileReply::words * 4, '\0'), payload;
        const auto put = [&report](int index, quint32 value) { qToLittleEndian(value, report.data() + index * 4); };
        put(MobileReply::magic, 0x4f4e4652);
        put(MobileReply::version, 2);
        put(MobileReply::stage, word(0) == 1 ? 6 : 10);
        put(MobileReply::count, 1);
        partnerGiven |= word(2) != 0;
        const auto oid = word(1);
        if (word(0) == 1) {
            put(MobileReply::count, notes.size());
            put(MobileReply::unchanged, notes.size());
            for (const auto id : notes.keys()) {
                payload.resize(payload.size() + 4);
                qToLittleEndian(id, payload.data() + payload.size() - 4);
            }
        } else if (word(0) == 2) {
            payload = notes[oid];
            put(MobileReply::packetResult, 0x00140001);
        } else if (input.mid(28).startsWith(notes[oid])) {
            notes[oid] = input.mid(28 + notes[oid].size());
        } else {
            put(MobileReply::setupResult, 0x80040001);
        }
        result = payload + report;
    }
};

extern "C" {
bool FrondRapiConnected(const FrondRapi* client) { return client->connected; }
uint32_t FrondRapiError(FrondRapi* client) { return client->error; }
uint32_t FrondRapiOpenFile(FrondRapi* client, const uint16_t* path) {
    const auto name = QString::fromUtf16(reinterpret_cast<const char16_t*>(path));
    if (!client->call() || !client->answer(client->files.contains(name) ? 0 : 2)) return UINT32_MAX;
    client->handles[++client->lastHandle] = name;
    return client->lastHandle;
}
uint32_t FrondRapiReplace(FrondRapi* client, const uint16_t* path) {
    if (!client->call()) return UINT32_MAX;
    const auto name = QString::fromUtf16(reinterpret_cast<const char16_t*>(path));
    client->files[name].clear();
    client->handles[++client->lastHandle] = name;
    return client->lastHandle;
}
bool FrondRapiRead(FrondRapi* client, uint32_t handle, void* data, uint32_t capacity, uint32_t* count) {
    if (!client->call()) return false;
    const auto part = client->files[client->handles[handle]].mid(client->offsets[handle], capacity);
    memcpy(data, part.constData(), size_t(part.size()));
    client->offsets[handle] += part.size();
    *count = uint32_t(part.size());
    return true;
}
bool FrondRapiWrite(FrondRapi* client, uint32_t handle, const void* data, uint32_t size) {
    if (!client->call()) return false;
    client->files[client->handles[handle]].append(static_cast<const char*>(data), size);
    return true;
}
bool FrondRapiCloseFile(FrondRapi* client, uint32_t handle) {
    if (!client->call()) return false;
    return client->handles.remove(handle);
}
bool FrondRapiRemove(FrondRapi* client, const uint16_t* path) {
    if (!client->call()) return false;
    const auto name = QString::fromUtf16(reinterpret_cast<const char16_t*>(path));
    // The program stays locked until it has replied.
    if (name.endsWith(".exe") && !client->resultPath.isEmpty()) return client->answer(32);
    return client->answer(client->files.remove(name) ? 0 : 2);
}
bool FrondRapiRun(FrondRapi* client, const uint16_t* path, const uint16_t* args) {
    if (!client->call()) return false;
    const auto stem = QString::fromUtf16(reinterpret_cast<const char16_t*>(path)).chopped(4);
    if (!client->files.contains(stem + ".exe") || !stem.endsWith(QString::fromUtf16(reinterpret_cast<const char16_t*>(args))))
        return client->answer(2);
    client->help(client->files[stem + ".in"]);
    client->resultPath = stem + ".out";
    client->started.start();
    client->launched = true;
    return true;
}
}

namespace {
struct Link {
    FrondRapi client;
    frondSync::SyncPipe control, rapi;
    std::shared_ptr<frondSync::RapiAccess> access = std::make_shared<frondSync::RapiAccess>();

    Link() { access->Set(frondSync::RapiAccess::State::ready, &client, &control, &rapi); }
    Result sync(FakeDesktop& desktop, const QString& ledger) {
        Result result;
        try {
            const auto mobile = openMobile(connectedHandheld(access), QByteArray(3000, 'x'), 3000);
            syncSection(desktop, *mobile, "section", ledger, {}, result);
        } catch (const Failure& failure) {
            result.error = failure.text;
        }
        return result;
    }
    bool clean() const {
        for (const auto& path : client.files.keys()) if (path.startsWith("\\Temp\\frondly")) return false;
        return client.files.contains("\\Temp\\other.txt") && client.handles.isEmpty();
    }
};

void checkConnectedHandheld() {
    using State = frondSync::RapiAccess::State;
    const QString dropped = "The handheld disconnected.";
    int calls = 0;
    {
        QTemporaryDir folder;
        FakeDesktop desktop;
        Link link;
        link.client.notes = {{1, formatted2007()}, {2, plain2007()}};
        const auto ledger = folder.filePath("ledger.json");
        auto result = link.sync(desktop, ledger);
        check(result.error.isEmpty() && result.desktop == 1 && result.skipped == 1 && link.clean(), "Notes come from the connected handheld");
        desktop.pages["page-1"].lines = {"Desktop edit."};
        link.client.calls = 0;
        result = link.sync(desktop, ledger);
        calls = link.client.calls;
        check(result.error.isEmpty() && result.mobile == 1 && link.clean() && link.client.notes[1] == formatted2007() &&
              decodeMobile(link.client.notes[2])->text.body == "Desktop edit.", "A desktop edit reaches the connected handheld");
        check(link.sync(desktop, ledger).unchanged == 1 && !link.client.partnerGiven, "The helper is left to pick the partner number");

        // The same handheld is needed the next time.
        link.client.files["\\frondly-onenote-device.id"] = QByteArray(32, 'a');
        check(link.sync(desktop, ledger).error.contains("paired with a different"), "A section stays with one handheld");

        link.access->Set(State::busy);
        check(link.sync(desktop, ledger).error == "Wait for the current ActiveSync operation to finish.", "A busy link says so");
        link.access->Set(State::disconnected);
        check(link.sync(desktop, ledger).error == dropped, "A closed link says so");
    }
    // A drop during the first sync can leave the identifier file empty.
    {
        const QString idPath = "\\frondly-onenote-device.id";
        bool left = false;
        for (int cut = 0; !left && cut < calls; ++cut) {
            QTemporaryDir folder;
            FakeDesktop desktop;
            Link link;
            link.client.notes = {{2, plain2007()}};
            link.client.cutAt = cut;
            const auto ledger = folder.filePath("ledger.json");
            auto result = link.sync(desktop, ledger);
            left = link.client.files.contains(idPath) && link.client.files[idPath].isEmpty();
            if (!left) continue;
            check(result.error == dropped, "A dropped first sync says so");
            link.client.connected = true;
            link.client.cutAt = -1;
            link.client.handles.clear();
            result = link.sync(desktop, ledger);
            check(result.error.isEmpty() && result.desktop == 1 && link.client.files[idPath].size() == 32,
                  "An empty identifier file is written again");
            link.client.files[idPath] = "not an identifier";
            check(link.sync(desktop, ledger).error.contains("identifier is invalid") &&
                  link.client.files[idPath] == "not an identifier", "Any other identifier is left and fails");
        }
        check(left, "A drop leaves an empty identifier file");
    }
    // The link drops in each call of a sync that writes to the handheld, and the next sync finishes it.
    check(calls > 20, "The write takes several calls");
    for (int cut = 0; cut < calls; ++cut) {
        QTemporaryDir folder;
        FakeDesktop desktop;
        Link link;
        link.client.notes = {{2, plain2007()}};
        const auto ledger = folder.filePath("ledger.json");
        link.sync(desktop, ledger);
        desktop.pages["page-1"].lines = {"Desktop edit."};
        link.client.calls = 0;
        link.client.cutAt = cut;
        auto result = link.sync(desktop, ledger);
        // Clearing up after the last reply isn't part of the result.
        check(result.error == dropped || (result.error.isEmpty() && result.mobile + result.skipped == 1) , "A dropped link says so");
        link.client.connected = true;
        link.client.cutAt = -1;
        link.client.handles.clear();
        result = link.sync(desktop, ledger);
        check(result.error.isEmpty() && result.conflicts == 0 && result.mobile + result.unchanged == 1 && desktop.pages.size() == 1 &&
              decodeMobile(link.client.notes[2])->text.body == "Desktop edit.", "The sync after a dropped link finishes the write");
    }
    // Closing the window stops the sync, which clears its files. A closed link ends it at once.
    for (const bool closeLink : {false, true}) {
        QTemporaryDir folder;
        FakeDesktop desktop;
        Link link;
        link.client.notes = {{2, plain2007()}};
        link.client.delay = 700;
        Result result;
        const std::unique_ptr<QThread> worker(QThread::create([&] { result = link.sync(desktop, folder.filePath("ledger.json")); }));
        worker->start();
        while (!link.client.launched) QThread::msleep(1);
        QElapsedTimer time;
        time.start();
        if (closeLink) link.rapi.Close();
        else worker->requestInterruption();
        worker->wait();
        check(time.elapsed() < 3000 && desktop.pages.isEmpty() && result.error == (closeLink ? dropped : "OneNote sync stopped."),
              "Closing midway ends the sync");
        check(closeLink || link.clean(), "A stopped sync clears its files off the handheld");
    }
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    {
        Bench bench;
        const auto mixed = sample() + "extra";
        bench.mobile.notes[1] = mixed;
        const auto result = bench.run();
        check(result.skipped==1 && result.originals.value(1)==mixed && !bench.desktop.writes && !bench.mobile.writes,
              "Unsupported mobile data is available unchanged for export");
    }
    if (app.arguments().contains("--originals")) {
        checkPages();
        return failed != 0;
    }
    const Text original{"A mobile note", "First line."};
    const Text mobileEdit{"A mobile note", "Edited on mobile."};
    const Text desktopEdit{"A mobile note", "First line.\nEdited on desktop."};
    const auto packet = sample();
    const auto decoded = decodeMobile(packet);
    check(decoded && decoded->text == original, "The real packet shape decodes");
    const auto updated = replaceMobileText(packet, desktopEdit);
    const auto decodedUpdate = decodeMobile(updated);
    check(decoded && decodedUpdate && decoded->key == decodedUpdate->key && decodedUpdate->text == desktopEdit,
          "The text update keeps the mobile identity and line breaks");
    check(!decodeMobile(packet + "extra"), "Additional data and multipart packets are rejected");
    auto formatted = packet;
    formatted.replace("First line.", "{\\b plain!}");
    check(!decodeMobile(formatted), "Formatted RTF is rejected");
    auto badLength = packet;
    badLength[5] = char(0xff);
    check(!decodeMobile(badLength), "A malformed filename length is rejected");
    check(replaceMobileText(packet, {"Renamed", "First line."}).isEmpty(), "Unsupported rename is rejected");
    check(replaceMobileText(packet, {"A mobile note", "Injected \\par"}).isEmpty(), "RTF control input is rejected");
    const Text latin{"A mobile note", QStringLiteral("Café, naïve, €")};
    const auto nativeLatin = sample(latin.body.toUtf8());
    const auto latinDecoded = decodeMobile(nativeLatin);
    check(latinDecoded && latinDecoded->text == latin, "Native URTF contains UTF-8 even with its legacy code-page header");
    check(replaceMobileText(packet, latin) == nativeLatin, "A Latin edit writes the native UTF-8 packet shape");
    check(!decodeMobile(sample(QByteArray::fromHex("636166e9"))), "Malformed UTF-8 is rejected");
    check(!decodeMobile(sample(QStringLiteral("café, 日本語").toUtf8())), "Mixed scripts still require layout support");
    check(!decodeMobile(sample("Bold text\\b0")) && !decodeMobile(sample("RTF escape \\'e9")),
          "Additional RTF control words and escape encodings are rejected");
    check(decide(original, original, original) == Action::unchanged, "A repeat sync is idempotent");
    check(decide(original, mobileEdit, original) == Action::sendToDesktop, "One mobile edit goes to desktop");
    check(decide(original, original, desktopEdit) == Action::sendToMobile, "One desktop edit goes to mobile");
    check(decide(original, mobileEdit, desktopEdit) == Action::conflict, "Independent edits conflict");
    check(decide(original, desktopEdit, desktopEdit) == Action::unchanged, "Identical edits converge");
    check(isPlainDesktopParagraph(false, {}, "p", "left"), "Default OneNote body remains plain text");
    check(isPlainDesktopParagraph(true, "font-family:Calibri;font-size:17.0pt", "p", "left"),
          "OneNote's default title style is allowed");
    check(isPlainDesktopParagraph(true, {}, "PageTitle", "left"), "A new page's default title is plain");
    check(!isPlainDesktopParagraph(false, {}, "Heading1", "left"), "A heading's quick style is rejected");
    check(!isPlainDesktopParagraph(false, {}, "PageTitle", "left"), "Title formatting is rejected in a body");
    check(!isPlainDesktopParagraph(false, {}, "p", "center"), "Explicit alignment is rejected");
    check(!isPlainDesktopParagraph(false, "font-weight:bold", "p", "left"), "Explicit body style is rejected");
    checkHelperCalls();
    checkInterruptedCreation();
    checkInterruptedUpdates();
    checkLineBreaks();
    checkSpacing();
    checkLists();
    checkPages();
    checkLedger();
    checkHelperFiles();
    checkMobile2007();
    checkConnectedHandheld();
    return failed != 0;
}
