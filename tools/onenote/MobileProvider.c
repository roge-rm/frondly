#include "Leftovers.h"

typedef unsigned int Dword;
typedef int Bool;
typedef int Result;
typedef void* Handle;
typedef const __WCHAR_TYPE__* Path;
typedef unsigned char Byte;

extern Handle (*__imp_LoadLibraryW)(Path);
extern void* (*__imp_GetProcAddressW)(Handle, Path);
extern Handle (*__imp_CreateFileW)(Path, Dword, Dword, void*, Dword, Dword, Handle);
extern Bool (*__imp_ReadFile)(Handle, void*, Dword, Dword*, void*);
extern Bool (*__imp_WriteFile)(Handle, const void*, Dword, Dword*, void*);
extern Bool (*__imp_CloseHandle)(Handle);
extern Dword (*__imp_GetLastError)(void);
extern Bool (*__imp_MoveFileW)(Path, Path);
extern Path (*__imp_GetCommandLineW)(void);

enum { handshake = 0, enumerate = 1, download = 2, upload = 3 };
enum { max_packet = 16384, max_notes = 16384, last_packet = 0x00140001 };
enum { changed_before_write = 0x80040001, unsupported_packet = 0x80040002, incomplete_list = 0x80040003 };
enum { find_more_volumes = 1, find_done = 2 };

typedef struct {
    __WCHAR_TYPE__ object_type[100];
    Bool set;
    Dword code;
    void* data;
    Dword size;
} SyncRequest;

typedef struct {
    Dword flags;
    __WCHAR_TYPE__ object_type[100];
    Dword *ids;
    Dword unchanged, changed;
    void *volume;
    Dword volume_size;
    void *user;
} FindInfo;

typedef struct {
    Dword size;
    Bool reading;
    Dword flags;
    Result result;
    __WCHAR_TYPE__ object_type[100];
    void *notify;
    Dword oid, new_oid;
    void *volume;
    Dword volume_size;
} Setup;

typedef struct Handler Handler;
typedef struct {
    void *query_interface, *add_ref;
    Dword (*release)(Handler*);
    Result (*setup)(Handler*, Setup*);
    Result (*reset)(Handler*, Setup*);
    Result (*get_packet)(Handler*, Byte**, Dword*, Dword);
    Result (*set_packet)(Handler*, Byte*, Dword);
} VTable;
struct Handler { VTable *methods; };

// Calls a function in OneNote's DLL from ARM code. OneNote Mobile 2007's DLL returns with "pop {pc}",
// which can't go back to Thumb code on an ARMv4T processor. The words are:
// push {r4, lr}; ldr ip, [sp, #8]; mov lr, pc; bx ip; pop {r4, lr}; bx lr
__asm__(".text\n.balign 4\narm_call:\n"
        ".long 0xe92d4010\n.long 0xe59dc008\n.long 0xe1a0e00f\n"
        ".long 0xe12fff1c\n.long 0xe8bd4010\n.long 0xe12fff1e\n");
extern const Byte arm_call[];

static Dword provider(const void *function, Dword a, Dword b, Dword c, Dword d) {
    typedef Dword (*ArmCall)(Dword, Dword, Dword, Dword, const void*);
    // The linker marks code addresses as Thumb.
    return ((ArmCall)((Dword)arm_call & ~3u))(a, b, c, d, function);
}

static SyncRequest request = {.object_type = L"OneNote Note"};
static FindInfo find = {.object_type = L"OneNote Note"};
static Setup setup = {.size = sizeof(Setup), .object_type = L"OneNote Note"};
_Static_assert(__builtin_offsetof(SyncRequest, set) == 200, "SDREQUEST");
_Static_assert(__builtin_offsetof(FindInfo, ids) == 204, "FINDOBJINFO");
_Static_assert(sizeof(Setup) == 236, "REPLSETUP on CE");

static struct {
    Dword action, oid, partner, request[4];
} command;

