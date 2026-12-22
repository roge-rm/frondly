#include "PimContactSlots.h"

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <vector>

namespace frondly::pim {
namespace {

using frondSync::PimRecord;

// The value and label of a phone, or the parts of an address. A free slot has only empty parts.
using Entry = std::vector<std::string>;
using Entries = std::vector<Entry>;

struct Group {
    int slots;
    std::vector<std::string> fields;
    bool phones;

    std::string key(int slot, size_t part) const {
        return !phones && slot == 0 ? fields[part] : fields[part] + std::to_string(slot + 1);
    }
};

const Group phoneGroup{7, {"phone", "phoneLabel"}, true};
const Group addressGroup{3, {"street", "city", "state", "postalCode", "country"}, false};

std::string field(const PimRecord& record, const std::string& key) {
    const auto found = record.fields.find(key);
    return found == record.fields.end() ? std::string{} : found->second;
}

bool blank(const Entry& entry) {
    return std::all_of(entry.begin(), entry.end(), [](const auto& part) { return part.empty(); });
}

Entries read(const PimRecord& record, const Group& group) {
    Entries result;
    for (int slot = 0; slot < group.slots; ++slot) {
        Entry entry;
        for (size_t part = 0; part < group.fields.size(); ++part) entry.push_back(field(record, group.key(slot, part)));
        if (group.phones) {
            // Palm labels its empty slots too. The defaults match the vCard writer.
            if (entry[0].empty()) entry[1].clear();
            else if (entry[1].empty()) entry[1] = entry[0].find('@') == std::string::npos ? "3" : "4";
        }
        result.push_back(std::move(entry));
    }
    return result;
}

void store(PimRecord& record, const std::string& key, const std::string& value) {
    if (value.empty()) record.fields.erase(key);
    else record.fields[key] = value;
}

constexpr int identical = 6;

int likeness(const Entry& a, const Entry& b, bool phones) {
    if (a == b) return identical;
    if (phones) return a[0] == b[0] ? 2 : a[1] == b[1] ? 1 : 0;
    int same = 0;
    for (size_t part = 0; part < a.size(); ++part) same += !a[part].empty() && a[part] == b[part];
    return same;
}

// Finds the best partner in right for each entry in left, or -1. Ties go to the same slot, then the first one.
std::vector<int> pair(const Entries& left, const Entries& right, bool phones, int least) {
    std::vector<int> result(left.size(), -1);
    std::vector<bool> taken(right.size());
    for (int level = identical; level >= least; --level) {
        for (size_t i = 0; i < left.size(); ++i) {
            if (result[i] >= 0 || blank(left[i])) continue;
            const auto fits = [&](size_t j) {
                return !taken[j] && !blank(right[j]) && likeness(left[i], right[j], phones) == level;
            };
            size_t match = i;
            if (!fits(match))
                for (match = 0; match < right.size() && !fits(match);) ++match;
            if (match == right.size()) continue;
            result[i] = int(match);
            taken[match] = true;
        }
    }
    return result;
}

void importGroup(PimRecord& local, const PimRecord& before, const PimRecord& remote, const Group& group) {
    const auto base = read(before, group);
    const auto current = read(remote, group);
    const auto home = pair(base, read(local, group), group.phones, 1);
    const auto next = pair(base, current, group.phones, 0);
    std::vector<bool> placed(current.size());
    for (size_t i = 0; i < base.size(); ++i) {
        if (home[i] < 0) continue;
        if (next[i] >= 0) placed[next[i]] = true;
        const Entry changed = next[i] < 0 ? Entry(group.fields.size()) : current[next[i]];
        for (size_t part = 0; part < changed.size(); ++part) {
            // An emptied phone slot keeps its label for the handheld's edit screen.
            const bool emptied = group.phones && part == 1 && changed[0].empty();
            if (changed[part] != base[i][part] && !emptied) store(local, group.key(home[i], part), changed[part]);
        }
    }
    for (size_t i = 0; i < current.size(); ++i) {
        if (placed[i] || blank(current[i])) continue;
        const auto slots = read(local, group);
        const auto free = std::find_if(slots.begin(), slots.end(), blank);
        // The extra entries stay on the desktop.
        if (free == slots.end()) break;
        const int slot = int(free - slots.begin());
        for (size_t part = 0; part < group.fields.size(); ++part) store(local, group.key(slot, part), current[i][part]);
        // This ActiveSync tag belonged to the slot's old number.
        if (group.phones) local.fields.erase("airsyncPhoneTag" + std::to_string(slot + 1));
    }
}

bool exportGroup(PimRecord& outgoing, const PimRecord& local, const PimRecord& localBase, const PimRecord& remote,
                 const Group& group) {
    const auto slots = read(local, group);
    const auto base = read(localBase, group);
    auto result = read(remote, group);
    const auto home = pair(result, base, group.phones, 1);
    std::vector<bool> used(slots.size());
    std::vector<bool> settled(result.size());
    int last = -1;
    for (size_t i = 0; i < result.size(); ++i) {
        if (!blank(result[i])) last = int(i);
        // An entry that never reached the handheld stays as it is.
        settled[i] = home[i] < 0 || slots[home[i]] == base[home[i]];
        if (home[i] >= 0 && settled[i]) used[home[i]] = true;
    }
    // An entry moved to another slot on the handheld keeps its place on the desktop.
    for (size_t i = 0; i < result.size(); ++i) {
        if (settled[i]) continue;
        for (size_t slot = 0; slot < slots.size(); ++slot) {
            if (used[slot] || slots[slot] != base[home[i]]) continue;
            used[slot] = settled[i] = true;
            break;
        }
    }
    for (size_t i = 0; i < result.size(); ++i) {
        if (settled[i]) continue;
        const size_t slot = home[i];
        if (used[slot] || blank(slots[slot])) {
            result[i] = Entry(group.fields.size());
            continue;
        }
        used[slot] = true;
        for (size_t part = 0; part < group.fields.size(); ++part)
            if (slots[slot][part] != base[slot][part]) result[i][part] = slots[slot][part];
    }
    for (size_t slot = 0; slot < slots.size(); ++slot) {
        if (used[slot] || blank(slots[slot]) || slots[slot] == base[slot]) continue;
        // A gap can hold desktop data this record doesn't show, so it is used last.
        size_t place = size_t(last + 1);
        if (place == result.size()) place = size_t(std::find_if(result.begin(), result.end(), blank) - result.begin());
        else ++last;
        if (place == result.size()) return false;
        result[place] = slots[slot];
    }
    for (int slot = 0; slot < group.slots; ++slot)
        for (size_t part = 0; part < group.fields.size(); ++part)
            store(outgoing, group.key(slot, part), result[slot][part]);
    return true;
}

}  // namespace

bool isContactSlot(const std::string& key) {
    for (const auto* group : {&phoneGroup, &addressGroup})
        for (int slot = 0; slot < group->slots; ++slot)
            for (size_t part = 0; part < group->fields.size(); ++part)
                if (key == group->key(slot, part)) return true;
    return false;
}

void importContactSlots(PimRecord& local, const PimRecord& before, const PimRecord& remote) {
    // displayPhone counts slots from 0.
    const auto shown = field(local, "displayPhone");
    const auto shownSlot = shown.empty() ? std::string{} : "phone" + std::to_string(std::atoi(shown.c_str()) + 1);
    const bool wasFilled = !shown.empty() && !field(local, shownSlot).empty();
    importGroup(local, before, remote, phoneGroup);
    importGroup(local, before, remote, addressGroup);
    if (!wasFilled || !field(local, shownSlot).empty()) return;
    const auto phones = read(local, phoneGroup);
    const auto first = std::find_if_not(phones.begin(), phones.end(), blank);
    local.fields["displayPhone"] = std::to_string(first == phones.end() ? 0 : first - phones.begin());
}

bool exportContactSlots(PimRecord& local, const PimRecord& localBase, const PimRecord& remote) {
    auto outgoing = local;
    if (!exportGroup(outgoing, local, localBase, remote, phoneGroup) ||
        !exportGroup(outgoing, local, localBase, remote, addressGroup)) return false;
    local = std::move(outgoing);
    return true;
}

void sortContactSlots(PimRecord& record) {
    for (const auto* group : {&phoneGroup, &addressGroup}) {
        auto entries = read(record, *group);
        // Free slots have only empty parts and end up last.
        std::sort(entries.begin(), entries.end(), std::greater<>());
        for (int slot = 0; slot < group->slots; ++slot)
            for (size_t part = 0; part < group->fields.size(); ++part)
                store(record, group->key(slot, part), entries[slot][part]);
    }
}

}  // namespace frondly::pim
