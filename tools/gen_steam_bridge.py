#!/usr/bin/env python3
"""Generate the steam_api.dll -> libsteam_api.so bridge thunks.

The Steamworks flat API is a stable C ABI: every interface method also exists
as SteamAPI_ISteam<Interface>_<Method>(ISteam<Interface>* self, ...).  This
script parses the public flat header and emits:

  * thiscall vtable stubs used when a guest calls a wrapped interface object
  * cdecl flat-API stubs used when a guest imports SteamAPI_ISteam* directly
  * interface/vtable/export metadata consumed by src/win32/steam_bridge.cpp

Regenerate with: python3 tools/gen_steam_bridge.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADER = ROOT / "third_party/steamworks/steam_api_flat.h"
OUT_H = ROOT / "src/generated/steam_bridge_generated.h"
OUT_CPP = ROOT / "src/generated/steam_bridge_generated.cpp"
OUT_ASM = ROOT / "src/generated/steam_bridge_generated.S"

SRC = HEADER.read_text()
SRC = re.sub(r"//.*", "", SRC)
SRC = re.sub(r"/\*.*?\*/", "", SRC, flags=re.S)

FUNC_RE = re.compile(
    r"S_API\s+([^;]+?)\s+(SteamAPI_ISteam(\w+)_(\w+))\s*\((.*?)\)\s*;",
    re.S,
)

# Types that occupy two 32-bit argument slots when passed by value.
TWO_SLOT_TYPES = {
    "uint64", "int64", "double", "uint64_steamid", "uint64_gameid",
    "SteamAPICall_t", "PublishedFileId_t", "UGCHandle_t",
    "SteamNetworkingMicroseconds", "SteamInventoryUpdateHandle_t",
    "SteamItemInstanceID_t", "UGCFileWriteStreamHandle_t",
    "UGCUpdateHandle_t", "UGCQueryHandle_t", "PublishedFileUpdateHandle_t",
    "ControllerHandle_t", "ControllerActionSetHandle_t",
    "ControllerDigitalActionHandle_t", "ControllerAnalogActionHandle_t",
    "InputHandle_t", "InputActionSetHandle_t", "InputDigitalActionHandle_t",
    "InputAnalogActionHandle_t", "SteamLeaderboardEntries_t",
    "SteamLeaderboard_t", "PartyBeaconID_t",
    "TimelineEventHandle_t",
}

# Return types that are returned by value in registers (or are pointers).
# Everything else is conservatively treated as a 32-bit EAX return.  The flat
# API deliberately uses uint64 typedefs instead of C++ class returns.
RET_32 = {
    "bool", "void", "int", "int8", "int16", "int32", "uint8", "uint16",
    "uint32", "uint64", "int64", "float", "double", "char", "short",
    "unsigned int", "long", "SteamAPICall_t", "uint64_steamid", "EResult",
    "HSteamPipe", "HSteamUser", "HServerListRequest", "HServerQuery",
    "HSteamListenSocket", "HSteamNetConnection", "HSteamNetPollGroup",
    "HAuthTicket", "HHTMLBrowser", "HTTPCookieContainerHandle",
    "HTTPRequestHandle", "ScreenshotHandle", "SteamInventoryResult_t",
    "SteamInventoryUpdateHandle_t", "SteamItemDef_t", "SteamItemInstanceID_t",
    "SteamLeaderboard_t", "SteamLeaderboardEntries_t", "SteamNetworkingPOPID",
    "UGCFileWriteStreamHandle_t", "UGCQueryHandle_t", "UGCUpdateHandle_t",
    "PublishedFileUpdateHandle_t", "RemotePlayCursorID_t",
    "RemotePlaySessionID_t", "SNetListenSocket_t", "SNetSocket_t",
    "ControllerHandle_t", "ControllerActionSetHandle_t",
    "ControllerAnalogActionHandle_t", "ControllerDigitalActionHandle_t",
    "InputHandle_t", "InputActionSetHandle_t", "InputAnalogActionHandle_t",
    "InputDigitalActionHandle_t", "FriendsGroupID_t", "PartyBeaconID_t",
    "TimelineEventHandle_t", "SteamNetworkingMicroseconds", "AppId_t",
    "DepotId_t", "AccountID_t", "RTime32", "UGCHandle_t",
    "PublishedFileId_t",
}


def split_params(text):
    parts, cur, depth = [], "", 0
    for ch in text:
        if ch in "(<":
            depth += 1
        elif ch in ")>":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(cur)
            cur = ""
        else:
            cur += ch
    if cur.strip():
        parts.append(cur)
    return parts


def param_type(param):
    p = " ".join(param.split())
    p = re.sub(r"\[[^\]]*\]", "", p)
    # Drop the parameter name from the end.
    p = re.sub(r"\s+\w+$", "", p)
    return p.strip()


def slot_count(param):
    t = param_type(param)
    if "*" in t or "&" in t:
        return 1
    words = re.findall(r"\w+", t)
    for w in reversed(words):
        if w in TWO_SLOT_TYPES:
            return 2
    if "CSteamID" in t:
        return 2
    return 1


def ident(name):
    return re.sub(r"[^A-Za-z0-9_]", "_", name)


methods = []
for ret, name, iface, meth, params in FUNC_RE.findall(SRC):
    params = split_params(params)
    explicit = params[1:] if params else []
    methods.append({
        "name": " ".join(name.split()),
        "ret": " ".join(ret.split()),
        "iface": iface,
        "method": meth,
        "arg_bytes": 4 * sum(slot_count(p) for p in explicit),
        # Flat C returns the ID in EDX:EAX; the MSVC C++ method returns a
        # CSteamID object through a hidden thiscall stack argument.
        "sret": " ".join(ret.split()) in {"uint64_steamid", "uint64_gameid"},
    })

# Rebuild interface method index lists cleanly.
ifaces = []
by_name = {}
for idx, m in enumerate(methods):
    if m["iface"] not in by_name:
        by_name[m["iface"]] = len(ifaces)
        ifaces.append({"name": m["iface"], "methods": []})
    ifaces[by_name[m["iface"]]]["methods"].append(idx)

# ---------------------------------------------------------------- header
h = []
h.append("// Generated by tools/gen_steam_bridge.py. Do not edit.")
h.append("#pragma once")
h.append('#include "core/common.h"')
h.append("")
h.append("struct SteamMethodSym { const char* name; void** slot; };")
h.append("struct SteamIfaceDesc {")
h.append("    const char* name;")
h.append("    const char* accessor_prefix;")
h.append("    void* vtable;")
h.append("    u32 method_count;")
h.append("    void** accessor_slot;")
h.append("};")
h.append("struct SteamExportDesc { const char* name; void* fn; };")
h.append("")
h.append('extern "C" {')
for i in range(len(methods)):
    h.append(f"    extern void* g_steam_fn_{i};")
for i, iface in enumerate(ifaces):
    h.append(f'    extern void* g_steam_accessor_{ident(iface["name"])};')
h.append("}")
h.append("")
h.append("extern const SteamMethodSym g_steam_method_syms[];")
h.append("extern const u32 g_steam_method_sym_count;")
h.append("extern const SteamIfaceDesc g_steam_ifaces[];")
h.append("extern const u32 g_steam_iface_count;")
h.append("extern const SteamExportDesc g_steam_flat_exports[];")
h.append("extern const u32 g_steam_flat_export_count;")
h.append("extern const SteamExportDesc g_steam_accessor_exports[];")
h.append("extern const u32 g_steam_accessor_export_count;")
h.append("")
# Bake the interface-name index into the binary: steam_bridge.cpp builds the
# constexpr table from this list, which matches g_steam_ifaces above.
h.append("/* Interface name list, in the same order as g_steam_ifaces. */")
h.append("static constexpr const char *g_steam_iface_names[] = {")
for iface in ifaces:
    h.append(f'    "{iface["name"]}",')
h.append("};")
h.append("constexpr unsigned g_steam_iface_name_count =")
h.append("    (unsigned)(sizeof(g_steam_iface_names) / sizeof(g_steam_iface_names[0]));")
cap = 16
while cap < 2 * len(ifaces):
    cap *= 2
h.append(f"#define STEAM_IFACE_HASH_CAP {cap}u")
OUT_H.write_text("\n".join(h) + "\n")

# ---------------------------------------------------------------- C++
c = []
c.append("// Generated by tools/gen_steam_bridge.py. Do not edit.")
c.append('#include "generated/steam_bridge_generated.h"')
c.append("")
c.append('extern "C" {')
for i in range(len(methods)):
    c.append(f"    extern void steam_vtbl_stub_{i}();")
    c.append(f"    extern void steam_flat_stub_{i}();")
c.append("    void* steam_iface_get(u32 index);")
c.append("}")
c.append("")
for iface in ifaces:
    iname = ident(iface["name"])
    c.append(f"static void* g_steam_vtbl_{iname}[] = {{")
    for idx in iface["methods"]:
        c.append(f"    (void*)&steam_vtbl_stub_{idx},")
    c.append("};")
    c.append("")
c.append("const SteamMethodSym g_steam_method_syms[] = {")
for i, m in enumerate(methods):
    c.append(f'    {{"{m["name"]}", &g_steam_fn_{i}}},')
c.append("};")
c.append("const u32 g_steam_method_sym_count = (u32)(sizeof(g_steam_method_syms) / sizeof(g_steam_method_syms[0]));")
c.append("")
c.append("const SteamIfaceDesc g_steam_ifaces[] = {")
for i, iface in enumerate(ifaces):
    iname = ident(iface["name"])
    c.append(f'    {{"{iface["name"]}", "SteamAPI_Steam{iface["name"]}_v", '
             f'(void*)g_steam_vtbl_{iname}, (u32)(sizeof(g_steam_vtbl_{iname}) / '
             f'sizeof(g_steam_vtbl_{iname}[0])), &g_steam_accessor_{iname}}},')
c.append("};")
c.append("const u32 g_steam_iface_count = (u32)(sizeof(g_steam_ifaces) / sizeof(g_steam_ifaces[0]));")
c.append("")
c.append("const SteamExportDesc g_steam_flat_exports[] = {")
for i, m in enumerate(methods):
    c.append(f'    {{"{m["name"]}", (void*)&steam_flat_stub_{i}}},')
c.append("};")
c.append("const u32 g_steam_flat_export_count = (u32)(sizeof(g_steam_flat_exports) / sizeof(g_steam_flat_exports[0]));")
c.append("")
# Interface accessors: every vNNN spelling maps to the same wrapped interface.
for i, iface in enumerate(ifaces):
    iname = ident(iface["name"])
    for ver in range(1, 31):
        c.append(f'extern "C" __attribute__((force_align_arg_pointer)) '
                 f'void* SteamAPI_Steam{iface["name"]}_v{ver:03d}() '
                 f'{{ return steam_iface_get({i}); }}')
c.append("")
c.append("const SteamExportDesc g_steam_accessor_exports[] = {")
for iface in ifaces:
    for ver in range(1, 31):
        c.append(f'    {{"SteamAPI_Steam{iface["name"]}_v{ver:03d}", '
                 f'(void*)&SteamAPI_Steam{iface["name"]}_v{ver:03d}}},')
c.append("};")
c.append("const u32 g_steam_accessor_export_count = (u32)(sizeof(g_steam_accessor_exports) / sizeof(g_steam_accessor_exports[0]));")
OUT_CPP.write_text("\n".join(c) + "\n")

# ---------------------------------------------------------------- assembly
a = []
a.append("// Generated by tools/gen_steam_bridge.py. Do not edit.")
a.append("\t.section .bss")
for i in range(len(methods)):
    a.append(f"\t.globl g_steam_fn_{i}")
    a.append(f"\t.type g_steam_fn_{i}, @object")
    a.append(f"\t.size g_steam_fn_{i}, 4")
    a.append(f"g_steam_fn_{i}:")
    a.append("\t.zero 4")
for iface in ifaces:
    iname = ident(iface["name"])
    a.append(f"\t.globl g_steam_accessor_{iname}")
    a.append(f"\t.type g_steam_accessor_{iname}, @object")
    a.append(f"\t.size g_steam_accessor_{iname}, 4")
    a.append(f"g_steam_accessor_{iname}:")
    a.append("\t.zero 4")
a.append("\t.text")


def emit_thiscall(idx, nbytes, u64_sret=False):
    a.append(f"\t.globl steam_vtbl_stub_{idx}")
    a.append(f"\t.type steam_vtbl_stub_{idx}, @function")
    a.append(f"steam_vtbl_stub_{idx}:")
    a.append("\tpushl %ebp")
    a.append("\tpushl %esi")
    a.append("\tpushl %ebx")
    a.append("\tleal 12(%esp), %ebp")
    a.append("\tmovl (%ebp), %esi")
    a.append("\tmovl %ecx, %eax")
    a.append("\tmovl 4(%eax), %eax")
    a.append("\tmovl %esp, %ecx")
    a.append(f"\tsubl ${nbytes + 4 + 15}, %ecx")
    a.append("\tandl $-16, %ecx")
    a.append("\tmovl %ecx, %esp")
    a.append("\tmovl %eax, 0(%esp)")
    for off in range(0, nbytes, 4):
        guest_offset = 8 + off if u64_sret else 4 + off
        a.append(f"\tmovl {guest_offset}(%ebp), %eax")
        a.append(f"\tmovl %eax, {4 + off}(%esp)")
    a.append("#ifdef MEW4G_STATIC_MUSL")
    a.append("\tmovw %fs, %ax")
    a.append("\ttestw %ax, %ax")
    a.append("\tjz 8f")
    a.append("\tmovw %fs:0xE00, %ax")
    a.append("\ttestw %ax, %ax")
    a.append("\tjz 8f")
    a.append("\tmovw %ax, %gs")
    a.append("8:")
    a.append("#endif")
    a.append(f"\tcall *g_steam_fn_{idx}")
    a.append("#ifdef MEW4G_STATIC_MUSL")
    a.append("\tmovw %fs, %cx")
    a.append("\ttestw %cx, %cx")
    a.append("\tjz 9f")
    a.append("\tmovw %fs:0xE04, %cx")
    a.append("\ttestw %cx, %cx")
    a.append("\tjz 9f")
    a.append("\tmovw %cx, %gs")
    a.append("9:")
    a.append("#endif")
    if u64_sret:
        a.append("\tmovl 4(%ebp), %ecx")
        a.append("\tmovl %eax, 0(%ecx)")
        a.append("\tmovl %edx, 4(%ecx)")
        a.append("\tmovl %ecx, %eax")
    a.append("\tmovl %esi, %ecx")
    a.append("\tleal -12(%ebp), %esp")
    a.append("\tpopl %ebx")
    a.append("\tpopl %esi")
    a.append("\tpopl %ebp")
    if u64_sret:
        a.append(f"\taddl ${nbytes + 8}, %esp")
    else:
        a.append(f"\taddl ${nbytes + 4}, %esp")
    a.append("\tpushl %ecx")
    a.append("\tret")
    a.append(f"\t.size steam_vtbl_stub_{idx}, .-steam_vtbl_stub_{idx}")


def emit_flat(idx, nbytes):
    a.append(f"\t.globl steam_flat_stub_{idx}")
    a.append(f"\t.type steam_flat_stub_{idx}, @function")
    a.append(f"steam_flat_stub_{idx}:")
    a.append("\tpushl %ebp")
    a.append("\tpushl %esi")
    a.append("\tleal 8(%esp), %ebp")
    a.append("\tmovl %ebp, %esi")
    a.append("\tmovl 4(%ebp), %eax")
    a.append("\ttestl %eax, %eax")
    a.append("\tjz 1f")
    a.append("\tmovl 4(%eax), %eax")
    a.append("1:")
    a.append("\tmovl %esp, %ecx")
    a.append(f"\tsubl ${nbytes + 4 + 15}, %ecx")
    a.append("\tandl $-16, %ecx")
    a.append("\tmovl %ecx, %esp")
    a.append("\tmovl %eax, 0(%esp)")
    for off in range(0, nbytes, 4):
        a.append(f"\tmovl {8 + off}(%ebp), %eax")
        a.append(f"\tmovl %eax, {4 + off}(%esp)")
    a.append("#ifdef MEW4G_STATIC_MUSL")
    a.append("\tmovw %fs, %ax")
    a.append("\ttestw %ax, %ax")
    a.append("\tjz 8f")
    a.append("\tmovw %fs:0xE00, %ax")
    a.append("\ttestw %ax, %ax")
    a.append("\tjz 8f")
    a.append("\tmovw %ax, %gs")
    a.append("8:")
    a.append("#endif")
    a.append(f"\tcall *g_steam_fn_{idx}")
    a.append("#ifdef MEW4G_STATIC_MUSL")
    a.append("\tmovw %fs, %cx")
    a.append("\ttestw %cx, %cx")
    a.append("\tjz 9f")
    a.append("\tmovw %fs:0xE04, %cx")
    a.append("\ttestw %cx, %cx")
    a.append("\tjz 9f")
    a.append("\tmovw %cx, %gs")
    a.append("9:")
    a.append("#endif")
    a.append(f"\taddl ${nbytes + 4}, %esp")
    a.append("\tleal -8(%ebp), %esp")
    a.append("\tpopl %esi")
    a.append("\tpopl %ebp")
    a.append("\tret")
    a.append(f"\t.size steam_flat_stub_{idx}, .-steam_flat_stub_{idx}")


for i, m in enumerate(methods):
    emit_thiscall(i, m["arg_bytes"], m["sret"])
    emit_flat(i, m["arg_bytes"])

a.append('\t.section .note.GNU-stack,"",@progbits')
OUT_ASM.write_text("\n".join(a) + "\n")

print(f"generated {len(methods)} methods across {len(ifaces)} interfaces")
