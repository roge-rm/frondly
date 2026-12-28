#import <Contacts/Contacts.h>
#import <EventKit/EventKit.h>

#include "NativeProvider.h"

#include <QSet>

namespace frondly::pim::native {
namespace {
const Error denied{Status::unauthorized, "Allow full access in System Settings, Privacy & Security, then reconnect."};
const Error changed{Status::conflict, "The Apple folder or record changed. Preview again."};
const Error failed{Status::unconfirmed, "Could not confirm the change in the Apple app."};
QString text(NSString* value) { return value ? QString::fromNSString(value) : QString{}; }
QDateTime local(NSDate* value) { return QDateTime::fromMSecsSinceEpoch(qRound64(value.timeIntervalSince1970 * 1000)); }
NSDate* date(QDateTime value) { return [NSDate dateWithTimeIntervalSince1970:value.toMSecsSinceEpoch()/1000.0]; }

NSArray* properties() {
    return @[CNContactIdentifierKey, CNContactGivenNameKey, CNContactFamilyNameKey,
             CNContactOrganizationNameKey, CNContactJobTitleKey, CNContactPhoneNumbersKey, CNContactEmailAddressesKey];
}

QString phoneType(NSString* label) {
    if ([label isEqualToString:CNLabelWork]) return "0";
    if ([label isEqualToString:CNLabelHome]) return "1";
    if ([label isEqualToString:CNLabelPhoneNumberMobile] || [label isEqualToString:CNLabelPhoneNumberiPhone]) return "7";
    return {};
}

RemoteRecord contact(CNContact* c) {
    RemoteRecord item;
    item.id = text(c.identifier);
    auto& r = item.record;
    r.kind = PimKind::contacts;
    put(r, "firstName", text(c.givenName));
    put(r, "lastName", text(c.familyName));
    put(r, "company", text(c.organizationName));
    put(r, "title", text(c.jobTitle));
    int index = 0;
    QSet<QString> labels;
    for (CNLabeledValue<CNPhoneNumber*>* phone in c.phoneNumbers) {
        const auto label = phoneType(phone.label);
        if (label.isEmpty() || labels.contains(label)) item.supported = false;
        labels.insert(label);
        auto suffix = std::to_string(++index);
        put(r, "phone" + suffix, text(phone.value.stringValue));
        put(r, "phoneLabel" + suffix, label);
    }
    if (c.emailAddresses.count > 1) item.supported = false;
    for (CNLabeledValue<NSString*>* email in c.emailAddresses) {
        auto suffix = std::to_string(++index);
        put(r, "phone" + suffix, text(email.value));
        put(r, "phoneLabel" + suffix, "4");
    }
    return finish(item, {});
}

void update(CNMutableContact* c, const PimRecord& r) {
    c.givenName = field(r,"firstName").toNSString();
    c.familyName = field(r,"lastName").toNSString();
    c.jobTitle = field(r,"title").toNSString();
    c.organizationName = field(r,"company").toNSString();
    NSMutableArray* phones = [NSMutableArray array];
    NSMutableArray* emails = [NSMutableArray array];
    for (int i = 1; i <= 7; ++i) {
        auto n = std::to_string(i);
        const auto label = field(r, "phoneLabel" + n);
        const auto number = field(r, "phone" + n);
        if (number.isEmpty()) continue;
        if (label == "4") {
            CNLabeledValue* prior = c.emailAddresses.firstObject;
            [emails addObject:prior ? [prior labeledValueBySettingValue:number.toNSString()]
                                    : [CNLabeledValue labeledValueWithLabel:CNLabelOther value:number.toNSString()]];
        } else {
            NSString* tag = label == "0" ? CNLabelWork : label == "1" ? CNLabelHome : CNLabelPhoneNumberMobile;
            CNPhoneNumber* value = [CNPhoneNumber phoneNumberWithStringValue:number.toNSString()];
            CNLabeledValue* previous = nil;
            for (CNLabeledValue* p in c.phoneNumbers) if (phoneType(p.label) == label) previous = p;
            [phones addObject:previous ? [previous labeledValueBySettingValue:value]
                                       : [CNLabeledValue labeledValueWithLabel:tag value:value]];
        }
    }
    c.phoneNumbers = phones;
    c.emailAddresses = emails;
}

RemoteRecord eventRow(EKEvent* e) {
    RemoteRecord item;
    item.id = text(e.calendarItemIdentifier);
    auto& r = item.record;
    r.kind = PimKind::calendar;
    item.supported = !e.hasRecurrenceRules && !e.isDetached && !e.hasAttendees &&
        e.status != EKEventStatusCanceled && setTimes(r, {local(e.startDate), local(e.endDate), bool(e.allDay)});
    put(r, "summary", text(e.title));
    put(r, "note", text(e.notes));
    put(r, "location", text(e.location));
    return finish(item, text(e.lastModifiedDate.description));
}

class Apple final : public Store {
    CNContactStore* contacts = nil;
    EKEventStore* events = nil;
    QDateTime start = QDate::currentDate().addYears(-1).startOfDay();
    QDateTime end = QDate::currentDate().addYears(2).startOfDay();

