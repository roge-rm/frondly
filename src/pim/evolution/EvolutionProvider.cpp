#include <libebook/libebook.h>
#include <libecal/libecal.h>
#include <libedataserver/libedataserver.h>

#include "EvolutionProvider.h"
#include "../PimICalendar.h"
#include "../PimVCard.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QMap>
#include <QUuid>

namespace frondly::pim {
namespace {

using frondSync::PimKind;
using Operation = WriteRequest::Operation;

struct Unref {
    void operator()(gpointer object) const { g_object_unref(object); }
};
template<typename T>
using Object = std::unique_ptr<T, Unref>;

struct Free {
    void operator()(gpointer data) const { g_free(data); }
};
using GString = std::unique_ptr<gchar, Free>;

struct ListUnref {
    void operator()(GSList* list) const { g_slist_free_full(list, g_object_unref); }
};
using Objects = std::unique_ptr<GSList, ListUnref>;

struct SourcesUnref {
    void operator()(GList* list) const { g_list_free_full(list, g_object_unref); }
};
using Sources = std::unique_ptr<GList, SourcesUnref>;

struct EdsError {
    GError* error{};
    ~EdsError() { g_clear_error(&error); }

    bool is(GQuark domain, int code) const { return g_error_matches(error, domain, code); }
};

struct SourceType {
    PimKind kind;
    const char* extension;
    ECalClientSourceType calendarType;
    ICalComponentKind component;
};

const SourceType types[]{
    {PimKind::contacts, E_SOURCE_EXTENSION_ADDRESS_BOOK, E_CAL_CLIENT_SOURCE_TYPE_LAST, I_CAL_NO_COMPONENT},
    {PimKind::calendar, E_SOURCE_EXTENSION_CALENDAR, E_CAL_CLIENT_SOURCE_TYPE_EVENTS, I_CAL_VEVENT_COMPONENT},
    {PimKind::tasks, E_SOURCE_EXTENSION_TASK_LIST, E_CAL_CLIENT_SOURCE_TYPE_TASKS, I_CAL_VTODO_COMPONENT},
    {PimKind::memos, E_SOURCE_EXTENSION_MEMO_LIST, E_CAL_CLIENT_SOURCE_TYPE_MEMOS, I_CAL_VJOURNAL_COMPONENT}
};

const SourceType& sourceType(PimKind kind) {
    for (const auto& type : types)
        if (type.kind == kind) return type;
    Q_UNREACHABLE();
}

QString message(const char* text) {
    return QCoreApplication::translate("EvolutionPim", text);
}

Error adaptError(const EdsError& failure) {
    if (!failure.error) return {Status::failed, message("Evolution Data Server did not complete the operation.")};
    Status status = Status::failed;
    if (failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC)
        || failure.is(E_BOOK_CLIENT_ERROR, E_BOOK_CLIENT_ERROR_CONTACT_ID_ALREADY_EXISTS)
        || failure.is(E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_ID_ALREADY_EXISTS)) {
        status = Status::conflict;
    } else if (failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_PERMISSION_DENIED)
               || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_AUTHENTICATION_REQUIRED)
               || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_AUTHENTICATION_FAILED)) {
        status = Status::unauthorized;
    } else if (failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_BUSY)
               || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_REPOSITORY_OFFLINE)
               || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_OFFLINE_UNAVAILABLE)
               || failure.is(G_IO_ERROR, G_IO_ERROR_TIMED_OUT)
               || failure.is(G_DBUS_ERROR, G_DBUS_ERROR_NO_REPLY)) {
        status = Status::retryLater;
    }
    return {status, QString::fromUtf8(failure.error->message)};
}

// Sorts the reply to an add or modify call that failed.
Error writeFailure(const EdsError& failure) {
    auto error = adaptError(failure);
    if (failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_PERMISSION_DENIED)
        || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_INVALID_ARG)
        || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_NOT_SUPPORTED)
        || failure.is(E_BOOK_CLIENT_ERROR, E_BOOK_CLIENT_ERROR_NO_SPACE)
        || failure.is(E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_INVALID_OBJECT)
        || failure.is(E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_INVALID_RANGE)
        || failure.is(E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_UNKNOWN_USER)) {
        error.status = Status::rejected;
    } else if (failure.is(E_BOOK_CLIENT_ERROR, E_BOOK_CLIENT_ERROR_CONTACT_NOT_FOUND)
               || failure.is(E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) {
        error.status = Status::conflict;
    } else if (failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_BUSY)
               || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_REPOSITORY_OFFLINE)
               || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_OFFLINE_UNAVAILABLE)
               || failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_NOT_OPENED)) {
        error.status = Status::unavailable;
    } else if (failure.is(E_CLIENT_ERROR, E_CLIENT_ERROR_DBUS_ERROR)
               || (failure.error && (failure.error->domain == G_DBUS_ERROR || failure.error->domain == G_IO_ERROR))) {
        // The data server can finish the call after the connection to it drops.
        error.status = Status::retryLater;
    } else if (error.status == Status::failed) {
        error.status = Status::unconfirmed;
    }
    return error;
}

