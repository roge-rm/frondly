#pragma once
// Clears files that an interrupted OneNote sync left in the handheld's \Temp. Built with 16-bit wide characters.

typedef __WCHAR_TYPE__ Char;
_Static_assert(sizeof(Char) == 2, "WCHAR");

// WIN32_FIND_DATAW on Windows CE, which has one word between the size and the name.
typedef struct {
    unsigned int attributes, times[6], size_high, size_low, oid;
    Char name[260];
} FindData;

extern void* (*__imp_FindFirstFileW)(const Char*, FindData*);
extern int (*__imp_FindNextFileW)(void*, FindData*);
extern int (*__imp_FindClose)(void*);
extern int (*__imp_DeleteFileW)(const Char*);

enum { token_length = 32 };
static const Char note_folder[] = L"\\Temp\\";
static const Char note_prefix[] = L"frondly-note-";
static const Char note_endings[][5] = {L".in", L".out", L".tmp", L".exe"};

// True for "frondly-note-", 32 lower-case hex digits and one of our endings, unless the digits are this run's token.
static int is_leftover(const Char *name, const Char *own_token) {
    for (const Char *c = note_prefix; *c; ++c) {
        if (*name++ != *c) return 0;
    }
    int own = 1;
    for (int i = 0; i < token_length; ++i) {
        const Char c = *name++;
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) return 0;
        if (c != own_token[i]) own = 0;
    }
    if (own) return 0;
    for (unsigned i = 0; i < sizeof note_endings / sizeof *note_endings; ++i) {
        const Char *a = name, *b = note_endings[i];
        while (*a && *a == *b) { ++a; ++b; }
        if (*a == *b) return 1;
    }
    return 0;
}

// A file that another helper still has open can't be deleted, so it stays for the next run.
static void clear_leftovers(const Char *own_token) {
    static FindData found;
    static Char path[sizeof note_folder / sizeof(Char) + 260];
    void *search = __imp_FindFirstFileW(L"\\Temp\\frondly-note-*", &found);
    if (search == (void*)-1) return;
    do {
        if (!is_leftover(found.name, own_token)) continue;
        Char *end = path;
        for (const Char *c = note_folder; *c; ++c) *end++ = *c;
        for (const Char *c = found.name; *c; ++c) *end++ = *c;
        *end = 0;
        __imp_DeleteFileW(path);
    } while (__imp_FindNextFileW(search, &found));
    __imp_FindClose(search);
}
