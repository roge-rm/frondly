#include "NativeProvider.h"

#include <windows.h>
#include <oleauto.h>
#include <vector>

namespace frondly::pim::native {
namespace {
struct Failure {};
void check(HRESULT hr) { if (FAILED(hr)) throw Failure{}; }

// Outlook runs in a separate process. Keep every automation object on the sync thread.
struct Value : VARIANT {
    Value() { VariantInit(this); }
    Value(int n) : Value() { vt = VT_I4; lVal = n; }
    Value(bool b) : Value() { vt = VT_BOOL; boolVal = b ? VARIANT_TRUE : VARIANT_FALSE; }
    Value(const QString& s) : Value() {
        vt = VT_BSTR;
        bstrVal = SysAllocStringLen(reinterpret_cast<const wchar_t*>(s.utf16()), UINT(s.size()));
        if (!bstrVal) throw Failure{};
    }
    Value(QDateTime t) : Value() {
        SYSTEMTIME st{};
        st.wYear = t.date().year();
        st.wMonth = t.date().month();
        st.wDay = t.date().day();
        st.wHour = t.time().hour();
        st.wMinute = t.time().minute();
        vt = VT_DATE;
        if (!t.isValid() || !SystemTimeToVariantTime(&st, &date)) throw Failure{};
    }
    Value(const Value& other) : Value() { check(VariantCopy(this, const_cast<Value*>(&other))); }
    Value& operator=(const Value&) = delete;
    ~Value() { VariantClear(this); }
    Value invoke(const wchar_t* name, WORD mode = DISPATCH_PROPERTYGET,
                 std::initializer_list<Value> args = {}) const {
        if (vt != VT_DISPATCH || !pdispVal) throw Failure{};
        auto key = const_cast<wchar_t*>(name);
        DISPID id, named = DISPID_PROPERTYPUT;
        check(pdispVal->GetIDsOfNames(IID_NULL, &key, 1, LOCALE_USER_DEFAULT, &id));
        // Arguments are passed in reverse order.
        std::vector<Value> values(args);
        DISPPARAMS params{values.data(), nullptr, UINT(values.size()), 0};
        if (mode == DISPATCH_PROPERTYPUT) {
            params.rgdispidNamedArgs = &named;
            params.cNamedArgs = 1;
        }
        Value result;
        check(pdispVal->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, mode, &params, &result, nullptr, nullptr));
        return result;
    }
    void set(const wchar_t* name, const Value& v) const { invoke(name, DISPATCH_PROPERTYPUT, {v}); }
    QString text() const {
        if (vt != VT_BSTR) throw Failure{};
        return QString::fromWCharArray(bstrVal, SysStringLen(bstrVal));
    }
    int number() const {
        if (vt == VT_BOOL) return boolVal != VARIANT_FALSE;
        if (vt == VT_I2) return iVal;
        if (vt != VT_I4) throw Failure{};
        return lVal;
    }
    QDateTime time() const {
        SYSTEMTIME st{};
        if (vt != VT_DATE || !VariantTimeToSystemTime(date, &st)) throw Failure{};
        return {QDate(st.wYear, st.wMonth, st.wDay), QTime(st.wHour, st.wMinute, st.wSecond)};
    }
};
static_assert(sizeof(Value) == sizeof(VARIANT));

constexpr int types[]{2, 1, 3, 5};
constexpr int classes[]{40, 26, 48, 44};
const wchar_t* phones[]{L"BusinessTelephoneNumber", L"HomeTelephoneNumber", L"MobileTelephoneNumber", L"Email1Address"};
const char* labels[]{"0", "1", "7", "4"};
const wchar_t* names[]{L"FirstName", L"LastName", L"CompanyName", L"JobTitle"};
const char* keys[]{"firstName", "lastName", "company", "title"};

const QString sensitivity = "http://schemas.microsoft.com/mapi/proptag/0x00360003";
bool normal(const Value& item, PimKind kind) {
    if (kind != PimKind::memos) return !item.invoke(L"Sensitivity").number();
    try {
        return !item.invoke(L"PropertyAccessor").invoke(L"GetProperty", DISPATCH_METHOD, {sensitivity}).number();
    } catch (Failure&) {
        return false;
    }
}

RemoteRecord decode(const Value& item, PimKind kind) {
    RemoteRecord row;
    row.id = item.invoke(L"EntryID").text();
    auto& r = row.record;
    r.kind = kind;
    row.supported = item.invoke(L"Class").number() == classes[int(kind)] && normal(item, kind);
    if (row.supported && kind == PimKind::calendar)
        row.supported = !item.invoke(L"IsRecurring").number() && !item.invoke(L"MeetingStatus").number();
    if (row.supported && kind == PimKind::tasks)
        row.supported = !item.invoke(L"IsRecurring").number() && !item.invoke(L"Ownership").number();
    if (row.supported && kind == PimKind::contacts) {
        int slot = 0;
        for (int i = 0; i < 4; ++i) {
            put(r, keys[i], item.invoke(names[i]).text());
            const auto number = item.invoke(phones[i]).text();
            if (number.isEmpty()) continue;
            if (i == 3 && item.invoke(L"Email1AddressType").text() != "SMTP") row.supported = false;
            const auto index = std::to_string(++slot);
            put(r, "phone" + index, number);
            put(r, "phoneLabel" + index, labels[i]);
        }
    } else if (row.supported) {
        put(r, kind == PimKind::memos ? "text" : "note", item.invoke(L"Body").text());
        if (kind != PimKind::memos) put(r, "summary", item.invoke(L"Subject").text());
        if (kind == PimKind::calendar) {
            put(r, "location", item.invoke(L"Location").text());
            row.supported = setTimes(r, {item.invoke(L"Start").time(), item.invoke(L"End").time(),
                                         bool(item.invoke(L"AllDayEvent").number())});
        } else if (kind == PimKind::tasks) {
            const auto due = item.invoke(L"DueDate").time().date();
            if (due.year() != 4501) put(r, "dueDate", due.toString(Qt::ISODate));
            put(r, "complete", item.invoke(L"Complete").number() ? "1" : "0");
        }
    }
    return finish(row, item.invoke(L"LastModificationTime").time().toString(Qt::ISODate));
}

QString numberFor(const PimRecord& r, const char* label) {
    for (int i = 1; i <= 7; ++i)
        if (field(r, "phoneLabel" + std::to_string(i)) == label) return field(r, "phone" + std::to_string(i));
    return {};
}

QString folderId(const Value& f) {
    return f.invoke(L"StoreID").text() + "/" + f.invoke(L"EntryID").text();
}

class Outlook final : public Store {
    HRESULT apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::unique_ptr<Value> session;

