#include <stdint.h>
#include <stdio.h>

extern "C" {
extern void* g_steam_fn_35;
extern void* g_steam_fn_69;
extern void* g_steam_fn_690;
int call_inventory(void* object, int result, uint64_t id);
int call_get_id(void* object, uint64_t* result);
int call_friend(void* object, uint64_t* result, int index, int flags);
}

static void* expected_self;
static int seen_index, seen_flags;
static uint64_t seen_id;
extern "C" int host_inventory(void* self, int result, uint64_t id) {
    seen_index = result;
    seen_id = id;
    return self == expected_self ? 123 : 0;
}
extern "C" uint64_t host_get_id(void* self) {
    return self == expected_self ? 0x123456789abcdef0ULL : 0;
}
extern "C" uint64_t host_friend(void* self, int index, int flags) {
    seen_index = index;
    seen_flags = flags;
    return self == expected_self ? 0xfedcba9876543210ULL : 0;
}

// Emulate MSVC x86 thiscall: ECX is the wrapper and the first stack
// parameter is the hidden result pointer. Verify callee stack cleanup too.
asm(
    ".text\n"
    ".globl call_get_id\n"
    "call_get_id:\n"
    "pushl %ebp\n movl %esp, %ebp\n pushl %esi\n"
    "movl %esp, %esi\n pushl 12(%ebp)\n movl 8(%ebp), %ecx\n"
    "call steam_vtbl_stub_35\n"
    "cmpl %esi, %esp\n jne 1f\n cmpl 12(%ebp), %eax\n jne 1f\n"
    "movl $1, %eax\n jmp 2f\n"
    "1: xorl %eax, %eax\n"
    "2: movl %esi, %esp\n popl %esi\n leave\n ret\n"
    ".globl call_friend\n"
    "call_friend:\n"
    "pushl %ebp\n movl %esp, %ebp\n pushl %esi\n"
    "movl %esp, %esi\n pushl 20(%ebp)\n pushl 16(%ebp)\n pushl 12(%ebp)\n"
    "movl 8(%ebp), %ecx\n call steam_vtbl_stub_69\n"
    "cmpl %esi, %esp\n jne 3f\n cmpl 12(%ebp), %eax\n jne 3f\n"
    "movl $1, %eax\n jmp 4f\n"
    "3: xorl %eax, %eax\n"
    "4: movl %esi, %esp\n popl %esi\n leave\n ret\n"
    ".globl call_inventory\n"
    "call_inventory:\n"
    "pushl %ebp\n movl %esp, %ebp\n pushl %esi\n"
    "movl %esp, %esi\n pushl 20(%ebp)\n pushl 16(%ebp)\n pushl 12(%ebp)\n"
    "movl 8(%ebp), %ecx\n call steam_vtbl_stub_690\n"
    "cmpl %esi, %esp\n jne 5f\n cmpl $123, %eax\n jne 5f\n"
    "movl $1, %eax\n jmp 6f\n"
    "5: xorl %eax, %eax\n"
    "6: movl %esi, %esp\n popl %esi\n leave\n ret\n"
);

int main() {
    int host = 0;
    void* wrapper[2] = {nullptr, &host};
    expected_self = &host;
    g_steam_fn_35 = (void*)&host_get_id;
    g_steam_fn_69 = (void*)&host_friend;
    g_steam_fn_690 = (void*)&host_inventory;
    uint64_t result = 0;
    if (!call_get_id(wrapper, &result) || result != 0x123456789abcdef0ULL ||
        !call_friend(wrapper, &result, 42, 77) || result != 0xfedcba9876543210ULL ||
        seen_index != 42 || seen_flags != 77 ||
        !call_inventory(wrapper, 91, 0x1122334455667788ULL) ||
        seen_index != 91 || seen_id != 0x1122334455667788ULL) {
        fputs("Steam thiscall return ABI failed\n", stderr);
        return 1;
    }
    return 0;
}
