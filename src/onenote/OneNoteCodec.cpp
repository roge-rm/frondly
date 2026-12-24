#include "OneNoteSync.h"

#include <QRegularExpression>
#include <QtEndian>

namespace oneNote {
namespace {
constexpr qsizetype frameSize = 4;
constexpr qsizetype nameOffset = 7;
constexpr qsizetype packetLimit = 16384;

const QRegularExpression namePattern(R"re(\A[^\\/:*?"<>|\x00-\x1f]{1,150}\.[0-9]+sp\z)re");
const QRegularExpression mobileRtf(
    R"re(\A(\{\\urtf1\\ansi\\ansicpg[0-9]+\\deff0\\deflang[0-9]+\{\\fonttbl\{\\f0\\fswiss\\fcharset0 [^{}\\\r\n]+;\}\}\r\n\{\\\*\\generator [A-Za-z0-9. ]+;\}\\viewkind4\\uc1\\pard\\f0\\fs[0-9]+ )((?:[^{}\\\r\n]*\\par\r\n)+)(\}\r\n\x00)\z)re");

bool canWrite(const Text& text) {
    static const QRegularExpression rtfControl(R"re([{}\\])re");
    return !text.title.isEmpty() && text.title.size() <= 120 && !text.title.contains(u'\n') &&
        text.body.count(u'\n') <= 63 && isPlainText(text.title) && isPlainText(text.body) &&
        !text.title.contains(rtfControl) && !text.body.contains(rtfControl);
}

struct Packet {
    MobileNote note;
    qsizetype rtfLengthOffset;
    QRegularExpressionMatch rtf;
};

std::optional<Packet> unpack(const QByteArray& packet) {
    if (packet.size() < 12 || packet.size() > packetLimit ||
        qFromLittleEndian<quint32>(packet.constData()) != packet.size() - frameSize || packet[4] != char(1))
        return {};
    const auto nameLength = qFromLittleEndian<quint16>(packet.constData() + 5);
    const auto rtfLengthOffset = nameOffset + 2 * nameLength;
    if (nameLength > 160 || rtfLengthOffset + 4 > packet.size() ||
        qFromLittleEndian<quint32>(packet.constData() + rtfLengthOffset) != packet.size() - rtfLengthOffset - 4)
        return {};
    QString name;
    for (int i = 0; i < nameLength; ++i)
        name.append(QChar(qFromLittleEndian<quint16>(packet.constData() + nameOffset + 2 * i)));
    if (!namePattern.match(name).hasMatch()) return {};

    // OneNote Mobile's URTF stores UTF-8, including with its ansicpg1252 header.
    const auto bytes = packet.mid(rtfLengthOffset + 4);
    const auto decoded = QString::fromUtf8(bytes);
    if (decoded.toUtf8() != bytes) return {};
    const auto rtf = mobileRtf.match(decoded);
    if (!rtf.hasMatch()) return {};
    auto lines = rtf.captured(2).split(QStringLiteral("\\par\r\n"));
    if (lines.size() < 2 || !lines.takeLast().isEmpty()) return {};
    Text text{lines.takeFirst(), lines.join(u'\n')};
    if (!canWrite(text)) return {};
    return Packet{{name, text}, rtfLengthOffset, rtf};
}
}

std::optional<MobileNote> decodeMobile(const QByteArray& packet) {
    const auto contents = unpack(packet);
    return contents ? std::optional(contents->note) : std::nullopt;
}

QByteArray replaceMobileText(const QByteArray& packet, const Text& text) {
    const auto input = unpack(packet);
    if (!input || !canWrite(text) || text.title != input->note.text.title) return {};
    auto rtf = input->rtf.captured(1) + text.title + QStringLiteral("\\par\r\n");
    if (!text.body.isEmpty()) {
        for (const auto& line : text.body.split(u'\n')) rtf += line + QStringLiteral("\\par\r\n");
    }
    rtf += input->rtf.captured(3);
    const auto bytes = rtf.toUtf8();
    auto result = packet.left(input->rtfLengthOffset + 4);
    result += bytes;
    if (result.size() > packetLimit) return {};
    qToLittleEndian<quint32>(result.size() - frameSize, result.data());
    qToLittleEndian<quint32>(bytes.size(), result.data() + input->rtfLengthOffset);
    return result;
}

Action decide(const Text& baseline, const Text& mobile, const Text& desktop) {
    if (mobile == desktop) return Action::unchanged;
    if (desktop == baseline) return Action::sendToDesktop;
    if (mobile == baseline) return Action::sendToMobile;
    return Action::conflict;
}

bool isPlainText(QStringView text) {
    for (const auto character : text) {
        if (character == u'\n' || (character >= u' ' && character <= u'~') ||
            (character >= u'\u00A1' && character <= u'\u00FF' && character != u'\u00AD') ||
            character == u'\u20AC') continue;
        return false;
    }
    return true;
}

bool isPlainDesktopStyle(bool title, const QString& style) {
    static const QRegularExpression font(
        R"re(\Afont-family:Calibri;font-size:(11|17)(?:\.0+)?pt;?\z)re",
        QRegularExpression::CaseInsensitiveOption);
    return style.isEmpty() || font.match(style).captured(1) == (title ? "17" : "11");
}

bool isPlainDesktopParagraph(bool title, const QString& style, const QString& quickStyle, const QString& alignment) {
    const bool defaultQuickStyle = quickStyle.isEmpty() || quickStyle == "p" || (title && quickStyle == "PageTitle");
    return defaultQuickStyle && (alignment.isEmpty() || alignment == "left") &&
        (style.isEmpty() || (title && isPlainDesktopStyle(title, style)));
}

} // namespace oneNote