    void list(const Value& folders, PimKind kind, QList<Collection>& out, int depth) {
        if (depth > 32 || out.size() > 4096) throw Failure{};
        const auto count = folders.invoke(L"Count").number();
        for (int i = 1; i <= count; ++i) {
            auto folder = folders.invoke(L"Item", DISPATCH_METHOD | DISPATCH_PROPERTYGET, {i});
            if (folder.invoke(L"DefaultItemType").number() == types[int(kind)])
                out.append({folderId(folder), folder.invoke(L"FolderPath").text(), kind, true, false});
            list(folder.invoke(L"Folders"), kind, out, depth + 1);
        }
    }

    Value folder(const Collection& c) {
        auto f = session->invoke(L"GetFolderFromID", DISPATCH_METHOD, {c.id.section('/',0,0), c.id.section('/',1)});
        if (folderId(f) != c.id || f.invoke(L"DefaultItemType").number() != types[int(c.kind)]) throw Failure{};
        return f;
    }
 public:
    ~Outlook() override {
        session.reset();
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
    Error folders(PimKind kind, QString& account, QList<Collection>& result) override {
        try {
            check(apartment);
            CLSID id;
            check(CLSIDFromProgID(L"Outlook.Application", &id));
            Value app;
            app.vt = VT_DISPATCH;
            check(CoCreateInstance(id, nullptr, CLSCTX_LOCAL_SERVER, IID_IDispatch,
                                   reinterpret_cast<void**>(&app.pdispVal)));
            session = std::make_unique<Value>(app.invoke(L"Session"));
            account = session->invoke(L"DefaultStore").invoke(L"StoreID").text();
            list(session->invoke(L"Folders"), kind, result, 0);
            return {};
        } catch (Failure&) {
            return {Status::unavailable, "Open classic Outlook with a working profile. New Outlook cannot use this connection."};
        }
    }
    Error read(const Collection& c, QList<RemoteRecord>& rows) override {
        try {
            auto items = folder(c).invoke(L"Items");
            const int count = items.invoke(L"Count").number();
            for (int i = 1; i <= count; ++i)
                rows.append(decode(items.invoke(L"Item", DISPATCH_METHOD | DISPATCH_PROPERTYGET, {i}), c.kind));
            if (items.invoke(L"Count").number() != count) throw Failure{};
            return {};
        } catch (Failure&) { return {Status::unavailable, "Could not read the whole Outlook folder."}; }
    }
    Error save(const Collection& c, const WriteRequest& w, RemoteRecord& result) override {
        bool saving = false;
        try {
            const bool create = w.id.isEmpty();
            auto f = folder(c);
            auto obj = create ? f.invoke(L"Items").invoke(L"Add", DISPATCH_METHOD, {types[int(c.kind)]})
                              : session->invoke(L"GetItemFromID", DISPATCH_METHOD, {c.id.section('/',0,0), w.id});
            PimRecord old;
            if (!create) {
                auto row = decode(obj, c.kind);
                if (!row.supported || row.id != w.id || row.revision != w.expectedRevision ||
                    folderId(obj.invoke(L"Parent")) != c.id)
                    return {Status::conflict, "The Outlook item changed."};
                old = row.record;
            }
            const auto& r = w.record;
            if (!create && (c.kind == PimKind::calendar || c.kind == PimKind::tasks) &&
                field(r,"note") != field(old,"note"))
                return {Status::unsupported, "Edit the body in Outlook to keep its formatting."};
            if (create && c.kind == PimKind::memos)
                obj.invoke(L"PropertyAccessor").invoke(L"SetProperty", DISPATCH_METHOD, {0, sensitivity});
            auto change = [&](const wchar_t* prop, const char* key) {
                if (field(old,key) != field(r,key)) obj.set(prop, field(r,key));
            };
            if (c.kind == PimKind::contacts) {
                for (int i = 0; i < 4; ++i) {
                    change(names[i], keys[i]);
                    if (numberFor(old, labels[i]) != numberFor(r, labels[i]))
                        obj.set(phones[i], numberFor(r, labels[i]));
                }
            } else {
                if (c.kind != PimKind::memos) change(L"Subject", "summary");
                change(L"Body", c.kind == PimKind::memos ? "text" : "note");
                if (c.kind == PimKind::calendar) {
                    change(L"Location", "location");
                    const auto e = *times(r);
                    obj.set(L"AllDayEvent", e.allDay);
                    obj.set(L"Start", e.start);
                    obj.set(L"End", e.end);
                } else if (c.kind == PimKind::tasks) {
                    const auto due = QDate::fromString(field(r,"dueDate"), Qt::ISODate);
                    if (field(old,"dueDate") != field(r,"dueDate"))
                        obj.set(L"DueDate", (due.isValid() ? due : QDate(4501,1,1)).startOfDay());
                    if (field(old,"complete") != field(r,"complete")) obj.set(L"Complete", field(r,"complete") == "1");
                }
            }
            saving = true;
            obj.invoke(L"Save", DISPATCH_METHOD);
            const auto id = obj.invoke(L"EntryID").text();
            auto stored = session->invoke(L"GetItemFromID", DISPATCH_METHOD, {c.id.section('/',0,0), id});
            if (folderId(stored.invoke(L"Parent")) != c.id) throw Failure{};
            result = decode(stored, c.kind);
            return {};
        } catch (Failure&) {
            return {saving ? Status::unconfirmed : Status::unavailable, "Could not confirm the Outlook change."};
        }
    }
};
}
std::unique_ptr<Store> openStore() { return std::make_unique<Outlook>(); }
}
