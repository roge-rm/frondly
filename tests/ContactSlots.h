#pragma once

#include <QStringList>
#include <QTemporaryDir>

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>

#include "pim/PimDesktopSync.h"
#include "sync/SyncStore.h"

#define SLOT_CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "ContactSlots.h line %d: %s\n", __LINE__, #condition); std::exit(1); } } while (false)

// Edits the stored desktop contact in its own format.
struct SlotDesktop {
    frondly::pim::Provider* provider;
    std::function<QStringList()> phones;     // "type value" in stored order
    std::function<QStringList()> streets;
    std::function<void(const QString&)> note;
    std::function<void(const QString&, const QString&)> changePhone;  // An empty new value deletes it.
    std::function<void(const QString&, const QString&)> addPhone;     // type, value
    std::function<void(const QString&, const QString&)> changeStreet;
    std::function<void(const QString&)> addStreet;
};

struct SlotSync {
    explicit SlotSync(frondly::pim::Provider& provider) : provider(provider) {
        std::string error;
        SLOT_CHECK(root.isValid() && library.Open(root.path().toStdString(), error));
        SLOT_CHECK(library.CreateProfile("Slots", info, error) && local.Open(library.ProfilePath(info), error));
        profile = {root.path(), info.id, {}};
        QList<frondly::pim::Collection> books;
        SLOT_CHECK(provider.collections(source.account, books).status == frondly::pim::Status::ok && !books.isEmpty());
        source.provider = "test";
        source.collection = books.first();
        SLOT_CHECK(storeSource(profile, source.collection.kind, source).status == frondly::pim::Status::ok);
    }

    frondly::pim::Preview preview(bool deletions = false) {
        frondly::pim::Preview shown;
        const auto error = previewSync(profile, source, provider, deletions, shown);
        if (error.status != frondly::pim::Status::ok) std::fprintf(stderr, "%s\n", qPrintable(error.message));
        SLOT_CHECK(error.status == frondly::pim::Status::ok);
        return shown;
    }

    // Expects one change in the given direction, and nothing left over after it.
    void run(int toFrondly, int toDesktop, bool skips = false) {
        const auto shown = preview();
        SLOT_CHECK(shown.toFrondly == toFrondly && shown.toDesktop == toDesktop && shown.conflicts.isEmpty());
        frondly::pim::Outcome outcome;
        const auto error = applySync(profile, source, provider, false, shown.ticket, outcome);
        if (error.status != frondly::pim::Status::ok) std::fprintf(stderr, "%s\n", qPrintable(error.message));
        SLOT_CHECK(error.status == frondly::pim::Status::ok);
        SLOT_CHECK(outcome.skipped.size() == (skips ? 1 : 0));
        if (!skips) SLOT_CHECK(!preview().hasChanges());
    }

    frondSync::PimRecord only() {
        const auto records = local.PimRecords(source.collection.kind);
        SLOT_CHECK(records.size() == 1);
        return records.front();
    }

    void edit(const std::map<std::string, std::string>& values) {
        auto record = only();
        for (const auto& [key, value] : values) {
            if (value.empty()) record.fields.erase(key);
            else record.fields[key] = value;
        }
        std::string error;
        SLOT_CHECK(local.SavePimRecord(record, error));
    }

    frondly::pim::Provider& provider;
    QTemporaryDir root;
    frondSync::SyncLibrary library;
    frondSync::ProfileInfo info;
    frondSync::SyncProfile local;
    frondly::pim::Profile profile;
    frondly::pim::Source source;
};

// The filled phone and street slots, like "1:0=111" for slot 1 with the Work label.
inline QStringList slotsOf(const frondSync::PimRecord& record) {
    const auto text = [&](const std::string& key) {
        const auto found = record.fields.find(key);
        return found == record.fields.end() ? QString{} : QString::fromStdString(found->second);
    };
    QStringList result;
    for (int slot = 1; slot <= 7; ++slot) {
        const auto suffix = std::to_string(slot);
        if (!text("phone" + suffix).isEmpty())
            result << QStringLiteral("%1:%2=%3").arg(slot).arg(text("phoneLabel" + suffix), text("phone" + suffix));
    }
    for (const std::string suffix : {"", "2", "3"})
        if (!text("street" + suffix).isEmpty())
            result << QStringLiteral("street%1=%2 %3").arg(QString::fromStdString(suffix), text("street" + suffix), text("city" + suffix));
    return result;
}