bool localSource(ESourceRegistry* registry, ESource* source, const SourceType& type) {
    if (!source || !e_source_registry_check_enabled(registry, source)
        || !e_source_has_extension(source, type.extension))
        return false;
    auto* extension = E_SOURCE_BACKEND(e_source_get_extension(source, type.extension));
    const auto backend = e_source_backend_get_backend_name(extension);
    return backend && g_str_equal(backend, "local");
}

Object<EClient> open(const Collection& collection, Error& error) {
    const auto& type = sourceType(collection.kind);
    EdsError failure;
    Object<ESourceRegistry> registry(e_source_registry_new_sync(nullptr, &failure.error));
    if (!registry) {
        error = adaptError(failure);
        return {};
    }
    Object<ESource> source(e_source_registry_ref_source(registry.get(), collection.id.toUtf8().constData()));
    if (!localSource(registry.get(), source.get(), type)) {
        error = {Status::unsupported, message("This local Evolution collection is no longer available.")};
        return {};
    }
    // A local collection can open before EDS reports its online state.
    constexpr auto connectTimeoutSeconds = guint(-1);
    Object<EClient> client(collection.kind == PimKind::contacts
        ? e_book_client_connect_sync(source.get(), connectTimeoutSeconds, nullptr, &failure.error)
        : e_cal_client_connect_sync(source.get(), type.calendarType, connectTimeoutSeconds, nullptr, &failure.error));
    if (!client) error = adaptError(failure);
    return client;
}

QString revision(const QByteArray& raw) {
    return QString::fromLatin1(QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex());
}

QString contactId(EContact* contact) {
    return QString::fromUtf8(static_cast<const char*>(e_contact_get_const(contact, E_CONTACT_UID)));
}

QByteArray contactRaw(EContact* contact) {
#if EDS_CHECK_VERSION(3, 59, 1)
    GString raw(e_vcard_convert_to_string(E_VCARD(contact), E_VCARD_VERSION_30));
#else
    GString raw(e_vcard_to_string(E_VCARD(contact), EVC_FORMAT_VCARD_30));
#endif
    return QByteArray(raw.get());
}

QByteArray contactContent(EContact* contact, bool preserveRevision) {
    const Object<EContact> content(e_contact_duplicate(contact));
    // EDS can move UID ahead of other attributes on an individual read. It is already the record ID.
    e_contact_set(content.get(), E_CONTACT_UID, nullptr);
    if (!preserveRevision) e_contact_set(content.get(), E_CONTACT_REV, nullptr);
    return contactRaw(content.get());
}

QByteArray calendarRaw(ICalComponent* component) {
    GString raw(i_cal_component_as_ical_string(component));
    return QByteArray(raw.get());
}

bool detached(ICalComponent* component) {
    return i_cal_component_count_properties(component, I_CAL_RECURRENCEID_PROPERTY) > 0;
}

RemoteRecord projectContact(EContact* contact, const QByteArray& raw) {
    RemoteRecord result{contactId(contact), revision(contactContent(contact, true)), {}, false};
    result.record.kind = PimKind::contacts;
    QString warning;
    const bool list = e_contact_get(contact, E_CONTACT_IS_LIST);
    result.supported = decodeVCard(raw, result.record, warning) && !list;
    if (!result.supported) result.problem = list ? message("This is a contact list.") : warning;
    return result;
}

RemoteRecord projectCalendar(const QString& id, const QByteArray& raw, PimKind kind) {
    RemoteRecord result{id, revision(raw), {}, false};
    result.record.kind = kind;
    QString warning;
    result.supported = decodeICalendar(raw, kind, result.record, warning);
    if (!result.supported) result.problem = warning;
    return result;
}

constexpr const char* allContacts = "(contains \"x-evolution-any-field\" \"\")";
constexpr auto bookFlags = E_BOOK_OPERATION_FLAG_CONFLICT_FAIL;
const auto calendarFlags = ECalOperationFlags(E_CAL_OPERATION_FLAG_CONFLICT_FAIL
                                             | E_CAL_OPERATION_FLAG_DISABLE_ITIP_MESSAGE);

