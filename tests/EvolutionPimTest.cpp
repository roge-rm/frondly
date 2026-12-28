#include <libebook/libebook.h>
#include <libecal/libecal.h>
#include <libedataserver/libedataserver.h>

#include "../src/pim/PimICalendar.h"
#include "../src/pim/evolution/EvolutionProvider.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QUuid>

#include <cstdlib>
#include <memory>

using namespace frondly::pim;
using frondSync::PimKind;

namespace {

void check(bool valid, const char* message) {
    if (!valid) {
        qCritical("%s", message);
        std::exit(EXIT_FAILURE);
    }
}

void check(const Error& error) {
    if (error.status != Status::ok) {
        qCritical("Evolution provider: %s", qPrintable(error.message));
        std::exit(EXIT_FAILURE);
    }
}

RemoteRecord read(Provider& provider, const Collection& collection, const QString& id) {
    Snapshot snapshot;
    check(provider.snapshot(collection, snapshot));
    check(snapshot.complete, "snapshot incomplete");
    for (const auto& item : snapshot.records)
        if (item.id == id) return item;
    check(false, "expected record missing");
    return {};
}

RemoteRecord create(Provider& provider, const Collection& collection, const char* key, const char* value,
                    WriteRequest* original = nullptr) {
    WriteRequest write;
    write.createKey = QUuid::createUuid().toString(QUuid::WithoutBraces);
    write.record.kind = collection.kind;
    write.record.fields[key] = value;
    RemoteRecord created, retried;
    check(provider.write(collection, write, created));
    check(!created.id.isEmpty() && !created.revision.isEmpty(), "create acknowledgement incomplete");
    check(provider.write(collection, write, retried));
    check(created.id == retried.id && created.revision == retried.revision, "create retry returned a different record");
    if (original) *original = write;
    write.record.fields[key] += " - changed";
    check(provider.write(collection, write, retried).status == Status::conflict,
          "a create retry acknowledged conflicting content");
    const auto stored = read(provider, collection, created.id);
    check(stored.supported && stored.revision == created.revision && stored.record.fields.at(key) == value,
          "creating the item did not persist the requested field");
    return stored;
}

void testWriteErrors() {
    const struct {
        GQuark domain;
        int code;
        Status status;
    } errors[]{
        {E_CLIENT_ERROR, E_CLIENT_ERROR_PERMISSION_DENIED, Status::rejected},
        {E_CLIENT_ERROR, E_CLIENT_ERROR_INVALID_ARG, Status::rejected},
        {E_BOOK_CLIENT_ERROR, E_BOOK_CLIENT_ERROR_NO_SPACE, Status::rejected},
        {E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_INVALID_OBJECT, Status::rejected},
        {E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC, Status::conflict},
        {E_BOOK_CLIENT_ERROR, E_BOOK_CLIENT_ERROR_CONTACT_ID_ALREADY_EXISTS, Status::conflict},
        {E_BOOK_CLIENT_ERROR, E_BOOK_CLIENT_ERROR_CONTACT_NOT_FOUND, Status::conflict},
        {E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_ID_ALREADY_EXISTS, Status::conflict},
        {E_CAL_CLIENT_ERROR, E_CAL_CLIENT_ERROR_OBJECT_NOT_FOUND, Status::conflict},
        {E_CLIENT_ERROR, E_CLIENT_ERROR_AUTHENTICATION_REQUIRED, Status::unauthorized},
        {E_CLIENT_ERROR, E_CLIENT_ERROR_BUSY, Status::unavailable},
        {E_CLIENT_ERROR, E_CLIENT_ERROR_REPOSITORY_OFFLINE, Status::unavailable},
        {E_CLIENT_ERROR, E_CLIENT_ERROR_NOT_OPENED, Status::unavailable},
        // The call may have finished.
        {E_CLIENT_ERROR, E_CLIENT_ERROR_DBUS_ERROR, Status::retryLater},
        {G_DBUS_ERROR, G_DBUS_ERROR_NO_REPLY, Status::retryLater},
        {G_IO_ERROR, G_IO_ERROR_TIMED_OUT, Status::retryLater},
        {G_IO_ERROR, G_IO_ERROR_CLOSED, Status::retryLater},
        {E_CLIENT_ERROR, E_CLIENT_ERROR_OTHER_ERROR, Status::unconfirmed},
    };
    for (const auto& error : errors) {
        const auto sorted = evolutionWriteError(g_error_new_literal(error.domain, error.code, "Test error"));
        if (sorted.status != error.status) qCritical("%s %d", g_quark_to_string(error.domain), error.code);
        check(sorted.status == error.status && sorted.message == "Test error", "Evolution write error sorted wrong");
    }
    check(evolutionWriteError(nullptr).status == Status::unconfirmed, "a write that failed without an error was sorted wrong");
}

void testGuardedContact(Provider& provider) {
    GError* error = nullptr;
    auto* registry = e_source_registry_new_sync(nullptr, &error);
    check(registry, error ? error->message : "missing Evolution registry");
    auto* scratch = e_source_new(nullptr, nullptr, &error);
    check(scratch, error ? error->message : "test book source allocation failed");
    e_source_set_display_name(scratch, "Guarded test book");
    e_source_set_parent(scratch, "local-stub");
    auto* backend = E_SOURCE_BACKEND(e_source_get_extension(scratch, E_SOURCE_EXTENSION_ADDRESS_BOOK));
    e_source_backend_set_backend_name(backend, "local");
    auto* revisionGuard = E_SOURCE_REVISION_GUARDS(e_source_get_extension(scratch, E_SOURCE_EXTENSION_REVISION_GUARDS));
    e_source_revision_guards_set_enabled(revisionGuard, TRUE);
    check(e_source_registry_commit_source_sync(registry, scratch, nullptr, &error),
          error ? error->message : "test book could not be created");
    auto* source = e_source_registry_ref_source(registry, e_source_get_uid(scratch));
    check(source, "guarded test book source missing");
    auto* client = E_BOOK_CLIENT(e_book_client_connect_sync(source, guint(-1), nullptr, &error));
    check(client, error ? error->message : "missing Evolution address book client");
    const Collection collection{QString::fromUtf8(e_source_get_uid(source)), "Guarded test book", PimKind::contacts};
    WriteRequest original;
    auto record = create(provider, collection, "firstName", "Guarded Contact", &original);
    auto id = record.id.toUtf8();
    EContact* stale = nullptr;
    check(e_book_client_get_contact_sync(client, id.constData(), &stale, nullptr, &error),
          error ? error->message : "test contact missing");

    EContact* foreign = e_contact_duplicate(stale);
    e_vcard_add_attribute_with_value(E_VCARD(foreign), e_vcard_attribute_new(nullptr, "X-FRONDLY-PROVIDER-TEST"),
                                     "keep this desktop field");
    check(e_book_client_modify_contact_sync(client, foreign, E_BOOK_OPERATION_FLAG_CONFLICT_FAIL,
                                           nullptr, &error), error ? error->message : "test desktop edit failed");
    g_object_unref(foreign);
    RemoteRecord output;
    check(provider.write(collection, original, output).status == Status::conflict,
          "create retry acknowledged an unprojected desktop edit");
    record = read(provider, collection, record.id);

    WriteRequest update;
    update.operation = WriteRequest::Operation::update;
    update.id = record.id;
    update.expectedRevision = record.revision;
    update.record = record.record;
    update.record.fields["firstName"] = "Handheld edit";
    check(provider.write(collection, update, output));
    e_contact_set(stale, E_CONTACT_GIVEN_NAME, "Stale native edit");
    check(!e_book_client_modify_contact_sync(client, stale, E_BOOK_OPERATION_FLAG_CONFLICT_FAIL,
                                            nullptr, &error)
          && g_error_matches(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC),
          "Evolution did not reject a stale native REV in the guarded address book");
    g_clear_error(&error);
    g_object_unref(stale);
    g_object_unref(client);
    g_object_unref(source);
    g_object_unref(scratch);
    g_object_unref(registry);
}

void testCalendar(Provider& provider, const Collection& collection) {
    GError* error = nullptr;
    auto* registry = e_source_registry_new_sync(nullptr, &error);
    check(registry, error ? error->message : "missing Evolution registry");
    auto* source = e_source_registry_ref_source(registry, collection.id.toUtf8().constData());
    check(source, "calendar source missing");
    auto* client = E_CAL_CLIENT(e_cal_client_connect_sync(source, E_CAL_CLIENT_SOURCE_TYPE_EVENTS, guint(-1),
                                                         nullptr, &error));
    check(client, error ? error->message : "missing Evolution calendar client");

    auto* timezone = i_cal_timezone_get_builtin_timezone("America/Edmonton");
    check(timezone, "Edmonton time zone not available");
    check(e_cal_client_add_timezone_sync(client, timezone, nullptr, &error),
          error ? error->message : "adding native time zone failed");
    const QByteArray initial =
        "BEGIN:VEVENT\r\nUID:frondly-provider-test\r\nDTSTAMP:20260301T120000Z\r\n"
        "DTSTART;TZID=America/Edmonton:20260302T091500\r\nDTEND;TZID=America/Edmonton:20260302T100000\r\n"
        "RRULE:FREQ=WEEKLY;BYDAY=MO;COUNT=6\r\n"
        "EXDATE;TZID=America/Edmonton:20260309T091500\r\nSUMMARY:Recurring lab event\r\n"
        "X-FRONDLY-TEST:leave me in place\r\nEND:VEVENT\r\n";
    auto* fixture = i_cal_component_new_from_string(initial.constData());
    check(fixture, "calendar fixture could not be parsed");
    gchar* id = nullptr;
    check(e_cal_client_create_object_sync(client, fixture, E_CAL_OPERATION_FLAG_DISABLE_ITIP_MESSAGE, &id,
                                          nullptr, &error), error ? error->message : "creating the native event failed");
    const auto original = read(provider, collection, QString::fromUtf8(id));
    check(original.supported && original.record.fields.at("date") == "2026-03-02"
          && original.record.fields.at("startTime") == "09:15"
          && original.record.fields.at("repeatUntil") == "2026-04-06"
          && original.record.fields.at("exceptions") == "2026-03-09",
          "native recurrence, local time or exception was not projected");
    ICalComponent* stale = nullptr;
    check(e_cal_client_get_object_sync(client, id, nullptr, &stale, nullptr, &error),
          error ? error->message : "reading baseline recurrence failed");

    WriteRequest update;
    update.operation = WriteRequest::Operation::update;
    update.id = original.id;
    update.expectedRevision = original.revision;
    update.record = original.record;
    update.record.fields["summary"] = "Updated from the handheld";
    RemoteRecord updated;
    check(provider.write(collection, update, updated));
    check(updated.supported && updated.record.fields.at("summary") == "Updated from the handheld"
          && updated.record.fields.at("exceptions") == "2026-03-09", "calendar update lost its exclusion");
    check(provider.write(collection, update, updated).status == Status::conflict,
          "a stale revision was not rejected");
    ICalComponent* after = nullptr;
    check(e_cal_client_get_object_sync(client, id, nullptr, &after, nullptr, &error),
          error ? error->message : "reading the native update failed");
    gchar* encoded = i_cal_component_as_ical_string(after);
    const QByteArray stored(encoded);
    check(stored.contains("DTSTART;TZID=America/Edmonton:20260302T091500")
          && stored.contains("EXDATE;TZID=America/Edmonton:20260309T091500")
          && stored.contains("X-FRONDLY-TEST:leave me in place"), "calendar update lost zone or provider data");

    const auto flags = ECalOperationFlags(E_CAL_OPERATION_FLAG_CONFLICT_FAIL | E_CAL_OPERATION_FLAG_DISABLE_ITIP_MESSAGE);
    i_cal_component_set_sequence(after, 4);
    check(e_cal_client_modify_object_sync(client, after, E_CAL_OBJ_MOD_ALL, flags, nullptr, &error),
          error ? error->message : "editing the native event sequence failed");
    ICalComponent* bumped = nullptr;
    check(e_cal_client_get_object_sync(client, id, nullptr, &bumped, nullptr, &error),
          error ? error->message : "reading the bumped calendar sequence failed");
    check(i_cal_component_get_sequence(stale) < i_cal_component_get_sequence(bumped),
          "the stale and stored calendar sequence should differ");
    g_object_unref(bumped);
    i_cal_component_set_summary(stale, "Native edit based on stale calendar data");
    if (e_cal_client_modify_object_sync(client, stale, E_CAL_OBJ_MOD_ALL, flags, nullptr, &error)) {
        const auto item = read(provider, collection, original.id);
        check(item.record.fields.at("summary") == "Native edit based on stale calendar data",
              "calendar accepted a stale native write but did not apply it");
        qInfo("Evolution's local calendar accepted a stale native write even with CONFLICT_FAIL.");
    } else {
        check(g_error_matches(error, E_CLIENT_ERROR, E_CLIENT_ERROR_OUT_OF_SYNC),
              error ? error->message : "calendar stale native write failed unexpectedly");
        g_clear_error(&error);
    }

    // Evolution's editor names a zone by its libical ID.
    const QByteArray zone = ";TZID=" + QByteArray(i_cal_timezone_get_tzid(timezone)) + ':';
    check(zone.contains("/freeassociation.sourceforge.net/"), "Evolution no longer prefixes its zone names");
    const QByteArray native = QByteArray(initial).replace(";TZID=America/Edmonton:", zone).replace("frondly-provider-test", "native-zone")
                                  .replace("COUNT=6", "UNTIL=20260407T055959Z");
    auto* zoned = i_cal_component_new_from_string(native.constData());
    gchar* zonedId = nullptr;
    check(e_cal_client_create_object_sync(client, zoned, E_CAL_OPERATION_FLAG_DISABLE_ITIP_MESSAGE, &zonedId, nullptr, &error),
          error ? error->message : "creating an event with an Evolution zone failed");
    auto prefixed = read(provider, collection, QString::fromUtf8(zonedId));
    if (!prefixed.supported) qCritical("%s", qPrintable(prefixed.problem));
    check(prefixed.supported && prefixed.record.fields.at("startTime") == "09:15"
          && prefixed.record.fields.at("exceptions") == "2026-03-09" && prefixed.record.fields.at("repeatUntil") == "2026-04-06",
          "an event with an Evolution zone was not read");
    WriteRequest move;
    move.operation = WriteRequest::Operation::update;
    move.id = prefixed.id;
    move.expectedRevision = prefixed.revision;
    move.record = prefixed.record;
    move.record.fields["startTime"] = "09:30";
    check(provider.write(collection, move, prefixed));
    ICalComponent* moved = nullptr;
    check(e_cal_client_get_object_sync(client, zonedId, nullptr, &moved, nullptr, &error),
          error ? error->message : "reading the moved event failed");
    gchar* movedText = i_cal_component_as_ical_string(moved);
    const auto unfolded = QByteArray(movedText).replace("\r\n ", "");
    check(unfolded.contains("DTSTART" + zone + "20260302T093000") && unfolded.contains("EXDATE" + zone + "20260309T093000"),
          "the update changed the event's zone name");
    g_free(movedText);
    g_free(zonedId);
    g_object_unref(moved);
    g_object_unref(zoned);

    // An edited occurrence is separate data and has no handheld representation.
    const QByteArray detached =
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n" + initial +
        "BEGIN:VEVENT\r\nUID:frondly-provider-test\r\nRECURRENCE-ID:20260316T091500\r\n"
        "DTSTART:20260316T093000\r\nDTEND:20260316T100000\r\n"
        "SUMMARY:Moved occurrence\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
    frondSync::PimRecord skipped;
    QString incompatible;
    check(!decodeICalendar(detached, PimKind::calendar, skipped, incompatible),
          "moved recurrence was accepted as an ordinary event");

    g_free(encoded);
    g_free(id);
    g_object_unref(after);
    g_object_unref(stale);
    g_object_unref(fixture);
    g_object_unref(client);
    g_object_unref(source);
    g_object_unref(registry);
}

void run() {
    testWriteErrors();
    auto provider = makeEvolutionProvider();
    QString account;
    QList<Collection> sources;
    check(provider->collections(account, sources));
    check(!account.isEmpty(), "Evolution account identifier missing");

    QMap<PimKind, Collection> collections;
    for (const auto& source : sources)
        if (!collections.contains(source.kind)) collections.insert(source.kind, source);
    check(collections.size() == 4, "contacts, calendar, tasks and memo sources were not all discovered");

    const auto contacts = collections.value(PimKind::contacts);
    for (const auto& collection : collections)
        check(!collection.deletable, "Evolution cannot safely delete a remote item by revision");
    auto contact = create(*provider, contacts, "firstName", "Test Person");
    WriteRequest remove;
    remove.operation = WriteRequest::Operation::remove;
    remove.id = contact.id;
    remove.expectedRevision = contact.revision;
    RemoteRecord deleted;
    check(provider->write(contacts, remove, deleted).status == Status::unsupported,
          "Evolution accepted a deletion without a native revision guard");
    check(read(*provider, contacts, contact.id).revision == contact.revision,
          "the rejected contact delete changed the record");

    auto missing = contacts;
    missing.id = "missing-address-book";
    Snapshot snapshot;
    check(provider->snapshot(missing, snapshot).status == Status::unsupported && !snapshot.complete,
          "unavailable address book treated as an empty one");
    provider.reset();
    provider = makeEvolutionProvider();
    QString again;
    check(provider->collections(again, sources));
    check(again == account && read(*provider, contacts, contact.id).revision == contact.revision,
          "reopened Evolution provider lost its account or contact");

    testGuardedContact(*provider);
    create(*provider, collections.value(PimKind::tasks), "summary", "Try handheld tasks");
    create(*provider, collections.value(PimKind::memos), "text", "Temporary memo\nSecond line");
    testCalendar(*provider, collections.value(PimKind::calendar));
    qInfo("Evolution contact revision guards, safe create retry, recurrence, time zone, exclusion, tasks and memos passed.");
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 3 && args[1] == "--isolated") {
        const auto root = args[2];
        check(root.startsWith(QDir::tempPath() + "/frondly-eds-") && qEnvironmentVariable("HOME") == root
              && qEnvironmentVariable("XDG_DATA_HOME") == root + "/data"
              && qEnvironmentVariable("XDG_CONFIG_HOME") == root + "/config"
              && qEnvironmentVariable("XDG_CACHE_HOME") == root + "/cache"
              && qEnvironmentVariableIsSet("DBUS_SESSION_BUS_ADDRESS"), "refusing to open a non-test Evolution registry");
        run();
        return EXIT_SUCCESS;
    }