inline void testContactSlots(SlotDesktop desktop) {
    SlotSync sync(*desktop.provider);
    frondSync::PimRecord palm;
    palm.kind = frondSync::PimKind::contacts;
    palm.fields = {{"lastName", "Palmer"}, {"phone1", "111"}, {"phone4", "444"}, {"phone5", "a@example.test"},
                   {"phoneLabel1", "0"}, {"phoneLabel2", "1"}, {"phoneLabel3", "2"}, {"phoneLabel4", "7"},
                   {"phoneLabel5", "4"}, {"displayPhone", "4"}, {"street", "1 First"}, {"city", "Edmonton"},
                   {"street3", "3 Third"}, {"city3", "Edmonton"}};
    std::string error;
    SLOT_CHECK(sync.local.SavePimRecord(palm, error));
    sync.run(0, 1);
    SLOT_CHECK((desktop.phones() == QStringList{"work 111", "cell 444", "email a@example.test"}));

    // Unrelated edits, twice each way.
    for (const char* round : {"one", "two"}) {
        const auto before = sync.only().fields;
        desktop.note(round);
        sync.run(1, 0);
        auto after = sync.only().fields;
        SLOT_CHECK(after.at("note") == round);
        after.erase("note");
        auto expected = before;
        expected.erase("note");
        SLOT_CHECK(after == expected);
        sync.edit({{"title", round}});
        sync.run(0, 1);
        SLOT_CHECK((desktop.phones() == QStringList{"work 111", "cell 444", "email a@example.test"}));
        SLOT_CHECK((desktop.streets() == QStringList{"1 First", "3 Third"}));
    }

    // Changed on the desktop.
    desktop.changePhone("a@example.test", "b@example.test");
    desktop.changeStreet("3 Third", "33 Third");
    sync.run(1, 0);
    SLOT_CHECK((slotsOf(sync.only()) == QStringList{"1:0=111", "4:7=444", "5:4=b@example.test", "street=1 First Edmonton",
                                                    "street3=33 Third Edmonton"}));
    sync.edit({{"title", "three"}});
    sync.run(0, 1);
    SLOT_CHECK((desktop.phones() == QStringList{"work 111", "cell 444", "email b@example.test"}));

    // Deleted on the desktop. The entries after it move up there, and stay put here.
    desktop.changePhone("111", {});
    desktop.changeStreet("1 First", {});
    sync.run(1, 0);
    SLOT_CHECK((slotsOf(sync.only()) == QStringList{"4:7=444", "5:4=b@example.test", "street3=33 Third Edmonton"}));
    SLOT_CHECK(sync.only().fields.at("displayPhone") == "4");
    sync.edit({{"title", "four"}});
    sync.run(0, 1);
    SLOT_CHECK((desktop.phones() == QStringList{"cell 444", "email b@example.test"}));
    SLOT_CHECK(desktop.streets() == QStringList{"33 Third"});

    // Added on the desktop.
    desktop.addPhone("home", "222");
    desktop.addStreet("2 Second");
    sync.run(1, 0);
    SLOT_CHECK((slotsOf(sync.only()) == QStringList{"1:1=222", "4:7=444", "5:4=b@example.test", "street=2 Second ",
                                                    "street3=33 Third Edmonton"}));
    desktop.note("three");
    sync.run(1, 0);
    SLOT_CHECK(slotsOf(sync.only()).size() == 5);

    // Changed, deleted, moved and added on the handheld.
    sync.edit({{"phone4", "4444"}, {"street3", "3 Third"}});
    sync.run(0, 1);
    auto phones = desktop.phones();
    phones.sort();
    SLOT_CHECK((phones == QStringList{"cell 4444", "email b@example.test", "home 222"}));
    sync.edit({{"phone1", {}}, {"phone2", "222"}, {"phoneLabel2", "1"}, {"phone7", "777"}, {"phoneLabel7", "0"},
               {"street", {}}, {"street2", "9 Ninth"}});
    sync.run(0, 1);
    phones = desktop.phones();
    phones.sort();
    SLOT_CHECK((phones == QStringList{"cell 4444", "email b@example.test", "home 222", "work 777"}));
    SLOT_CHECK((desktop.streets() == QStringList{"3 Third", "9 Ninth"}));
    sync.edit({{"phone4", {}}});
    sync.run(0, 1);
    desktop.note("four");
    sync.run(1, 0);
    SLOT_CHECK((slotsOf(sync.only()) == QStringList{"2:1=222", "5:4=b@example.test", "7:0=777", "street2=9 Ninth ",
                                                    "street3=3 Third Edmonton"}));

    // The entry shown in the handheld's list is deleted.
    desktop.changePhone("b@example.test", {});
    sync.run(1, 0);
    SLOT_CHECK(sync.only().fields.at("displayPhone") == "1");
    SLOT_CHECK(desktop.phones().size() == 2);
}
