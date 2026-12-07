#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    PSID admins = 0;
    if (!ConvertStringSidToSidA("S-1-5-32-544", &admins) || !IsValidSid(admins) ||
        GetLengthSid(admins) != 16 || *GetSidSubAuthority(admins, 0) != 32 ||
        *GetSidSubAuthority(admins, 1) != 544) {
        out("security2 parse sid failed\n"); ExitProcess(1);
    }
    BYTE wk[SECURITY_MAX_SID_SIZE];
    DWORD wklen = sizeof(wk);
    if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, 0, wk, &wklen) ||
        wklen != 16 || !EqualSid(wk, admins)) {
        out("security2 well known failed\n"); ExitProcess(2);
    }
    PSID world = 0;
    DWORD worldlen = sizeof(wk);
    if (!ConvertStringSidToSidA("S-1-1-0", &world) ||
        !CreateWellKnownSid(WinWorldSid, 0, wk, &worldlen) || !EqualSid(wk, world)) {
        out("security2 world failed\n"); ExitProcess(3);
    }
    BOOL member = TRUE;
    if (!CheckTokenMembership(0, admins, &member) || member) {
        out("security2 membership failed\n"); ExitProcess(4);
    }

    BYTE acl_buffer[256];
    ACL* acl = (ACL*)acl_buffer;
    if (!InitializeAcl(acl, sizeof(acl_buffer), ACL_REVISION) ||
        !AddAccessAllowedAce(acl, ACL_REVISION, 0x1F01FF, admins)) {
        out("security2 acl failed\n"); ExitProcess(5);
    }
    ACL_SIZE_INFORMATION asi;
    if (!GetAclInformation(acl, &asi, sizeof(asi), AclSizeInformation) ||
        asi.AceCount != 1) {
        out("security2 acl info failed\n"); ExitProcess(6);
    }
    void* ace = 0;
    if (!GetAce(acl, 0, &ace) || !ace) { out("security2 get ace failed\n"); ExitProcess(7); }
    {
        BYTE oldbuf[256];
        ACL* old = (ACL*)oldbuf;
        if (!InitializeAcl(old, sizeof(oldbuf), ACL_REVISION) ||
            !AddAccessAllowedAce(old, ACL_REVISION, 0x1F01FF, admins) ||
            !AddAccessAllowedAce(old, ACL_REVISION, 0x1F01FF, world)) {
            out("security2 entries old acl failed\n"); ExitProcess(40);
        }
        EXPLICIT_ACCESS_A ea;
        memset(&ea, 0, sizeof(ea));
        ea.grfAccessMode = REVOKE_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
        ea.Trustee.ptstrName = (LPSTR)admins;
        ACL* merged = 0;
        if (SetEntriesInAclA(1, &ea, old, &merged) != ERROR_SUCCESS || !merged ||
            merged->AceCount != 1) {
            out("security2 entries revoke failed\n"); ExitProcess(41);
        }
        void* first = 0;
        if (!GetAce(merged, 0, &first) ||
            !EqualSid((PBYTE)first + 8, world)) {
            out("security2 entries revoke sid failed\n"); ExitProcess(42);
        }
        LocalFree(merged);
        ea.grfAccessMode = SET_ACCESS;
        ea.grfAccessPermissions = 0x1;
        merged = 0;
        if (SetEntriesInAclA(1, &ea, old, &merged) != ERROR_SUCCESS || !merged ||
            merged->AceCount != 2) {
            out("security2 entries set failed\n"); ExitProcess(43);
        }
        LocalFree(merged);
    }

    SECURITY_DESCRIPTOR sd;
    if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) ||
        !SetSecurityDescriptorOwner(&sd, admins, FALSE)) {
        out("security2 sd set failed\n"); ExitProcess(8);
    }
    BOOL present = 0;
    ACL* got_acl = 0;
    PSID owner = 0;
    WORD control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorDacl(&sd, &present, &got_acl, 0) || !present ||
        got_acl != acl || !GetSecurityDescriptorOwner(&sd, &owner, 0) || owner != admins ||
        !GetSecurityDescriptorControl(&sd, &control, &revision) ||
        revision != SECURITY_DESCRIPTOR_REVISION || !IsValidSecurityDescriptor(&sd)) {
        out("security2 sd get failed\n"); ExitProcess(9);
    }
    BYTE rel[512];
    DWORD relsize = sizeof(rel);
    if (!MakeSelfRelativeSD(&sd, (SECURITY_DESCRIPTOR*)rel, &relsize)) {
        out("security2 self relative failed\n"); ExitProcess(10);
    }

    void* sec_owner = 0;
    void* sec_sd = 0;
    ACL* sec_dacl = 0;
    if (GetSecurityInfo(GetCurrentProcess(), SE_KERNEL_OBJECT,
                        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                        &sec_owner, 0, &sec_dacl, 0, &sec_sd) != ERROR_SUCCESS ||
        !sec_sd || !sec_owner || !sec_dacl ||
        !(((SECURITY_DESCRIPTOR*)sec_sd)->Control & SE_SELF_RELATIVE)) {
        out("security2 get info failed\n"); ExitProcess(12);
    }
    BYTE* sd_base = (BYTE*)sec_sd;
    DWORD sd_len = GetSecurityDescriptorLength((SECURITY_DESCRIPTOR*)sec_sd);
    if ((BYTE*)sec_owner < sd_base + sizeof(SECURITY_DESCRIPTOR) ||
        (BYTE*)sec_owner >= sd_base + sd_len ||
        (BYTE*)sec_dacl < sd_base + sizeof(SECURITY_DESCRIPTOR) ||
        (BYTE*)sec_dacl >= sd_base + sd_len) {
        out("security2 get info range failed\n"); ExitProcess(13);
    }
    PSID sd_owner = 0;
    if (!GetSecurityDescriptorOwner((SECURITY_DESCRIPTOR*)sec_sd, &sd_owner, 0) ||
        sd_owner != sec_owner) {
        out("security2 get info owner failed\n"); ExitProcess(14);
    }
    LocalFree(sec_sd);

    SECURITY_DESCRIPTOR abs2;
    DWORD abs2_size = sizeof(abs2);
    BYTE dacl2[512];
    DWORD dacl2_size = sizeof(dacl2);
    BYTE owner2[SECURITY_MAX_SID_SIZE];
    DWORD owner2_size = sizeof(owner2);
    if (!MakeAbsoluteSD((SECURITY_DESCRIPTOR*)rel, &abs2, &abs2_size,
                        (ACL*)dacl2, &dacl2_size, 0, 0, owner2, &owner2_size, 0, 0) ||
        abs2.Owner != owner2 || abs2.Group || abs2.Sacl || !abs2.Dacl) {
        out("security2 absolute sd optional buffers failed\n"); ExitProcess(15);
    }

    TRUSTEE_W trustee;
    BuildTrusteeWithSidW(&trustee, admins);
    if (trustee.TrusteeForm != TRUSTEE_IS_SID || trustee.ptstrName != (WCHAR*)admins) {
        out("security2 trustee failed\n"); ExitProcess(11);
    }

    FreeSid(world);
    FreeSid(admins);
    out("security2 ok\n");
    ExitProcess(0);
}