// Follows the packets or note IDs. Raise the version here and in OneNoteSync.cpp when this changes.
static struct {
    Dword magic, version, stage, error, reply[5], count, unchanged, changed, more;
    Result set, size, get, start, find, setup, packet, reset, cleanup;
    Dword new_oid;
} report = {.magic = 0x4f4e4652, .version = 2};

static Byte buffer[max_packet];
static __WCHAR_TYPE__ input_path[] = L"\\Temp\\frondly-note-00000000000000000000000000000000.in";
static __WCHAR_TYPE__ temp_path[] = L"\\Temp\\frondly-note-00000000000000000000000000000000.tmp";
static __WCHAR_TYPE__ result_path[] = L"\\Temp\\frondly-note-00000000000000000000000000000000.out";

// Listing as partner 1 or 2 clears the change markers that another computer paired with the handheld needs.
enum { default_partner = 3 };

static Bool read_token(void) {
    Path command = __imp_GetCommandLineW();
    Path end = command;
    while (*end) ++end;
    while (end > command && end[-1] == ' ') --end;
    if (end - command < 32 || (end - command > 32 && end[-33] != ' ')) return 0;
    Path token = end - 32;
    for (unsigned i = 0; i < 32; ++i) {
        __WCHAR_TYPE__ c = token[i];
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) return 0;
        const unsigned start = sizeof(L"\\Temp\\frondly-note-") / sizeof(c) - 1;
        input_path[start + i] = temp_path[start + i] = result_path[start + i] = c;
    }
    return 1;
}

static Bool read_data(Handle file, void *dest, Dword size) {
    Dword count = 0;
    return __imp_ReadFile(file, dest, size, &count, 0) && count == size;
}

static Bool write_data(Handle file, const void *data, Dword size) {
    Dword count = 0;
    return __imp_WriteFile(file, data, size, &count, 0) && count == size;
}

static void stage(Dword mark) {
    report.stage = mark;
}

// Verify the exact mobile packet on the device immediately before sending a write.
static Bool matches_current(Handler *handler, Handle input) {
    Dword expected_length = 0;
    if (!read_data(input, &expected_length, sizeof expected_length) ||
        !expected_length || expected_length > max_packet ||
        !read_data(input, buffer, expected_length)) return 0;
    setup.reading = 1;
    if ((Result)provider(handler->methods->setup, (Dword)handler, (Dword)&setup, 0, 0) < 0) return 0;
    Byte *bytes = 0;
    Dword length = 0;
    Result status = provider(handler->methods->get_packet, (Dword)handler, (Dword)&bytes, (Dword)&length, max_packet);
    Bool matches = status == last_packet && length == expected_length && bytes;
    if (matches) {
        for (Dword i = 0; i < length; ++i) {
            if (bytes[i] != buffer[i]) { matches = 0; break; }
        }
    }
    return (Result)provider(handler->methods->reset, (Dword)handler, (Dword)&setup, 0, 0) >= 0 && matches;
}

