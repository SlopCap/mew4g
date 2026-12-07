#include "win32/advapi_security.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/teb.h"
#include "module/module.h"

#include <strings.h>

constexpr u32 TOKEN_QUERY = 0x0008;
constexpr u32 TOKEN_ADJUST_PRIVILEGES = 0x0020;
constexpr u32 TOKEN_ALL_ACCESS = 0x000F01FF;
constexpr u32 SE_FILE_OBJECT = 1;
constexpr u32 SE_OWNER_DEFAULTED = 0x0001;
constexpr u32 SE_GROUP_DEFAULTED = 0x0002;
constexpr u32 SE_DACL_PRESENT = 0x0004;
constexpr u32 SE_DACL_DEFAULTED = 0x0008;
constexpr u32 SE_SACL_PRESENT = 0x0010;
constexpr u32 SE_SACL_DEFAULTED = 0x0020;
constexpr u32 SE_SELF_RELATIVE = 0x8000;
constexpr u32 SE_PRIVILEGE_ENABLED = 0x0002;
constexpr u32 SE_GROUP_MANDATORY = 0x0001;
constexpr u32 SE_GROUP_ENABLED_BY_DEFAULT = 0x0002;
constexpr u32 SE_GROUP_ENABLED = 0x0004;
constexpr u32 SE_GROUP_USE_FOR_DENY_ONLY = 0x0010;
constexpr u32 SE_GROUP_INTEGRITY = 0x0020;
constexpr u32 ERROR_INSUFFICIENT_BUFFER_LOCAL = 122;
constexpr u32 ERROR_NO_TOKEN = 1008;
constexpr u32 ERROR_NOT_ALL_ASSIGNED = 1300;
constexpr u32 ERROR_NO_SUCH_PRIVILEGE = 1313;
constexpr u32 ERROR_INVALID_PARAMETER_LOCAL = 87;

struct SID {
    u8 Revision;
    u8 SubAuthorityCount;
    u8 IdentifierAuthority[6];
    u32 SubAuthority[1];
};

struct SID_IDENTIFIER_AUTHORITY {
    u8 Value[6];
};

struct LUID {
    u32 LowPart;
    i32 HighPart;
};

struct LUID_AND_ATTRIBUTES {
    LUID Luid;
    u32 Attributes;
};

struct TOKEN_PRIVILEGES {
    u32 PrivilegeCount;
    LUID_AND_ATTRIBUTES Privileges[1];
};

struct SID_AND_ATTRIBUTES {
    void* Sid;
    u32 Attributes;
};

struct TOKEN_USER {
    SID_AND_ATTRIBUTES User;
};

struct TOKEN_MANDATORY_LABEL {
    SID_AND_ATTRIBUTES Label;
};

struct SECURITY_DESCRIPTOR {
    u8 Revision;
    u8 Sbz1;
    u16 Control;
    void* Owner;
    void* Group;
    void* Sacl;
    void* Dacl;
};

struct ACL {
    u8 AclRevision;
    u8 Sbz1;
    u16 AclSize;
    u16 AceCount;
    u16 Sbz2;
};

struct ACE_HEADER {
    u8 AceType;
    u8 AceFlags;
    u16 AceSize;
};

struct ACCESS_ALLOWED_ACE {
    ACE_HEADER Header;
    u32 Mask;
    u32 SidStart;
};

struct ACL_SIZE_INFORMATION {
    u32 AceCount;
    u32 AclBytesInUse;
    u32 AclBytesFree;
};

struct ACL_REVISION_INFORMATION {
    u32 AclRevision;
};

struct TRUSTEE_W {
    void* pMultipleTrustee;
    u32 MultipleTrusteeOperation;
    u32 TrusteeForm;
    u32 TrusteeType;
    u16* ptstrName;
};

struct TOKEN_DEFAULT_DACL {
    ACL* DefaultDacl;
};

// Tokens are reference counted because SetThreadToken keeps a token alive
// independently of the handle the guest used to install it.
struct TokenObj {
    u32 refs;
    u32 type;             // TokenPrimary (1) or TokenImpersonation (2)
    u32 impersonation_level;
    u32 session_id;
    u32 integrity_rid;
    u32 flags;            // bit 0: UIAccess, bit 1: virtualization enabled
    u32 privilege_count;
    LUID_AND_ATTRIBUTES privileges[32];
    u32 group_count;
    u32 group_len[8];
    u32 group_attrs[8];
    u8 groups[8][68];
    u32 user_len;
    u32 owner_len;
    u32 primary_group_len;
    u8 user[68];
    u8 owner[68];
    u8 primary_group[68];
    u32 dacl_len;
    u8 dacl[128];
};

static TokenObj* token_from(u32 h) {
    return (TokenObj*)handle_get(h, HANDLE_TOKEN);
}

static u32 sid_length(const SID* sid) {
    if (!sid)
        return 0;
    return 8 + (u32)sid->SubAuthorityCount * 4;
}

static u32 make_sid(u8* buf, const u8 authority[6], u8 count, const u32* subs) {
    SID* sid = (SID*)buf;
    sid->Revision = 1;
    sid->SubAuthorityCount = count;
    memcpy(sid->IdentifierAuthority, authority, 6);
    for (u8 i = 0; i < count; i++)
        sid->SubAuthority[i] = subs[i];
    return sid_length(sid);
}

static const u8 kAuthorityNt[6] = {0, 0, 0, 0, 0, 5};
static const u8 kAuthorityMandatory[6] = {0, 0, 0, 0, 0, 16};

static u32 user_sid(u8* buf) {
    u32 subs[] = {21, 1000, 0, 1};
    return make_sid(buf, kAuthorityNt, 4, subs);
}

extern "C" BOOL MEW4GAPI IsValidSid(const void* sid);

static u32 builtin_sid(u8* buf, u32 rid) {
    u32 subs[] = {32, rid};
    return make_sid(buf, kAuthorityNt, 2, subs);
}

// The privilege table mirrors the LUID values of a Server 2003 system. Only
// the name/LUID mapping matters to guests; no privilege actually elevates.
struct PrivilegeDef {
    const char* name;
    const char* display;
    u32 luid;
};

static const PrivilegeDef kPrivilegeDefs[] = {
    {"SeCreateTokenPrivilege", "Create a token object", 2},
    {"SeAssignPrimaryTokenPrivilege", "Replace a process level token", 3},
    {"SeLockMemoryPrivilege", "Lock pages in memory", 4},
    {"SeIncreaseQuotaPrivilege", "Adjust memory quotas for a process", 5},
    {"SeUnsolicitedInputPrivilege", "Read unsolicited input from a terminal", 6},
    {"SeMachineAccountPrivilege", "Add workstations to domain", 7},
    {"SeTcbPrivilege", "Act as part of the operating system", 8},
    {"SeSecurityPrivilege", "Manage auditing and security log", 9},
    {"SeTakeOwnershipPrivilege", "Take ownership of files or other objects", 10},
    {"SeLoadDriverPrivilege", "Load and unload device drivers", 11},
    {"SeSystemProfilePrivilege", "Profile system performance", 12},
    {"SeSystemtimePrivilege", "Change the system time", 13},
    {"SeProfileSingleProcessPrivilege", "Profile single process", 14},
    {"SeIncreaseBasePriorityPrivilege", "Increase scheduling priority", 15},
    {"SeCreatePagefilePrivilege", "Create a pagefile", 16},
    {"SeCreatePermanentPrivilege", "Create permanent shared objects", 17},
    {"SeBackupPrivilege", "Back up files and directories", 18},
    {"SeRestorePrivilege", "Restore files and directories", 19},
    {"SeShutdownPrivilege", "Shut down the system", 20},
    {"SeDebugPrivilege", "Debug programs", 21},
    {"SeAuditPrivilege", "Generate security audits", 22},
    {"SeSystemEnvironmentPrivilege", "Modify firmware environment values", 23},
    {"SeChangeNotifyPrivilege", "Bypass traverse checking", 24},
    {"SeRemoteShutdownPrivilege", "Force shutdown from a remote system", 25},
    {"SeUndockPrivilege", "Remove computer from docking station", 26},
    {"SeSyncAgentPrivilege", "Synchronize directory service data", 27},
    {"SeEnableDelegationPrivilege", "Enable computer and user accounts to be trusted for delegation", 28},
    {"SeManageVolumePrivilege", "Perform volume maintenance tasks", 29},
};

static const PrivilegeDef* privilege_by_name(const char* name) {
    if (!name)
        return nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(kPrivilegeDefs); i++) {
        if (strcasecmp(kPrivilegeDefs[i].name, name) == 0)
            return &kPrivilegeDefs[i];
    }
    return nullptr;
}

static const PrivilegeDef* privilege_by_luid(u32 luid) {
    for (u32 i = 0; i < ARRAY_SIZE(kPrivilegeDefs); i++) {
        if (kPrivilegeDefs[i].luid == luid)
            return &kPrivilegeDefs[i];
    }
    return nullptr;
}

static u32 full_access_dacl(u8* buf, const u8* sid, u32 sid_len) {
    u32 ace_size = 8 + sid_len;
    ACL* acl = (ACL*)buf;
    memset(acl, 0, sizeof(ACL));
    acl->AclRevision = 2;
    acl->AclSize = (u16)(sizeof(ACL) + ace_size);
    acl->AceCount = 1;
    u8* p = buf + sizeof(ACL);
    ACE_HEADER* h = (ACE_HEADER*)p;
    h->AceType = 0; // ACCESS_ALLOWED_ACE_TYPE
    h->AceFlags = 0;
    h->AceSize = (u16)ace_size;
    *(u32*)(p + 4) = 0x001F01FF; // FILE_ALL_ACCESS
    memcpy(p + 8, sid, sid_len);
    return (u32)sizeof(ACL) + ace_size;
}

static void token_add_privilege(TokenObj* t, u32 luid, u32 attrs) {
    if (!t || t->privilege_count >= ARRAY_SIZE(t->privileges))
        return;
    LUID_AND_ATTRIBUTES* p = &t->privileges[t->privilege_count++];
    p->Luid.LowPart = luid;
    p->Luid.HighPart = 0;
    p->Attributes = attrs;
}

static void token_add_group(TokenObj* t, const u8* sid, u32 len, u32 attrs) {
    if (!t || t->group_count >= ARRAY_SIZE(t->groups))
        return;
    u32 i = t->group_count++;
    memcpy(t->groups[i], sid, len);
    t->group_len[i] = len;
    t->group_attrs[i] = attrs;
}

static TokenObj* token_new(void) {
    TokenObj* t = (TokenObj*)calloc(1, sizeof(TokenObj));
    if (!t)
        return nullptr;
    t->refs = 1;
    t->type = 1; // TokenPrimary
    t->session_id = 1;
    t->integrity_rid = 8192; // medium
    t->user_len = user_sid(t->user);

    u8 sid[68];
    u32 len = builtin_sid(sid, 544); // BUILTIN\Administrators
    memcpy(t->owner, sid, len);
    t->owner_len = len;
    u32 subs[] = {21, 1000, 0, 513}; // Domain Users
    t->primary_group_len = make_sid(t->primary_group, kAuthorityNt, 4, subs);

    token_add_privilege(t, 24, SE_PRIVILEGE_ENABLED); // SeChangeNotifyPrivilege
    token_add_privilege(t, 20, 0);                   // SeShutdownPrivilege
    token_add_privilege(t, 26, 0);                   // SeUndockPrivilege

    // A standard (non-elevated) interactive account: the Administrators group
    // is present but deny-only, exactly as in a filtered token.
    len = builtin_sid(sid, 544);
    token_add_group(t, sid, len, SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT |
                                      SE_GROUP_USE_FOR_DENY_ONLY);
    len = builtin_sid(sid, 545); // BUILTIN\Users
    token_add_group(t, sid, len, SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED);
    u32 everyone[] = {0};
    u8 world[6] = {0, 0, 0, 0, 0, 1};
    len = make_sid(sid, world, 1, everyone); // Everyone (S-1-1-0)
    token_add_group(t, sid, len, SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED);
    u32 auth_users[] = {11};
    len = make_sid(sid, kAuthorityNt, 1, auth_users);
    token_add_group(t, sid, len, SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED);
    u32 interactive[] = {4};
    len = make_sid(sid, kAuthorityNt, 1, interactive);
    token_add_group(t, sid, len, SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED);
    u32 local[] = {0};
    u8 local_authority[6] = {0, 0, 0, 0, 0, 2};
    len = make_sid(sid, local_authority, 1, local); // LOCAL (S-1-2-0)
    token_add_group(t, sid, len, SE_GROUP_MANDATORY | SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED);

    t->dacl_len = full_access_dacl(t->dacl, t->user, t->user_len);
    return t;
}

static void token_release(TokenObj* t) {
    if (!t)
        return;
    if (__sync_sub_and_fetch(&t->refs, 1) == 0)
        free(t);
}

static u32 token_alloc_handle(TokenObj* t) {
    if (!t)
        return 0;
    u32 h = handle_alloc(HANDLE_TOKEN, t);
    if (!h)
        token_release(t);
    return h;
}

void token_close_object(void* ptr) {
    token_release((TokenObj*)ptr);
}