bool findContact(EBookClient* client, const QString& id, Object<EContact>& contact, Error& error) {
    EdsError failure;
    EContact* found = nullptr;
    if (!e_book_client_get_contact_sync(client, id.toUtf8().constData(), &found, nullptr, &failure.error)) {
        if (failure.is(E_BOOK_CLIENT_ERROR, E_BOOK_CLIENT_ERROR_CONTACT_NOT_FOUND)) return true;
        error = adaptError(failure);
        return false;
    }
    contact.reset(found);
    return true;
}

bool findCalendar(ECalClient* client, const QString& id, Objects& objects, Error& error) {
    EdsError failure;
    GSList* found = nullptr;
    if (!e_cal_client_get_objects_for_uid_sync(client, id.toUtf8().constData(), &found, nullptr, &failure.error)) {
        if (failure.is(E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND)) return true;
        error = adaptError(failure);
        return false;
    }
    objects.reset(found);
    return true;
}

ICalComponent* singleCalendar(GSList* objects) {
    if (!objects || objects->next) return nullptr;
    auto* component = e_cal_component_get_icalcomponent(E_CAL_COMPONENT(objects->data));
    return component && !detached(component) ? component : nullptr;
}

Error simultaneousChange() {
    return {Status::conflict, message("The Evolution record changed since it was read.")};
}

Error unsafeRecord() {
    return {Status::unsupported, message("This record cannot safely be changed on the handheld.")};
}

Error readbackFailure() {
    return {Status::unconfirmed, message("Evolution did not return the record it just saved.")};
}

Error createConflict() {
    return {Status::conflict, message("An Evolution record with this sync identifier contains different data.")};
}

bool sameProjection(const RemoteRecord& first, const RemoteRecord& second) {
    return first.supported && second.supported && first.record.fields == second.record.fields
           && first.record.extras == second.record.extras && first.record.category == second.record.category
           && first.record.secret == second.record.secret && first.record.archived == second.record.archived;
}

QByteArray calendarContent(ICalComponent* item) {
    const Object<ICalComponent> content(i_cal_component_clone(item));
    for (const auto type : {I_CAL_DTSTAMP_PROPERTY, I_CAL_CREATED_PROPERTY, I_CAL_LASTMODIFIED_PROPERTY,
                            I_CAL_SEQUENCE_PROPERTY}) {
        while (auto* entry = i_cal_component_get_first_property(content.get(), type)) {
            i_cal_component_remove_property(content.get(), entry);
            g_object_unref(entry);
        }
    }
    return calendarRaw(content.get());
}

QString createdUid(const QString& createKey) {
    const QUuid key(createKey);
    return key.isNull() ? QString{} : QStringLiteral("frondly-") + key.toString(QUuid::WithoutBraces);
}

QString sourceUid(const WriteRequest& request) {
    return request.operation == Operation::create ? createdUid(request.createKey) : request.id;
}

Error writeContact(EBookClient* client, const WriteRequest& request, RemoteRecord& result) {
    const QString uid = sourceUid(request);
    if (uid.isEmpty()) return {Status::rejected, message("The contact is missing its sync identifier.")};

    Object<EContact> old;
    Error error;
    if (!findContact(client, uid, old, error)) return beforeWrite(error, request.retry);
    const bool creating = request.operation == Operation::create;
    QByteArray raw;
    if (old) {
        raw = contactRaw(old.get());
        result = projectContact(old.get(), raw);
        if (!creating && result.revision != request.expectedRevision) return simultaneousChange();
        if (!creating && !result.supported) return unsafeRecord();
    } else if (!creating) {
        return simultaneousChange();
    }

    QString invalid;
    const auto encoded = encodeVCard(request.record, uid, creating ? QByteArray{} : raw, invalid);
    if (encoded.isEmpty()) return {Status::unsupported, invalid};
    Object<EContact> updated(e_contact_new_from_vcard_with_uid(encoded.constData(), uid.toUtf8().constData()));
    if (!updated || contactId(updated.get()) != uid) return unsafeRecord();
    if (creating && old) {
        const auto wanted = projectContact(updated.get(), contactRaw(updated.get()));
        return sameProjection(result, wanted) && contactContent(old.get(), false) == contactContent(updated.get(), false)
            ? Error{} : createConflict();
    }

    EdsError failure;
    if (creating) {
        gchar* added = nullptr;
        if (!e_book_client_add_contact_sync(client, updated.get(), bookFlags, &added, nullptr, &failure.error))
            return writeFailure(failure);
        GString addedUid(added);
        if (QString::fromUtf8(addedUid.get()) != uid) return readbackFailure();
    } else {
        // The local book checks REV when this source has Evolution's Revision Guards enabled.
        e_contact_set(updated.get(), E_CONTACT_REV, e_contact_get_const(old.get(), E_CONTACT_REV));
        Object<EContact> fresh;
        if (!findContact(client, uid, fresh, error)) return beforeWrite(error, request.retry);
        if (!fresh || revision(contactContent(fresh.get(), true)) != request.expectedRevision) return simultaneousChange();
        if (!e_book_client_modify_contact_sync(client, updated.get(), bookFlags, nullptr, &failure.error))
            return writeFailure(failure);
    }
    Object<EContact> stored;
    if (!findContact(client, uid, stored, error)) return afterWrite(error);
    if (!stored) return readbackFailure();
    result = projectContact(stored.get(), contactRaw(stored.get()));
    return result.supported ? Error{} : readbackFailure();
}