static void exchange(Handle input, Handle output) {
    stage(1);
    if (!read_data(input, &command, sizeof command)) return;
    stage(11);
    Handle dll = __imp_LoadLibraryW(L"\\Windows\\OneNoteSyncDevice.dll");
    if (!dll) {
        report.start = __imp_GetLastError();
        dll = __imp_LoadLibraryW(L"OneNoteSyncDevice.dll");
        if (!dll) return;
    }
    stage(2);
    void *sync = __imp_GetProcAddressW(dll, (Path)6);
    if (!sync) return;
    stage(3);
    request.set = 1;
    request.code = 1;
    request.data = command.request;
    request.size = sizeof command.request;
    report.set = provider(sync, (Dword)&request, 0, 0, 0);
    request.set = 0;
    request.code = 2;
    request.data = 0;
    request.size = 0;
    report.size = provider(sync, (Dword)&request, 0, 0, 0);
    if (report.set || report.size || request.size != sizeof report.reply) return;
    request.data = report.reply;
    report.get = provider(sync, (Dword)&request, 0, 0, 0);
    if (report.get) return;
    stage(4);
    if (command.action == handshake) return;
    if (!command.partner) command.partner = default_partner;

    void *init = __imp_GetProcAddressW(dll, (Path)3);
    void *status = __imp_GetProcAddressW(dll, (Path)5);
    if (!init || !status) return;
    Handler *handler = 0;
    report.start = provider(init, (Dword)request.object_type, (Dword)&handler, command.partner, 0);
    if (!report.start || !handler) return;
    stage(5);
    provider(status, (Dword)request.object_type, 1, 0, 0);
    if (command.action == enumerate) {
        void *find_objects = __imp_GetProcAddressW(dll, (Path)1);
        if (find_objects) {
            report.find = provider(find_objects, (Dword)&find, 0, 0, 0);
            report.unchanged = find.unchanged;
            report.changed = find.changed;
            report.more = (find.flags & find_more_volumes) != 0;
            Dword *ids = find.ids;
            if (!report.find && find.unchanged <= max_notes && find.changed <= max_notes - find.unchanged) {
                const Dword count = find.unchanged + find.changed;
                if (!count || (ids && write_data(output, ids, count * sizeof *ids))) report.count = count;
                else report.find = incomplete_list;
            }
            if (ids) {
                find.flags = find_done;
                report.cleanup = provider(find_objects, (Dword)&find, 0, 0, 0);
            }
            stage(6);
        }
    } else if (command.action == download || command.action == upload) {
        setup.oid = command.oid;
        if (command.action == upload && !matches_current(handler, input)) {
            report.setup = changed_before_write;
            goto done;
        }
        setup.oid = command.oid;
        setup.new_oid = 0;
        setup.reading = command.action == download;
        stage(7);
        report.setup = provider(handler->methods->setup, (Dword)handler, (Dword)&setup, 0, 0);
        if (report.setup >= 0) {
            stage(8);
            do {
                Dword length = 0;
                if (setup.reading) {
                    Byte *bytes = 0;
                    report.packet = provider(handler->methods->get_packet, (Dword)handler, (Dword)&bytes, (Dword)&length, max_packet);
                    if (report.packet == 0 || report.packet == (Result)0x8007000e ||
                        report.packet == (Result)0x8007007a || length > max_packet) {
                        report.packet = unsupported_packet;
                        break;
                    }
                    if (report.packet < 0 || length > max_packet || (length && !bytes)) break;
                    if (!write_data(output, &length, sizeof length) || !write_data(output, bytes, length)) break;
                    ++report.count;
                } else {
                    if (!read_data(input, &length, sizeof length)) break;
                    if (!length || length > max_packet || !read_data(input, buffer, length)) break;
                    report.packet = provider(handler->methods->set_packet, (Dword)handler, (Dword)buffer, length, 0);
                    if (report.packet < 0) break;
                    ++report.count;
                }
            } while (0);
            stage(9);
            report.reset = provider(handler->methods->reset, (Dword)handler, (Dword)&setup, 0, 0);
            report.new_oid = setup.new_oid;
            stage(10);
        }
    }
done:
    provider(status, (Dword)request.object_type, 2, 0, 0);
    provider(handler->methods->release, (Dword)handler, 0, 0, 0);
    provider(init, 0, (Dword)&handler, command.partner, 0);
}

int autorun(void) {
    if (!read_token()) return 4;
    clear_leftovers(input_path + sizeof(L"\\Temp\\frondly-note-") / sizeof(Char) - 1);
    Handle invalid = (Handle)-1;
    Handle input = __imp_CreateFileW(input_path, 0x80000000, 1, 0, 3, 0x80, 0);
    if (input == invalid) return 1;
    Handle output = __imp_CreateFileW(temp_path, 0x40000000, 0, 0, 1, 0x80, 0);
    if (output == invalid) { __imp_CloseHandle(input); return 2; }
    exchange(input, output);
    report.error = __imp_GetLastError();
    write_data(output, &report, sizeof report);
    __imp_CloseHandle(output);
    __imp_CloseHandle(input);
    return __imp_MoveFileW(temp_path, result_path) ? 0 : 3;
}
