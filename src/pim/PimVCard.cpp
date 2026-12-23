#include "PimVCard.h"

#include <QDate>
#include <QList>
#include <QStringConverter>
#include <QStringList>
#include <QUrl>

namespace frondly::pim {
namespace {
using frondSync::PimRecord;

struct Property {
    QString name, head, value;
    bool removed{false};
};

QStringList splitValue(const QString& text, QChar separator)
{
    QStringList result{QString{}};
    bool quoted = false;
    for (QChar character : text) {
        if (character == separator && !quoted) result.append(QString{});
        else result.last().append(character);
        quoted = !quoted && character == '\\';
    }
    return result;
}

QString decoded(const QString& value)
{
    QString result;
    bool escaped = false;
    for (QChar character : value) {
        if (escaped) {
            result.append(character == 'n' || character == 'N' ? QChar('\n') : character);
            escaped = false;
        } else if (character == '\\') {
            escaped = true;
        } else {
            result.append(character);
        }
    }
    if (escaped) result.append('\\');
    return result;
}

QString encoded(QString value)
{
    value.replace('\\', QStringLiteral("\\\\"));
    value.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    value.replace('\r', '\n');
    value.replace('\n', QStringLiteral("\\n"));
    value.replace(',', QStringLiteral("\\,"));
    value.replace(';', QStringLiteral("\\;"));
    return value;
}

class Card {
public:
    bool parse(const QByteArray& bytes, QString& error)
    {
        QStringDecoder utf8(QStringDecoder::Utf8);
        QString text = utf8(bytes);
        if (utf8.hasError() || text.contains(QChar::Null)) {
            error = QStringLiteral("This vCard is not UTF-8.");
            return false;
        }
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        QStringList lines;
        for (const auto& line : text.split('\n')) {
            if (line.startsWith(' ') || line.startsWith('\t')) {
                if (lines.isEmpty()) {
                    error = QStringLiteral("This vCard begins with a folded line.");
                    return false;
                }
                lines.last().append(line.mid(1));
            } else if (!line.isEmpty()) {
                lines.append(line);
            }
        }
        if (lines.size() < 3 || lines.first().compare(QStringLiteral("BEGIN:VCARD"), Qt::CaseInsensitive) ||
            lines.last().compare(QStringLiteral("END:VCARD"), Qt::CaseInsensitive)) {
            error = QStringLiteral("This resource is not a single vCard.");
            return false;
        }
        for (qsizetype index = 1; index < lines.size() - 1; ++index) {
            const QString& line = lines.at(index);
            bool quoted = false;
            qsizetype colon = 0;
            for (; colon < line.size(); ++colon) {
                if (line.at(colon) == '"') quoted = !quoted;
                if (line.at(colon) == ':' && !quoted) break;
            }
            if (colon == 0 || colon == line.size() || line.contains('\r')) {
                error = QStringLiteral("This vCard contains an invalid property.");
                return false;
            }
            const auto head = line.left(colon);
            const QString name = head.section(';', 0, 0).section('.', -1).toUpper();
            const auto value = line.mid(colon + 1);
            if (name == QStringLiteral("BEGIN") || name == QStringLiteral("END")) {
                error = QStringLiteral("This resource contains more than one vCard.");
                return false;
            }
            properties.append({name, head, value});
        }
        const QString version = value(QStringLiteral("VERSION"));
        if (version != QStringLiteral("3.0") && version != QStringLiteral("4.0")) {
            error = QStringLiteral("This vCard version is unsupported.");
            return false;
        }
        const QString kind = value(QStringLiteral("KIND")) + value(QStringLiteral("X-ADDRESSBOOKSERVER-KIND"));
        if (!kind.isEmpty() && kind.compare(QStringLiteral("individual"), Qt::CaseInsensitive) &&
            kind.compare(QStringLiteral("org"), Qt::CaseInsensitive)) {
            error = QStringLiteral("This address book entry is a group or an unsupported kind.");
            return false;
        }
        // Rewriting legacy per-property encodings would leave the encoding declaration out of sync.
        for (const auto& item : properties) {
            if (item.head.contains(QStringLiteral(";ENCODING=QUOTED-PRINTABLE"), Qt::CaseInsensitive) ||
                item.head.contains(QStringLiteral(";CHARSET="), Qt::CaseInsensitive)) {
                error = QStringLiteral("This vCard uses a legacy property encoding.");
                return false;
            }
        }
        return true;
    }