// SetThreadToken impersonation is per guest thread, like the real thread token.
static thread_local TokenObj* g_thread_token = nullptr;

static void token_take_thread_ref(TokenObj* t) {
    if (t)
        __sync_add_and_fetch(&t->refs, 1);
}

static void token_set_thread_token(TokenObj* t) {
    if (t == g_thread_token)
        return;
    token_take_thread_ref(t);
    TokenObj* old = g_thread_token;
    g_thread_token = t;
    token_release(old);
}


static u32 acl_used_bytes(const ACL* acl) {
    if (!acl)
        return 0;
    u32 used = sizeof(ACL);
    const u8* p = (const u8*)acl + sizeof(ACL);
    for (u16 i = 0; i < acl->AceCount; i++) {
        const ACE_HEADER* h = (const ACE_HEADER*)p;
        if (h->AceSize < sizeof(ACE_HEADER) || used + h->AceSize > acl->AclSize)
            break;
        used += h->AceSize;
        p += h->AceSize;
    }
    return used;
}

static void well_known_authority(u8 out[6], u64 value) {
    for (int i = 5; i >= 0; i--) {
        out[i] = (u8)(value & 0xff);
        value >>= 8;
    }
}

extern "C" {

static bool token_buffer_ok(void* info, u32 len, u32 need, u32* ret_len) {
    if (ret_len)
        *ret_len = need;
    if (!info || len < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return false;
    }
    return true;
}

static bool write_sid_attributes(const u8* sid, u32 sid_len, u32 attrs, void* info,
                                 u32 len, u32* ret_len) {
    u32 need = (u32)sizeof(SID_AND_ATTRIBUTES) + sid_len;
    if (!token_buffer_ok(info, len, need, ret_len))
        return false;
    SID_AND_ATTRIBUTES* sa = (SID_AND_ATTRIBUTES*)info;
    sa->Sid = (u8*)info + sizeof(SID_AND_ATTRIBUTES);
    sa->Attributes = attrs;
    memcpy(sa->Sid, sid, sid_len);
    return true;
}

static bool write_sid_only(const u8* sid, u32 sid_len, void* info, u32 len, u32* ret_len) {
    u32 need = 4 + sid_len;
    if (!token_buffer_ok(info, len, need, ret_len))
        return false;
    *(void**)info = (u8*)info + 4;
    memcpy((u8*)info + 4, sid, sid_len);
    return true;
}

static u32 token_copy_handle(const TokenObj* src) {
    if (!src)
        return 0;
    TokenObj* t = (TokenObj*)malloc(sizeof(TokenObj));
    if (!t)
        return 0;
    memcpy(t, src, sizeof(TokenObj));
    t->refs = 1;
    return token_alloc_handle(t);
}

BOOL MEW4GAPI OpenProcessToken(u32 process, u32 access, u32* token) {
    (void)access;
    if (!token) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    if (process != 0 && process != kInvalidHandleValue && process != kCurrentProcessHandle &&
        !handle_get_any(process, nullptr)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    TokenObj* t = token_new();
    u32 h = token_alloc_handle(t);
    if (!h) {
        teb_set_last_error(8 /* ERROR_NOT_ENOUGH_MEMORY */);
        return FALSE_;
    }
    *token = h;
    return TRUE_;
}

BOOL MEW4GAPI OpenThreadToken(u32 thread, u32 access, BOOL open_as_self, u32* token) {
    if (!token) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    if (thread != 0 && thread != kInvalidHandleValue && thread != kCurrentThreadHandle &&
        !handle_get_any(thread, nullptr)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (g_thread_token) {
        u32 h = token_copy_handle(g_thread_token);
        if (!h) {
            teb_set_last_error(8);
            return FALSE_;
        }
        *token = h;
        return TRUE_;
    }
    // No impersonation is active: Windows always reports ERROR_NO_TOKEN
    // regardless of OpenAsSelf.
    (void)open_as_self;
    (void)access;
    teb_set_last_error(ERROR_NO_TOKEN);
    return FALSE_;
}

BOOL MEW4GAPI DuplicateToken(u32 existing, u32 level, u32* token) {
    TokenObj* src = token_from(existing);
    if (!src || !token) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 h = token_copy_handle(src);
    if (!h) {
        teb_set_last_error(8);
        return FALSE_;
    }
    // DuplicateToken always yields an impersonation token.
    TokenObj* t = token_from(h);
    t->type = 2;
    t->impersonation_level = level;
    *token = h;
    return TRUE_;
}

BOOL MEW4GAPI DuplicateTokenEx(u32 existing, u32 access, void* attrs, u32 level, u32 type,
                             u32* token) {
    (void)access; (void)attrs;
    TokenObj* src = token_from(existing);
    if (!src || !token) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 h = token_copy_handle(src);
    if (!h) {
        teb_set_last_error(8);
        return FALSE_;
    }
    TokenObj* t = token_from(h);
    t->type = type ? type : src->type;
    if (level)
        t->impersonation_level = level;
    *token = h;
    return TRUE_;
}

BOOL MEW4GAPI CreateRestrictedToken(u32 existing, u32 flags, u32 disable_sid_count,
                                   const SID_AND_ATTRIBUTES* disable_sids,
                                   u32 delete_priv_count,
                                   const LUID_AND_ATTRIBUTES* delete_privs,
                                   u32 restricted_sid_count,
                                   const SID_AND_ATTRIBUTES* restricted_sids,
                                   u32* new_token) {
    TokenObj* src = token_from(existing);
    if (!src || !new_token) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 h = token_copy_handle(src);
    if (!h) {
        teb_set_last_error(8);
        return FALSE_;
    }
    TokenObj* t = token_from(h);
    if (flags & 0x1) { // DISABLE_MAX_PRIVILEGE
        for (u32 i = 0; i < t->privilege_count; i++)
            t->privileges[i].Attributes &= ~SE_PRIVILEGE_ENABLED;
    }
    // SIDs in SidsToDisable become deny-only groups.
    for (u32 i = 0; i < disable_sid_count && disable_sids; i++) {
        const void* sid = disable_sids[i].Sid;
        if (!sid || !IsValidSid(sid))
            continue;
        u32 len = sid_length((const SID*)sid);
        for (u32 j = 0; j < t->group_count; j++) {
            if (t->group_len[j] == len && memcmp(t->groups[j], sid, len) == 0) {
                t->group_attrs[j] |= SE_GROUP_USE_FOR_DENY_ONLY;
                t->group_attrs[j] &= ~SE_GROUP_ENABLED;
            }
        }
    }
    // PrivilegesToDelete removes privileges entirely.
    for (u32 i = 0; i < delete_priv_count && delete_privs; i++) {
        u32 out = 0;
        for (u32 j = 0; j < t->privilege_count; j++) {
            if (t->privileges[j].Luid.LowPart == delete_privs[i].Luid.LowPart &&
                t->privileges[j].Luid.HighPart == delete_privs[i].Luid.HighPart)
                continue;
            if (out != j)
                t->privileges[out] = t->privileges[j];
            out++;
        }
        t->privilege_count = out;
    }
    for (u32 i = 0; i < restricted_sid_count && restricted_sids; i++) {
        const void* sid = restricted_sids[i].Sid;
        if (sid && IsValidSid(sid))
            token_add_group(t, (const u8*)sid, sid_length((const SID*)sid),
                            SE_GROUP_USE_FOR_DENY_ONLY);
    }
    *new_token = h;
    return TRUE_;
}

BOOL MEW4GAPI SetThreadToken(u32* thread, u32 token) {
    if (thread && *thread != kCurrentThreadHandle && *thread != kInvalidHandleValue &&
        !handle_get_any(*thread, nullptr)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!token) {
        token_set_thread_token(nullptr);
        return TRUE_;
    }
    TokenObj* t = token_from(token);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    token_set_thread_token(t);
    return TRUE_;
}

BOOL MEW4GAPI ImpersonateLoggedOnUser(u32 token) {
    TokenObj* t = token_from(token);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    token_set_thread_token(t);
    return TRUE_;
}

BOOL MEW4GAPI ImpersonateSelf(u32 level) {
    TokenObj* t = token_new();
    if (!t) {
        teb_set_last_error(8);
        return FALSE_;
    }
    t->type = 2; // TokenImpersonation
    t->impersonation_level = level;
    token_set_thread_token(t);
    token_release(t);
    return TRUE_;
}

BOOL MEW4GAPI RevertToSelf(void) {
    token_set_thread_token(nullptr);
    return TRUE_;
}

BOOL MEW4GAPI GetTokenInformation(u32 token, u32 cls, void* info, u32 len, u32* ret_len) {
    TokenObj* t = token_from(token);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    switch (cls) {
    case 1: // TokenUser
        return write_sid_attributes(t->user, t->user_len, 0, info, len, ret_len) ? TRUE_ : FALSE_;
    case 2: { // TokenGroups
        u32 need = 4 + t->group_count * (u32)sizeof(SID_AND_ATTRIBUTES);
        for (u32 i = 0; i < t->group_count; i++)
            need += t->group_len[i];
        if (!token_buffer_ok(info, len, need, ret_len))
            return FALSE_;
        *(u32*)info = t->group_count;
        SID_AND_ATTRIBUTES* list = (SID_AND_ATTRIBUTES*)((u8*)info + 4);
        u8* p = (u8*)info + 4 + t->group_count * sizeof(SID_AND_ATTRIBUTES);
        for (u32 i = 0; i < t->group_count; i++) {
            list[i].Sid = p;
            list[i].Attributes = t->group_attrs[i];
            memcpy(p, t->groups[i], t->group_len[i]);
            p += t->group_len[i];
        }
        return TRUE_;
    }
    case 3: { // TokenPrivileges
        u32 need = 4 + t->privilege_count * (u32)sizeof(LUID_AND_ATTRIBUTES);
        if (!token_buffer_ok(info, len, need, ret_len))
            return FALSE_;
        TOKEN_PRIVILEGES* tp = (TOKEN_PRIVILEGES*)info;
        tp->PrivilegeCount = t->privilege_count;
        for (u32 i = 0; i < t->privilege_count; i++)
            tp->Privileges[i] = t->privileges[i];
        return TRUE_;
    }
    case 4: // TokenOwner
        return write_sid_only(t->owner, t->owner_len, info, len, ret_len) ? TRUE_ : FALSE_;
    case 5: // TokenPrimaryGroup
        return write_sid_only(t->primary_group, t->primary_group_len, info, len, ret_len)
                   ? TRUE_
                   : FALSE_;
    case 6: { // TokenDefaultDacl
        u32 need = 4 + t->dacl_len;
        if (!token_buffer_ok(info, len, need, ret_len))
            return FALSE_;
        TOKEN_DEFAULT_DACL* dd = (TOKEN_DEFAULT_DACL*)info;
        if (t->dacl_len) {
            dd->DefaultDacl = (ACL*)((u8*)info + 4);
            memcpy(dd->DefaultDacl, t->dacl, t->dacl_len);
        } else {
            dd->DefaultDacl = nullptr;
        }
        return TRUE_;
    }
    case 7: { // TokenSource
        u32 need = 8 + (u32)sizeof(LUID);
        if (!token_buffer_ok(info, len, need, ret_len))
            return FALSE_;
        u8* p = (u8*)info;
        memset(p, 0, need);
        memcpy(p, "mew4g", 5);
        *(LUID*)(p + 8) = (LUID){1, 0};
        return TRUE_;
    }
    case 8: // TokenType
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = t->type;
        return TRUE_;
    case 9: // TokenImpersonationLevel
        if (t->type != 2) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = t->impersonation_level;
        return TRUE_;
    case 10: { // TokenStatistics
        struct TokenStatistics {
            LUID TokenId;
            LUID AuthenticationId;
            u64 ExpirationTime;
            u32 Type;
            u32 ImpersonationLevel;
            u32 DynamicCharged;
            u32 DynamicAvailable;
            u32 GroupCount;
            u32 PrivilegeCount;
            LUID ModifiedId;
        };
        u32 need = (u32)sizeof(TokenStatistics);
        if (!token_buffer_ok(info, len, need, ret_len))
            return FALSE_;
        TokenStatistics* ts = (TokenStatistics*)info;
        memset(ts, 0, need);
        static volatile u32 token_serial;
        u32 serial = __sync_add_and_fetch(&token_serial, 1);
        ts->TokenId = (LUID){serial, 0};
        ts->AuthenticationId = (LUID){1000, 0};
        ts->Type = t->type;
        ts->ImpersonationLevel = t->impersonation_level;
        ts->GroupCount = t->group_count;
        ts->PrivilegeCount = t->privilege_count;
        ts->ModifiedId = (LUID){serial, 0};
        return TRUE_;
    }
    case 11: // TokenRestrictedSids
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = 0;
        return TRUE_;
    case 12: // TokenSessionId
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = t->session_id;
        return TRUE_;
    case 14: // TokenSessionReference
    case 15: // TokenSandBoxInert
    case 16: // TokenAuditPolicy
    case 20: // TokenElevation
    case 21: // TokenHasRestrictions
    case 23: // TokenVirtualizationAllowed
    case 27: { // TokenMandatoryPolicy
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = 0;
        return TRUE_;
    }
    case 17: { // TokenOrigin
        u32 need = (u32)sizeof(LUID);
        if (!token_buffer_ok(info, len, need, ret_len))
            return FALSE_;
        *(LUID*)info = (LUID){1000, 0};
        return TRUE_;
    }
    case 18: // TokenElevationType
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = 1; // TokenElevationTypeDefault
        return TRUE_;
    case 22: { // TokenAccessInformation
        // TOKEN_ACCESS_INFORMATION (Win10 layout). The runtime has no SID hash
        // tables to point at, so the hash pointers stay NULL with empty lists,
        // but the scalar fields and size must be correct.
        struct TokenAccessInformation {
            u32 sid_hash;
            u32 restricted_sid_hash;
            u32 privileges;
            LUID authentication_id;
            u32 token_type;
            u32 impersonation_level;
            u32 mandatory_policy;
            u32 flags;
            u32 app_container_number;
            u32 package_sid;
            u32 capabilities_hash;
        };
        static_assert(sizeof(TokenAccessInformation) == 48, "TOKEN_ACCESS_INFORMATION layout");
        if (!token_buffer_ok(info, len, sizeof(TokenAccessInformation), ret_len))
            return FALSE_;
        TokenAccessInformation* tai = (TokenAccessInformation*)info;
        memset(tai, 0, sizeof(*tai));
        tai->authentication_id = (LUID){1000, 0};
        tai->token_type = t->type;
        tai->impersonation_level = t->impersonation_level;
        return TRUE_;
    }
    case 24: // TokenVirtualizationEnabled
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = (t->flags & 2) ? 1 : 0;
        return TRUE_;
    case 25: { // TokenIntegrityLevel
        u8 sidbuf[68];
        u32 subs[] = {t->integrity_rid};
        u32 sidlen = make_sid(sidbuf, kAuthorityMandatory, 1, subs);
        return write_sid_attributes(sidbuf, sidlen, SE_GROUP_INTEGRITY, info, len, ret_len)
                   ? TRUE_
                   : FALSE_;
    }
    case 26: // TokenUIAccess
        if (!token_buffer_ok(info, len, 4, ret_len))
            return FALSE_;
        *(u32*)info = (t->flags & 1) ? 1 : 0;
        return TRUE_;
    case 28: { // TokenLogonSid
        u8 sidbuf[68];
        u32 subs[] = {1000};
        u32 sidlen = make_sid(sidbuf, kAuthorityNt, 1, subs);
        u32 need = 4 + (u32)sizeof(SID_AND_ATTRIBUTES) + sidlen;
        if (!token_buffer_ok(info, len, need, ret_len))
            return FALSE_;
        *(u32*)info = 1;
        SID_AND_ATTRIBUTES* g = (SID_AND_ATTRIBUTES*)((u8*)info + 4);
        u8* p = (u8*)info + 4 + sizeof(SID_AND_ATTRIBUTES);
        g->Sid = p;
        g->Attributes = SE_GROUP_ENABLED_BY_DEFAULT | SE_GROUP_ENABLED;
        memcpy(p, sidbuf, sidlen);
        return TRUE_;
    }
    default:
        if (ret_len)
            *ret_len = 0;
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
}

BOOL MEW4GAPI SetTokenInformation(u32 token, u32 cls, void* info, u32 len) {
    TokenObj* t = token_from(token);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (!info) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    switch (cls) {
    case 4: // TokenOwner
    case 5: { // TokenPrimaryGroup
        if (len < sizeof(void*)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        const SID* sid = *(const SID* const*)info;
        if (!sid || !IsValidSid(sid)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        u32 sid_len = sid_length(sid);
        u8* dst = cls == 4 ? t->owner : t->primary_group;
        memcpy(dst, sid, sid_len);
        if (cls == 4)
            t->owner_len = sid_len;
        else
            t->primary_group_len = sid_len;
        return TRUE_;
    }
    case 6: { // TokenDefaultDacl
        if (len < sizeof(TOKEN_DEFAULT_DACL)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        TOKEN_DEFAULT_DACL* dd = (TOKEN_DEFAULT_DACL*)info;
        if (dd->DefaultDacl) {
            u32 acl_len = dd->DefaultDacl->AclSize;
            if (acl_len > sizeof(t->dacl)) {
                teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
                return FALSE_;
            }
            memcpy(t->dacl, dd->DefaultDacl, acl_len);
            t->dacl_len = acl_len;
        } else {
            t->dacl_len = 0;
        }
        return TRUE_;
    }
    case 12: // TokenSessionId
        if (len < 4) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        t->session_id = *(u32*)info;
        return TRUE_;
    case 23: // TokenVirtualizationAllowed
    case 24: // TokenVirtualizationEnabled
    case 26: // TokenUIAccess
        if (len < 4) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        if (cls != 23) {
            u32 bit = cls == 26 ? 1u : 2u;
            if (*(u32*)info)
                t->flags |= bit;
            else
                t->flags &= ~bit;
        }
        return TRUE_;
    case 25: { // TokenIntegrityLevel
        if (len < sizeof(TOKEN_MANDATORY_LABEL)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        TOKEN_MANDATORY_LABEL* label = (TOKEN_MANDATORY_LABEL*)info;
        if (!label->Label.Sid || !IsValidSid(label->Label.Sid)) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        const SID* sid = (const SID*)label->Label.Sid;
        if (sid->SubAuthorityCount == 0) {
            teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
            return FALSE_;
        }
        t->integrity_rid = sid->SubAuthority[sid->SubAuthorityCount - 1];
        return TRUE_;
    }
    default:
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
}

BOOL MEW4GAPI LookupPrivilegeValueA(const char* system, const char* name, LUID* luid) {
    (void)system;
    if (!luid) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    const PrivilegeDef* def = privilege_by_name(name);
    if (!def) {
        teb_set_last_error(ERROR_NO_SUCH_PRIVILEGE);
        return FALSE_;
    }
    luid->LowPart = def->luid;
    luid->HighPart = 0;
    return TRUE_;
}

BOOL MEW4GAPI LookupPrivilegeValueW(const u16* system, const u16* name, LUID* luid) {
    (void)system;
    char tmp[128];
    if (name)
        utf16_to_utf8(name, -1, tmp, sizeof(tmp));
    else
        tmp[0] = 0;
    return LookupPrivilegeValueA(nullptr, tmp, luid);
}

BOOL MEW4GAPI LookupPrivilegeNameA(const char* system, LUID* luid, char* name, u32* size) {
    (void)system;
    if (!luid || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    const PrivilegeDef* def = (luid->HighPart == 0) ? privilege_by_luid(luid->LowPart) : nullptr;
    if (!def) {
        teb_set_last_error(ERROR_NO_SUCH_PRIVILEGE);
        return FALSE_;
    }
    u32 need = (u32)strlen(def->name) + 1;
    if (!name || *size < need) {
        *size = need;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    memcpy(name, def->name, need);
    *size = need - 1;
    return TRUE_;
}

BOOL MEW4GAPI LookupPrivilegeNameW(const u16* system, LUID* luid, u16* name, u32* size) {
    (void)system;
    if (!luid || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    const PrivilegeDef* def = (luid->HighPart == 0) ? privilege_by_luid(luid->LowPart) : nullptr;
    if (!def) {
        teb_set_last_error(ERROR_NO_SUCH_PRIVILEGE);
        return FALSE_;
    }
    i32 need = utf8_to_utf16(def->name, -1, nullptr, 0) + 1;
    if (!name || *size < (u32)need) {
        *size = (u32)need;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    utf8_to_utf16(def->name, -1, name, (i32)*size);
    *size = (u32)need - 1;
    return TRUE_;
}

BOOL MEW4GAPI LookupPrivilegeDisplayNameA(const char* system, const char* name, char* display,
                                       u32* size, u32* language) {
    (void)system;
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    const PrivilegeDef* def = privilege_by_name(name);
    if (!def) {
        teb_set_last_error(ERROR_NO_SUCH_PRIVILEGE);
        return FALSE_;
    }
    u32 need = (u32)strlen(def->display) + 1;
    if (!display || *size < need) {
        *size = need;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    memcpy(display, def->display, need);
    *size = need - 1;
    if (language)
        *language = 0x0409;
    return TRUE_;
}

BOOL MEW4GAPI LookupPrivilegeDisplayNameW(const u16* system, const u16* name, u16* display,
                                       u32* size, u32* language) {
    (void)system;
    if (!size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    char tmp[128];
    if (name)
        utf16_to_utf8(name, -1, tmp, sizeof(tmp));
    else
        tmp[0] = 0;
    const PrivilegeDef* def = privilege_by_name(tmp);
    if (!def) {
        teb_set_last_error(ERROR_NO_SUCH_PRIVILEGE);
        return FALSE_;
    }
    i32 need = utf8_to_utf16(def->display, -1, nullptr, 0) + 1;
    if (!display || *size < (u32)need) {
        *size = (u32)need;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    utf8_to_utf16(def->display, -1, display, (i32)*size);
    *size = (u32)need - 1;
    if (language)
        *language = 0x0409;
    return TRUE_;
}

BOOL MEW4GAPI AdjustTokenPrivileges(u32 token, BOOL disable_all,
                                  const TOKEN_PRIVILEGES* new_state, u32 len,
                                  TOKEN_PRIVILEGES* prev, u32* ret_len) {
    TokenObj* t = token_from(token);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 change_count = disable_all ? t->privilege_count
                                   : (new_state ? new_state->PrivilegeCount : 0);
    u32 required = 4 + change_count * (u32)sizeof(LUID_AND_ATTRIBUTES);
    if (prev && len < required) {
        if (ret_len)
            *ret_len = required;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    if (ret_len)
        *ret_len = prev ? required : 0;
    if (prev) {
        // PreviousState describes the state of each privilege before the call.
        u32 out = 0;
        if (disable_all) {
            for (u32 i = 0; i < t->privilege_count; i++) {
                if (t->privileges[i].Attributes & SE_PRIVILEGE_ENABLED)
                    prev->Privileges[out++] = t->privileges[i];
            }
        } else if (new_state) {
            for (u32 i = 0; i < new_state->PrivilegeCount; i++) {
                const LUID_AND_ATTRIBUTES* in = &new_state->Privileges[i];
                for (u32 j = 0; j < t->privilege_count; j++) {
                    if (t->privileges[j].Luid.LowPart == in->Luid.LowPart &&
                        t->privileges[j].Luid.HighPart == in->Luid.HighPart) {
                        prev->Privileges[out++] = t->privileges[j];
                        break;
                    }
                }
            }
        }
        prev->PrivilegeCount = out;
    }
    bool all_assigned = true;
    if (disable_all) {
        for (u32 i = 0; i < t->privilege_count; i++)
            t->privileges[i].Attributes &= ~SE_PRIVILEGE_ENABLED;
    } else if (new_state) {
        for (u32 i = 0; i < new_state->PrivilegeCount; i++) {
            const LUID_AND_ATTRIBUTES* in = &new_state->Privileges[i];
            bool found = false;
            for (u32 j = 0; j < t->privilege_count; j++) {
                if (t->privileges[j].Luid.LowPart == in->Luid.LowPart &&
                    t->privileges[j].Luid.HighPart == in->Luid.HighPart) {
                    t->privileges[j].Attributes = in->Attributes;
                    found = true;
                    break;
                }
            }
            if (!found)
                all_assigned = false;
        }
    }
    // A NULL NewState with DisableAllPrivileges FALSE is a no-op, not an error;
    // some programs call AdjustTokenPrivileges that way.
    teb_set_last_error(all_assigned ? 0 : ERROR_NOT_ALL_ASSIGNED);
    return TRUE_;
}

BOOL MEW4GAPI LookupAccountNameA(const char* system, const char* account, void* sid,
                               u32* sid_len, char* domain, u32* domain_len, i32* use) {
    (void)system;
    (void)account;
    u8 buf[64];
    u32 need = user_sid(buf);
    const char* d = "MEW4G";
    u32 dn = (u32)strlen(d) + 1;
    if (!sid_len) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    BOOL ok = TRUE_;
    if (!sid || *sid_len < need) {
        *sid_len = need;
        ok = FALSE_;
    } else {
        memcpy(sid, buf, need);
        *sid_len = need;
    }
    if (domain_len) {
        if (!domain || *domain_len < dn) {
            *domain_len = dn;
            ok = FALSE_;
        } else {
            memcpy(domain, d, dn);
            *domain_len = dn - 1;
        }
    }
    if (use)
        *use = 1; // SidTypeUser
    if (!ok)
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
    return ok;
}

BOOL MEW4GAPI LookupAccountNameW(const u16* system, const u16* account, void* sid,
                               u32* sid_len, u16* domain, u32* domain_len, i32* use) {
    (void)system;
    (void)account;
    u8 buf[64];
    u32 need = user_sid(buf);
    const char* d = "MEW4G";
    u32 dn = (u32)utf8_to_utf16(d, -1, nullptr, 0) + 1;
    if (!sid_len) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    BOOL ok = TRUE_;
    if (!sid || *sid_len < need) {
        *sid_len = need;
        ok = FALSE_;
    } else {
        memcpy(sid, buf, need);
        *sid_len = need;
    }
    if (domain_len) {
        if (!domain || *domain_len < dn) {
            *domain_len = dn;
            ok = FALSE_;
        } else {
            utf8_to_utf16(d, -1, domain, (i32)*domain_len);
            *domain_len = dn - 1;
        }
    }
    if (use)
        *use = 1; // SidTypeUser
    if (!ok)
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
    return ok;
}

BOOL MEW4GAPI LookupAccountSidA(const char* system, const void* sid, char* name,
                              u32* name_len, char* domain, u32* domain_len, i32* use) {
    (void)system;
    if (!sid) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    const char* n = "user";
    u32 nn = (u32)strlen(n) + 1;
    const char* d = "MEW4G";
    u32 dn = (u32)strlen(d) + 1;
    BOOL ok = TRUE_;
    if (name_len) {
        if (!name || *name_len < nn) {
            *name_len = nn;
            ok = FALSE_;
        } else {
            memcpy(name, n, nn);
            *name_len = nn - 1;
        }
    }
    if (domain_len) {
        if (!domain || *domain_len < dn) {
            *domain_len = dn;
            ok = FALSE_;
        } else {
            memcpy(domain, d, dn);
            *domain_len = dn - 1;
        }
    }
    if (use)
        *use = 1;
    if (!ok)
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
    return ok;
}

BOOL MEW4GAPI LookupAccountSidW(const u16* system, const void* sid, u16* name,
                              u32* name_len, u16* domain, u32* domain_len, i32* use) {
    (void)system;
    if (!sid) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    const char* n = "user";
    u32 nn = (u32)utf8_to_utf16(n, -1, nullptr, 0) + 1;
    const char* d = "MEW4G";
    u32 dn = (u32)utf8_to_utf16(d, -1, nullptr, 0) + 1;
    BOOL ok = TRUE_;
    if (name_len) {
        if (!name || *name_len < nn) {
            *name_len = nn;
            ok = FALSE_;
        } else {
            utf8_to_utf16(n, -1, name, (i32)*name_len);
            *name_len = nn - 1;
        }
    }
    if (domain_len) {
        if (!domain || *domain_len < dn) {
            *domain_len = dn;
            ok = FALSE_;
        } else {
            utf8_to_utf16(d, -1, domain, (i32)*domain_len);
            *domain_len = dn - 1;
        }
    }
    if (use)
        *use = 1;
    if (!ok)
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER);
    return ok;
}

BOOL MEW4GAPI AllocateAndInitializeSid(const SID_IDENTIFIER_AUTHORITY* authority, u8 count,
                                     u32 a0, u32 a1, u32 a2, u32 a3, u32 a4, u32 a5,
                                     u32 a6, u32 a7, void** sid_out) {
    if (!authority || !sid_out || count > 8)
        return FALSE_;
    u32 values[8] = {a0, a1, a2, a3, a4, a5, a6, a7};
    u32 len = 8 + (u32)count * 4;
    SID* sid = (SID*)calloc(1, len);
    if (!sid)
        return FALSE_;
    sid->Revision = 1;
    sid->SubAuthorityCount = count;
    memcpy(sid->IdentifierAuthority, authority->Value, 6);
    for (u8 i = 0; i < count; i++)
        sid->SubAuthority[i] = values[i];
    *sid_out = sid;
    return TRUE_;
}

void* MEW4GAPI FreeSid(void* sid) {
    free(sid);
    return nullptr;
}

BOOL MEW4GAPI IsValidSid(const void* sid) {
    if (!sid)
        return FALSE_;
    const SID* s = (const SID*)sid;
    return s->Revision == 1 && s->SubAuthorityCount <= 15;
}

u32 MEW4GAPI GetLengthSid(const void* sid) {
    return sid_length((const SID*)sid);
}

u32 MEW4GAPI GetSidLengthRequired(u8 count) {
    return 8 + (u32)count * 4;
}

BOOL MEW4GAPI EqualSid(const void* a, const void* b) {
    if (!a || !b)
        return FALSE_;
    u32 la = sid_length((const SID*)a);
    u32 lb = sid_length((const SID*)b);
    return la == lb && memcmp(a, b, la) == 0;
}

BOOL MEW4GAPI CopySid(u32 dst_len, void* dst, const void* src) {
    if (!dst || !src)
        return FALSE_;
    u32 len = sid_length((const SID*)src);
    if (dst_len < len)
        return FALSE_;
    memcpy(dst, src, len);
    return TRUE_;
}

void* MEW4GAPI GetSidIdentifierAuthority(const void* sid) {
    return sid ? (void*)((const u8*)sid + 2) : nullptr;
}

u32* MEW4GAPI GetSidSubAuthority(const void* sid, u32 index) {
    if (!sid)
        return nullptr;
    const SID* s = (const SID*)sid;
    if (index >= s->SubAuthorityCount)
        return nullptr;
    return (u32*)((u8*)sid + 8) + index;
}

u8* MEW4GAPI GetSidSubAuthorityCount(const void* sid) {
    return sid ? (u8*)((const u8*)sid + 1) : nullptr;
}

BOOL MEW4GAPI ConvertSidToStringSidA(const void* sid, char** out) {
    if (!sid || !out)
        return FALSE_;
    const SID* s = (const SID*)sid;
    // A SID has at most 15 sub-authorities; reading past that would run off
    // the guest's allocation.
    if (s->SubAuthorityCount > 15)
        return FALSE_;
    u64 auth = 0;
    for (int i = 0; i < 6; i++)
        auth = (auth << 8) | s->IdentifierAuthority[i];
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "S-%u-%llu", s->Revision, (unsigned long long)auth);
    if (n < 0 || n >= (int)sizeof(buf))
        return FALSE_;
    for (u8 i = 0; i < s->SubAuthorityCount; i++) {
        usize left = sizeof(buf) - (usize)n;
        int added = snprintf(buf + n, left, "-%u", s->SubAuthority[i]);
        if (added < 0 || (usize)added >= left)
            return FALSE_;
        n += added;
    }
    *out = strdup(buf);
    return *out != nullptr;
}

BOOL MEW4GAPI ConvertSidToStringSidW(const void* sid, u16** out) {
    if (!out)
        return FALSE_;
    char* a = nullptr;
    if (!ConvertSidToStringSidA(sid, &a))
        return FALSE_;
    i32 need = utf8_to_utf16(a, -1, nullptr, 0) + 1;
    u16* w = (u16*)malloc((usize)need * 2);
    if (w)
        utf8_to_utf16(a, -1, w, need);
    free(a);
    *out = w;
    return w != nullptr;
}

BOOL MEW4GAPI InitializeSecurityDescriptor(SECURITY_DESCRIPTOR* sd, u32 revision) {
    if (!sd)
        return FALSE_;
    memset(sd, 0, sizeof(*sd));
    sd->Revision = (u8)revision;
    return TRUE_;
}

BOOL MEW4GAPI SetSecurityDescriptorDacl(SECURITY_DESCRIPTOR* sd, BOOL present, ACL* dacl,
                                      BOOL defaulted) {
    if (!sd)
        return FALSE_;
    if (sd->Control & SE_SELF_RELATIVE) {
        teb_set_last_error(1338); // ERROR_INVALID_SECURITY_DESCR
        return FALSE_;
    }
    if (present) {
        sd->Control |= SE_DACL_PRESENT;
        if (defaulted)
            sd->Control |= SE_DACL_DEFAULTED;
        else
            sd->Control &= ~SE_DACL_DEFAULTED;
        sd->Dacl = dacl;
    } else {
        sd->Control &= ~(SE_DACL_PRESENT | SE_DACL_DEFAULTED);
        sd->Dacl = nullptr;
    }
    return TRUE_;
}

static void* sd_field_ptr(const SECURITY_DESCRIPTOR* sd, void* field) {
    if (!field)
        return nullptr;
    if (sd->Control & SE_SELF_RELATIVE)
        return (void*)((u8*)sd + (u32)(uptr)field);
    return field;
}

BOOL MEW4GAPI GetSecurityDescriptorDacl(const SECURITY_DESCRIPTOR* sd, i32* present,
                                      ACL** dacl, i32* defaulted) {
    if (!sd)
        return FALSE_;
    if (present)
        *present = (sd->Control & SE_DACL_PRESENT) != 0;
    if (dacl)
        *dacl = (ACL*)sd_field_ptr(sd, sd->Dacl);
    if (defaulted)
        *defaulted = (sd->Control & SE_DACL_DEFAULTED) != 0;
    return TRUE_;
}

BOOL MEW4GAPI InitializeAcl(ACL* acl, u32 size, u32 revision) {
    if (!acl || size < sizeof(ACL))
        return FALSE_;
    memset(acl, 0, size);
    acl->AclRevision = (u8)revision;
    acl->AclSize = (u16)size;
    return TRUE_;
}

constexpr u32 OWNER_SECURITY_INFORMATION = 0x00000001;
constexpr u32 GROUP_SECURITY_INFORMATION = 0x00000002;
constexpr u32 DACL_SECURITY_INFORMATION = 0x00000004;
constexpr u32 SACL_SECURITY_INFORMATION = 0x00000008;

// Builds one allocation holding an absolute security descriptor plus the
// owner/group SIDs and a full-access DACL, the layout GetNamedSecurityInfo
// callers expect. None of the components are enforced; the DACL mirrors the
// caller's own token.
static SECURITY_DESCRIPTOR* alloc_absolute_sd(u32 info, void** owner, void** group,
                                              ACL** dacl, ACL** sacl, u32* total_size) {
    TokenObj* t = token_new();
    if (!t)
        return nullptr;
    u32 owner_len = (info & OWNER_SECURITY_INFORMATION) ? t->owner_len : 0;
    u32 group_len = (info & GROUP_SECURITY_INFORMATION) ? t->primary_group_len : 0;
    u32 dacl_len = (info & DACL_SECURITY_INFORMATION) ? t->dacl_len : 0;
    u32 total = (u32)sizeof(SECURITY_DESCRIPTOR) + owner_len + group_len + dacl_len;
    SECURITY_DESCRIPTOR* sd = (SECURITY_DESCRIPTOR*)calloc(1, total);
    if (!sd) {
        token_release(t);
        return nullptr;
    }
    sd->Revision = 1;
    sd->Sbz1 = 0;
    u8* p = (u8*)sd + sizeof(SECURITY_DESCRIPTOR);
    if (owner_len) {
        sd->Owner = p;
        memcpy(p, t->owner, owner_len);
        p += owner_len;
    }
    if (group_len) {
        sd->Group = p;
        memcpy(p, t->primary_group, group_len);
        p += group_len;
    }
    if (dacl_len) {
        sd->Dacl = (ACL*)p;
        memcpy(p, t->dacl, dacl_len);
        sd->Control |= SE_DACL_PRESENT;
        p += dacl_len;
    }
    if (sacl) {
        sd->Sacl = nullptr;
        sd->Control &= ~SE_SACL_PRESENT;
    }
    if (owner)
        *owner = sd->Owner;
    if (group)
        *group = sd->Group;
    if (dacl)
        *dacl = (ACL*)sd->Dacl;
    if (sacl)
        *sacl = (ACL*)sd->Sacl;
    if (total_size)
        *total_size = total;
    token_release(t);
    return sd;
}

u32 MEW4GAPI SetSecurityInfo(u32 handle, u32 type, u32 info, void* owner, void* group,
                           ACL* dacl, ACL* sacl) {
    (void)type; (void)info; (void)owner; (void)group; (void)dacl; (void)sacl;
    if (handle != 0 && handle != kInvalidHandleValue && handle != kCurrentProcessHandle &&
        handle != kCurrentThreadHandle && !handle_get_any(handle, nullptr)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return ERROR_INVALID_HANDLE;
    }
    return 0;
}

static u32 align4(u32 value);
static u32 sd_component_length(const SECURITY_DESCRIPTOR* sd, const void* field,
                               bool require_valid);
BOOL MEW4GAPI MakeSelfRelativeSD(const SECURITY_DESCRIPTOR* absolute,
                                 SECURITY_DESCRIPTOR* relative, u32* size);

// GetSecurityInfo/GetNamedSecurityInfo return a self-relative descriptor whose
// out-parameters point into that same allocation.
static SECURITY_DESCRIPTOR* alloc_self_relative_sd(u32 info, void** owner, void** group,
                                                   ACL** dacl, ACL** sacl) {
    SECURITY_DESCRIPTOR* abs =
        alloc_absolute_sd(info, nullptr, nullptr, nullptr, nullptr, nullptr);
    if (!abs)
        return nullptr;
    u32 need = (u32)sizeof(SECURITY_DESCRIPTOR) +
               align4(sd_component_length(abs, abs->Owner, true)) +
               align4(sd_component_length(abs, abs->Group, true)) +
               align4(sd_component_length(abs, abs->Sacl, false)) +
               align4(sd_component_length(abs, abs->Dacl, false));
    SECURITY_DESCRIPTOR* rel = (SECURITY_DESCRIPTOR*)calloc(1, need);
    u32 size = need;
    bool ok = rel && MakeSelfRelativeSD(abs, rel, &size);
    free(abs);
    if (!ok) {
        free(rel);
        return nullptr;
    }
    if (owner) *owner = sd_field_ptr(rel, rel->Owner);
    if (group) *group = sd_field_ptr(rel, rel->Group);
    if (dacl) *dacl = (ACL*)sd_field_ptr(rel, rel->Dacl);
    if (sacl) *sacl = (ACL*)sd_field_ptr(rel, rel->Sacl);
    return rel;
}

u32 MEW4GAPI GetSecurityInfo(u32 handle, u32 type, u32 info, void** owner, void** group,
                           ACL** dacl, ACL** sacl, void** sd) {
    (void)type;
    if (!sd) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return ERROR_INVALID_PARAMETER_LOCAL;
    }
    if (handle != 0 && handle != kInvalidHandleValue && handle != kCurrentProcessHandle &&
        handle != kCurrentThreadHandle && !handle_get_any(handle, nullptr)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return ERROR_INVALID_HANDLE;
    }
    SECURITY_DESCRIPTOR* result = alloc_self_relative_sd(info, owner, group, dacl, sacl);
    if (!result) {
        teb_set_last_error(8 /* ERROR_NOT_ENOUGH_MEMORY */);
        return 8;
    }
    *sd = result;
    return 0;
}

u32 MEW4GAPI GetNamedSecurityInfoA(const char* name, u32 type, u32 info, void** owner,
                                 void** group, ACL** dacl, ACL** sacl, void** sd) {
    (void)name; (void)type;
    if (!sd) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return ERROR_INVALID_PARAMETER_LOCAL;
    }
    SECURITY_DESCRIPTOR* result = alloc_self_relative_sd(info, owner, group, dacl, sacl);
    if (!result) {
        teb_set_last_error(8 /* ERROR_NOT_ENOUGH_MEMORY */);
        return 8;
    }
    *sd = result;
    return 0;
}

u32 MEW4GAPI GetNamedSecurityInfoW(const u16* name, u32 type, u32 info, void** owner,
                                 void** group, ACL** dacl, ACL** sacl, void** sd) {
    (void)name;
    return GetNamedSecurityInfoA(nullptr, type, info, owner, group, dacl, sacl, sd);
}

u32 MEW4GAPI SetNamedSecurityInfoW(u16* name, u32 type, u32 info, void* owner, void* group,
                                 ACL* dacl, ACL* sacl) {
    (void)type; (void)info; (void)owner; (void)group; (void)dacl; (void)sacl;
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return ERROR_INVALID_PARAMETER_LOCAL;
    }
    return 0;
}

u32 MEW4GAPI SetNamedSecurityInfoA(char* name, u32 type, u32 info, void* owner, void* group,
                                 ACL* dacl, ACL* sacl) {
    (void)type; (void)info; (void)owner; (void)group; (void)dacl; (void)sacl;
    if (!name) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return ERROR_INVALID_PARAMETER_LOCAL;
    }
    return 0;
}

BOOL MEW4GAPI ConvertStringSidToSidA(const char* str, void** sid_out) {
    if (!str || !sid_out) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    if ((str[0] != 'S' && str[0] != 's') || str[1] != '-') {
        teb_set_last_error(1337); // ERROR_INVALID_SID
        return FALSE_;
    }
    const char* p = str + 2;
    char* end = nullptr;
    u32 revision = (u32)strtoul(p, &end, 10);
    if (end == p || *end != '-') {
        teb_set_last_error(1337);
        return FALSE_;
    }
    p = end + 1;
    u64 authority = strtoull(p, &end, 10);
    if (end == p) {
        teb_set_last_error(1337);
        return FALSE_;
    }
    p = end;
    u32 subs[15];
    u32 count = 0;
    while (*p == '-') {
        // A SID holds at most 15 sub-authorities; rejecting the 16th instead
        // of silently ignoring it avoids accepting malformed strings.
        if (count == 15) {
            teb_set_last_error(1337);
            return FALSE_;
        }
        p++;
        subs[count] = (u32)strtoul(p, &end, 10);
        if (end == p) {
            teb_set_last_error(1337);
            return FALSE_;
        }
        p = end;
        count++;
    }
    if (*p != '\0') {
        teb_set_last_error(1337);
        return FALSE_;
    }
    u32 len = 8 + count * 4;
    SID* sid = (SID*)calloc(1, len);
    if (!sid)
        return FALSE_;
    sid->Revision = (u8)revision;
    sid->SubAuthorityCount = (u8)count;
    well_known_authority(sid->IdentifierAuthority, authority);
    for (u32 i = 0; i < count; i++)
        sid->SubAuthority[i] = subs[i];
    *sid_out = sid;
    return TRUE_;
}

BOOL MEW4GAPI ConvertStringSidToSidW(const u16* str, void** sid_out) {
    char tmp[256];
    utf16_to_utf8(str, -1, tmp, sizeof(tmp));
    return ConvertStringSidToSidA(tmp, sid_out);
}

BOOL MEW4GAPI CreateWellKnownSid(u32 type, void* domain, void* sid, u32* size) {
    u8 authority[6] = {0, 0, 0, 0, 0, 5};
    u32 subs[8] = {};
    u32 count = 0;
    switch (type) {
    case 1: // WinWorldSid
        authority[5] = 1;
        subs[count++] = 0;
        break;
    case 2: // WinLocalSid
        authority[5] = 2;
        subs[count++] = 0;
        break;
    case 9: // WinNetworkSid
        subs[count++] = 2;
        break;
    case 18: // WinAuthenticatedUserSid
        subs[count++] = 11;
        break;
    case 22: // WinSystemSid
        subs[count++] = 18;
        break;
    case 23: // WinLocalServiceSid
        subs[count++] = 19;
        break;
    case 24: // WinNetworkServiceSid
        subs[count++] = 20;
        break;
    case 26: // WinBuiltinAdministratorsSid
        subs[count++] = 32;
        subs[count++] = 544;
        break;
    case 27: // WinBuiltinUsersSid
        subs[count++] = 32;
        subs[count++] = 545;
        break;
    case 28: // WinBuiltinGuestsSid
        subs[count++] = 32;
        subs[count++] = 546;
        break;
    case 29: // WinBuiltinPowerUsersSid
        subs[count++] = 32;
        subs[count++] = 547;
        break;
    default:
        return FALSE_;
    }
    (void)domain;
    u32 len = 8 + count * 4;
    if (!sid || !size || *size < len) {
        if (size)
            *size = len;
        teb_set_last_error(!size ? ERROR_INVALID_PARAMETER_LOCAL
                                 : ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    SID* s = (SID*)sid;
    s->Revision = 1;
    s->SubAuthorityCount = (u8)count;
    memcpy(s->IdentifierAuthority, authority, 6);
    for (u32 i = 0; i < count; i++)
        s->SubAuthority[i] = subs[i];
    *size = len;
    return TRUE_;
}

static bool token_has_sid(const TokenObj* t, const void* sid, bool need_enabled) {
    if (!t || !sid || !IsValidSid(sid))
        return false;
    u32 len = sid_length((const SID*)sid);
    if (len == t->user_len && memcmp(t->user, sid, len) == 0)
        return true;
    for (u32 i = 0; i < t->group_count; i++) {
        if (t->group_len[i] != len || memcmp(t->groups[i], sid, len) != 0)
            continue;
        if (need_enabled && !(t->group_attrs[i] & SE_GROUP_ENABLED))
            return false;
        return true;
    }
    return false;
}

// Resolves a token argument, falling back to the thread/process token when the
// caller passes NULL, as CheckTokenMembership and PrivilegeCheck allow.
static TokenObj* token_or_default(u32 token, TokenObj** temporary) {
    *temporary = nullptr;
    if (token)
        return token_from(token);
    if (g_thread_token)
        return g_thread_token;
    *temporary = token_new();
    return *temporary;
}

BOOL MEW4GAPI CheckTokenMembership(u32 token, const void* sid, BOOL* is_member) {
    if (!is_member) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    *is_member = FALSE_;
    if (!sid || !IsValidSid(sid)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    TokenObj* temporary = nullptr;
    TokenObj* t = token_or_default(token, &temporary);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    *is_member = token_has_sid(t, sid, true) ? TRUE_ : FALSE_;
    token_release(temporary);
    return TRUE_;
}

struct PRIVILEGE_SET {
    u32 PrivilegeCount;
    u32 Control;
    LUID_AND_ATTRIBUTES Privilege[1];
};

BOOL MEW4GAPI PrivilegeCheck(u32 token, PRIVILEGE_SET* required, BOOL* result) {
    if (!required || !result) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    *result = FALSE_;
    TokenObj* temporary = nullptr;
    TokenObj* t = token_or_default(token, &temporary);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    u32 matched = 0;
    for (u32 i = 0; i < required->PrivilegeCount; i++) {
        bool found = false;
        for (u32 j = 0; j < t->privilege_count; j++) {
            if (t->privileges[j].Luid.LowPart == required->Privilege[i].Luid.LowPart &&
                t->privileges[j].Luid.HighPart == required->Privilege[i].Luid.HighPart &&
                (t->privileges[j].Attributes & SE_PRIVILEGE_ENABLED)) {
                found = true;
                break;
            }
        }
        if (found) {
            required->Privilege[i].Attributes |= 0x80000000u; // SE_PRIVILEGE_USED_FOR_ACCESS
            matched++;
        }
    }
    bool ok = (required->Control & 1u)
                  ? (matched == required->PrivilegeCount)
                  : (matched > 0 || required->PrivilegeCount == 0);
    *result = ok ? TRUE_ : FALSE_;
    token_release(temporary);
    return TRUE_;
}

struct GENERIC_MAPPING {
    u32 GenericRead;
    u32 GenericWrite;
    u32 GenericExecute;
    u32 GenericAll;
};

void MEW4GAPI MapGenericMask(u32* access, const GENERIC_MAPPING* mapping) {
    if (!access || !mapping)
        return;
    u32 mask = *access;
    if (mask & 0x80000000u)
        mask |= mapping->GenericRead;
    if (mask & 0x40000000u)
        mask |= mapping->GenericWrite;
    if (mask & 0x20000000u)
        mask |= mapping->GenericExecute;
    if (mask & 0x10000000u)
        mask |= mapping->GenericAll;
    *access = mask & ~(0x80000000u | 0x40000000u | 0x20000000u | 0x10000000u);
}

BOOL MEW4GAPI AccessCheck(const SECURITY_DESCRIPTOR* sd, u32 client_token,
                          u32 desired_access, const GENERIC_MAPPING* mapping,
                          void* privilege_set, u32* privilege_len,
                          u32* granted_access, BOOL* access_status) {
    if (!sd || !granted_access || !access_status) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    if (mapping)
        MapGenericMask(&desired_access, mapping);
    TokenObj* temporary = nullptr;
    TokenObj* t = token_or_default(client_token, &temporary);
    if (!t) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (privilege_len) {
        if (*privilege_len < 8 || !privilege_set) {
            *privilege_len = 8;
            teb_set_last_error(122); // ERROR_INSUFFICIENT_BUFFER
            token_release(temporary);
            return FALSE_;
        }
        PRIVILEGE_SET* ps = (PRIVILEGE_SET*)privilege_set;
        ps->PrivilegeCount = 0;
        ps->Control = 0;
        *privilege_len = 8;
    }
    *granted_access = 0;
    *access_status = FALSE_;
    bool max_allowed = (desired_access & 0x02000000u) != 0; // MAXIMUM_ALLOWED
    u32 wanted = desired_access & ~0x02000000u;
    const ACL* dacl = (const ACL*)sd_field_ptr(sd, sd->Dacl);
    if (!(sd->Control & SE_DACL_PRESENT) || !dacl) {
        // A missing or NULL DACL grants everything.
        *granted_access = max_allowed ? (mapping ? mapping->GenericAll : 0x001fffffu) : wanted;
        *access_status = TRUE_;
    } else {
        u32 granted = 0;
        u32 denied_mask = 0;
        bool denied = false;
        const u8* p = (const u8*)dacl + sizeof(ACL);
        for (u16 i = 0; i < dacl->AceCount && !denied; i++) {
            const ACE_HEADER* h = (const ACE_HEADER*)p;
            if (h->AceSize < 8 || (u32)(p - (const u8*)dacl) + h->AceSize > dacl->AclSize)
                break;
            const ACCESS_ALLOWED_ACE* ace = (const ACCESS_ALLOWED_ACE*)p;
            // Deny ACEs also match deny-only groups; allow ACEs need an
            // enabled group.
            if ((h->AceType == 0 || h->AceType == 1) &&
                token_has_sid(t, (const u8*)p + 8, h->AceType == 0)) {
                if (h->AceType == 1) {
                    u32 remaining = wanted & ~granted;
                    if (remaining & ace->Mask)
                        denied = true;
                    denied_mask |= (ace->Mask & ~granted);
                } else {
                    granted |= (ace->Mask & ~denied_mask);
                }
            }
            p += h->AceSize;
        }
        if (max_allowed) {
            bool ok = !denied && (wanted & ~granted) == 0 && (granted != 0 || wanted == 0);
            *access_status = ok ? TRUE_ : FALSE_;
            *granted_access = ok ? granted : 0;
        } else {
            bool ok = !denied && (wanted & ~granted) == 0;
            *access_status = ok ? TRUE_ : FALSE_;
            *granted_access = ok ? wanted : 0;
        }
        if (!*access_status)
            teb_set_last_error(5); // ERROR_ACCESS_DENIED
    }
    token_release(temporary);
    return TRUE_;
}

BOOL MEW4GAPI GetSecurityDescriptorOwner(const SECURITY_DESCRIPTOR* sd, void** owner,
                                       i32* defaulted) {
    if (!sd)
        return FALSE_;
    if (owner)
        *owner = sd_field_ptr(sd, sd->Owner);
    if (defaulted)
        *defaulted = (sd->Control & SE_OWNER_DEFAULTED) ? 1 : 0;
    return TRUE_;
}

BOOL MEW4GAPI GetSecurityDescriptorGroup(const SECURITY_DESCRIPTOR* sd, void** group,
                                       i32* defaulted) {
    if (!sd)
        return FALSE_;
    if (group)
        *group = sd_field_ptr(sd, sd->Group);
    if (defaulted)
        *defaulted = (sd->Control & SE_GROUP_DEFAULTED) ? 1 : 0;
    return TRUE_;
}

BOOL MEW4GAPI GetSecurityDescriptorSacl(const SECURITY_DESCRIPTOR* sd, i32* present,
                                      ACL** sacl, i32* defaulted) {
    if (!sd)
        return FALSE_;
    if (present)
        *present = (sd->Control & SE_SACL_PRESENT) != 0;
    if (sacl)
        *sacl = (ACL*)sd_field_ptr(sd, sd->Sacl);
    if (defaulted)
        *defaulted = (sd->Control & SE_SACL_DEFAULTED) ? 1 : 0;
    return TRUE_;
}

BOOL MEW4GAPI SetSecurityDescriptorOwner(SECURITY_DESCRIPTOR* sd, void* owner, BOOL defaulted) {
    if (!sd)
        return FALSE_;
    if (sd->Control & SE_SELF_RELATIVE) {
        teb_set_last_error(1338); // ERROR_INVALID_SECURITY_DESCR
        return FALSE_;
    }
    if (defaulted)
        sd->Control |= SE_OWNER_DEFAULTED;
    else
        sd->Control &= ~SE_OWNER_DEFAULTED;
    sd->Owner = owner;
    return TRUE_;
}

BOOL MEW4GAPI SetSecurityDescriptorGroup(SECURITY_DESCRIPTOR* sd, void* group, BOOL defaulted) {
    if (!sd)
        return FALSE_;
    if (sd->Control & SE_SELF_RELATIVE) {
        teb_set_last_error(1338); // ERROR_INVALID_SECURITY_DESCR
        return FALSE_;
    }
    if (defaulted)
        sd->Control |= SE_GROUP_DEFAULTED;
    else
        sd->Control &= ~SE_GROUP_DEFAULTED;
    sd->Group = group;
    return TRUE_;
}

BOOL MEW4GAPI SetSecurityDescriptorSacl(SECURITY_DESCRIPTOR* sd, BOOL present, ACL* sacl,
                                      BOOL defaulted) {
    if (!sd)
        return FALSE_;
    if (sd->Control & SE_SELF_RELATIVE) {
        teb_set_last_error(1338); // ERROR_INVALID_SECURITY_DESCR
        return FALSE_;
    }
    if (present) {
        sd->Control |= SE_SACL_PRESENT;
        if (defaulted)
            sd->Control |= SE_SACL_DEFAULTED;
        else
            sd->Control &= ~SE_SACL_DEFAULTED;
        sd->Sacl = sacl;
    } else {
        sd->Control &= ~(SE_SACL_PRESENT | SE_SACL_DEFAULTED);
        sd->Sacl = nullptr;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetSecurityDescriptorControl(const SECURITY_DESCRIPTOR* sd, u16* control,
                                         u32* revision) {
    if (!sd)
        return FALSE_;
    if (control)
        *control = sd->Control;
    if (revision)
        *revision = sd->Revision;
    return TRUE_;
}

static const void* sd_relative_component(const SECURITY_DESCRIPTOR* sd, const void* field,
                                         u32* len) {
    *len = 0;
    if (!field)
        return nullptr;
    if (sd->Control & SE_SELF_RELATIVE)
        return (const u8*)sd + (u32)(uptr)field;
    return field;
}

static u32 sd_component_length(const SECURITY_DESCRIPTOR* sd, const void* field,
                               bool is_sid) {
    u32 ignored;
    const void* ptr = sd_relative_component(sd, field, &ignored);
    if (!ptr)
        return 0;
    return is_sid ? sid_length((const SID*)ptr) : ((const ACL*)ptr)->AclSize;
}

static u32 sd_total_size(const SECURITY_DESCRIPTOR* sd) {
    u32 total = (u32)sizeof(SECURITY_DESCRIPTOR);
    total += (sd_component_length(sd, sd->Owner, true) + 3) & ~3u;
    total += (sd_component_length(sd, sd->Group, true) + 3) & ~3u;
    total += (sd_component_length(sd, sd->Sacl, false) + 3) & ~3u;
    total += (sd_component_length(sd, sd->Dacl, false) + 3) & ~3u;
    return (total + 3) & ~3u;
}

u32 MEW4GAPI GetSecurityDescriptorLength(const SECURITY_DESCRIPTOR* sd) {
    if (!sd)
        return 0;
    return sd_total_size(sd);
}

BOOL MEW4GAPI IsValidSecurityDescriptor(const SECURITY_DESCRIPTOR* sd) {
    return sd && sd->Revision == 1 ? TRUE_ : FALSE_;
}

static u32 align4(u32 value) {
    return (value + 3) & ~3u;
}

BOOL MEW4GAPI MakeSelfRelativeSD(const SECURITY_DESCRIPTOR* absolute,
                               SECURITY_DESCRIPTOR* relative, u32* size) {
    if (!absolute || !size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    if (absolute->Control & SE_SELF_RELATIVE) {
        u32 need = sd_total_size(absolute);
        if (!relative || *size < need) {
            *size = need;
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
            return FALSE_;
        }
        memcpy(relative, absolute, need);
        *size = need;
        return TRUE_;
    }
    u32 owner_len = sd_component_length(absolute, absolute->Owner, true);
    u32 group_len = sd_component_length(absolute, absolute->Group, true);
    u32 sacl_len = sd_component_length(absolute, absolute->Sacl, false);
    u32 dacl_len = sd_component_length(absolute, absolute->Dacl, false);
    u32 need = (u32)sizeof(SECURITY_DESCRIPTOR) + align4(owner_len) + align4(group_len) +
               align4(sacl_len) + align4(dacl_len);
    if (!relative || *size < need) {
        *size = need;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    memset(relative, 0, need);
    relative->Revision = absolute->Revision;
    relative->Sbz1 = absolute->Sbz1;
    relative->Control = (absolute->Control & ~SE_SELF_RELATIVE) | SE_SELF_RELATIVE;
    u8* p = (u8*)relative + sizeof(SECURITY_DESCRIPTOR);
    if (owner_len) {
        u32 off = (u32)(p - (u8*)relative);
        relative->Owner = (void*)(uptr)off;
        memcpy(p, absolute->Owner, owner_len);
        p += align4(owner_len);
    }
    if (group_len) {
        u32 off = (u32)(p - (u8*)relative);
        relative->Group = (void*)(uptr)off;
        memcpy(p, absolute->Group, group_len);
        p += align4(group_len);
    }
    if (sacl_len) {
        u32 off = (u32)(p - (u8*)relative);
        relative->Sacl = (void*)(uptr)off;
        memcpy(p, absolute->Sacl, sacl_len);
        p += align4(sacl_len);
    }
    if (dacl_len) {
        u32 off = (u32)(p - (u8*)relative);
        relative->Dacl = (void*)(uptr)off;
        memcpy(p, absolute->Dacl, dacl_len);
    }
    *size = need;
    return TRUE_;
}

BOOL MEW4GAPI MakeAbsoluteSD(const SECURITY_DESCRIPTOR* relative,
                            SECURITY_DESCRIPTOR* absolute, u32* absolute_size,
                            ACL* dacl, u32* dacl_size, ACL* sacl, u32* sacl_size,
                            void* owner, u32* owner_size, void* group, u32* group_size) {
    if (!relative || !absolute_size) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    if (!(relative->Control & SE_SELF_RELATIVE)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    u32 owner_len = sd_component_length(relative, relative->Owner, true);
    u32 group_len = sd_component_length(relative, relative->Group, true);
    u32 sacl_len = sd_component_length(relative, relative->Sacl, false);
    u32 dacl_len = sd_component_length(relative, relative->Dacl, false);
    bool fits = true;
    // An absent component needs no destination buffer at all; only a component
    // that is present in the self-relative descriptor requires one.
    if (owner_size) {
        if (owner_len && (!owner || *owner_size < owner_len)) {
            *owner_size = owner_len;
            fits = false;
        } else if (!owner_len) {
            *owner_size = 0;
        }
    }
    if (group_size) {
        if (group_len && (!group || *group_size < group_len)) {
            *group_size = group_len;
            fits = false;
        } else if (!group_len) {
            *group_size = 0;
        }
    }
    if (sacl_size) {
        if (sacl_len && (!sacl || *sacl_size < sacl_len)) {
            *sacl_size = sacl_len;
            fits = false;
        } else if (!sacl_len) {
            *sacl_size = 0;
        }
    }
    if (dacl_size) {
        if (dacl_len && (!dacl || *dacl_size < dacl_len)) {
            *dacl_size = dacl_len;
            fits = false;
        } else if (!dacl_len) {
            *dacl_size = 0;
        }
    }
    u32 need = (u32)sizeof(SECURITY_DESCRIPTOR);
    if (!absolute || *absolute_size < need) {
        *absolute_size = need;
        fits = false;
    }
    if (!fits) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    memset(absolute, 0, sizeof(SECURITY_DESCRIPTOR));
    absolute->Revision = relative->Revision;
    absolute->Sbz1 = relative->Sbz1;
    absolute->Control = relative->Control & ~SE_SELF_RELATIVE;
    unsigned ignored;
    const void* src;
    if (owner_len && owner) {
        src = sd_relative_component(relative, relative->Owner, &ignored);
        memcpy(owner, src, owner_len);
        absolute->Owner = owner;
    }
    if (group_len && group) {
        src = sd_relative_component(relative, relative->Group, &ignored);
        memcpy(group, src, group_len);
        absolute->Group = group;
    }
    if (sacl_len && sacl) {
        src = sd_relative_component(relative, relative->Sacl, &ignored);
        memcpy(sacl, src, sacl_len);
        absolute->Sacl = sacl;
    }
    if (dacl_len && dacl) {
        src = sd_relative_component(relative, relative->Dacl, &ignored);
        memcpy(dacl, src, dacl_len);
        absolute->Dacl = dacl;
    }
    *absolute_size = need;
    return TRUE_;
}

static bool copy_full_access_sd(u32 info, void* out, u32 len, u32* needed) {
    u32 absolute_size = 0;
    SECURITY_DESCRIPTOR* absolute =
        alloc_absolute_sd(info, nullptr, nullptr, nullptr, nullptr, &absolute_size);
    if (!absolute) {
        teb_set_last_error(8 /* ERROR_NOT_ENOUGH_MEMORY */);
        return false;
    }
    u32 need = sd_total_size(absolute);
    if (needed)
        *needed = need;
    if (!out || len < need) {
        free(absolute);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return false;
    }
    u32 size = need;
    BOOL ok = MakeSelfRelativeSD(absolute, (SECURITY_DESCRIPTOR*)out, &size);
    free(absolute);
    return ok != FALSE_;
}

BOOL MEW4GAPI GetFileSecurityA(const char* path, u32 info, void* sd, u32 length,
                              u32* needed) {
    if (!path || !*path || !needed) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    return copy_full_access_sd(info, sd, length, needed) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI GetFileSecurityW(const u16* path, u32 info, void* sd, u32 length,
                              u32* needed) {
    if (!path || !*path || !needed) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    return copy_full_access_sd(info, sd, length, needed) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI SetFileSecurityA(const char* path, u32 info, const SECURITY_DESCRIPTOR* sd) {
    (void)info;
    if (!path || !*path || !sd) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI SetFileSecurityW(const u16* path, u32 info, const SECURITY_DESCRIPTOR* sd) {
    (void)info;
    if (!path || !*path || !sd) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    return TRUE_;
}

static bool valid_kernel_handle(u32 handle) {
    // -1 is both INVALID_HANDLE_VALUE and the GetCurrentProcess() pseudo handle
    // in this runtime, so it is accepted as a valid object handle here.
    if (handle == kInvalidHandleValue || handle == kCurrentProcessHandle ||
        handle == kCurrentThreadHandle)
        return true;
    return handle != 0 && handle_get_any(handle, nullptr) != nullptr;
}

BOOL MEW4GAPI GetKernelObjectSecurity(u32 handle, u32 info, void* sd, u32 length,
                                     u32* needed) {
    if (!needed || !valid_kernel_handle(handle)) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    return copy_full_access_sd(info, sd, length, needed) ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI SetKernelObjectSecurity(u32 handle, u32 info,
                                     const SECURITY_DESCRIPTOR* sd) {
    (void)info;
    if (!valid_kernel_handle(handle) || !sd) {
        teb_set_last_error(sd ? ERROR_INVALID_HANDLE : ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI GetPrivateObjectSecurity(const void* object_descriptor, u32 info, void* result,
                                      u32 length, u32* needed) {
    (void)info;
    if (!object_descriptor || !needed) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    const SECURITY_DESCRIPTOR* sd = (const SECURITY_DESCRIPTOR*)object_descriptor;
    u32 need = sd_total_size(sd);
    *needed = need;
    if (!result || length < need) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_LOCAL);
        return FALSE_;
    }
    if (sd->Control & SE_SELF_RELATIVE) {
        memcpy(result, sd, need);
        return TRUE_;
    }
    u32 size = length;
    return MakeSelfRelativeSD(sd, (SECURITY_DESCRIPTOR*)result, &size);
}

BOOL MEW4GAPI SetPrivateObjectSecurity(u32 info, const SECURITY_DESCRIPTOR* modification,
                                      void** object_descriptor, void* mapping, u32 token) {
    (void)info; (void)mapping; (void)token;
    if (!modification || !object_descriptor) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return FALSE_;
    }
    // Ownership/ACLs are not enforced, so the modification is accepted as-is.
    return TRUE_;
}

struct TRUSTEE_A {
    void* pMultipleTrustee;
    u32 MultipleTrusteeOperation;
    u32 TrusteeForm;
    u32 TrusteeType;
    i8* ptstrName;
};

struct EXPLICIT_ACCESS_A {
    u32 grfAccessPermissions;
    u32 grfAccessMode;
    u32 grfInheritance;
    TRUSTEE_A Trustee;
};

struct EXPLICIT_ACCESS_W {
    u32 grfAccessPermissions;
    u32 grfAccessMode;
    u32 grfInheritance;
    TRUSTEE_W Trustee;
};

static u32 acl_add_entry(u32 count, const void* entries, bool wide, ACL* acl,
                         u32 initial_used) {
    u32 pos = initial_used;
    u32 acl_size = acl ? acl->AclSize : 0;
    for (u32 i = 0; i < count; i++) {
        u32 mode, mask, inheritance, form;
        const void* name;
        if (wide) {
            const EXPLICIT_ACCESS_W* e = &((const EXPLICIT_ACCESS_W*)entries)[i];
            mode = e->grfAccessMode;
            mask = e->grfAccessPermissions;
            inheritance = e->grfInheritance;
            form = e->Trustee.TrusteeForm;
            name = e->Trustee.ptstrName;
        } else {
            const EXPLICIT_ACCESS_A* e = &((const EXPLICIT_ACCESS_A*)entries)[i];
            mode = e->grfAccessMode;
            mask = e->grfAccessPermissions;
            inheritance = e->grfInheritance;
            form = e->Trustee.TrusteeForm;
            name = e->Trustee.ptstrName;
        }
        if (mode == 0 || mode == 4) // NOT_USED_ACCESS / REVOKE_ACCESS
            continue;
        u8 scratch[68];
        const SID* sid = nullptr;
        if (form == 0) { // TRUSTEE_IS_SID
            sid = (const SID*)name;
        } else if (form == 1) { // TRUSTEE_IS_NAME
            u32 sl = sizeof(scratch);
            char domain[64];
            u32 dl = sizeof(domain);
            i32 use = 0;
            BOOL ok;
            if (wide) {
                char aname[128];
                utf16_to_utf8((const u16*)name, -1, aname, sizeof(aname));
                ok = LookupAccountNameA(nullptr, aname, scratch, &sl, domain, &dl, &use);
            } else {
                ok = LookupAccountNameA(nullptr, (const char*)name, scratch, &sl, domain, &dl, &use);
            }
            if (!ok)
                return ERROR_INVALID_PARAMETER_LOCAL;
            sid = (const SID*)scratch;
        } else {
            return ERROR_INVALID_PARAMETER_LOCAL;
        }
        if (!sid || !IsValidSid(sid))
            return ERROR_INVALID_PARAMETER_LOCAL;
        u32 sid_len = sid_length(sid);
        u32 ace_size = 8 + sid_len;
        if (pos + ace_size > acl_size)
            return ERROR_INSUFFICIENT_BUFFER_LOCAL;
        u8* p = (u8*)acl + pos;
        ACE_HEADER* h = (ACE_HEADER*)p;
        switch (mode) {
        case 1: case 2: h->AceType = 0; break; // GRANT_ACCESS / SET_ACCESS -> ACCESS_ALLOWED_ACE_TYPE
        case 3: h->AceType = 1; break;         // DENY_ACCESS -> ACCESS_DENIED_ACE_TYPE
        case 5: h->AceType = 2; inheritance |= 0x40; break; // SET_AUDIT_SUCCESS -> SYSTEM_AUDIT_ACE_TYPE
        case 6: h->AceType = 2; inheritance |= 0x80; break; // SET_AUDIT_FAILURE -> SYSTEM_AUDIT_ACE_TYPE
        default: return ERROR_INVALID_PARAMETER_LOCAL;
        }
        h->AceFlags = (u8)inheritance;
        h->AceSize = (u16)ace_size;
        *(u32*)(p + 4) = mask;
        memcpy(p + 8, sid, sid_len);
        acl->AceCount++;
        pos += ace_size;
    }
    return 0;
}

// SET_ACCESS and REVOKE_ACCESS replace the trustee's existing ACEs. Resolve
// the entry's trustee on demand so name-form trustees work too.
static bool explicit_entry_matches_sid(u32 i, const void* entries, bool wide,
                                       const SID* sid) {
    u32 mode, form;
    const void* name;
    if (wide) {
        const EXPLICIT_ACCESS_W* e = &((const EXPLICIT_ACCESS_W*)entries)[i];
        mode = e->grfAccessMode;
        form = e->Trustee.TrusteeForm;
        name = e->Trustee.ptstrName;
    } else {
        const EXPLICIT_ACCESS_A* e = &((const EXPLICIT_ACCESS_A*)entries)[i];
        mode = e->grfAccessMode;
        form = e->Trustee.TrusteeForm;
        name = e->Trustee.ptstrName;
    }
    if (mode != 2 && mode != 4) // SET_ACCESS / REVOKE_ACCESS
        return false;
    u8 scratch[68];
    const SID* target = nullptr;
    if (form == 0) {
        target = (const SID*)name;
    } else if (form == 1) {
        u32 sl = sizeof(scratch);
        char domain[64];
        u32 dl = sizeof(domain);
        i32 use = 0;
        char aname[128];
        if (wide) {
            utf16_to_utf8((const u16*)name, -1, aname, sizeof(aname));
            if (!LookupAccountNameA(nullptr, aname, scratch, &sl, domain, &dl, &use))
                return false;
        } else if (!LookupAccountNameA(nullptr, (const char*)name, scratch, &sl, domain, &dl,
                                       &use)) {
            return false;
        }
        target = (const SID*)scratch;
    } else {
        return false;
    }
    if (!target || !IsValidSid(target))
        return false;
    return EqualSid(sid, target) != 0;
}

static u32 set_entries_in_acl(u32 count, const void* entries, const ACL* old_acl,
                              ACL** new_acl, bool wide) {
    if (!new_acl || (count && !entries)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER_LOCAL);
        return ERROR_INVALID_PARAMETER_LOCAL;
    }
    *new_acl = nullptr;
    u32 old_used = old_acl ? acl_used_bytes(old_acl) : 0;
    // Dry run to measure the new ACEs.
    u32 total = (u32)sizeof(ACL) + (old_used > sizeof(ACL) ? old_used - sizeof(ACL) : 0);
    for (u32 i = 0; i < count; i++) {
        u32 mode, form;
        const void* name;
        if (wide) {
            const EXPLICIT_ACCESS_W* e = &((const EXPLICIT_ACCESS_W*)entries)[i];
            mode = e->grfAccessMode;
            form = e->Trustee.TrusteeForm;
            name = e->Trustee.ptstrName;
        } else {
            const EXPLICIT_ACCESS_A* e = &((const EXPLICIT_ACCESS_A*)entries)[i];
            mode = e->grfAccessMode;
            form = e->Trustee.TrusteeForm;
            name = e->Trustee.ptstrName;
        }
        if (mode == 0 || mode == 4)
            continue;
        u8 scratch[68];
        const SID* sid = nullptr;
        if (form == 0) {
            sid = (const SID*)name;
        } else if (form == 1) {
            u32 sl = sizeof(scratch);
            char domain[64];
            u32 dl = sizeof(domain);
            i32 use = 0;
            if (wide) {
                char aname[128];
                utf16_to_utf8((const u16*)name, -1, aname, sizeof(aname));
                if (!LookupAccountNameA(nullptr, aname, scratch, &sl, domain, &dl, &use))
                    return ERROR_INVALID_PARAMETER_LOCAL;
            } else if (!LookupAccountNameA(nullptr, (const char*)name, scratch, &sl, domain, &dl,
                                           &use)) {
                return ERROR_INVALID_PARAMETER_LOCAL;
            }
            sid = (const SID*)scratch;
        } else {
            return ERROR_INVALID_PARAMETER_LOCAL;
        }
        if (!sid || !IsValidSid(sid))
            return ERROR_INVALID_PARAMETER_LOCAL;
        total += 8 + sid_length(sid);
    }
    ACL* acl = (ACL*)calloc(1, total);
    if (!acl) {
        teb_set_last_error(8);
        return 8;
    }
    InitializeAcl(acl, total, 2);
    u32 used = sizeof(ACL);
    if (old_used > sizeof(ACL)) {
        u32 off = (u32)sizeof(ACL);
        while (off + sizeof(ACE_HEADER) <= old_used) {
            const ACE_HEADER* h = (const ACE_HEADER*)((const u8*)old_acl + off);
            if (h->AceSize < sizeof(ACE_HEADER) || off + h->AceSize > old_used)
                break;
            bool remove = false;
            if ((h->AceType == 0 || h->AceType == 1) && h->AceSize >= 8 + 8) {
                const SID* ace_sid = (const SID*)((const u8*)h + 8);
                if (sid_length(ace_sid) <= (u32)h->AceSize - 8) {
                    for (u32 i = 0; i < count && !remove; i++)
                        remove = explicit_entry_matches_sid(i, entries, wide, ace_sid);
                }
            }
            if (!remove) {
                memcpy((u8*)acl + used, h, h->AceSize);
                used += h->AceSize;
                acl->AceCount++;
            }
            off += h->AceSize;
        }
    }
    u32 err = acl_add_entry(count, entries, wide, acl, used);
    if (err) {
        free(acl);
        teb_set_last_error(err);
        return err;
    }
    *new_acl = acl;
    return 0;
}

u32 MEW4GAPI SetEntriesInAclA(u32 count, const void* entries, const ACL* old_acl,
                            ACL** new_acl) {
    return set_entries_in_acl(count, entries, old_acl, new_acl, false);
}

u32 MEW4GAPI SetEntriesInAclW(u32 count, const void* entries, const ACL* old_acl,
                            ACL** new_acl) {
    return set_entries_in_acl(count, entries, old_acl, new_acl, true);
}

BOOL MEW4GAPI AddAce(ACL* acl, u32 revision, u32 index, const void* ace, u32 size) {
    (void)revision;
    if (!acl || !ace || size < sizeof(ACE_HEADER))
        return FALSE_;
    u32 used = acl_used_bytes(acl);
    if (used + size > acl->AclSize)
        return FALSE_;
    u32 insert_off = used;
    if (index < acl->AceCount) {
        u32 off = (u32)sizeof(ACL);
        for (u32 i = 0; i < index; i++) {
            const ACE_HEADER* h = (const ACE_HEADER*)((const u8*)acl + off);
            if (h->AceSize < sizeof(ACE_HEADER) || off + h->AceSize > used)
                return FALSE_;
            off += h->AceSize;
        }
        insert_off = off;
        memmove((u8*)acl + insert_off + size, (u8*)acl + insert_off, used - insert_off);
    }
    // Count how many ACEs are in the contiguous pAceList buffer.
    u32 added_count = 0;
    u32 scan = 0;
    while (scan < size) {
        if (size - scan < sizeof(ACE_HEADER))
            return FALSE_;
        const ACE_HEADER* h = (const ACE_HEADER*)((const u8*)ace + scan);
        if (h->AceSize < sizeof(ACE_HEADER) || scan + h->AceSize > size)
            return FALSE_;
        scan += h->AceSize;
        added_count++;
    }
    if (!added_count)
        return FALSE_;
    memcpy((u8*)acl + insert_off, ace, size);
    acl->AceCount = (u16)(acl->AceCount + added_count);
    return TRUE_;
}

BOOL MEW4GAPI AddAccessAllowedAce(ACL* acl, u32 revision, u32 mask, void* sid) {
    if (!acl || !sid)
        return FALSE_;
    u32 sid_len = sid_length((const SID*)sid);
    u8 ace[4 + 4 + 68];
    u32 total = 4 + 4 + sid_len;
    if (total > sizeof(ace))
        return FALSE_;
    ACCESS_ALLOWED_ACE* a = (ACCESS_ALLOWED_ACE*)ace;
    a->Header.AceType = 0; // ACCESS_ALLOWED_ACE_TYPE
    a->Header.AceFlags = 0;
    a->Header.AceSize = (u16)total;
    a->Mask = mask;
    memcpy(ace + 8, sid, sid_len);
    return AddAce(acl, revision, 0xffffffffu, ace, total);
}

BOOL MEW4GAPI AddAccessDeniedAce(ACL* acl, u32 revision, u32 mask, void* sid) {
    if (!acl || !sid)
        return FALSE_;
    u32 sid_len = sid_length((const SID*)sid);
    u8 ace[4 + 4 + 68];
    u32 total = 4 + 4 + sid_len;
    if (total > sizeof(ace))
        return FALSE_;
    ACCESS_ALLOWED_ACE* a = (ACCESS_ALLOWED_ACE*)ace;
    a->Header.AceType = 1; // ACCESS_DENIED_ACE_TYPE
    a->Header.AceFlags = 0;
    a->Header.AceSize = (u16)total;
    a->Mask = mask;
    memcpy(ace + 8, sid, sid_len);
    return AddAce(acl, revision, 0xffffffffu, ace, total);
}

BOOL MEW4GAPI GetAce(const ACL* acl, u32 index, void** ace) {
    if (!acl || !ace || acl->AclSize < sizeof(ACL))
        return FALSE_;
    const u8* p = (const u8*)acl + sizeof(ACL);
    const u8* end = (const u8*)acl + acl->AclSize;
    for (u32 i = 0; i < acl->AceCount; i++) {
        if (p > end || (usize)(end - p) < sizeof(ACE_HEADER))
            return FALSE_;
        const ACE_HEADER* h = (const ACE_HEADER*)p;
        if (h->AceSize < sizeof(ACE_HEADER) || (usize)(end - p) < h->AceSize)
            return FALSE_;
        if (i == index) {
            *ace = (void*)p;
            return TRUE_;
        }
        p += h->AceSize;
    }
    return FALSE_;
}

BOOL MEW4GAPI GetAclInformation(const ACL* acl, void* info, u32 len, u32 cls) {
    if (!acl || !info)
        return FALSE_;
    if (cls == 2) { // AclSizeInformation
        if (len < sizeof(ACL_SIZE_INFORMATION))
            return FALSE_;
        ACL_SIZE_INFORMATION* si = (ACL_SIZE_INFORMATION*)info;
        si->AceCount = acl->AceCount;
        si->AclBytesInUse = acl_used_bytes(acl);
        si->AclBytesFree = acl->AclSize > si->AclBytesInUse ? acl->AclSize - si->AclBytesInUse : 0;
        return TRUE_;
    }
    if (cls == 1) { // AclRevisionInformation
        if (len < sizeof(ACL_REVISION_INFORMATION))
            return FALSE_;
        ((ACL_REVISION_INFORMATION*)info)->AclRevision = acl->AclRevision;
        return TRUE_;
    }
    return FALSE_;
}

void MEW4GAPI BuildTrusteeWithSidW(TRUSTEE_W* trustee, void* sid) {
    if (!trustee)
        return;
    trustee->pMultipleTrustee = nullptr;
    trustee->MultipleTrusteeOperation = 0;
    trustee->TrusteeForm = 0; // TRUSTEE_IS_SID
    trustee->TrusteeType = 0; // TRUSTEE_IS_UNKNOWN
    trustee->ptstrName = (u16*)sid;
}

u32 MEW4GAPI GetEffectiveRightsFromAclW(const ACL* acl, TRUSTEE_W* trustee, u32* rights) {
    (void)acl;
    (void)trustee;
    if (rights)
        *rights = 0;
    return 0;
}

BOOL MEW4GAPI SetSecurityDescriptorControl(SECURITY_DESCRIPTOR* sd, u16 mask, u16 bits) {
    if (!sd)
        return FALSE_;
    sd->Control = (u16)((sd->Control & ~mask) | (bits & mask));
    return TRUE_;
}

} // extern "C"

bool token_duplicate_handle(u32 source, u32* out) {
    TokenObj* src = token_from(source);
    if (!src || !out)
        return false;
    u32 h = token_copy_handle(src);
    if (!h)
        return false;
    *out = h;
    return true;
}

static const ModuleExport g_security_exports[] = {
    {"OpenProcessToken", 0, (void*)(uptr)&OpenProcessToken, nullptr},
    {"OpenThreadToken", 0, (void*)(uptr)&OpenThreadToken, nullptr},
    {"DuplicateToken", 0, (void*)(uptr)&DuplicateToken, nullptr},
    {"DuplicateTokenEx", 0, (void*)(uptr)&DuplicateTokenEx, nullptr},
    {"SetThreadToken", 0, (void*)(uptr)&SetThreadToken, nullptr},
    {"ImpersonateLoggedOnUser", 0, (void*)(uptr)&ImpersonateLoggedOnUser, nullptr},
    {"ImpersonateSelf", 0, (void*)(uptr)&ImpersonateSelf, nullptr},
    {"RevertToSelf", 0, (void*)(uptr)&RevertToSelf, nullptr},
    {"GetTokenInformation", 0, (void*)(uptr)&GetTokenInformation, nullptr},
    {"AdjustTokenPrivileges", 0, (void*)(uptr)&AdjustTokenPrivileges, nullptr},
    {"LookupPrivilegeValueA", 0, (void*)(uptr)&LookupPrivilegeValueA, nullptr},
    {"LookupPrivilegeValueW", 0, (void*)(uptr)&LookupPrivilegeValueW, nullptr},
    {"LookupAccountNameA", 0, (void*)(uptr)&LookupAccountNameA, nullptr},
    {"LookupAccountNameW", 0, (void*)(uptr)&LookupAccountNameW, nullptr},
    {"LookupAccountSidA", 0, (void*)(uptr)&LookupAccountSidA, nullptr},
    {"LookupAccountSidW", 0, (void*)(uptr)&LookupAccountSidW, nullptr},
    {"AllocateAndInitializeSid", 0, (void*)(uptr)&AllocateAndInitializeSid, nullptr},
    {"FreeSid", 0, (void*)(uptr)&FreeSid, nullptr},
    {"IsValidSid", 0, (void*)(uptr)&IsValidSid, nullptr},
    {"GetLengthSid", 0, (void*)(uptr)&GetLengthSid, nullptr},
    {"GetSidLengthRequired", 0, (void*)(uptr)&GetSidLengthRequired, nullptr},
    {"EqualSid", 0, (void*)(uptr)&EqualSid, nullptr},
    {"CopySid", 0, (void*)(uptr)&CopySid, nullptr},
    {"GetSidIdentifierAuthority", 0, (void*)(uptr)&GetSidIdentifierAuthority, nullptr},
    {"GetSidSubAuthority", 0, (void*)(uptr)&GetSidSubAuthority, nullptr},
    {"GetSidSubAuthorityCount", 0, (void*)(uptr)&GetSidSubAuthorityCount, nullptr},
    {"ConvertSidToStringSidA", 0, (void*)(uptr)&ConvertSidToStringSidA, nullptr},
    {"ConvertSidToStringSidW", 0, (void*)(uptr)&ConvertSidToStringSidW, nullptr},
    {"InitializeSecurityDescriptor", 0, (void*)(uptr)&InitializeSecurityDescriptor, nullptr},
    {"SetSecurityDescriptorDacl", 0, (void*)(uptr)&SetSecurityDescriptorDacl, nullptr},
    {"GetSecurityDescriptorDacl", 0, (void*)(uptr)&GetSecurityDescriptorDacl, nullptr},
    {"InitializeAcl", 0, (void*)(uptr)&InitializeAcl, nullptr},
    {"SetSecurityInfo", 0, (void*)(uptr)&SetSecurityInfo, nullptr},
    {"GetNamedSecurityInfoA", 0, (void*)(uptr)&GetNamedSecurityInfoA, nullptr},
    {"GetNamedSecurityInfoW", 0, (void*)(uptr)&GetNamedSecurityInfoW, nullptr},
    {"SetNamedSecurityInfoW", 0, (void*)(uptr)&SetNamedSecurityInfoW, nullptr},
    {"SetNamedSecurityInfoA", 0, (void*)(uptr)&SetNamedSecurityInfoA, nullptr},
    {"GetSecurityInfo", 0, (void*)(uptr)&GetSecurityInfo, nullptr},
    {"SetTokenInformation", 0, (void*)(uptr)&SetTokenInformation, nullptr},
    {"CreateRestrictedToken", 0, (void*)(uptr)&CreateRestrictedToken, nullptr},
    {"LookupPrivilegeNameA", 0, (void*)(uptr)&LookupPrivilegeNameA, nullptr},
    {"LookupPrivilegeNameW", 0, (void*)(uptr)&LookupPrivilegeNameW, nullptr},
    {"LookupPrivilegeDisplayNameA", 0, (void*)(uptr)&LookupPrivilegeDisplayNameA, nullptr},
    {"LookupPrivilegeDisplayNameW", 0, (void*)(uptr)&LookupPrivilegeDisplayNameW, nullptr},
    {"PrivilegeCheck", 0, (void*)(uptr)&PrivilegeCheck, nullptr},
    {"MapGenericMask", 0, (void*)(uptr)&MapGenericMask, nullptr},
    {"AccessCheck", 0, (void*)(uptr)&AccessCheck, nullptr},
    {"GetFileSecurityA", 0, (void*)(uptr)&GetFileSecurityA, nullptr},
    {"GetFileSecurityW", 0, (void*)(uptr)&GetFileSecurityW, nullptr},
    {"SetFileSecurityA", 0, (void*)(uptr)&SetFileSecurityA, nullptr},
    {"SetFileSecurityW", 0, (void*)(uptr)&SetFileSecurityW, nullptr},
    {"GetKernelObjectSecurity", 0, (void*)(uptr)&GetKernelObjectSecurity, nullptr},
    {"SetKernelObjectSecurity", 0, (void*)(uptr)&SetKernelObjectSecurity, nullptr},
    {"GetPrivateObjectSecurity", 0, (void*)(uptr)&GetPrivateObjectSecurity, nullptr},
    {"SetPrivateObjectSecurity", 0, (void*)(uptr)&SetPrivateObjectSecurity, nullptr},
    {"SetEntriesInAclA", 0, (void*)(uptr)&SetEntriesInAclA, nullptr},
    {"SetEntriesInAclW", 0, (void*)(uptr)&SetEntriesInAclW, nullptr},
    {"MakeAbsoluteSD", 0, (void*)(uptr)&MakeAbsoluteSD, nullptr},
    {"SetSecurityDescriptorControl", 0, (void*)(uptr)&SetSecurityDescriptorControl, nullptr},
};

void security_init(void) {
    Module* m = module_find("advapi32.dll");
    if (!m)
        return;
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_security_exports); i++)
        installed += module_add_export(m, g_security_exports[i].name,
                                       g_security_exports[i].fn) ? 1 : 0;
    struct { const char* name; void* fn; } extra[] = {
        {"ConvertStringSidToSidA", (void*)(uptr)&ConvertStringSidToSidA},
        {"ConvertStringSidToSidW", (void*)(uptr)&ConvertStringSidToSidW},
        {"CreateWellKnownSid", (void*)(uptr)&CreateWellKnownSid},
        {"CheckTokenMembership", (void*)(uptr)&CheckTokenMembership},
        {"GetSecurityDescriptorDacl", (void*)(uptr)&GetSecurityDescriptorDacl},
        {"GetSecurityDescriptorOwner", (void*)(uptr)&GetSecurityDescriptorOwner},
        {"GetSecurityDescriptorGroup", (void*)(uptr)&GetSecurityDescriptorGroup},
        {"GetSecurityDescriptorSacl", (void*)(uptr)&GetSecurityDescriptorSacl},
        {"SetSecurityDescriptorOwner", (void*)(uptr)&SetSecurityDescriptorOwner},
        {"SetSecurityDescriptorGroup", (void*)(uptr)&SetSecurityDescriptorGroup},
        {"SetSecurityDescriptorSacl", (void*)(uptr)&SetSecurityDescriptorSacl},
        {"GetSecurityDescriptorControl", (void*)(uptr)&GetSecurityDescriptorControl},
        {"GetSecurityDescriptorLength", (void*)(uptr)&GetSecurityDescriptorLength},
        {"IsValidSecurityDescriptor", (void*)(uptr)&IsValidSecurityDescriptor},
        {"AddAce", (void*)(uptr)&AddAce},
        {"AddAccessAllowedAce", (void*)(uptr)&AddAccessAllowedAce},
        {"AddAccessDeniedAce", (void*)(uptr)&AddAccessDeniedAce},
        {"GetAce", (void*)(uptr)&GetAce},
        {"GetAclInformation", (void*)(uptr)&GetAclInformation},
        {"BuildTrusteeWithSidW", (void*)(uptr)&BuildTrusteeWithSidW},
        {"GetEffectiveRightsFromAclW", (void*)(uptr)&GetEffectiveRightsFromAclW},
        {"MakeSelfRelativeSD", (void*)(uptr)&MakeSelfRelativeSD},
    };
    for (u32 i = 0; i < ARRAY_SIZE(extra); i++)
        installed += module_add_export(m, extra[i].name, extra[i].fn) ? 1 : 0;
    LOG_DEBUG("advapi32: installed %u security exports", installed);
}
