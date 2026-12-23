// The handheld helper's cleanup of \Temp, against a small list of files.
#include "Leftovers.h"

#include <stdio.h>

#define OWN L"0123456789abcdef0123456789abcdef"
#define OLD L"fedcba9876543210fedcba9876543210"

static struct { const Char *name; int ours, open, deleted; } files[] = {
    {L"frondly-note-" OLD L".in", 1, 0, 0},
    {L"frondly-note-" OLD L".out", 1, 0, 0},
    {L"frondly-note-" OLD L".tmp", 1, 0, 0},
    {L"frondly-note-" OLD L".exe", 1, 0, 0},
    {L"frondly-note-1123456789abcdef0123456789abcdef.in", 1, 1, 0},
    {L"frondly-note-0123456789abcdef0123456789abcdee.out", 1, 0, 0},
    {L"frondly-note-" OWN L".in", 0, 0, 0},
    {L"frondly-note-" OWN L".exe", 0, 0, 0},
    {L"frondly-note-" OLD, 0, 0, 0},
    {L"frondly-note-" OLD L".", 0, 0, 0},
    {L"frondly-note-" OLD L".i", 0, 0, 0},
    {L"frondly-note-" OLD L".txt", 0, 0, 0},
    {L"frondly-note-" OLD L".in.bak", 0, 0, 0},
    {L"frondly-note-" OLD L"0.in", 0, 0, 0},
    {L"frondly-note-FEDCBA9876543210fedcba9876543210.in", 0, 0, 0},
    {L"frondly-note-fedcba.in", 0, 0, 0},
    {L"frondly-note-", 0, 0, 0},
    {L"frondly-note-shopping list.in", 0, 0, 0},
    {L"my-frondly-note-" OLD L".in", 0, 0, 0},
};
enum { count = sizeof files / sizeof *files };

static int next, closed, unknown, empty;

static int same(const Char *a, const Char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int find_next(void *search, FindData *found) {
    (void)search;
    if (next == count) return 0;
    const Char *from = files[next++].name;
    Char *to = found->name;
    while ((*to++ = *from++)) {}
    return 1;
}

static void *find_first(const Char *pattern, FindData *found) {
    if (empty || !same(pattern, L"\\Temp\\frondly-note-*")) return (void*)-1;
    next = 0;
    find_next(0, found);
    return &next;
}

static int find_close(void *search) { closed += search == &next; return 1; }

static int delete_file(const Char *path) {
    for (const Char *c = L"\\Temp\\"; *c; ++c) {
        if (*path++ != *c) { ++unknown; return 0; }
    }
    for (int i = 0; i < count; ++i) {
        if (!same(path, files[i].name)) continue;
        if (files[i].open) return 0;
        files[i].deleted = 1;
        return 1;
    }
    ++unknown;
    return 0;
}

void* (*__imp_FindFirstFileW)(const Char*, FindData*) = find_first;
int (*__imp_FindNextFileW)(void*, FindData*) = find_next;
int (*__imp_FindClose)(void*) = find_close;
int (*__imp_DeleteFileW)(const Char*) = delete_file;

int main(void) {
    int failed = 0;
    clear_leftovers(OWN);
    for (int i = 0; i < count; ++i) {
        if (files[i].deleted == (files[i].ours && !files[i].open)) continue;
        fprintf(stderr, "File %d was %s\n", i, files[i].deleted ? "deleted" : "kept");
        failed = 1;
    }
    empty = 1;
    clear_leftovers(OWN);
    if (closed != 1 || unknown || __builtin_offsetof(FindData, name) != 40) {
        fprintf(stderr, "The search didn't finish cleanly\n");
        failed = 1;
    }
    return failed;
}
