#include "onenote/OneNoteSync.h"

#include <QDebug>
#include <QtEndian>

#include <initializer_list>

namespace {
QByteArray sample(const QByteArray& body = "First line.") {
    const QByteArray rtf = "{\\urtf1\\ansi\\ansicpg1252\\deff0\\deflang1033"
        "{\\fonttbl{\\f0\\fswiss\\fcharset0 Tahoma;}}\r\n"
        "{\\*\\generator msftedit 5.50.30.2001;}\\viewkind4\\uc1\\pard\\f0\\fs18 "
        "A mobile note\\par\r\n" + body + "\\par\r\n}\r\n" + QByteArray(1, '\0');
    const QByteArray name = "A mobile note.00000001.1sp";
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
}

int main() {
    using namespace oneNote;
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
    return failed != 0;
}