Error writeCalendar(ECalClient* client, const Collection& collection, const WriteRequest& request, RemoteRecord& result) {
    const QString uid = sourceUid(request);
    if (uid.isEmpty()) return {Status::rejected, message("The calendar item is missing its sync identifier.")};
    Objects old;
    Error error;
    if (!findCalendar(client, uid, old, error)) return beforeWrite(error, request.retry);
    const bool creating = request.operation == Operation::create;
    QByteArray raw;
    auto* existing = singleCalendar(old.get());
    if (old) {
        if (!existing) return creating ? createConflict() : unsafeRecord();
        raw = calendarRaw(existing);
        result = projectCalendar(uid, raw, collection.kind);
        if (!creating && result.revision != request.expectedRevision) return simultaneousChange();
        if (!creating && !result.supported) return unsafeRecord();
    } else if (!creating) {
        return simultaneousChange();
    }

    QString invalid;
    const auto encoded = encodeICalendar(request.record, uid, creating ? QByteArray{} : raw, invalid);
    if (encoded.isEmpty()) return {Status::unsupported, invalid};
    Object<ICalComponent> parsed(i_cal_component_new_from_string(encoded.constData()));
    if (!parsed) return unsafeRecord();
    const auto type = sourceType(collection.kind).component;
    Object<ICalComponent> child;
    if (i_cal_component_isa(parsed.get()) == I_CAL_VCALENDAR_COMPONENT)
        child.reset(i_cal_component_get_first_component(parsed.get(), type));
    auto* updated = child ? child.get() : parsed.get();
    if (i_cal_component_isa(updated) != type) return unsafeRecord();
    if (creating && existing) {
        const auto wanted = projectCalendar(uid, calendarRaw(updated), collection.kind);
        return sameProjection(result, wanted) && calendarContent(existing) == calendarContent(updated)
                   ? Error{} : createConflict();
    }

    EdsError failure;
    if (creating) {
        gchar* added = nullptr;
        if (!e_cal_client_create_object_sync(client, updated, calendarFlags, &added, nullptr, &failure.error))
            return writeFailure(failure);
        GString addedUid(added);
        if (QString::fromUtf8(addedUid.get()) != uid) return readbackFailure();
    } else {
        // The file calendar backend cannot check a per-item revision during modify.
        Objects fresh;
        if (!findCalendar(client, uid, fresh, error)) return beforeWrite(error, request.retry);
        auto* freshItem = singleCalendar(fresh.get());
        if (!freshItem || revision(calendarRaw(freshItem)) != request.expectedRevision) return simultaneousChange();
        if (!e_cal_client_modify_object_sync(client, updated, E_CAL_OBJ_MOD_ALL, calendarFlags,
                                            nullptr, &failure.error))
            return writeFailure(failure);
    }
    Objects stored;
    if (!findCalendar(client, uid, stored, error)) return afterWrite(error);
    auto* item = singleCalendar(stored.get());
    if (!item) return readbackFailure();
    result = projectCalendar(uid, calendarRaw(item), collection.kind);
    return result.supported ? Error{} : readbackFailure();
}

class EvolutionProvider final : public Provider {
public:
    Error collections(QString& accountId, QList<Collection>& result) override {
        result.clear();
        EdsError failure;
        Object<ESourceRegistry> registry(e_source_registry_new_sync(nullptr, &failure.error));
        if (!registry) return adaptError(failure);
        // Local built-in source UIDs may be reused under another XDG data directory.
        const auto location = QDir(QString::fromUtf8(g_get_user_data_dir())).absolutePath();
        accountId = QStringLiteral("evolution:") + revision(location.toUtf8());
        for (const auto& type : types) {
            Sources sources(e_source_registry_list_enabled(registry.get(), type.extension));
            for (const auto* node = sources.get(); node; node = node->next) {
                auto* source = E_SOURCE(node->data);
                if (!localSource(registry.get(), source, type)) continue;
                GString displayName(e_source_registry_dup_unique_display_name(registry.get(), source, type.extension));
                result.append({QString::fromUtf8(e_source_get_uid(source)), QString::fromUtf8(displayName.get()),
                               type.kind, true, false});
            }
        }
        return {};
    }

