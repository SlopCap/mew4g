#include "win32/kernel32/exceptions.h"
#include "win32/win32.h"
#include "core/arena.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/sync.h"
#include "core/teb.h"
#include "module/module.h"

#include <setjmp.h>
#include <stdio.h>
#include <string.h>

// Minimal host stubs for standalone exceptions.cpp unit tests.
void log_printf(LogLevel, const char*, ...) {}
int mew4g_mutex_lock(mew4g_mutex_t*) { return 0; }
int mew4g_mutex_unlock(mew4g_mutex_t*) { return 0; }

Arena g_arena = {};
uptr arena_block_for(const Arena*, uptr, u32*) { return 0; }

u32 module_count(void) { return 0; }
Module* module_at(u32) { return nullptr; }
Module* module_find(const char*) { return nullptr; }
Module* module_find_containing(u32) { return nullptr; }
bool module_set_export_fn(Module*, const char*, void*) { return false; }

static TEB g_fake_teb = {};
static TEB* g_cur_teb = nullptr;
TEB* teb_current(void) { return g_cur_teb; }
u32 guest_thread_current_id(void) { return 1; }

static jmp_buf g_exit_jb;
static u32 g_last_exit_code = 0;
NORETURN void guest_thread_exit_process(u32 code) {
    g_last_exit_code = code;
    longjmp(g_exit_jb, 1);
}

struct TestExceptionRecord {
    u32 ExceptionCode;
    u32 ExceptionFlags;
    void* ExceptionRecord;
    void* ExceptionAddress;
    u32 NumberParameters;
    u32 ExceptionInformation[15];
};

struct TestContext {
    u32 ContextFlags;
    u32 Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
    u8 FloatSave[0x70];
    u32 SegGs, SegFs, SegEs, SegDs;
    u32 Edi, Esi, Ebx, Edx, Ecx, Eax;
    u32 Ebp, Eip, SegCs, EFlags;
    u32 Esp, SegSs;
    u8 ExtendedRegisters[0x200];
};

struct TestExceptionPointers {
    TestExceptionRecord* ExceptionRecord;
    TestContext* ContextRecord;
};

extern "C" {
void* MEW4GAPI SetUnhandledExceptionFilter(void* filter);
i32 MEW4GAPI UnhandledExceptionFilter(void* ep);
void MEW4GAPI RaiseException(u32 code, u32 flags, u32 nargs, const u32* args);
void* MEW4GAPI AddVectoredExceptionHandler(u32 first, void* handler);
u32 MEW4GAPI RemoveVectoredExceptionHandler(void* handle);
void* MEW4GAPI AddVectoredContinueHandler(u32 first, void* handler);
u32 MEW4GAPI RemoveVectoredContinueHandler(void* handle);
void MEW4GAPI RtlUnwind(void* target_frame, void* target_ip, void* record, void* return_value);
u32 MEW4GAPI SetErrorMode(u32 mode);
u32 MEW4GAPI GetErrorMode(void);
}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "exceptions_test failed at line %d\n", __LINE__); return 1; } } while (0)

static int g_order_log[16];
static int g_order_len = 0;
static u32 g_seen_code = 0;
static u32 g_seen_eax = 0, g_seen_ecx = 0, g_seen_edx = 0, g_seen_ebx = 0, g_seen_esi = 0, g_seen_edi = 0;

static i32 MEW4GAPI veh_record_1(TestExceptionPointers* ep) {
    g_order_log[g_order_len++] = 1;
    g_seen_code = ep->ExceptionRecord->ExceptionCode;
    return 0; // EXCEPTION_CONTINUE_SEARCH
}

static i32 MEW4GAPI veh_record_2(TestExceptionPointers* ep) {
    g_order_log[g_order_len++] = 2;
    g_seen_code = ep->ExceptionRecord->ExceptionCode;
    g_seen_eax = ep->ContextRecord->Eax;
    g_seen_ecx = ep->ContextRecord->Ecx;
    g_seen_edx = ep->ContextRecord->Edx;
    g_seen_ebx = ep->ContextRecord->Ebx;
    g_seen_esi = ep->ContextRecord->Esi;
    g_seen_edi = ep->ContextRecord->Edi;
    return -1; // EXCEPTION_CONTINUE_EXECUTION
}

static i32 MEW4GAPI vch_record_10(TestExceptionPointers*) {
    g_order_log[g_order_len++] = 10;
    return 0;
}

static i32 MEW4GAPI vch_record_20(TestExceptionPointers*) {
    g_order_log[g_order_len++] = 20;
    return 0;
}

static i32 MEW4GAPI uef_handler(TestExceptionPointers* ep) {
    g_order_log[g_order_len++] = 99;
    g_seen_code = ep->ExceptionRecord->ExceptionCode;
    return 0; // EXCEPTION_CONTINUE_SEARCH -> UnhandledExceptionFilter returns EXCEPTION_EXECUTE_HANDLER
}

static int g_cycle_calls = 0;
static i32 MEW4GCDECL cycle_seh_handler(void*, void*, void*, void*) {
    g_cycle_calls++;
    return 1; // ExceptionContinueSearch
}