    QList<qsizetype> indexes(const QString& first, const QString& second = {}) const
    {
        QList<qsizetype> result;
        for (qsizetype i = 0; i < properties.size(); ++i) {
            const auto& property = properties.at(i);
            if (!property.removed && (property.name == first || (!second.isEmpty() && property.name == second)))
                result.append(i);
        }
        return result;
    }

    QString value(const QString& name) const
    {
        const auto matches = indexes(name);
        return matches.isEmpty() ? QString{} : properties.at(matches.first()).value;
    }

    void set(const QString& name, const QString& value)
    {
        const auto matches = indexes(name);
        if (matches.isEmpty()) {
            if (!value.isEmpty()) properties.append({name, name, value});
        } else {
            auto& property = properties[matches.first()];
            property.value = value;
            property.removed = value.isEmpty();
        }
    }

    QByteArray serialize() const
    {
        QByteArray bytes("BEGIN:VCARD\r\n");
        for (const auto& property : properties) {
            if (property.removed) continue;
            const auto line = (property.head + ':' + property.value).toUtf8();
            qsizetype start = 0;
            for (qsizetype length = 75; line.size() - start > length; length = 74) {
                qsizetype end = start + length;
                while ((static_cast<unsigned char>(line[end]) & 0xc0) == 0x80) --end;
                bytes.append(line.sliced(start, end - start)).append("\r\n ");
                start = end;
            }
            bytes.append(line.sliced(start)).append("\r\n");
        }
        return bytes.append("END:VCARD\r\n");
    }