    Error snapshot(const Collection& collection, Snapshot& result) override {
        result = {{}, false};
        Error error;
        const auto client = open(collection, error);
        if (!client) return error;
        EdsError failure;
        GSList* items = nullptr;
        if (collection.kind == PimKind::contacts) {
            if (!e_book_client_get_contacts_sync(E_BOOK_CLIENT(client.get()), allContacts, &items,
                                                 nullptr, &failure.error))
                return adaptError(failure);
            const Objects owner(items);
            for (const auto* node = items; node; node = node->next) {
                auto* contact = E_CONTACT(node->data);
                auto record = projectContact(contact, contactRaw(contact));
                if (record.id.isEmpty()) return {Status::failed, message("Evolution returned a contact without an identifier.")};
                result.records.append(std::move(record));
            }
        } else {
            if (!e_cal_client_get_object_list_sync(E_CAL_CLIENT(client.get()), "#t", &items, nullptr, &failure.error))
                return adaptError(failure);
            const Objects owner(items);
            QMap<QString, RemoteRecord> records;
            for (const auto* node = items; node; node = node->next) {
                auto* component = I_CAL_COMPONENT(node->data);
                const QString uid = QString::fromUtf8(i_cal_component_get_uid(component));
                if (uid.isEmpty()) return {Status::failed, message("Evolution returned an item without an identifier.")};
                if (records.contains(uid)) {
                    records[uid].supported = false;
                    records[uid].problem = message("The event has changed occurrences. Edit it in Evolution.");
                } else {
                    auto projected = projectCalendar(uid, calendarRaw(component), collection.kind);
                    if (detached(component)) {
                        projected.supported = false;
                        projected.problem = message("The event has changed occurrences. Edit it in Evolution.");
                    }
                    records.insert(uid, std::move(projected));
                }
            }
            result.records = records.values();
        }
        result.complete = true;
        return {};
    }

    Error write(const Collection& collection, const WriteRequest& request, RemoteRecord& result) override {
        result = {};
        // The address book and calendar remove calls accept IDs without a revision precondition.
        if (request.operation == Operation::remove)
            return {Status::unsupported, message("Evolution cannot check revisions when removing records.")};
        if (request.record.kind != collection.kind)
            return {Status::rejected, message("The record does not belong to this Evolution collection.")};
        if (request.operation != Operation::create && request.expectedRevision.isEmpty())
            return simultaneousChange();
        Error error;
        const auto client = open(collection, error);
        if (!client) return beforeWrite(error, request.retry);
        // The cached setting can still be the default just after the client opens.
        EdsError failure;
        if (e_client_is_readonly(client.get())
            && !e_client_retrieve_properties_sync(client.get(), nullptr, &failure.error))
            return beforeWrite(adaptError(failure), request.retry);
        if (e_client_is_readonly(client.get()))
            return {Status::unauthorized, message("This Evolution collection is read-only.")};
        if (collection.kind == PimKind::contacts)
            return writeContact(E_BOOK_CLIENT(client.get()), request, result);
        return writeCalendar(E_CAL_CLIENT(client.get()), collection, request, result);
    }

    std::optional<frondSync::PimRecord> projected(const Collection& collection, const frondSync::PimRecord& record) const override {
        QString problem;
        frondSync::PimRecord result;
        const auto uid = QStringLiteral("frondly");
        const bool stored = collection.kind == PimKind::contacts
            ? decodeVCard(encodeVCard(record, uid, {}, problem), result, problem)
            : decodeICalendar(encodeICalendar(record, uid, {}, problem), collection.kind, result, problem);
        return stored ? std::optional(result) : std::nullopt;
    }

    QStringList createdIds(const Collection&, const QString& createKey) const override {
        const auto uid = createdUid(createKey);
        return uid.isEmpty() ? QStringList{} : QStringList{uid};
    }
};

}  // namespace

std::unique_ptr<Provider> makeEvolutionProvider() {
    return std::make_unique<EvolutionProvider>();
}

Error evolutionWriteError(_GError* error) {
    const EdsError failure{error};
    return writeFailure(failure);
}

}  // namespace frondly::pim