static void call_raise_with_regs(u32 code, u32 flags) {
    __asm__ volatile(
        "pushl $0\n\t"
        "pushl $0\n\t"
        "pushl %1\n\t"
        "pushl %0\n\t"
        "movl $0x11111111, %%eax\n\t"
        "movl $0x22222222, %%ecx\n\t"
        "movl $0x33333333, %%edx\n\t"
        "movl $0x44444444, %%ebx\n\t"
        "movl $0x55555555, %%esi\n\t"
        "movl $0x66666666, %%edi\n\t"
        "call RaiseException\n\t"
        :
        : "g"(code), "g"(flags)
        : "eax", "ecx", "edx", "ebx", "esi", "edi", "memory", "cc");
}

int main(void) {
    // 1. Atomic SetErrorMode / GetErrorMode
    CHECK(GetErrorMode() == 0);
    CHECK(SetErrorMode(0x0001u) == 0);
    CHECK(GetErrorMode() == 0x0001u);
    CHECK(SetErrorMode(0x8003u) == 0x0001u);
    CHECK(GetErrorMode() == 0x8003u);

    // 2. VEH + VCH ordering (first=0 vs first=1) + RaiseException register capture + continue
    void* h_veh2 = AddVectoredExceptionHandler(0, (void*)(uptr)&veh_record_2);
    void* h_veh1 = AddVectoredExceptionHandler(1, (void*)(uptr)&veh_record_1);
    void* h_vch20 = AddVectoredContinueHandler(0, (void*)(uptr)&vch_record_20);
    void* h_vch10 = AddVectoredContinueHandler(1, (void*)(uptr)&vch_record_10);
    CHECK(h_veh1 != nullptr && h_veh2 != nullptr);
    CHECK(h_vch10 != nullptr && h_vch20 != nullptr);

    g_order_len = 0;
    call_raise_with_regs(0x12345678u, 0);
    CHECK(g_seen_code == 0x12345678u);
    CHECK(g_seen_eax == 0x11111111u);
    CHECK(g_seen_ecx == 0x22222222u);
    CHECK(g_seen_edx == 0x33333333u);
    CHECK(g_seen_ebx == 0x44444444u);
    CHECK(g_seen_esi == 0x55555555u);
    CHECK(g_seen_edi == 0x66666666u);
    CHECK(g_order_len == 4);
    CHECK(g_order_log[0] == 1);
    CHECK(g_order_log[1] == 2);
    CHECK(g_order_log[2] == 10);
    CHECK(g_order_log[3] == 20);

    // 3. SetThreadName (0x406D1388) returns cleanly without invoking VEH/VCH
    g_order_len = 0;
    RaiseException(0x406D1388u, 0, 0, nullptr);
    CHECK(g_order_len == 0);

    // 4. EXCEPTION_NONCONTINUABLE (0x1) must NOT resume when VEH returns CONTINUE_EXECUTION;
    //    it must raise STATUS_NONCONTINUABLE_EXCEPTION (0xC0000025) and exit.
    g_last_exit_code = 0;
    if (setjmp(g_exit_jb) == 0) {
        RaiseException(0xE06D7363u, 1u, 0, nullptr);
        CHECK(0 && "should not resume noncontinuable exception");
    }
    CHECK(g_last_exit_code == 0xC0000025u);

    // 5. Remove VEH/VCH and verify removal & double-remove return 0
    CHECK(RemoveVectoredExceptionHandler(h_veh1) == 1);
    CHECK(RemoveVectoredExceptionHandler(h_veh1) == 0);
    CHECK(RemoveVectoredExceptionHandler(h_veh2) == 1);
    CHECK(RemoveVectoredContinueHandler(h_vch10) == 1);
    CHECK(RemoveVectoredContinueHandler(h_vch10) == 0);
    CHECK(RemoveVectoredContinueHandler(h_vch20) == 1);

    // 6. SetUnhandledExceptionFilter + UnhandledExceptionFilter when no VEH/SEH handles it
    //    Also tests RaiseException with teb_current() == nullptr (host thread safety).
    g_cur_teb = nullptr;
    CHECK(SetUnhandledExceptionFilter((void*)(uptr)&uef_handler) == nullptr);
    g_order_len = 0;
    g_last_exit_code = 0;
    if (setjmp(g_exit_jb) == 0) {
        RaiseException(0xDEAD1234u, 0, 0, nullptr);
        CHECK(0 && "unhandled exception should exit");
    }
    CHECK(g_order_len == 1 && g_order_log[0] == 99);
    CHECK(g_seen_code == 0xDEAD1234u);
    CHECK(g_last_exit_code == 0xDEAD1234u);
    CHECK(SetUnhandledExceptionFilter(nullptr) == (void*)(uptr)&uef_handler);

    // 7. RtlUnwind self-cycle guard: a self-referential SEH frame must stop after 1 call
    static struct SehFrame {
        u32 next;
        u32 handler;
    } cyclic;
    cyclic.next = (u32)(uptr)&cyclic;
    cyclic.handler = (u32)(uptr)&cycle_seh_handler;
    g_fake_teb.exception_list = (u32)(uptr)&cyclic;
    g_cur_teb = &g_fake_teb;
    g_cycle_calls = 0;
    RtlUnwind(nullptr, nullptr, nullptr, nullptr);
    CHECK(g_cycle_calls == 1);
    CHECK(g_fake_teb.exception_list == 0xffffffffu);
    g_cur_teb = nullptr;

    printf("exceptions ok\n");
    return 0;
}