    QTemporaryDir root(QDir::tempPath() + "/frondly-eds-XXXXXX");
    check(root.isValid(), "cannot create a private Evolution test directory");
    for (const QString dir : {"data", "config", "cache", "runtime"}) {
        check(QDir(root.path()).mkdir(dir), "cannot create a private Evolution test subdirectory");
        check(QFile::setPermissions(root.filePath(dir), QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                   | QFileDevice::ExeOwner), "cannot protect a private Evolution test subdirectory");
    }
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("HOME", root.path());
    env.insert("XDG_DATA_HOME", root.filePath("data"));
    env.insert("XDG_CONFIG_HOME", root.filePath("config"));
    env.insert("XDG_CACHE_HOME", root.filePath("cache"));
    env.insert("XDG_RUNTIME_DIR", root.filePath("runtime"));
    env.insert("TZ", "America/Edmonton");
    env.remove("DBUS_SESSION_BUS_ADDRESS");
    QProcess isolated;
    isolated.setProcessEnvironment(env);
    isolated.setProcessChannelMode(QProcess::ForwardedChannels);
    isolated.start(QStringLiteral("dbus-run-session"),
                   {"--", app.applicationFilePath(), "--isolated", root.path()});
    if (!isolated.waitForStarted()) {
        qCritical("dbus-run-session is not available");
        return EXIT_FAILURE;
    }
    if (!isolated.waitForFinished(45000)) {
        isolated.kill();
        isolated.waitForFinished();
        qCritical("private Evolution test timed out");
        return EXIT_FAILURE;
    }
    return isolated.exitStatus() == QProcess::NormalExit ? isolated.exitCode() : EXIT_FAILURE;
}