    bool allowed(PimKind kind) {
        if (kind == PimKind::contacts)
            return [CNContactStore authorizationStatusForEntityType:CNEntityTypeContacts] == CNAuthorizationStatusAuthorized;
        auto status = [EKEventStore authorizationStatusForEntityType:EKEntityTypeEvent];
        if (@available(macOS 14.0, *)) return status == EKAuthorizationStatusFullAccess;
        return status == EKAuthorizationStatusAuthorized;
    }
    bool request(PimKind k) {
        if (allowed(k)) return true;
        auto ready = dispatch_semaphore_create(0);
        auto completion = ^(BOOL, NSError*) { dispatch_semaphore_signal(ready); };
        if (k == PimKind::contacts) {
            [contacts requestAccessForEntityType:CNEntityTypeContacts completionHandler:completion];
        } else if (@available(macOS 14.0, *)) {
            [events requestFullAccessToEventsWithCompletion:completion];
        } else {
            [events requestAccessToEntityType:EKEntityTypeEvent completion:completion];
        }
        return !dispatch_semaphore_wait(ready, dispatch_time(DISPATCH_TIME_NOW, 120 * NSEC_PER_SEC)) && allowed(k);
    }
    CNContact* find(const Collection& c, const QString& id, bool create = false) {
        NSError* error = nil;
        auto containers = [contacts containersMatchingPredicate:nil error:&error];
        for (CNContainer* container in containers) {
            if (text(container.identifier) != c.id) continue;
            if (create) return [CNMutableContact new];
            auto query = [[CNContactFetchRequest alloc] initWithKeysToFetch:properties()];
            query.unifyResults = NO;
            query.predicate = [CNContact predicateForContactsInContainerWithIdentifier:container.identifier];
            __block CNContact* result = nil;
            NSString* wanted = id.toNSString();
            BOOL ok = [contacts enumerateContactsWithFetchRequest:query error:&error usingBlock:^(CNContact* contact, BOOL* stop) {
                if ([contact.identifier isEqualToString:wanted]) { result = contact; *stop = YES; }
            }];
            return ok ? result : nil;
        }
        return nil;
    }
 public:
    Error folders(PimKind k, QString& account, QList<Collection>& result) override {
        @autoreleasepool {
            if (k == PimKind::contacts) contacts = [CNContactStore new];
            else if (k == PimKind::calendar) events = [EKEventStore new];
            else return {Status::unsupported, "Choose Contacts or Calendar."};
            if (!request(k)) return denied;
            account = "Apple local stores";
            if (contacts) {
                NSError* error = nil;
                for (CNContainer* c in [contacts containersMatchingPredicate:nil error:&error])
                    result.append({text(c.identifier), text(c.name), k, c.type != CNContainerTypeExchange, false});
                if (error) return denied;
            } else {
                for (EKCalendar* calendar in [events calendarsForEntityType:EKEntityTypeEvent])
                    result.append({text(calendar.calendarIdentifier), text(calendar.source.title) + " / " + text(calendar.title),
                                   k, bool(calendar.allowsContentModifications), false});
            }
            return {};
        }
    }
    Error read(const Collection& c, QList<RemoteRecord>& rows) override {
        @autoreleasepool {
            if (!allowed(c.kind)) return denied;
            if (contacts) {
                if (!find(c, {}, true)) return changed;
                CNContactFetchRequest* query = [[CNContactFetchRequest alloc] initWithKeysToFetch:properties()];
                query.unifyResults = NO;
                query.predicate = [CNContact predicateForContactsInContainerWithIdentifier:c.id.toNSString()];
                NSError* error = nil;
                auto* target = &rows;
                BOOL ok = [contacts enumerateContactsWithFetchRequest:query error:&error usingBlock:^(CNContact* entry, BOOL*) {
                    target->append(contact(entry));
                }];
                if (!ok || error) return denied;
            } else {
                EKCalendar* calendar = [events calendarWithIdentifier:c.id.toNSString()];
                if (!calendar) return changed;
                NSPredicate* query = [events predicateForEventsWithStartDate:date(start) endDate:date(end) calendars:@[calendar]];
                auto matches = [events eventsMatchingPredicate:query];
                if (!matches) return denied;
                QSet<QString> seen;
                for (EKEvent* event in matches) {
                    auto row = eventRow(event);
                    if (seen.contains(row.id) && !row.supported) continue;
                    seen.insert(row.id);
                    rows.append(row);
                }
            }
            if (!allowed(c.kind)) return denied;
            return {};
        }
    }
    Error save(const Collection& c, const WriteRequest& w, RemoteRecord& out) override {
        @autoreleasepool {
            if (!allowed(c.kind)) return denied;
            const bool create = w.id.isEmpty();
            NSError* error = nil;
            if (contacts) {
                CNContact* before = find(c, w.id, create);
                if (!before || (!create && contact(before).revision != w.expectedRevision)) return changed;
                CNMutableContact* entry = [before mutableCopy];
                update(entry, w.record);
                CNSaveRequest* save = [CNSaveRequest new];
                if (create) [save addContact:entry toContainerWithIdentifier:c.id.toNSString()];
                else [save updateContact:entry];
                if (![contacts executeSaveRequest:save error:&error]) return failed;
                auto after = find(c, text(entry.identifier));
                if (!after) return failed;
                out = contact(after);
            } else {
                auto t = *times(w.record);
                if (t.start < start || t.end > end) return {Status::unsupported, "Outside the Apple calendar date range."};
                [events refreshSourcesIfNecessary];
                EKCalendar* calendar = [events calendarWithIdentifier:c.id.toNSString()];
                if (!calendar || !calendar.allowsContentModifications) return changed;
                EKCalendarItem* item = create ? [EKEvent eventWithEventStore:events]
                                              : [events calendarItemWithIdentifier:w.id.toNSString()];
                if (![item isKindOfClass:[EKEvent class]]) return changed;
                EKEvent* e = (EKEvent*)item;
                if (!create && (text(e.calendar.calendarIdentifier) != c.id || eventRow(e).revision != w.expectedRevision))
                    return changed;
                e.calendar = calendar;
                e.title = field(w.record, "summary").toNSString();
                e.notes = field(w.record, "note").toNSString();
                e.location = field(w.record, "location").toNSString();
                e.allDay = t.allDay;
                e.startDate = date(t.start);
                e.endDate = date(t.end);
                if (![events saveEvent:e span:EKSpanThisEvent commit:YES error:&error]) return failed;
                EKEvent* stored = [events eventWithIdentifier:e.eventIdentifier];
                if (!stored || text(stored.calendar.calendarIdentifier) != c.id) return failed;
                out = eventRow(stored);
            }
            return {};
        }
    }
};
}
std::unique_ptr<Store> openStore() { return std::make_unique<Apple>(); }
}
