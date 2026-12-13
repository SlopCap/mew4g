#include "win32/wtsapi32.h"
#include "bridge/ui_bridge.h"
#include "core/common.h"
#include "core/strings.h"
#include "core/teb.h"
#include "core/time.h"
#include "module/module.h"
#include "win32/guest_env.h"
#include "win32/win32.h"

#include <stdlib.h>

extern "C" u32 MEW4GAPI GetCurrentProcessId(void);

// wtsapi32 models one local console session. Everything the runtime knows
// about sessions (id 0, station "Console", the synthetic guest user and
// computer name) is reported consistently; the remote-administration surface
// that has no meaning here returns the same failures Windows does on a machine
// without the corresponding feature.

namespace {

constexpr u32 kWtsActive = 0;
constexpr u32 kWtsCurrentSession = 0xFFFFFFFFu;

bool is_valid_session_id(u32 session_id) {
    return session_id == kWtsCurrentSession || session_id == 0;
}

constexpr u32 kErrorAccessDenied = 5;
constexpr u32 kErrorOutOfMemory = 8;
constexpr u32 kErrorInvalidParameter = 87;
constexpr u32 kErrorCallNotImplemented = 120;
constexpr u32 kErrorInvalidUserBuffer = 1784;
constexpr u32 kErrorNotFound = 1168;
constexpr u32 kErrorNotSupported = 50;

enum WtsInfoClass : u32 {
    WTSInitialProgram = 0,
    WTSApplicationName = 1,
    WTSWorkingDirectory = 2,
    WTSOEMId = 3,
    WTSSessionId = 4,
    WTSUserName = 5,
    WTSWinStationName = 6,
    WTSDomainName = 7,
    WTSConnectState = 8,
    WTSClientBuildNumber = 9,
    WTSClientName = 10,
    WTSClientDirectory = 11,
    WTSClientProductId = 12,
    WTSClientHardwareId = 13,
    WTSClientAddress = 14,
    WTSClientDisplay = 15,
    WTSClientProtocolType = 16,
    WTSIdleTime = 17,
    WTSLogonTime = 18,
    WTSIncomingBytes = 19,
    WTSOutgoingBytes = 20,
    WTSIncomingFrames = 21,
    WTSOutgoingFrames = 22,
    WTSClientInfo = 23,
    WTSSessionInfo = 24,
    WTSSessionInfoEx = 25,
    WTSConfigInfo = 26,
    WTSValidationInfo = 27,
    WTSSessionAddressV4 = 28,
    WTSIsRemoteSession = 29,
};

// On 32-bit Windows LARGE_INTEGER is 8-byte aligned, which pads WTSINFO and
// WTSINFOEX as the guest expects. GCC's i386 default alignment for u64 is 4,
// so model the type explicitly instead of using u64 in these layouts.
struct alignas(8) WtsLargeInteger {
    u32 LowPart;
    i32 HighPart;
};

struct WtsSessionInfoW {
    u32 SessionId;
    u16* pWinStationName;
    u32 State;
};
static_assert(sizeof(WtsSessionInfoW) == 12, "WTS_SESSION_INFOW layout");

struct WtsSessionInfoA {
    u32 SessionId;
    char* pWinStationName;
    u32 State;
};
static_assert(sizeof(WtsSessionInfoA) == 12, "WTS_SESSION_INFOA layout");

struct WtsSessionInfo1W {
    u32 ExecEnvId;
    u32 State;
    u32 SessionId;
    u16* pSessionName;
    u16* pHostName;
    u16* pUserName;
    u16* pDomainName;
    u16* pFarmName;
};
static_assert(sizeof(WtsSessionInfo1W) == 32, "WTS_SESSION_INFO_1W layout");

struct WtsSessionInfo1A {
    u32 ExecEnvId;
    u32 State;
    u32 SessionId;
    char* pSessionName;
    char* pHostName;
    char* pUserName;
    char* pDomainName;
    char* pFarmName;
};
static_assert(sizeof(WtsSessionInfo1A) == 32, "WTS_SESSION_INFO_1A layout");

struct WtsProcessInfoW {
    u32 SessionId;
    u32 ProcessId;
    u16* pProcessName;
    void* pUserSid;
};
static_assert(sizeof(WtsProcessInfoW) == 16, "WTS_PROCESS_INFOW layout");

struct WtsProcessInfoA {
    u32 SessionId;
    u32 ProcessId;
    char* pProcessName;
    void* pUserSid;
};
static_assert(sizeof(WtsProcessInfoA) == 16, "WTS_PROCESS_INFOA layout");

struct WtsServerInfoW {
    u16* pServerName;
};
static_assert(sizeof(WtsServerInfoW) == 4, "WTS_SERVER_INFOW layout");

struct WtsServerInfoA {
    char* pServerName;
};
static_assert(sizeof(WtsServerInfoA) == 4, "WTS_SERVER_INFOA layout");

struct WtsInfoW {
    u32 State;
    u32 SessionId;
    u32 IncomingBytes;
    u32 OutgoingBytes;
    u32 IncomingFrames;
    u32 OutgoingFrames;
    u32 IncomingCompressedBytes;
    u32 OutgoingCompressedBytes;
    u16 WinStationName[32];
    u16 Domain[17];
    u16 UserName[21];
    WtsLargeInteger ConnectTime;
    WtsLargeInteger DisconnectTime;
    WtsLargeInteger LastInputTime;
    WtsLargeInteger LogonTime;
    WtsLargeInteger CurrentTime;
};
static_assert(sizeof(WtsInfoW) == 216, "WTSINFOW layout");

struct WtsInfoA {
    u32 State;
    u32 SessionId;
    u32 IncomingBytes;
    u32 OutgoingBytes;
    u32 IncomingFrames;
    u32 OutgoingFrames;
    u32 IncomingCompressedBytes;
    u32 OutgoingCompressedBytes;
    char WinStationName[32];
    char Domain[17];
    char UserName[21];
    WtsLargeInteger ConnectTime;
    WtsLargeInteger DisconnectTime;
    WtsLargeInteger LastInputTime;
    WtsLargeInteger LogonTime;
    WtsLargeInteger CurrentTime;
};
static_assert(sizeof(WtsInfoA) == 144, "WTSINFOA layout");

struct WtsInfoExLevel1W {
    u32 SessionId;
    u32 SessionState;
    i32 SessionFlags;
    u16 WinStationName[33];
    u16 UserName[21];
    u16 DomainName[18];
    WtsLargeInteger LogonTime;
    WtsLargeInteger ConnectTime;
    WtsLargeInteger DisconnectTime;
    WtsLargeInteger LastInputTime;
    WtsLargeInteger CurrentTime;
    u32 IncomingBytes;
    u32 OutgoingBytes;
    u32 IncomingFrames;
    u32 OutgoingFrames;
    u32 IncomingCompressedBytes;
    u32 OutgoingCompressedBytes;
};

struct WtsInfoExLevel1A {
    u32 SessionId;
    u32 SessionState;
    i32 SessionFlags;
    char WinStationName[33];
    char UserName[21];
    char DomainName[18];
    WtsLargeInteger LogonTime;
    WtsLargeInteger ConnectTime;
    WtsLargeInteger DisconnectTime;
    WtsLargeInteger LastInputTime;
    WtsLargeInteger CurrentTime;
    u32 IncomingBytes;
    u32 OutgoingBytes;
    u32 IncomingFrames;
    u32 OutgoingFrames;
    u32 IncomingCompressedBytes;
    u32 OutgoingCompressedBytes;
};

struct WtsInfoExW {
    u32 Level;
    u32 Reserved;
    WtsInfoExLevel1W Data;
};
static_assert(sizeof(WtsInfoExW) == 232, "WTSINFOEXW layout");

struct WtsInfoExA {
    u32 Level;
    u32 Reserved;
    WtsInfoExLevel1A Data;
};
static_assert(sizeof(WtsInfoExA) == 160, "WTSINFOEXA layout");

struct WtsConfigInfoW {
    u32 Version;
    u32 ConnectClientDrivesAtLogon;
    u32 ConnectPrinterAtLogon;
    u32 DisablePrinterRedirection;
    u32 DisableDefaultMainClientPrinter;
    u32 ShadowSettings;
    u16 LogonUserName[21];
    u16 LogonDomain[18];
    u16 WorkDirectory[261];
    u16 InitialProgram[261];
    u16 ApplicationName[261];
};
static_assert(sizeof(WtsConfigInfoW) == 1668, "WTSCONFIGINFOW layout");

struct WtsConfigInfoA {
    u32 Version;
    u32 ConnectClientDrivesAtLogon;
    u32 ConnectPrinterAtLogon;
    u32 DisablePrinterRedirection;
    u32 DisableDefaultMainClientPrinter;
    u32 ShadowSettings;
    char LogonUserName[21];
    char LogonDomain[18];
    char WorkDirectory[261];
    char InitialProgram[261];
    char ApplicationName[261];
};
static_assert(sizeof(WtsConfigInfoA) == 848, "WTSCONFIGINFOA layout");

struct WtsClientW {
    u16 ClientName[21];
    u16 Domain[18];
    u16 UserName[21];
    u16 WorkDirectory[261];
    u16 InitialProgram[261];
    u8 EncryptionLevel;
    u32 ClientAddressFamily;
    u16 ClientAddress[31];
    u16 HRes;
    u16 VRes;
    u16 ColorDepth;
    u16 ClientDirectory[261];
    u32 ClientBuildNumber;
    u32 ClientHardwareId;
    u16 ClientProductId;
    u16 OutBufCountHost;
    u16 OutBufCountClient;
    u16 OutBufLength;
    u16 DeviceId[261];
};
static_assert(sizeof(WtsClientW) == 2304, "WTSCLIENTW layout");

struct WtsClientA {
    char ClientName[21];
    char Domain[18];
    char UserName[21];
    char WorkDirectory[261];
    char InitialProgram[261];
    u8 EncryptionLevel;
    u32 ClientAddressFamily;
    u16 ClientAddress[31];
    u16 HRes;
    u16 VRes;
    u16 ColorDepth;
    char ClientDirectory[261];
    u32 ClientBuildNumber;
    u32 ClientHardwareId;
    u16 ClientProductId;
    u16 OutBufCountHost;
    u16 OutBufCountClient;
    u16 OutBufLength;
    char DeviceId[261];
};
static_assert(sizeof(WtsClientA) == 1200, "WTSCLIENTA layout");

struct WtsClientAddress {
    u32 AddressFamily;
    u8 Address[20];
};
static_assert(sizeof(WtsClientAddress) == 24, "WTS_CLIENT_ADDRESS layout");

struct WtsClientDisplay {
    u32 HorizontalResolution;
    u32 VerticalResolution;
    u32 ColorDepth;
};
static_assert(sizeof(WtsClientDisplay) == 12, "WTS_CLIENT_DISPLAY layout");

const char* guest_user_name(void) {
    const char* name = guest_env_get("USERNAME");
    return name && *name ? name : "user";
}

const char* guest_computer_name(void) {
    const char* name = guest_env_get("COMPUTERNAME");
    return name && *name ? name : "MEW4G";
}

void copy_utf8_to_wide(u16* dst, u32 cap, const char* src) {
    if (!dst || cap == 0)
        return;
    utf8_to_utf16(src ? src : "", -1, dst, (i32)cap);
    dst[cap - 1] = 0;
}

void copy_utf8_to_ansi(char* dst, u32 cap, const char* src) {
    if (!dst || cap == 0)
        return;
    utf8_to_acp(src ? src : "", -1, dst, (i32)cap);
    dst[cap - 1] = 0;
}

u32 wide_bytes_for(const char* src) {
    return (u32)(utf8_to_utf16(src ? src : "", -1, nullptr, 0) + 1) * sizeof(u16);
}

u32 ansi_bytes_for(const char* src) {
    return (u32)(utf8_to_acp(src ? src : "", -1, nullptr, 0) + 1);
}

u16* alloc_wide_string(const char* src, u32* bytes) {
    u32 size = wide_bytes_for(src);
    u16* out = (u16*)calloc(1, size);
    if (!out) {
        teb_set_last_error(kErrorOutOfMemory);
        return nullptr;
    }
    copy_utf8_to_wide(out, size / sizeof(u16), src);
    *bytes = size;
    return out;
}

char* alloc_ansi_string(const char* src, u32* bytes) {
    u32 size = ansi_bytes_for(src);
    char* out = (char*)calloc(1, size);
    if (!out) {
        teb_set_last_error(kErrorOutOfMemory);
        return nullptr;
    }
    copy_utf8_to_ansi(out, size, src);
    *bytes = size;
    return out;
}

void fill_large_integer(WtsLargeInteger* dst, u64 ticks) {
    dst->LowPart = (u32)ticks;
    dst->HighPart = (i32)(ticks >> 32);
}

u64 current_filetime(void) {
    return time_epoch_ns() / 100ull + 116444736000000000ull;
}

void fill_session_times(WtsLargeInteger* connect, WtsLargeInteger* disconnect,
                        WtsLargeInteger* last_input, WtsLargeInteger* logon,
                        WtsLargeInteger* current) {
    u64 now = current_filetime();
    fill_large_integer(connect, now);
    fill_large_integer(disconnect, 0);
    fill_large_integer(last_input, now);
    fill_large_integer(logon, now);
    fill_large_integer(current, now);
}

void fill_local_client_address(u8* address) {
    // WTS_CLIENT_ADDRESS stores the AF_INET address two bytes into Address.
    memset(address, 0, 20);
    address[2] = 127;
    address[5] = 1;
}

bool build_info_w(u16** out, u32* bytes) {
    WtsInfoW* info = (WtsInfoW*)calloc(1, sizeof(WtsInfoW));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    info->State = kWtsActive;
    info->SessionId = 0;
    copy_utf8_to_wide(info->WinStationName, 32, "Console");
    copy_utf8_to_wide(info->Domain, 17, guest_computer_name());
    copy_utf8_to_wide(info->UserName, 21, guest_user_name());
    fill_session_times(&info->ConnectTime, &info->DisconnectTime,
                       &info->LastInputTime, &info->LogonTime, &info->CurrentTime);
    *out = (u16*)info;
    *bytes = sizeof(WtsInfoW);
    return true;
}

bool build_info_a(char** out, u32* bytes) {
    WtsInfoA* info = (WtsInfoA*)calloc(1, sizeof(WtsInfoA));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    info->State = kWtsActive;
    info->SessionId = 0;
    copy_utf8_to_ansi(info->WinStationName, 32, "Console");
    copy_utf8_to_ansi(info->Domain, 17, guest_computer_name());
    copy_utf8_to_ansi(info->UserName, 21, guest_user_name());
    fill_session_times(&info->ConnectTime, &info->DisconnectTime,
                       &info->LastInputTime, &info->LogonTime, &info->CurrentTime);
    *out = (char*)info;
    *bytes = sizeof(WtsInfoA);
    return true;
}

bool build_info_ex_w(u16** out, u32* bytes) {
    WtsInfoExW* info = (WtsInfoExW*)calloc(1, sizeof(WtsInfoExW));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    info->Level = 1;
    info->Data.SessionId = 0;
    info->Data.SessionState = kWtsActive;
    copy_utf8_to_wide(info->Data.WinStationName, 33, "Console");
    copy_utf8_to_wide(info->Data.UserName, 21, guest_user_name());
    copy_utf8_to_wide(info->Data.DomainName, 18, guest_computer_name());
    fill_session_times(&info->Data.ConnectTime, &info->Data.DisconnectTime,
                       &info->Data.LastInputTime, &info->Data.LogonTime,
                       &info->Data.CurrentTime);
    *out = (u16*)info;
    *bytes = sizeof(WtsInfoExW);
    return true;
}

bool build_info_ex_a(char** out, u32* bytes) {
    WtsInfoExA* info = (WtsInfoExA*)calloc(1, sizeof(WtsInfoExA));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    info->Level = 1;
    info->Data.SessionId = 0;
    info->Data.SessionState = kWtsActive;
    copy_utf8_to_ansi(info->Data.WinStationName, 33, "Console");
    copy_utf8_to_ansi(info->Data.UserName, 21, guest_user_name());
    copy_utf8_to_ansi(info->Data.DomainName, 18, guest_computer_name());
    fill_session_times(&info->Data.ConnectTime, &info->Data.DisconnectTime,
                       &info->Data.LastInputTime, &info->Data.LogonTime,
                       &info->Data.CurrentTime);
    *out = (char*)info;
    *bytes = sizeof(WtsInfoExA);
    return true;
}

bool build_config_info_w(u16** out, u32* bytes) {
    WtsConfigInfoW* info = (WtsConfigInfoW*)calloc(1, sizeof(WtsConfigInfoW));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    info->Version = 1;
    copy_utf8_to_wide(info->LogonUserName, 21, guest_user_name());
    copy_utf8_to_wide(info->LogonDomain, 18, guest_computer_name());
    *out = (u16*)info;
    *bytes = sizeof(WtsConfigInfoW);
    return true;
}

bool build_config_info_a(char** out, u32* bytes) {
    WtsConfigInfoA* info = (WtsConfigInfoA*)calloc(1, sizeof(WtsConfigInfoA));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    info->Version = 1;
    copy_utf8_to_ansi(info->LogonUserName, 21, guest_user_name());
    copy_utf8_to_ansi(info->LogonDomain, 18, guest_computer_name());
    *out = (char*)info;
    *bytes = sizeof(WtsConfigInfoA);
    return true;
}

bool build_client_info_w(u16** out, u32* bytes) {
    WtsClientW* info = (WtsClientW*)calloc(1, sizeof(WtsClientW));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    copy_utf8_to_wide(info->ClientName, 21, guest_computer_name());
    copy_utf8_to_wide(info->Domain, 18, guest_computer_name());
    copy_utf8_to_wide(info->UserName, 21, guest_user_name());
    info->ClientAddressFamily = 2; // AF_INET
    copy_utf8_to_wide(info->ClientAddress, 31, "127.0.0.1");
    info->HRes = (u16)ui_bridge_display_width();
    info->VRes = (u16)ui_bridge_display_height();
    info->ColorDepth = 32;
    *out = (u16*)info;
    *bytes = sizeof(WtsClientW);
    return true;
}

bool build_client_info_a(char** out, u32* bytes) {
    WtsClientA* info = (WtsClientA*)calloc(1, sizeof(WtsClientA));
    if (!info) {
        teb_set_last_error(kErrorOutOfMemory);
        return false;
    }
    copy_utf8_to_ansi(info->ClientName, 21, guest_computer_name());
    copy_utf8_to_ansi(info->Domain, 18, guest_computer_name());
    copy_utf8_to_ansi(info->UserName, 21, guest_user_name());
    info->ClientAddressFamily = 2; // AF_INET
    copy_utf8_to_wide(info->ClientAddress, 31, "127.0.0.1");
    info->HRes = (u16)ui_bridge_display_width();
    info->VRes = (u16)ui_bridge_display_height();
    info->ColorDepth = 32;
    *out = (char*)info;
    *bytes = sizeof(WtsClientA);
    return true;
}

bool query_info_w(u32 info_class, u16** buffer, u32* bytes) {
    switch (info_class) {
    case WTSInitialProgram:
    case WTSApplicationName:
    case WTSWorkingDirectory:
    case WTSClientDirectory:
        *buffer = alloc_wide_string("", bytes);
        return *buffer != nullptr;
    case WTSUserName:
        *buffer = alloc_wide_string(guest_user_name(), bytes);
        return *buffer != nullptr;
    case WTSWinStationName:
        *buffer = alloc_wide_string("Console", bytes);
        return *buffer != nullptr;
    case WTSDomainName:
    case WTSClientName:
        *buffer = alloc_wide_string(guest_computer_name(), bytes);
        return *buffer != nullptr;
    case WTSSessionId: {
        u32* value = (u32*)calloc(1, sizeof(u32));
        if (!value) break;
        *value = 0;
        *buffer = (u16*)value;
        *bytes = sizeof(u32);
        return true;
    }
    case WTSConnectState: {
        u32* value = (u32*)calloc(1, sizeof(u32));
        if (!value) break;
        *value = kWtsActive;
        *buffer = (u16*)value;
        *bytes = sizeof(u32);
        return true;
    }
    case WTSClientBuildNumber:
    case WTSClientHardwareId: {
        u32* value = (u32*)calloc(1, sizeof(u32));
        if (!value) break;
        *value = 0;
        *buffer = (u16*)value;
        *bytes = sizeof(u32);
        return true;
    }
    case WTSIsRemoteSession: {
        u8* value = (u8*)calloc(1, sizeof(u8));
        if (!value) break;
        *value = 0;
        *buffer = (u16*)value;
        *bytes = sizeof(u8);
        return true;
    }
    case WTSClientProductId:
    case WTSClientProtocolType: {
        u16* value = (u16*)calloc(1, sizeof(u16));
        if (!value) break;
        *value = 0;
        *buffer = value;
        *bytes = sizeof(u16);
        return true;
    }
    case WTSClientAddress: {
        WtsClientAddress* value = (WtsClientAddress*)calloc(1, sizeof(WtsClientAddress));
        if (!value) break;
        value->AddressFamily = 2; // AF_INET
        fill_local_client_address(value->Address);
        *buffer = (u16*)value;
        *bytes = sizeof(WtsClientAddress);
        return true;
    }
    case WTSClientDisplay: {
        WtsClientDisplay* value = (WtsClientDisplay*)calloc(1, sizeof(WtsClientDisplay));
        if (!value) break;
        value->HorizontalResolution = (u32)ui_bridge_display_width();
        value->VerticalResolution = (u32)ui_bridge_display_height();
        value->ColorDepth = 8; // 16M colors
        *buffer = (u16*)value;
        *bytes = sizeof(WtsClientDisplay);
        return true;
    }
    case WTSClientInfo:
        return build_client_info_w(buffer, bytes);
    case WTSSessionInfo:
        return build_info_w(buffer, bytes);
    case WTSSessionInfoEx:
        return build_info_ex_w(buffer, bytes);
    case WTSConfigInfo:
        return build_config_info_w(buffer, bytes);
    case WTSOEMId:
    case WTSIdleTime:
    case WTSLogonTime:
    case WTSIncomingBytes:
    case WTSOutgoingBytes:
    case WTSIncomingFrames:
    case WTSOutgoingFrames:
    case WTSValidationInfo:
    case WTSSessionAddressV4:
        teb_set_last_error(kErrorNotSupported);
        return false;
    default:
        teb_set_last_error(kErrorInvalidParameter);
        return false;
    }
    teb_set_last_error(kErrorOutOfMemory);
    return false;
}

bool query_info_a(u32 info_class, char** buffer, u32* bytes) {
    switch (info_class) {
    case WTSInitialProgram:
    case WTSApplicationName:
    case WTSWorkingDirectory:
    case WTSClientDirectory:
        *buffer = alloc_ansi_string("", bytes);
        return *buffer != nullptr;
    case WTSUserName:
        *buffer = alloc_ansi_string(guest_user_name(), bytes);
        return *buffer != nullptr;
    case WTSWinStationName:
        *buffer = alloc_ansi_string("Console", bytes);
        return *buffer != nullptr;
    case WTSDomainName:
    case WTSClientName:
        *buffer = alloc_ansi_string(guest_computer_name(), bytes);
        return *buffer != nullptr;
    case WTSSessionId:
    case WTSConnectState:
    case WTSClientBuildNumber:
    case WTSClientHardwareId: {
        u32* value = (u32*)calloc(1, sizeof(u32));
        if (!value) break;
        *value = 0;
        *buffer = (char*)value;
        *bytes = sizeof(u32);
        return true;
    }
    case WTSIsRemoteSession: {
        u8* value = (u8*)calloc(1, sizeof(u8));
        if (!value) break;
        *value = 0;
        *buffer = (char*)value;
        *bytes = sizeof(u8);
        return true;
    }
    case WTSClientProductId:
    case WTSClientProtocolType: {
        u16* value = (u16*)calloc(1, sizeof(u16));
        if (!value) break;
        *value = 0;
        *buffer = (char*)value;
        *bytes = sizeof(u16);
        return true;
    }
    case WTSClientAddress: {
        WtsClientAddress* value = (WtsClientAddress*)calloc(1, sizeof(WtsClientAddress));
        if (!value) break;
        value->AddressFamily = 2; // AF_INET
        fill_local_client_address(value->Address);
        *buffer = (char*)value;
        *bytes = sizeof(WtsClientAddress);
        return true;
    }
    case WTSClientDisplay: {
        WtsClientDisplay* value = (WtsClientDisplay*)calloc(1, sizeof(WtsClientDisplay));
        if (!value) break;
        value->HorizontalResolution = (u32)ui_bridge_display_width();
        value->VerticalResolution = (u32)ui_bridge_display_height();
        value->ColorDepth = 8; // 16M colors
        *buffer = (char*)value;
        *bytes = sizeof(WtsClientDisplay);
        return true;
    }
    case WTSClientInfo:
        return build_client_info_a(buffer, bytes);
    case WTSSessionInfo:
        return build_info_a(buffer, bytes);
    case WTSSessionInfoEx:
        return build_info_ex_a(buffer, bytes);
    case WTSConfigInfo:
        return build_config_info_a(buffer, bytes);
    case WTSOEMId:
    case WTSIdleTime:
    case WTSLogonTime:
    case WTSIncomingBytes:
    case WTSOutgoingBytes:
    case WTSIncomingFrames:
    case WTSOutgoingFrames:
    case WTSValidationInfo:
    case WTSSessionAddressV4:
        teb_set_last_error(kErrorNotSupported);
        return false;
    default:
        teb_set_last_error(kErrorInvalidParameter);
        return false;
    }
    teb_set_last_error(kErrorOutOfMemory);
    return false;
}

const char* main_process_name(void) {
    Module* main_module = module_main();
    return main_module && main_module->name[0] ? main_module->name : "game.exe";
}

// ---- WTSAPI32 exports --------------------------------------------------

u32 MEW4GAPI WTSEnumerateSessionsW(u32 server, u32 reserved, u32 version,
                                   WtsSessionInfoW** info, u32* count) {
    (void)server;
    if (!info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (reserved || version != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    u32 name_bytes = wide_bytes_for("Console");
    WtsSessionInfoW* result =
        (WtsSessionInfoW*)calloc(1, sizeof(WtsSessionInfoW) + name_bytes);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    result->SessionId = 0;
    result->State = kWtsActive;
    result->pWinStationName = (u16*)(result + 1);
    copy_utf8_to_wide(result->pWinStationName, name_bytes / sizeof(u16), "Console");
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSEnumerateSessionsA(u32 server, u32 reserved, u32 version,
                                   WtsSessionInfoA** info, u32* count) {
    (void)server;
    if (!info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (reserved || version != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    u32 name_bytes = ansi_bytes_for("Console");
    WtsSessionInfoA* result =
        (WtsSessionInfoA*)calloc(1, sizeof(WtsSessionInfoA) + name_bytes);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    result->SessionId = 0;
    result->State = kWtsActive;
    result->pWinStationName = (char*)(result + 1);
    copy_utf8_to_ansi(result->pWinStationName, name_bytes, "Console");
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSEnumerateSessionsExW(u32 server, u32* level, u32 filter,
                                     WtsSessionInfo1W** info, u32* count) {
    (void)server;
    (void)filter;
    if (!level || !info || !count || *level != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    u32 session_bytes = wide_bytes_for("Console");
    u32 host_bytes = wide_bytes_for(guest_computer_name());
    u32 user_bytes = wide_bytes_for(guest_user_name());
    u32 domain_bytes = wide_bytes_for(guest_computer_name());
    u32 farm_bytes = wide_bytes_for("");
    u32 total = session_bytes + host_bytes + user_bytes + domain_bytes + farm_bytes;
    WtsSessionInfo1W* result = (WtsSessionInfo1W*)calloc(1, sizeof(WtsSessionInfo1W) + total);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    u8* cursor = (u8*)(result + 1);
    result->ExecEnvId = 0;
    result->State = kWtsActive;
    result->SessionId = 0;
    result->pSessionName = (u16*)cursor;
    copy_utf8_to_wide(result->pSessionName, session_bytes / sizeof(u16), "Console");
    cursor += session_bytes;
    result->pHostName = (u16*)cursor;
    copy_utf8_to_wide(result->pHostName, host_bytes / sizeof(u16), guest_computer_name());
    cursor += host_bytes;
    result->pUserName = (u16*)cursor;
    copy_utf8_to_wide(result->pUserName, user_bytes / sizeof(u16), guest_user_name());
    cursor += user_bytes;
    result->pDomainName = (u16*)cursor;
    copy_utf8_to_wide(result->pDomainName, domain_bytes / sizeof(u16), guest_computer_name());
    cursor += domain_bytes;
    result->pFarmName = (u16*)cursor;
    copy_utf8_to_wide(result->pFarmName, farm_bytes / sizeof(u16), "");
    *level = 1;
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSEnumerateSessionsExA(u32 server, u32* level, u32 filter,
                                     WtsSessionInfo1A** info, u32* count) {
    (void)server;
    (void)filter;
    if (!level || !info || !count || *level != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    u32 session_bytes = ansi_bytes_for("Console");
    u32 host_bytes = ansi_bytes_for(guest_computer_name());
    u32 user_bytes = ansi_bytes_for(guest_user_name());
    u32 domain_bytes = ansi_bytes_for(guest_computer_name());
    u32 farm_bytes = ansi_bytes_for("");
    u32 total = session_bytes + host_bytes + user_bytes + domain_bytes + farm_bytes;
    WtsSessionInfo1A* result = (WtsSessionInfo1A*)calloc(1, sizeof(WtsSessionInfo1A) + total);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    char* cursor = (char*)(result + 1);
    result->ExecEnvId = 0;
    result->State = kWtsActive;
    result->SessionId = 0;
    result->pSessionName = cursor;
    copy_utf8_to_ansi(result->pSessionName, session_bytes, "Console");
    cursor += session_bytes;
    result->pHostName = cursor;
    copy_utf8_to_ansi(result->pHostName, host_bytes, guest_computer_name());
    cursor += host_bytes;
    result->pUserName = cursor;
    copy_utf8_to_ansi(result->pUserName, user_bytes, guest_user_name());
    cursor += user_bytes;
    result->pDomainName = cursor;
    copy_utf8_to_ansi(result->pDomainName, domain_bytes, guest_computer_name());
    cursor += domain_bytes;
    result->pFarmName = cursor;
    copy_utf8_to_ansi(result->pFarmName, farm_bytes, "");
    *level = 1;
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSEnumerateProcessesW(u32 server, u32 reserved, u32 version,
                                    WtsProcessInfoW** info, u32* count) {
    (void)server;
    if (!info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (reserved || version != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    const char* name = main_process_name();
    u32 name_bytes = wide_bytes_for(name);
    WtsProcessInfoW* result =
        (WtsProcessInfoW*)calloc(1, sizeof(WtsProcessInfoW) + name_bytes);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    result->SessionId = 0;
    result->ProcessId = GetCurrentProcessId();
    result->pProcessName = (u16*)(result + 1);
    result->pUserSid = nullptr;
    copy_utf8_to_wide(result->pProcessName, name_bytes / sizeof(u16), name);
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSEnumerateProcessesA(u32 server, u32 reserved, u32 version,
                                    WtsProcessInfoA** info, u32* count) {
    (void)server;
    if (!info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (reserved || version != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    const char* name = main_process_name();
    u32 name_bytes = ansi_bytes_for(name);
    WtsProcessInfoA* result =
        (WtsProcessInfoA*)calloc(1, sizeof(WtsProcessInfoA) + name_bytes);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    result->SessionId = 0;
    result->ProcessId = GetCurrentProcessId();
    result->pProcessName = (char*)(result + 1);
    result->pUserSid = nullptr;
    copy_utf8_to_ansi(result->pProcessName, name_bytes, name);
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSEnumerateProcessesExW(u32 server, u32* level, u32 session_id,
                                      WtsProcessInfoW** info, u32* count) {
    (void)session_id;
    if (!level || !info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (*level != 0) {
        teb_set_last_error(kErrorCallNotImplemented);
        return FALSE_;
    }
    return WTSEnumerateProcessesW(server, 0, 1, info, count);
}

u32 MEW4GAPI WTSEnumerateProcessesExA(u32 server, u32* level, u32 session_id,
                                      WtsProcessInfoA** info, u32* count) {
    (void)session_id;
    if (!level || !info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (*level != 0) {
        teb_set_last_error(kErrorCallNotImplemented);
        return FALSE_;
    }
    return WTSEnumerateProcessesA(server, 0, 1, info, count);
}

u32 MEW4GAPI WTSEnumerateServersW(u16* domain, u32 reserved, u32 version,
                                  WtsServerInfoW** info, u32* count) {
    (void)domain;
    if (!info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (reserved || version != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    u32 name_bytes = wide_bytes_for(guest_computer_name());
    WtsServerInfoW* result =
        (WtsServerInfoW*)calloc(1, sizeof(WtsServerInfoW) + name_bytes);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    result->pServerName = (u16*)(result + 1);
    copy_utf8_to_wide(result->pServerName, name_bytes / sizeof(u16), guest_computer_name());
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSEnumerateServersA(char* domain, u32 reserved, u32 version,
                                  WtsServerInfoA** info, u32* count) {
    (void)domain;
    if (!info || !count) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    if (reserved || version != 1) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    u32 name_bytes = ansi_bytes_for(guest_computer_name());
    WtsServerInfoA* result =
        (WtsServerInfoA*)calloc(1, sizeof(WtsServerInfoA) + name_bytes);
    if (!result) {
        teb_set_last_error(kErrorOutOfMemory);
        return FALSE_;
    }
    result->pServerName = (char*)(result + 1);
    copy_utf8_to_ansi(result->pServerName, name_bytes, guest_computer_name());
    *info = result;
    *count = 1;
    return TRUE_;
}

u32 MEW4GAPI WTSQuerySessionInformationW(u32 server, u32 session_id, u32 info_class,
                                         u16** buffer, u32* bytes) {
    (void)server;
    if (!buffer || !bytes) {
        teb_set_last_error(kErrorInvalidUserBuffer);
        return FALSE_;
    }
    *buffer = nullptr;
    *bytes = 0;
    if (!is_valid_session_id(session_id)) {
        teb_set_last_error(kErrorNotFound);
        return FALSE_;
    }
    return query_info_w(info_class, buffer, bytes) ? TRUE_ : FALSE_;
}

u32 MEW4GAPI WTSQuerySessionInformationA(u32 server, u32 session_id, u32 info_class,
                                         char** buffer, u32* bytes) {
    (void)server;
    if (!buffer || !bytes) {
        teb_set_last_error(kErrorInvalidUserBuffer);
        return FALSE_;
    }
    *buffer = nullptr;
    *bytes = 0;
    if (!is_valid_session_id(session_id)) {
        teb_set_last_error(kErrorNotFound);
        return FALSE_;
    }
    // Numeric/scalar results have the same byte layout in both variants.
    if (info_class == WTSConnectState || info_class == WTSClientProtocolType)
        return WTSQuerySessionInformationW(server, session_id, info_class,
                                           (u16**)buffer, bytes);
    return query_info_a(info_class, buffer, bytes) ? TRUE_ : FALSE_;
}

void MEW4GAPI WTSFreeMemory(void* memory) {
    free(memory);
}

u32 MEW4GAPI WTSFreeMemoryExA(u32 type, void* memory, u32 entries) {
    (void)type;
    (void)entries;
    free(memory);
    return TRUE_;
}

u32 MEW4GAPI WTSFreeMemoryExW(u32 type, void* memory, u32 entries) {
    return WTSFreeMemoryExA(type, memory, entries);
}

u32 MEW4GAPI WTSOpenServerA(char* name) {
    (void)name;
    return 1; // opaque local-server handle
}

u32 MEW4GAPI WTSOpenServerW(u16* name) {
    (void)name;
    return 1;
}

u32 MEW4GAPI WTSOpenServerExA(char* name) {
    (void)name;
    return 1;
}

u32 MEW4GAPI WTSOpenServerExW(u16* name) {
    (void)name;
    return 1;
}

void MEW4GAPI WTSCloseServer(u32 server) {
    (void)server;
}

u32 MEW4GAPI WTSConnectSessionA(u32 logon_id, u32 target_logon_id,
                                char* password, u32 wait) {
    (void)logon_id;
    (void)target_logon_id;
    (void)password;
    (void)wait;
    return TRUE_;
}

u32 MEW4GAPI WTSConnectSessionW(u32 logon_id, u32 target_logon_id,
                                u16* password, u32 wait) {
    (void)logon_id;
    (void)target_logon_id;
    (void)password;
    (void)wait;
    return TRUE_;
}

u32 MEW4GAPI WTSDisconnectSession(u32 server, u32 session_id, u32 wait) {
    (void)server;
    (void)session_id;
    (void)wait;
    return TRUE_;
}

u32 MEW4GAPI WTSLogoffSession(u32 server, u32 session_id, u32 wait) {
    (void)server;
    (void)session_id;
    (void)wait;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSShutdownSystem(u32 server, u32 flag) {
    (void)server;
    (void)flag;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSTerminateProcess(u32 server, u32 process_id, u32 exit_code) {
    (void)server;
    (void)process_id;
    (void)exit_code;
    teb_set_last_error(kErrorAccessDenied);
    return FALSE_;
}

u32 MEW4GAPI WTSWaitSystemEvent(u32 server, u32 mask, u32* flags) {
    (void)server;
    (void)mask;
    if (flags)
        *flags = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSRegisterSessionNotification(u32 hwnd, u32 flags) {
    (void)hwnd;
    (void)flags;
    return TRUE_;
}

u32 MEW4GAPI WTSUnRegisterSessionNotification(u32 hwnd) {
    (void)hwnd;
    return TRUE_;
}

u32 MEW4GAPI WTSRegisterSessionNotificationEx(u32 server, u32 hwnd, u32 flags) {
    (void)server;
    (void)hwnd;
    (void)flags;
    return TRUE_;
}

u32 MEW4GAPI WTSUnRegisterSessionNotificationEx(u32 server, u32 hwnd) {
    (void)server;
    (void)hwnd;
    return TRUE_;
}

u32 MEW4GAPI WTSQueryUserToken(u32 session_id, u32* token) {
    (void)session_id;
    if (token)
        *token = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSQueryUserConfigA(char* server, char* user, u32 config_class,
                                 char** buffer, u32* bytes) {
    (void)server;
    (void)user;
    (void)config_class;
    if (buffer)
        *buffer = nullptr;
    if (bytes)
        *bytes = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSQueryUserConfigW(u16* server, u16* user, u32 config_class,
                                 u16** buffer, u32* bytes) {
    (void)server;
    (void)user;
    (void)config_class;
    if (buffer)
        *buffer = nullptr;
    if (bytes)
        *bytes = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSSetUserConfigA(char* server, char* user, u32 config_class,
                               char* buffer, u32 length) {
    (void)server;
    (void)user;
    (void)config_class;
    (void)buffer;
    (void)length;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSSetUserConfigW(u16* server, u16* user, u32 config_class,
                               u16* buffer, u32 length) {
    (void)server;
    (void)user;
    (void)config_class;
    (void)buffer;
    (void)length;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSSendMessageA(u32 server, u32 session_id, char* title,
                             u32 title_len, char* message, u32 message_len,
                             u32 style, u32 timeout, u32* response, u32 wait) {
    (void)server;
    (void)session_id;
    (void)title;
    (void)title_len;
    (void)message;
    (void)message_len;
    (void)style;
    (void)timeout;
    (void)wait;
    if (response)
        *response = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSSendMessageW(u32 server, u32 session_id, u16* title,
                             u32 title_len, u16* message, u32 message_len,
                             u32 style, u32 timeout, u32* response, u32 wait) {
    (void)server;
    (void)session_id;
    (void)title;
    (void)title_len;
    (void)message;
    (void)message_len;
    (void)style;
    (void)timeout;
    (void)wait;
    if (response)
        *response = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSStartRemoteControlSessionA(char* server, u32 logon_id,
                                           u8 hotkey_vk, u16 hotkey_modifiers) {
    (void)server;
    (void)logon_id;
    (void)hotkey_vk;
    (void)hotkey_modifiers;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSStartRemoteControlSessionW(u16* server, u32 logon_id,
                                           u8 hotkey_vk, u16 hotkey_modifiers) {
    (void)server;
    (void)logon_id;
    (void)hotkey_vk;
    (void)hotkey_modifiers;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSStopRemoteControlSession(u32 logon_id) {
    (void)logon_id;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSVirtualChannelOpen(u32 server, u32 session_id, char* name) {
    (void)server;
    (void)session_id;
    (void)name;
    teb_set_last_error(kErrorNotSupported);
    return 0;
}

u32 MEW4GAPI WTSVirtualChannelOpenEx(u32 session_id, char* name, u32 flags) {
    (void)session_id;
    (void)name;
    (void)flags;
    teb_set_last_error(kErrorNotSupported);
    return 0;
}

u32 MEW4GAPI WTSVirtualChannelClose(u32 channel) {
    (void)channel;
    teb_set_last_error(kErrorNotSupported);
    return FALSE_;
}

u32 MEW4GAPI WTSVirtualChannelRead(u32 channel, u32 timeout, char* buffer,
                                   u32 buffer_size, u32* bytes_read) {
    (void)channel;
    (void)timeout;
    (void)buffer;
    (void)buffer_size;
    if (bytes_read)
        *bytes_read = 0;
    teb_set_last_error(kErrorNotSupported);
    return FALSE_;
}

u32 MEW4GAPI WTSVirtualChannelWrite(u32 channel, char* buffer, u32 length,
                                    u32* bytes_written) {
    (void)channel;
    (void)buffer;
    (void)length;
    if (bytes_written)
        *bytes_written = 0;
    teb_set_last_error(kErrorNotSupported);
    return FALSE_;
}

u32 MEW4GAPI WTSVirtualChannelPurgeInput(u32 channel) {
    (void)channel;
    teb_set_last_error(kErrorNotSupported);
    return FALSE_;
}

u32 MEW4GAPI WTSVirtualChannelPurgeOutput(u32 channel) {
    (void)channel;
    teb_set_last_error(kErrorNotSupported);
    return FALSE_;
}

u32 MEW4GAPI WTSVirtualChannelQuery(u32 channel, u32 virtual_class,
                                    void** buffer, u32* bytes) {
    (void)channel;
    (void)virtual_class;
    if (buffer)
        *buffer = nullptr;
    if (bytes)
        *bytes = 0;
    teb_set_last_error(kErrorNotSupported);
    return FALSE_;
}

u32 MEW4GAPI WTSEnableChildSessions(u32 enable) {
    (void)enable;
    return TRUE_;
}

u32 MEW4GAPI WTSIsChildSessionsEnabled(u32* enabled) {
    if (!enabled) {
        teb_set_last_error(kErrorInvalidParameter);
        return FALSE_;
    }
    *enabled = FALSE_;
    return TRUE_;
}

u32 MEW4GAPI WTSGetChildSessionId(u32* session_id) {
    if (session_id)
        *session_id = 0;
    teb_set_last_error(kErrorNotFound);
    return FALSE_;
}

u32 MEW4GAPI WTSSetSessionInformationA(u32 info_class, u32 session_id,
                                       void* buffer, u32 length, u32* bytes) {
    (void)info_class;
    (void)session_id;
    (void)buffer;
    (void)length;
    if (bytes)
        *bytes = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSSetSessionInformationW(u32 info_class, u32 session_id,
                                       void* buffer, u32 length, u32* bytes) {
    return WTSSetSessionInformationA(info_class, session_id, buffer, length, bytes);
}

i32 MEW4GAPI WTSSetRenderHint(u32* render_hint_id, u32 hwnd, u32 hint_type,
                              u32 data_len, u8* data) {
    (void)render_hint_id;
    (void)hwnd;
    (void)hint_type;
    (void)data_len;
    (void)data;
    return (i32)0x80004001; // E_NOTIMPL
}

u32 MEW4GAPI WTSEnumerateListenersA(u32 server, void* reserved,
                                    u32 reserved2, char* listeners, u32* count) {
    (void)server;
    (void)reserved;
    (void)reserved2;
    (void)listeners;
    if (count)
        *count = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSEnumerateListenersW(u32 server, void* reserved,
                                    u32 reserved2, u16* listeners, u32* count) {
    (void)listeners;
    return WTSEnumerateListenersA(server, reserved, reserved2, nullptr, count);
}

u32 MEW4GAPI WTSQueryListenerConfigA(u32 server, void* reserved, u32 reserved2,
                                     char* name, void* buffer) {
    (void)server;
    (void)reserved;
    (void)reserved2;
    (void)name;
    (void)buffer;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSQueryListenerConfigW(u32 server, void* reserved, u32 reserved2,
                                     u16* name, void* buffer) {
    (void)name;
    return WTSQueryListenerConfigA(server, reserved, reserved2, nullptr, buffer);
}

u32 MEW4GAPI WTSCreateListenerA(u32 server, void* reserved, u32 reserved2,
                                char* name, void* buffer, u32 flag) {
    (void)server;
    (void)reserved;
    (void)reserved2;
    (void)name;
    (void)buffer;
    (void)flag;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSCreateListenerW(u32 server, void* reserved, u32 reserved2,
                                u16* name, void* buffer, u32 flag) {
    (void)name;
    return WTSCreateListenerA(server, reserved, reserved2, nullptr, buffer, flag);
}

u32 MEW4GAPI WTSSetListenerSecurityA(u32 server, void* reserved, u32 reserved2,
                                     char* name, u32 info, void* descriptor) {
    (void)server;
    (void)reserved;
    (void)reserved2;
    (void)name;
    (void)info;
    (void)descriptor;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSSetListenerSecurityW(u32 server, void* reserved, u32 reserved2,
                                     u16* name, u32 info, void* descriptor) {
    (void)name;
    return WTSSetListenerSecurityA(server, reserved, reserved2, nullptr, info, descriptor);
}

u32 MEW4GAPI WTSGetListenerSecurityA(u32 server, void* reserved, u32 reserved2,
                                     char* name, u32 info, void* descriptor,
                                     u32 length, u32* needed) {
    (void)server;
    (void)reserved;
    (void)reserved2;
    (void)name;
    (void)info;
    (void)descriptor;
    (void)length;
    if (needed)
        *needed = 0;
    teb_set_last_error(kErrorCallNotImplemented);
    return FALSE_;
}

u32 MEW4GAPI WTSGetListenerSecurityW(u32 server, void* reserved, u32 reserved2,
                                     u16* name, u32 info, void* descriptor,
                                     u32 length, u32* needed) {
    (void)name;
    return WTSGetListenerSecurityA(server, reserved, reserved2, nullptr, info,
                                   descriptor, length, needed);
}

} // namespace

static const ModuleExport g_wtsapi32_exports[] = {
    {"WTSCloseServer", 0, (void*)&WTSCloseServer, nullptr},
    {"WTSConnectSessionA", 0, (void*)&WTSConnectSessionA, nullptr},
    {"WTSConnectSessionW", 0, (void*)&WTSConnectSessionW, nullptr},
    {"WTSCreateListenerA", 0, (void*)&WTSCreateListenerA, nullptr},
    {"WTSCreateListenerW", 0, (void*)&WTSCreateListenerW, nullptr},
    {"WTSDisconnectSession", 0, (void*)&WTSDisconnectSession, nullptr},
    {"WTSEnableChildSessions", 0, (void*)&WTSEnableChildSessions, nullptr},
    {"WTSEnumerateListenersA", 0, (void*)&WTSEnumerateListenersA, nullptr},
    {"WTSEnumerateListenersW", 0, (void*)&WTSEnumerateListenersW, nullptr},
    {"WTSEnumerateProcessesA", 0, (void*)&WTSEnumerateProcessesA, nullptr},
    {"WTSEnumerateProcessesExA", 0, (void*)&WTSEnumerateProcessesExA, nullptr},
    {"WTSEnumerateProcessesExW", 0, (void*)&WTSEnumerateProcessesExW, nullptr},
    {"WTSEnumerateProcessesW", 0, (void*)&WTSEnumerateProcessesW, nullptr},
    {"WTSEnumerateServersA", 0, (void*)&WTSEnumerateServersA, nullptr},
    {"WTSEnumerateServersW", 0, (void*)&WTSEnumerateServersW, nullptr},
    {"WTSEnumerateSessionsA", 0, (void*)&WTSEnumerateSessionsA, nullptr},
    {"WTSEnumerateSessionsExA", 0, (void*)&WTSEnumerateSessionsExA, nullptr},
    {"WTSEnumerateSessionsExW", 0, (void*)&WTSEnumerateSessionsExW, nullptr},
    {"WTSEnumerateSessionsW", 0, (void*)&WTSEnumerateSessionsW, nullptr},
    {"WTSFreeMemory", 0, (void*)&WTSFreeMemory, nullptr},
    {"WTSFreeMemoryExA", 0, (void*)&WTSFreeMemoryExA, nullptr},
    {"WTSFreeMemoryExW", 0, (void*)&WTSFreeMemoryExW, nullptr},
    {"WTSGetChildSessionId", 0, (void*)&WTSGetChildSessionId, nullptr},
    {"WTSGetListenerSecurityA", 0, (void*)&WTSGetListenerSecurityA, nullptr},
    {"WTSGetListenerSecurityW", 0, (void*)&WTSGetListenerSecurityW, nullptr},
    {"WTSIsChildSessionsEnabled", 0, (void*)&WTSIsChildSessionsEnabled, nullptr},
    {"WTSLogoffSession", 0, (void*)&WTSLogoffSession, nullptr},
    {"WTSOpenServerA", 0, (void*)&WTSOpenServerA, nullptr},
    {"WTSOpenServerExA", 0, (void*)&WTSOpenServerExA, nullptr},
    {"WTSOpenServerExW", 0, (void*)&WTSOpenServerExW, nullptr},
    {"WTSOpenServerW", 0, (void*)&WTSOpenServerW, nullptr},
    {"WTSQueryListenerConfigA", 0, (void*)&WTSQueryListenerConfigA, nullptr},
    {"WTSQueryListenerConfigW", 0, (void*)&WTSQueryListenerConfigW, nullptr},
    {"WTSQuerySessionInformationA", 0, (void*)&WTSQuerySessionInformationA, nullptr},
    {"WTSQuerySessionInformationW", 0, (void*)&WTSQuerySessionInformationW, nullptr},
    {"WTSQueryUserConfigA", 0, (void*)&WTSQueryUserConfigA, nullptr},
    {"WTSQueryUserConfigW", 0, (void*)&WTSQueryUserConfigW, nullptr},
    {"WTSQueryUserToken", 0, (void*)&WTSQueryUserToken, nullptr},
    {"WTSRegisterSessionNotification", 0, (void*)&WTSRegisterSessionNotification, nullptr},
    {"WTSRegisterSessionNotificationEx", 0, (void*)&WTSRegisterSessionNotificationEx, nullptr},
    {"WTSSendMessageA", 0, (void*)&WTSSendMessageA, nullptr},
    {"WTSSendMessageW", 0, (void*)&WTSSendMessageW, nullptr},
    {"WTSSetListenerSecurityA", 0, (void*)&WTSSetListenerSecurityA, nullptr},
    {"WTSSetListenerSecurityW", 0, (void*)&WTSSetListenerSecurityW, nullptr},
    {"WTSSetRenderHint", 0, (void*)&WTSSetRenderHint, nullptr},
    {"WTSSetSessionInformationA", 0, (void*)&WTSSetSessionInformationA, nullptr},
    {"WTSSetSessionInformationW", 0, (void*)&WTSSetSessionInformationW, nullptr},
    {"WTSSetUserConfigA", 0, (void*)&WTSSetUserConfigA, nullptr},
    {"WTSSetUserConfigW", 0, (void*)&WTSSetUserConfigW, nullptr},
    {"WTSShutdownSystem", 0, (void*)&WTSShutdownSystem, nullptr},
    {"WTSStartRemoteControlSessionA", 0, (void*)&WTSStartRemoteControlSessionA, nullptr},
    {"WTSStartRemoteControlSessionW", 0, (void*)&WTSStartRemoteControlSessionW, nullptr},
    {"WTSStopRemoteControlSession", 0, (void*)&WTSStopRemoteControlSession, nullptr},
    {"WTSTerminateProcess", 0, (void*)&WTSTerminateProcess, nullptr},
    {"WTSUnRegisterSessionNotification", 0, (void*)&WTSUnRegisterSessionNotification, nullptr},
    {"WTSUnRegisterSessionNotificationEx", 0, (void*)&WTSUnRegisterSessionNotificationEx, nullptr},
    {"WTSVirtualChannelClose", 0, (void*)&WTSVirtualChannelClose, nullptr},
    {"WTSVirtualChannelOpen", 0, (void*)&WTSVirtualChannelOpen, nullptr},
    {"WTSVirtualChannelOpenEx", 0, (void*)&WTSVirtualChannelOpenEx, nullptr},
    {"WTSVirtualChannelPurgeInput", 0, (void*)&WTSVirtualChannelPurgeInput, nullptr},
    {"WTSVirtualChannelPurgeOutput", 0, (void*)&WTSVirtualChannelPurgeOutput, nullptr},
    {"WTSVirtualChannelQuery", 0, (void*)&WTSVirtualChannelQuery, nullptr},
    {"WTSVirtualChannelRead", 0, (void*)&WTSVirtualChannelRead, nullptr},
    {"WTSVirtualChannelWrite", 0, (void*)&WTSVirtualChannelWrite, nullptr},
    {"WTSWaitSystemEvent", 0, (void*)&WTSWaitSystemEvent, nullptr},
};

void wtsapi32_init(void) {
    module_register_builtin("wtsapi32.dll", g_wtsapi32_exports,
                            (u32)ARRAY_SIZE(g_wtsapi32_exports), 0, nullptr);
}