    QList<Property> properties;
};

bool hasType(const Property& property, const QString& type)
{
    for (const auto& parameter : property.head.section(';', 1).split(';')) {
        if (!parameter.startsWith(QStringLiteral("TYPE="), Qt::CaseInsensitive)) continue;
        auto values = parameter.mid(5);
        values.remove('"');
        for (const auto& value : values.split(',')) {
            if (value.compare(type, Qt::CaseInsensitive) == 0) return true;
        }
    }
    return false;
}

int phoneLabel(const Property& property)
{
    if (property.name == QStringLiteral("EMAIL")) return 4;
    if (hasType(property, QStringLiteral("CELL"))) return 7;
    if (hasType(property, QStringLiteral("FAX"))) return 2;
    if (hasType(property, QStringLiteral("PAGER"))) return 6;
    if (hasType(property, QStringLiteral("HOME"))) return 1;
    if (hasType(property, QStringLiteral("MAIN-NUMBER"))) return 5;
    if (hasType(property, QStringLiteral("WORK"))) return 0;
    return 3;
}

QString phoneValue(const Property& property)
{
    auto value = decoded(property.value);
    if (property.name == QStringLiteral("TEL") && value.startsWith(QStringLiteral("tel:"), Qt::CaseInsensitive))
        value = QUrl::fromPercentEncoding(value.mid(4).toUtf8());
    return value;
}

QString field(const PimRecord& record, const std::string& key)
{
    const auto found = record.fields.find(key);
    return found == record.fields.end() ? QString{} : QString::fromStdString(found->second);
}

void setField(PimRecord& record, const std::string& key, const QString& value)
{
    if (!value.isEmpty()) record.fields[key] = value.toStdString();
}

const char* addressFields[] = {"street", "city", "state", "postalCode", "country"};
const struct { const char* property; const char* field; } simpleFields[] = {
    {"TITLE", "title"}, {"NOTE", "note"}, {"URL", "webpage"}
};

PimRecord projected(const Card& card)
{
    PimRecord record;
    record.kind = frondSync::PimKind::contacts;
    const auto names = splitValue(card.value(QStringLiteral("N")), ';');
    setField(record, "lastName", decoded(names.value(0)));
    setField(record, "firstName", decoded(names.value(1)));
    if (!record.fields.count("lastName") && !record.fields.count("firstName"))
        setField(record, "firstName", decoded(card.value(QStringLiteral("FN"))));
    const auto organisation = splitValue(card.value(QStringLiteral("ORG")), ';');
    setField(record, "company", decoded(organisation.value(0)));
    for (const auto& item : simpleFields)
        setField(record, item.field, decoded(card.value(QLatin1String(item.property))));
    const auto birthday = card.value(QStringLiteral("BDAY"));
    const auto date = QDate::fromString(birthday, birthday.size() == 8 ? QStringLiteral("yyyyMMdd") : QStringLiteral("yyyy-MM-dd"));
    if (date.isValid()) setField(record, "birthday", date.toString(Qt::ISODate));
    record.category = decoded(splitValue(card.value(QStringLiteral("CATEGORIES")), ',').value(0)).toStdString();
    const auto accessClass = decoded(card.value(QStringLiteral("CLASS"))).trimmed();
    record.secret = accessClass.compare(QStringLiteral("PRIVATE"), Qt::CaseInsensitive) == 0 ||
                    accessClass.compare(QStringLiteral("CONFIDENTIAL"), Qt::CaseInsensitive) == 0 ||
                    card.value(QStringLiteral("X-FROND-PRIVATE")).trimmed().compare(QStringLiteral("TRUE"), Qt::CaseInsensitive) == 0;
    const auto phones = card.indexes(QStringLiteral("TEL"), QStringLiteral("EMAIL"));
    for (qsizetype i = 0; i < qMin<qsizetype>(phones.size(), 7); ++i) {
        const auto& property = card.properties.at(phones.at(i));
        const auto value = phoneValue(property);
        if (value.isEmpty()) continue;
        const auto slot = std::to_string(i + 1);
        setField(record, "phone" + slot, value);
        setField(record, "phoneLabel" + slot, QString::number(phoneLabel(property)));
    }
    const auto addresses = card.indexes(QStringLiteral("ADR"));
    for (qsizetype i = 0; i < qMin<qsizetype>(addresses.size(), 3); ++i) {
        const auto parts = splitValue(card.properties.at(addresses.at(i)).value, ';');
        const auto slot = i == 0 ? std::string{} : std::to_string(i + 1);
        for (int part = 0; part < 5; ++part)
            setField(record, addressFields[part] + slot, decoded(parts.value(part + 2)));
    }
    return record;
}

QString displayName(const PimRecord& record)
{
    auto display = (field(record, "firstName") + ' ' + field(record, "lastName")).trimmed();
    if (display.isEmpty()) display = field(record, "company");
    return display;
}

// The display name in the same style as the current one, or nothing if that isn't made from the name.
QString renamed(const QString& current, const QString& before, const QString& after)
{
    const auto parts = [](const QString& value) {
        auto result = splitValue(value, ';');
        for (auto& part : result) part = decoded(splitValue(part, ',').join(' ')).simplified();
        while (result.size() < 5) result.append(QString{});
        return result;
    };
    // Family, given and additional names, prefix and suffix.
    const auto old = parts(before), next = parts(after);
    const auto styled = [](const QStringList& name, int style) {
        const auto given = ((style & 1 ? name[3] + ' ' : QString{}) + name[1] + (style & 2 ? ' ' + name[2] : QString{})).simplified();
        auto text = style & 4 ? name[0] + (given.isEmpty() || name[0].isEmpty() ? QString{} : QStringLiteral(", ")) + given
                              : (given + ' ' + name[0]).trimmed();
        if (style & 24 && !name[4].isEmpty()) text += (style & 8 ? QStringLiteral(" ") : QStringLiteral(", ")) + name[4];
        return text;
    };
    for (int style = 0; style < 24; ++style)
        if (const auto text = styled(old, style); !text.isEmpty() && text == current.simplified()) return styled(next, style);
    return {};
}

Property newPhone(int label, const QString& value, bool version4, const QStringList& additionalTypes = {})
{
    static const char* types[] = {"work", "home", "fax", "", "", "main-number", "pager", "cell"};
    const auto name = label == 4 ? QStringLiteral("EMAIL") : QStringLiteral("TEL");
    auto head = name;
    auto selected = additionalTypes;
    const auto type = QLatin1String(types[qBound(0, label, 7)]);
    if (!type.isEmpty()) selected.prepend(type);
    if (!selected.isEmpty()) head += QStringLiteral(";TYPE=") + selected.join(',');
    if (label != 4 && version4) head += QStringLiteral(";VALUE=text");
    return {name, head, encoded(value)};
}

void putPhones(Card& card, const PimRecord& record)
{
    const auto indexes = card.indexes(QStringLiteral("TEL"), QStringLiteral("EMAIL"));
    const bool version4 = card.value(QStringLiteral("VERSION")) == QStringLiteral("4.0");
    for (int i = 0; i < 7; ++i) {
        const auto slot = std::to_string(i + 1);
        const auto value = field(record, "phone" + slot);
        const auto index = indexes.value(i, -1);
        auto labelText = field(record, "phoneLabel" + slot);
        const int label = labelText.isEmpty() ? (value.contains('@') ? 4 : 3) : labelText.toInt();
        if (index < 0) {
            if (!value.isEmpty()) card.properties.append(newPhone(label, value, version4));
            continue;
        }
        auto& current = card.properties[index];
        if (value.isEmpty()) current.removed = true;
        else if (value == phoneValue(current) && label == phoneLabel(current)) continue;
        else if (label == phoneLabel(current)) {
            // Preserve URI syntax, preferences and type parameters when only the number changes.
            if (current.name == QStringLiteral("TEL") && current.value.startsWith(QStringLiteral("tel:"), Qt::CaseInsensitive))
                current.value = QStringLiteral("tel:") + QString::fromLatin1(QUrl::toPercentEncoding(value, "+-().;="));
            else current.value = encoded(value);
        } else {
            const QStringList transferableTypes{QStringLiteral("work"), QStringLiteral("home"), QStringLiteral("fax"),
                                                QStringLiteral("main-number"), QStringLiteral("pager"), QStringLiteral("cell")};
            const auto parameters = current.head.section(';', 1).split(';', Qt::SkipEmptyParts);
            QStringList otherTypes, otherParameters;
            for (const auto& parameter : parameters) {
                if (parameter.startsWith(QStringLiteral("TYPE="), Qt::CaseInsensitive)) {
                    auto types = parameter.mid(5);
                    types.remove('"');
                    for (const auto& type : types.split(',', Qt::SkipEmptyParts)) {
                        if (!transferableTypes.contains(type, Qt::CaseInsensitive)) otherTypes.append(type);
                    }
                } else if (!parameter.startsWith(QStringLiteral("VALUE="), Qt::CaseInsensitive)) {
                    otherParameters.append(parameter);
                }
            }
            auto replacement = newPhone(label, value, version4, otherTypes);
            const auto group = current.head.section(';', 0, 0);
            const auto dot = group.lastIndexOf('.');
            if (dot >= 0) replacement.head.prepend(group.left(dot + 1));
            if (!otherParameters.isEmpty()) replacement.head += ';' + otherParameters.join(';');
            current = replacement;
        }
    }
}

void putAddresses(Card& card, const PimRecord& record, const PimRecord& previous)
{
    const auto indexes = card.indexes(QStringLiteral("ADR"));
    for (int i = 0; i < 3; ++i) {
        const auto index = indexes.value(i, -1);
        const auto slot = i == 0 ? std::string{} : std::to_string(i + 1);
        const auto& raw = index < 0 ? QString{} : card.properties.at(index).value;
        auto parts = splitValue(raw, ';');
        while (parts.size() < 7) parts.append(QString{});
        for (int part = 0; part < 5; ++part) {
            const auto fieldName = addressFields[part] + slot;
            const auto value = field(record, fieldName);
            if (value != field(previous, fieldName)) parts[part + 2] = encoded(value);
        }
        const auto combined = parts.join(';');
        const bool empty = combined.count(';') == combined.size();
        if (index < 0) {
            if (!empty) card.properties.append({QStringLiteral("ADR"), QStringLiteral("ADR"), combined});
        } else if (combined != raw) {
            card.properties[index].removed = empty;
            card.properties[index].value = combined;
        }
    }
}
}  // namespace

bool decodeVCard(const QByteArray& data, PimRecord& record, QString& error)
{
    Card card;
    if (!card.parse(data, error)) return false;
    record = projected(card);
    return true;
}

QString vCardUid(const QByteArray& data)
{
    Card card;
    QString error;
    return card.parse(data, error) ? decoded(card.value(QStringLiteral("UID"))) : QString{};
}

QByteArray encodeVCard(const PimRecord& record, const QString& stableUid,
                       const QByteArray& current, QString& error)
{
    Card card;
    if (!current.isEmpty() && !card.parse(current, error)) return {};
    if (current.isEmpty()) {
        if (stableUid.isEmpty()) {
            error = QStringLiteral("A vCard needs a stable identifier.");
            return {};
        }
        card.set(QStringLiteral("VERSION"), QStringLiteral("3.0"));
        card.set(QStringLiteral("UID"), encoded(stableUid));
    }
    const auto previous = projected(card);
    if (previous.secret && !record.secret) {
        error = QStringLiteral("This vCard is private or confidential.");
        return {};
    }
    const bool nameChanged = field(record, "firstName") != field(previous, "firstName") ||
                             field(record, "lastName") != field(previous, "lastName");
    const auto previousNames = card.value(QStringLiteral("N"));
    if (nameChanged || current.isEmpty()) {
        auto names = splitValue(card.value(QStringLiteral("N")), ';');
        while (names.size() < 5) names.append(QString{});
        if (field(record, "lastName") != field(previous, "lastName") || current.isEmpty())
            names[0] = encoded(field(record, "lastName"));
        if (field(record, "firstName") != field(previous, "firstName") || current.isEmpty())
            names[1] = encoded(field(record, "firstName"));
        card.set(QStringLiteral("N"), names.join(';'));
    }
    const auto previousName = decoded(card.value(QStringLiteral("FN")));
    const auto newName = displayName(record);
    if (current.isEmpty() || previousName.isEmpty() || (previousName == displayName(previous) && previousName != newName))
        card.set(QStringLiteral("FN"), encoded(newName.isEmpty() ? QStringLiteral("Unnamed contact") : newName));
    if (nameChanged && !current.isEmpty()) {
        // Evolution lists contacts by its own copy of the name.
        for (const auto& property : {QStringLiteral("FN"), QStringLiteral("X-EVOLUTION-FILE-AS")}) {
            const auto shown = decoded(card.value(property));
            if (property == QStringLiteral("FN") && shown != previousName) continue;  // Already changed above.
            const auto next = renamed(shown, previousNames, card.value(QStringLiteral("N")));
            if (!next.isEmpty()) card.set(property, encoded(next));
        }
    }

    if (field(record, "company") != field(previous, "company")) {
        auto parts = splitValue(card.value(QStringLiteral("ORG")), ';');
        parts[0] = encoded(field(record, "company"));
        card.set(QStringLiteral("ORG"), parts.join(';'));
    }
    for (const auto& item : simpleFields) {
        if (field(record, item.field) != field(previous, item.field))
            card.set(QLatin1String(item.property), encoded(field(record, item.field)));
    }
    if (field(record, "birthday") != field(previous, "birthday")) {
        const auto birthday = field(record, "birthday");
        const auto date = QDate::fromString(birthday, Qt::ISODate);
        if (!birthday.isEmpty() && !date.isValid()) {
            error = QStringLiteral("The contact has an invalid birthday.");
            return {};
        }
        card.set(QStringLiteral("BDAY"), date.isValid() ? date.toString(QStringLiteral("yyyy-MM-dd")) : QString{});
    }
    if (record.category != previous.category) {
        auto categories = splitValue(card.value(QStringLiteral("CATEGORIES")), ',');
        categories[0] = encoded(QString::fromStdString(record.category));
        categories.removeAll(QString{});
        card.set(QStringLiteral("CATEGORIES"), categories.join(','));
    }
    if (record.secret != previous.secret)
        card.set(QStringLiteral("X-FROND-PRIVATE"), record.secret ? QStringLiteral("TRUE") : QString{});
    putPhones(card, record);
    putAddresses(card, record, previous);
    return card.serialize();
}
}  // namespace frondly::pim
