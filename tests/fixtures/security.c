#include <windows.h>
#include <sddl.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    HANDLE token = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        out("security token failed\n");
        ExitProcess(1);
    }
    BYTE buf[256];
    DWORD len = 0;
    if (!GetTokenInformation(token, TokenUser, buf, sizeof(buf), &len) ||
        !IsValidSid(((TOKEN_USER*)buf)->User.Sid)) {
        out("security token user failed\n");
        ExitProcess(2);
    }
    {
        TOKEN_ACCESS_INFORMATION access;
        memset(&access, 0, sizeof(access));
        DWORD access_len = 0;
        if (!GetTokenInformation(token, TokenAccessInformation, &access,
                                 sizeof(access), &access_len) ||
            access_len != sizeof(access) || access.TokenType != TokenPrimary ||
            access.AuthenticationId.LowPart != 1000 || access.SidHash ||
            access.Privileges) {
            out("security token access information failed\n");
            ExitProcess(13);
        }
    }
    LUID luid;
    if (!LookupPrivilegeValueA(0, "SeDebugPrivilege", &luid)) {
        out("security privilege failed\n");
        ExitProcess(3);
    }
    if (!AdjustTokenPrivileges(token, FALSE, 0, 0, 0, 0)) {
        out("security adjust failed\n");
        ExitProcess(4);
    }
    LUID notify;
    TOKEN_PRIVILEGES change;
    TOKEN_PRIVILEGES previous;
    DWORD returned = 0;
    if (!LookupPrivilegeValueA(0, "SeChangeNotifyPrivilege", &notify)) {
        out("security notify privilege failed\n");
        ExitProcess(10);
    }
    change.PrivilegeCount = 1;
    change.Privileges[0].Luid = notify;
    change.Privileges[0].Attributes = 0;
    if (!AdjustTokenPrivileges(token, FALSE, &change, sizeof(previous), &previous, &returned) ||
        returned < 4 + sizeof(LUID_AND_ATTRIBUTES) || previous.PrivilegeCount != 1 ||
        previous.Privileges[0].Luid.LowPart != notify.LowPart ||
        !(previous.Privileges[0].Attributes & SE_PRIVILEGE_ENABLED)) {
        out("security previous state failed\n");
        ExitProcess(11);
    }
    SetLastError(0);
    if (AdjustTokenPrivileges(token, FALSE, &change, 4, &previous, &returned) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
        returned != 4 + sizeof(LUID_AND_ATTRIBUTES)) {
        out("security previous state size failed\n");
        ExitProcess(12);
    }
    CloseHandle(token);

    SID_IDENTIFIER_AUTHORITY nt = {{0, 0, 0, 0, 0, 5}};
    PSID sid = 0;
    if (!AllocateAndInitializeSid(&nt, 2, 32, 544, 0, 0, 0, 0, 0, 0, &sid) ||
        !IsValidSid(sid) || GetLengthSid(sid) != 16 ||
        *GetSidSubAuthority(sid, 0) != 32 || *GetSidSubAuthority(sid, 1) != 544) {
        out("security sid failed\n");
        ExitProcess(5);
    }
    char* str = 0;
    if (!ConvertSidToStringSidA(sid, &str) || lstrcmpA(str, "S-1-5-32-544") != 0) {
        out("security sid string failed\n");
        ExitProcess(6);
    }
    LocalFree(str);
    {
        WCHAR* wstr = 0;
        if (!ConvertSidToStringSidW(sid, &wstr) ||
            lstrcmpW(wstr, L"S-1-5-32-544") != 0 ||
            ConvertSidToStringSidW(sid, 0)) {
            out("security wide sid string failed\n");
            ExitProcess(14);
        }
        LocalFree(wstr);
    }
    {
        void* bad = 0;
        if (ConvertStringSidToSidA(
                "S-1-5-1-2-3-4-5-6-7-8-9-10-11-12-13-14-15-16", &bad)) {
            LocalFree(bad);
            out("security excess sub-authorities accepted\n");
            ExitProcess(15);
        }
    }
    FreeSid(sid);

    SECURITY_DESCRIPTOR sd;
    ACL acl;
    if (!InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !InitializeAcl(&acl, sizeof(acl), ACL_REVISION) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, &acl, FALSE)) {
        out("security descriptor failed\n");
        ExitProcess(7);
    }
    BYTE sidbuf[SECURITY_MAX_SID_SIZE];
    DWORD sidlen = sizeof(sidbuf);
    char domain[64];
    DWORD domainlen = sizeof(domain);
    SID_NAME_USE use;
    if (!LookupAccountNameA(0, "user", sidbuf, &sidlen, domain, &domainlen, &use) ||
        !IsValidSid(sidbuf) || use != SidTypeUser) {
        out("security lookup failed\n");
        ExitProcess(9);
    }

    out("security ok\n");
    ExitProcess(0);
}
