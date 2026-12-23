#include "onenote/OneNoteLink.h"

#include <QDebug>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <QtEndian>

#include <initializer_list>

namespace {
QByteArray sample(const QByteArray& body = "First line.", const QByteArray& title = "A mobile note") {
    const QByteArray rtf = "{\\urtf1\\ansi\\ansicpg1252\\deff0\\deflang1033"
        "{\\fonttbl{\\f0\\fswiss\\fcharset0 Tahoma;}}\r\n"
        "{\\*\\generator msftedit 5.50.30.2001;}\\viewkind4\\uc1\\pard\\f0\\fs18 "
        + title + "\\par\r\n" + body + "\\par\r\n}\r\n" + QByteArray(1, '\0');
    const QByteArray name = title + ".00000001.1sp";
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

int failed = 0;
void check(bool actual, const char* message) {
    if (actual) return;
    ++failed;
    qCritical() << message;
}

using namespace oneNote;

QByteArray note(const Text& text) {
    auto body = text.body.toUtf8();
    body.replace("\n", "\\par\r\n");
    return sample(body, text.title.toUtf8());
}

const QChar kept(0xE000);
const QChar noBreak(0x00A0);

// What OneNote 2010 did with the HTML in a page update: it folds spaces, except in a spacerun span.
QString stored(QString html) {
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
    enum Fault { none, refused, lostBefore, lostAfter, lostUnmarked };
    QMap<QString, Page> pages;
    Fault onCreate{none}, onWrite{none};
    int created{0}, writes{0};

    QByteArray call(const QByteArray& op, const QString& id) override {
        const QString space = "xmlns:one=\"http://schemas.microsoft.com/office/onenote/2010/onenote\"";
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

    QString create(const QString&, const QString& marker) override {
        if (onCreate == refused) throw DesktopError{{"refused"}, 0x8004200b};
        if (onCreate == lostBefore) throw Failure{"lost"};
        const auto id = QString("page-%1").arg(++created);
        pages[id].marker = onCreate == lostUnmarked ? QString{} : marker;
        if (onCreate != none) throw Failure{"lost"};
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
            if (name == "Meta") page.marker = xml.attributes().value("content").toString();
            if (name == "Title" || name == "Outline") container = name;
            if (name == "Outline") page.lines.clear();
            if (name != "T") continue;
            const auto text = stored(xml.readElementText());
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

    QString identity() override { return "device"; }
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

void checkSpacing() {
    const QString body = "   \n\n  lead\ntrail  \na  b   c\n \n x\none \nend\n";
    for (const bool plainText : {false, true}) {
        Bench bench;
        bench.desktop.plainText = plainText;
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
}

int main() {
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
    checkInterruptedCreation();
    checkInterruptedUpdates();
    checkSpacing();
    checkLists();
    return failed != 0;
}
