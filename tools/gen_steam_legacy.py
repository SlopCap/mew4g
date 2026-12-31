#!/usr/bin/env python3
"""Generate legacy (older Steamworks SDK) interface wrappers for the Steam bridge.

Older games (e.g. Sonic Mania's SteamClient017 context) request specific
interface versions such as SteamUser019 or STEAMUSERSTATS_INTERFACE_VERSION011.
Those versions have vtable layouts that differ from the latest flat header
(removed/added/reordered methods).  The host libsteam_api.so returns exact
version-specific implementations when asked for those version strings; these
generated guest-callable thunks forward old MSVC thiscall slots to the host
SysV vtable at the same slot (swapped for overload groups where MSVC emits
overloads in reverse order).

Run from the repository root: python3 tools/gen_steam_legacy.py
"""
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT_H = ROOT / "src/generated/steam_legacy_generated.h"
OUT_CPP = ROOT / "src/generated/steam_legacy_generated.cpp"
OUT_ASM = ROOT / "src/generated/steam_legacy_generated.S"

# (family, exact version string, [(method, guest stack bytes incl. hidden sret, sret, host vtable slot), ...])
IFACES = [
    ('User', 'SteamUser019', [
            ('GetHSteamUser', 0, False, 0),
            ('BLoggedOn', 0, False, 1),
            ('GetSteamID', 4, True, 2),
            ('InitiateGameConnection', 28, False, 3),
            ('TerminateGameConnection', 8, False, 4),
            ('TrackAppUsageEvent', 16, False, 5),
            ('GetUserDataFolder', 8, False, 6),
            ('StartVoiceRecording', 0, False, 7),
            ('StopVoiceRecording', 0, False, 8),
            ('GetAvailableVoice', 12, False, 9),
            ('GetVoice', 36, False, 10),
            ('DecompressVoice', 24, False, 11),
            ('GetVoiceOptimalSampleRate', 0, False, 12),
            ('GetAuthSessionTicket', 12, False, 13),
            ('BeginAuthSession', 16, False, 14),
            ('EndAuthSession', 8, False, 15),
            ('CancelAuthTicket', 4, False, 16),
            ('UserHasLicenseForApp', 12, False, 17),
            ('BIsBehindNAT', 0, False, 18),
            ('AdvertiseGame', 16, False, 19),
            ('RequestEncryptedAppTicket', 8, False, 20),
            ('GetEncryptedAppTicket', 12, False, 21),
            ('GetGameBadgeLevel', 8, False, 22),
            ('GetPlayerSteamLevel', 0, False, 23),
            ('RequestStoreAuthURL', 4, False, 24),
            ('BIsPhoneVerified', 0, False, 25),
            ('BIsTwoFactorEnabled', 0, False, 26),
            ('BIsPhoneIdentifying', 0, False, 27),
            ('BIsPhoneRequiringVerification', 0, False, 28)
    ]),
    ('Friends', 'SteamFriends015', [
            ('GetPersonaName', 0, False, 0),
            ('SetPersonaName', 4, False, 1),
            ('GetPersonaState', 0, False, 2),
            ('GetFriendCount', 4, False, 3),
            ('GetFriendByIndex', 12, True, 4),
            ('GetFriendRelationship', 8, False, 5),
            ('GetFriendPersonaState', 8, False, 6),
            ('GetFriendPersonaName', 8, False, 7),
            ('GetFriendGamePlayed', 12, False, 8),
            ('GetFriendPersonaNameHistory', 12, False, 9),
            ('GetFriendSteamLevel', 8, False, 10),
            ('GetPlayerNickname', 8, False, 11),
            ('GetFriendsGroupCount', 0, False, 12),
            ('GetFriendsGroupIDByIndex', 4, False, 13),
            ('GetFriendsGroupName', 4, False, 14),
            ('GetFriendsGroupMembersCount', 4, False, 15),
            ('GetFriendsGroupMembersList', 12, False, 16),
            ('HasFriend', 12, False, 17),
            ('GetClanCount', 0, False, 18),
            ('GetClanByIndex', 8, True, 19),
            ('GetClanName', 8, False, 20),
            ('GetClanTag', 8, False, 21),
            ('GetClanActivityCounts', 20, False, 22),
            ('DownloadClanActivityCounts', 8, False, 23),
            ('GetFriendCountFromSource', 8, False, 24),
            ('GetFriendFromSourceByIndex', 16, True, 25),
            ('IsUserInSource', 16, False, 26),
            ('SetInGameVoiceSpeaking', 12, False, 27),
            ('ActivateGameOverlay', 4, False, 28),
            ('ActivateGameOverlayToUser', 12, False, 29),
            ('ActivateGameOverlayToWebPage', 4, False, 30),
            ('ActivateGameOverlayToStore', 8, False, 31),
            ('SetPlayedWith', 8, False, 32),
            ('ActivateGameOverlayInviteDialog', 8, False, 33),
            ('GetSmallFriendAvatar', 8, False, 34),
            ('GetMediumFriendAvatar', 8, False, 35),
            ('GetLargeFriendAvatar', 8, False, 36),
            ('RequestUserInformation', 12, False, 37),
            ('RequestClanOfficerList', 8, False, 38),
            ('GetClanOwner', 12, True, 39),
            ('GetClanOfficerCount', 8, False, 40),
            ('GetClanOfficerByIndex', 16, True, 41),
            ('GetUserRestrictions', 0, False, 42),
            ('SetRichPresence', 8, False, 43),
            ('ClearRichPresence', 0, False, 44),
            ('GetFriendRichPresence', 12, False, 45),
            ('GetFriendRichPresenceKeyCount', 8, False, 46),
            ('GetFriendRichPresenceKeyByIndex', 12, False, 47),
            ('RequestFriendRichPresence', 8, False, 48),
            ('InviteUserToGame', 12, False, 49),
            ('GetCoplayFriendCount', 0, False, 50),
            ('GetCoplayFriend', 8, True, 51),
            ('GetFriendCoplayTime', 8, False, 52),
            ('GetFriendCoplayGame', 8, False, 53),
            ('JoinClanChatRoom', 8, False, 54),
            ('LeaveClanChatRoom', 8, False, 55),
            ('GetClanChatMemberCount', 8, False, 56),
            ('GetChatMemberByIndex', 16, True, 57),
            ('SendClanChatMessage', 12, False, 58),
            ('GetClanChatMessage', 28, False, 59),
            ('IsClanChatAdmin', 16, False, 60),
            ('IsClanChatWindowOpenInSteam', 8, False, 61),
            ('OpenClanChatWindowInSteam', 8, False, 62),
            ('CloseClanChatWindowInSteam', 8, False, 63),
            ('SetListenForFriendsMessages', 4, False, 64),
            ('ReplyToFriendMessage', 12, False, 65),
            ('GetFriendMessage', 24, False, 66),
            ('GetFollowerCount', 8, False, 67),
            ('IsFollowing', 8, False, 68),
            ('EnumerateFollowingList', 4, False, 69),
            ('IsClanPublic', 8, False, 70),
            ('IsClanOfficialGameGroup', 8, False, 71)
    ]),
    ('Utils', 'SteamUtils009', [
            ('GetSecondsSinceAppActive', 0, False, 0),
            ('GetSecondsSinceComputerActive', 0, False, 1),
            ('GetConnectedUniverse', 0, False, 2),
            ('GetServerRealTime', 0, False, 3),
            ('GetIPCountry', 0, False, 4),
            ('GetImageSize', 12, False, 5),
            ('GetImageRGBA', 12, False, 6),
            ('GetCSERIPPort', 8, False, 7),
            ('GetCurrentBatteryPower', 0, False, 8),
            ('GetAppID', 0, False, 9),
            ('SetOverlayNotificationPosition', 4, False, 10),
            ('IsAPICallCompleted', 12, False, 11),
            ('GetAPICallFailureReason', 8, False, 12),
            ('GetAPICallResult', 24, False, 13),
            ('RunFrame', 0, False, 14),
            ('GetIPCCallCount', 0, False, 15),
            ('SetWarningMessageHook', 4, False, 16),
            ('IsOverlayEnabled', 0, False, 17),
            ('BOverlayNeedsPresent', 0, False, 18),
            ('CheckFileSignature', 4, False, 19),
            ('ShowGamepadTextInput', 20, False, 20),
            ('GetEnteredGamepadTextLength', 0, False, 21),
            ('GetEnteredGamepadTextInput', 8, False, 22),
            ('GetSteamUILanguage', 0, False, 23),
            ('IsSteamRunningInVR', 0, False, 24),
            ('SetOverlayNotificationInset', 8, False, 25),
            ('IsSteamInBigPictureMode', 0, False, 26),
            ('StartVRDashboard', 0, False, 27),
            ('IsVRHeadsetStreamingEnabled', 0, False, 28),
            ('SetVRHeadsetStreamingEnabled', 4, False, 29),
            ('IsSteamChinaLauncher', 0, False, 30),
            ('InitFilterText', 0, False, 31),
            ('FilterText', 16, False, 32),
            ('GetIPv6ConnectivityState', 4, False, 33)
    ]),
    ('Matchmaking', 'SteamMatchMaking009', [
            ('GetFavoriteGameCount', 0, False, 0),
            ('GetFavoriteGame', 28, False, 1),
            ('AddFavoriteGame', 24, False, 2),
            ('RemoveFavoriteGame', 20, False, 3),
            ('RequestLobbyList', 0, False, 4),
            ('AddRequestLobbyListStringFilter', 12, False, 5),
            ('AddRequestLobbyListNumericalFilter', 12, False, 6),
            ('AddRequestLobbyListNearValueFilter', 8, False, 7),
            ('AddRequestLobbyListFilterSlotsAvailable', 4, False, 8),
            ('AddRequestLobbyListDistanceFilter', 4, False, 9),
            ('AddRequestLobbyListResultCountFilter', 4, False, 10),
            ('AddRequestLobbyListCompatibleMembersFilter', 8, False, 11),
            ('GetLobbyByIndex', 8, True, 12),
            ('CreateLobby', 8, False, 13),
            ('JoinLobby', 8, False, 14),
            ('LeaveLobby', 8, False, 15),
            ('InviteUserToLobby', 16, False, 16),
            ('GetNumLobbyMembers', 8, False, 17),
            ('GetLobbyMemberByIndex', 16, True, 18),
            ('GetLobbyData', 12, False, 19),
            ('SetLobbyData', 16, False, 20),
            ('GetLobbyDataCount', 8, False, 21),
            ('GetLobbyDataByIndex', 28, False, 22),
            ('DeleteLobbyData', 12, False, 23),
            ('GetLobbyMemberData', 20, False, 24),
            ('SetLobbyMemberData', 16, False, 25),
            ('SendLobbyChatMsg', 16, False, 26),
            ('GetLobbyChatEntry', 28, False, 27),
            ('RequestLobbyData', 8, False, 28),
            ('SetLobbyGameServer', 24, False, 29),
            ('GetLobbyGameServer', 20, False, 30),
            ('SetLobbyMemberLimit', 12, False, 31),
            ('GetLobbyMemberLimit', 8, False, 32),
            ('SetLobbyType', 12, False, 33),
            ('SetLobbyJoinable', 12, False, 34),
            ('GetLobbyOwner', 12, True, 35),
            ('SetLobbyOwner', 16, False, 36),
            ('SetLinkedLobby', 16, False, 37)
    ]),
    ('MatchmakingServers', 'SteamMatchMakingServers002', [
            ('RequestInternetServerList', 16, False, 0),
            ('RequestLANServerList', 8, False, 1),
            ('RequestFriendsServerList', 16, False, 2),
            ('RequestFavoritesServerList', 16, False, 3),
            ('RequestHistoryServerList', 16, False, 4),
            ('RequestSpectatorServerList', 16, False, 5),
            ('ReleaseRequest', 4, False, 6),
            ('GetServerDetails', 8, False, 7),
            ('CancelQuery', 4, False, 8),
            ('RefreshQuery', 4, False, 9),
            ('IsRefreshing', 4, False, 10),
            ('GetServerCount', 4, False, 11),
            ('RefreshServer', 8, False, 12),
            ('PingServer', 12, False, 13),
            ('PlayerDetails', 12, False, 14),
            ('ServerRules', 12, False, 15),
            ('CancelServerQuery', 4, False, 16)
    ]),
    ('UserStats', 'STEAMUSERSTATS_INTERFACE_VERSION011', [
            ('RequestCurrentStats', 0, False, 0),
            ('GetStat_2', 8, False, 2),
            ('GetStat', 8, False, 1),
            ('SetStat_2', 8, False, 4),
            ('SetStat', 8, False, 3),
            ('UpdateAvgRateStat', 16, False, 5),
            ('GetAchievement', 8, False, 6),
            ('SetAchievement', 4, False, 7),
            ('ClearAchievement', 4, False, 8),
            ('GetAchievementAndUnlockTime', 12, False, 9),
            ('StoreStats', 0, False, 10),
            ('GetAchievementIcon', 4, False, 11),
            ('GetAchievementDisplayAttribute', 8, False, 12),
            ('IndicateAchievementProgress', 12, False, 13),
            ('GetNumAchievements', 0, False, 14),
            ('GetAchievementName', 4, False, 15),
            ('RequestUserStats', 8, False, 16),
            ('GetUserStat_2', 16, False, 18),
            ('GetUserStat', 16, False, 17),
            ('GetUserAchievement', 16, False, 19),
            ('GetUserAchievementAndUnlockTime', 20, False, 20),
            ('ResetAllStats', 4, False, 21),
            ('FindOrCreateLeaderboard', 12, False, 22),
            ('FindLeaderboard', 4, False, 23),
            ('GetLeaderboardName', 8, False, 24),
            ('GetLeaderboardEntryCount', 8, False, 25),
            ('GetLeaderboardSortMethod', 8, False, 26),
            ('GetLeaderboardDisplayType', 8, False, 27),
            ('DownloadLeaderboardEntries', 20, False, 28),
            ('DownloadLeaderboardEntriesForUsers', 16, False, 29),
            ('GetDownloadedLeaderboardEntry', 24, False, 30),
            ('UploadLeaderboardScore', 24, False, 31),
            ('AttachLeaderboardUGC', 16, False, 32),
            ('GetNumberOfCurrentPlayers', 0, False, 33),
            ('RequestGlobalAchievementPercentages', 0, False, 34),
            ('GetMostAchievedAchievementInfo', 16, False, 35),
            ('GetNextMostAchievedAchievementInfo', 20, False, 36),
            ('GetAchievementAchievedPercent', 8, False, 37),
            ('RequestGlobalStats', 4, False, 38),
            ('GetGlobalStat_2', 8, False, 40),
            ('GetGlobalStat', 8, False, 39),
            ('GetGlobalStatHistory_2', 12, False, 42),
            ('GetGlobalStatHistory', 12, False, 41)
    ]),
    ('Apps', 'STEAMAPPS_INTERFACE_VERSION008', [
            ('BIsSubscribed', 0, False, 0),
            ('BIsLowViolence', 0, False, 1),
            ('BIsCybercafe', 0, False, 2),
            ('BIsVACBanned', 0, False, 3),
            ('GetCurrentGameLanguage', 0, False, 4),
            ('GetAvailableGameLanguages', 0, False, 5),
            ('BIsSubscribedApp', 4, False, 6),
            ('BIsDlcInstalled', 4, False, 7),
            ('GetEarliestPurchaseUnixTime', 4, False, 8),
            ('BIsSubscribedFromFreeWeekend', 0, False, 9),
            ('GetDLCCount', 0, False, 10),
            ('BGetDLCDataByIndex', 20, False, 11),
            ('InstallDLC', 4, False, 12),
            ('UninstallDLC', 4, False, 13),
            ('RequestAppProofOfPurchaseKey', 4, False, 14),
            ('GetCurrentBetaName', 8, False, 15),
            ('MarkContentCorrupt', 4, False, 16),
            ('GetInstalledDepots', 12, False, 17),
            ('GetAppInstallDir', 12, False, 18),
            ('BIsAppInstalled', 4, False, 19),
            ('GetAppOwner', 4, True, 20),
            ('GetLaunchQueryParam', 4, False, 21),
            ('GetDlcDownloadProgress', 12, False, 22),
            ('GetAppBuildId', 0, False, 23),
            ('RequestAllProofOfPurchaseKeys', 0, False, 24),
            ('GetFileDetails', 4, False, 25),
            ('GetLaunchCommandLine', 8, False, 26),
            ('BIsSubscribedFromFamilySharing', 0, False, 27),
            ('BIsTimedTrial', 8, False, 28),
            ('SetDlcContext', 4, False, 29),
            ('GetNumBetas', 8, False, 30),
            ('GetBetaInfo', 28, False, 31),
            ('SetActiveBeta', 4, False, 32)
    ]),
    ('Networking', 'SteamNetworking005', [
            ('SendP2PPacket', 24, False, 0),
            ('IsP2PPacketAvailable', 8, False, 1),
            ('ReadP2PPacket', 20, False, 2),
            ('AcceptP2PSessionWithUser', 8, False, 3),
            ('CloseP2PSessionWithUser', 8, False, 4),
            ('CloseP2PChannelWithUser', 12, False, 5),
            ('GetP2PSessionState', 12, False, 6),
            ('AllowP2PPacketRelay', 4, False, 7),
            ('CreateListenSocket', 16, False, 8),
            ('CreateP2PConnectionSocket', 20, False, 9),
            ('CreateConnectionSocket', 12, False, 10),
            ('DestroySocket', 8, False, 11),
            ('DestroyListenSocket', 8, False, 12),
            ('SendDataOnSocket', 16, False, 13),
            ('IsDataAvailableOnSocket', 8, False, 14),
            ('RetrieveDataFromSocket', 16, False, 15),
            ('IsDataAvailable', 12, False, 16),
            ('RetrieveData', 20, False, 17),
            ('GetSocketInfo', 20, False, 18),
            ('GetListenSocketInfo', 12, False, 19),
            ('GetSocketConnectionType', 4, False, 20),
            ('GetMaxPacketSize', 4, False, 21)
    ]),
    ('RemoteStorage', 'STEAMREMOTESTORAGE_INTERFACE_VERSION014', [
            ('FileWrite', 12, False, 0),
            ('FileRead', 12, False, 1),
            ('FileWriteAsync', 12, False, 2),
            ('FileReadAsync', 12, False, 3),
            ('FileReadAsyncComplete', 16, False, 4),
            ('FileForget', 4, False, 5),
            ('FileDelete', 4, False, 6),
            ('FileShare', 4, False, 7),
            ('SetSyncPlatforms', 8, False, 8),
            ('FileWriteStreamOpen', 4, False, 9),
            ('FileWriteStreamWriteChunk', 16, False, 10),
            ('FileWriteStreamClose', 8, False, 11),
            ('FileWriteStreamCancel', 8, False, 12),
            ('FileExists', 4, False, 13),
            ('FilePersisted', 4, False, 14),
            ('GetFileSize', 4, False, 15),
            ('GetFileTimestamp', 4, False, 16),
            ('GetSyncPlatforms', 4, False, 17),
            ('GetFileCount', 0, False, 18),
            ('GetFileNameAndSize', 8, False, 19),
            ('GetQuota', 8, False, 20),
            ('IsCloudEnabledForAccount', 0, False, 21),
            ('IsCloudEnabledForApp', 0, False, 22),
            ('SetCloudEnabledForApp', 4, False, 23),
            ('UGCDownload', 12, False, 24),
            ('GetUGCDownloadProgress', 16, False, 25),
            ('GetUGCDetails', 24, False, 26),
            ('UGCRead', 24, False, 27),
            ('GetCachedUGCCount', 0, False, 28),
            ('GetCachedUGCHandle', 4, False, 29),
            ('PublishWorkshopFile', 32, False, 30),
            ('CreatePublishedFileUpdateRequest', 8, False, 31),
            ('UpdatePublishedFileFile', 12, False, 32),
            ('UpdatePublishedFilePreviewFile', 12, False, 33),
            ('UpdatePublishedFileTitle', 12, False, 34),
            ('UpdatePublishedFileDescription', 12, False, 35),
            ('UpdatePublishedFileVisibility', 12, False, 36),
            ('UpdatePublishedFileTags', 12, False, 37),
            ('CommitPublishedFileUpdate', 8, False, 38),
            ('GetPublishedFileDetails', 12, False, 39),
            ('DeletePublishedFile', 8, False, 40),
            ('EnumerateUserPublishedFiles', 4, False, 41),
            ('SubscribePublishedFile', 8, False, 42),
            ('EnumerateUserSubscribedFiles', 4, False, 43),
            ('UnsubscribePublishedFile', 8, False, 44),
            ('UpdatePublishedFileSetChangeDescription', 12, False, 45),
            ('GetPublishedItemVoteDetails', 8, False, 46),
            ('UpdateUserPublishedItemVote', 12, False, 47),
            ('GetUserPublishedItemVoteDetails', 8, False, 48),
            ('EnumerateUserSharedWorkshopFiles', 20, False, 49),
            ('PublishVideo', 36, False, 50),
            ('SetUserPublishedFileAction', 12, False, 51),
            ('EnumeratePublishedFilesByUserAction', 8, False, 52),
            ('EnumeratePublishedWorkshopFiles', 24, False, 53),
            ('UGCDownloadToLocation', 16, False, 54)
    ]),
    ('Screenshots', 'STEAMSCREENSHOTS_INTERFACE_VERSION003', [
            ('WriteScreenshot', 16, False, 0),
            ('AddScreenshotToLibrary', 16, False, 1),
            ('TriggerScreenshot', 0, False, 2),
            ('HookScreenshots', 4, False, 3),
            ('SetLocation', 8, False, 4),
            ('TagUser', 12, False, 5),
            ('TagPublishedFile', 12, False, 6),
            ('IsScreenshotsHooked', 0, False, 7),
            ('AddVRScreenshotToLibrary', 12, False, 8)
    ]),
    ('HTTP', 'STEAMHTTP_INTERFACE_VERSION002', [
            ('CreateHTTPRequest', 8, False, 0),
            ('SetHTTPRequestContextValue', 12, False, 1),
            ('SetHTTPRequestNetworkActivityTimeout', 8, False, 2),
            ('SetHTTPRequestHeaderValue', 12, False, 3),
            ('SetHTTPRequestGetOrPostParameter', 12, False, 4),
            ('SendHTTPRequest', 8, False, 5),
            ('SendHTTPRequestAndStreamResponse', 8, False, 6),
            ('DeferHTTPRequest', 4, False, 7),
            ('PrioritizeHTTPRequest', 4, False, 8),
            ('GetHTTPResponseHeaderSize', 12, False, 9),
            ('GetHTTPResponseHeaderValue', 16, False, 10),
            ('GetHTTPResponseBodySize', 8, False, 11),
            ('GetHTTPResponseBodyData', 12, False, 12),
            ('GetHTTPStreamingResponseBodyData', 16, False, 13),
            ('ReleaseHTTPRequest', 4, False, 14),
            ('GetHTTPDownloadProgressPct', 8, False, 15),
            ('SetHTTPRequestRawPostBody', 16, False, 16),
            ('CreateCookieContainer', 4, False, 17),
            ('ReleaseCookieContainer', 4, False, 18),
            ('SetCookie', 16, False, 19),
            ('SetHTTPRequestCookieContainer', 8, False, 20),
            ('SetHTTPRequestUserAgentInfo', 8, False, 21),
            ('SetHTTPRequestRequiresVerifiedCertificate', 8, False, 22),
            ('SetHTTPRequestAbsoluteTimeoutMS', 8, False, 23),
            ('GetHTTPRequestWasTimedOut', 8, False, 24)
    ]),
    ('Controller', 'SteamController006', [
            ('Init', 0, False, 0),
            ('Shutdown', 0, False, 1),
            ('RunFrame', 0, False, 2),
            ('GetConnectedControllers', 4, False, 3),
            ('ShowBindingPanel', 8, False, 4),
            ('GetActionSetHandle', 4, False, 5),
            ('ActivateActionSet', 16, False, 6),
            ('GetCurrentActionSet', 8, False, 7),
            ('ActivateActionSetLayer', 16, False, 8),
            ('DeactivateActionSetLayer', 16, False, 9),
            ('DeactivateAllActionSetLayers', 8, False, 10),
            ('GetActiveActionSetLayers', 12, False, 11),
            ('GetDigitalActionHandle', 4, False, 12),
            ('GetDigitalActionData', 20, True, 13),
            ('GetDigitalActionOrigins', 28, False, 14),
            ('GetAnalogActionHandle', 4, False, 15),
            ('GetAnalogActionData', 20, True, 16),
            ('GetAnalogActionOrigins', 28, False, 17),
            ('StopAnalogActionMomentum', 16, False, 18),
            ('TriggerHapticPulse', 16, False, 19),
            ('TriggerRepeatedHapticPulse', 28, False, 20),
            ('TriggerVibration', 16, False, 21),
            ('SetLEDColor', 24, False, 22),
            ('GetGamepadIndexForController', 8, False, 23),
            ('GetControllerForGamepadIndex', 4, False, 24),
            ('GetMotionData', 12, True, 25),
            ('ShowDigitalActionOrigins', 28, False, 26),
            ('ShowAnalogActionOrigins', 28, False, 27),
            ('GetStringForActionOrigin', 4, False, 28),
            ('GetGlyphForActionOrigin', 4, False, 29),
            ('GetInputTypeForHandle', 8, False, 30)
    ]),
    ('UGC', 'STEAMUGC_INTERFACE_VERSION010', [
            ('CreateQueryUserUGCRequest', 28, False, 0),
            ('CreateQueryAllUGCRequest', 20, False, 1),
            ('CreateQueryUGCDetailsRequest', 8, False, 2),
            ('SendQueryUGCRequest', 8, False, 3),
            ('GetQueryUGCResult', 16, False, 4),
            ('GetQueryUGCPreviewURL', 20, False, 5),
            ('GetQueryUGCMetadata', 20, False, 6),
            ('GetQueryUGCChildren', 20, False, 7),
            ('GetQueryUGCStatistic', 20, False, 8),
            ('GetQueryUGCNumAdditionalPreviews', 12, False, 9),
            ('GetQueryUGCAdditionalPreview', 36, False, 10),
            ('GetQueryUGCNumKeyValueTags', 12, False, 11),
            ('GetQueryUGCKeyValueTag', 32, False, 12),
            ('ReleaseQueryUGCRequest', 8, False, 13),
            ('AddRequiredTag', 12, False, 14),
            ('AddExcludedTag', 12, False, 15),
            ('SetReturnOnlyIDs', 12, False, 16),
            ('SetReturnKeyValueTags', 12, False, 17),
            ('SetReturnLongDescription', 12, False, 18),
            ('SetReturnMetadata', 12, False, 19),
            ('SetReturnChildren', 12, False, 20),
            ('SetReturnAdditionalPreviews', 12, False, 21),
            ('SetReturnTotalOnly', 12, False, 22),
            ('SetReturnPlaytimeStats', 12, False, 23),
            ('SetLanguage', 12, False, 24),
            ('SetAllowCachedResponse', 12, False, 25),
            ('SetCloudFileNameFilter', 12, False, 26),
            ('SetMatchAnyTag', 12, False, 27),
            ('SetSearchText', 12, False, 28),
            ('SetRankedByTrendDays', 12, False, 29),
            ('AddRequiredKeyValueTag', 16, False, 30),
            ('RequestUGCDetails', 12, False, 31),
            ('CreateItem', 8, False, 32),
            ('StartItemUpdate', 12, False, 33),
            ('SetItemTitle', 12, False, 34),
            ('SetItemDescription', 12, False, 35),
            ('SetItemUpdateLanguage', 12, False, 36),
            ('SetItemMetadata', 12, False, 37),
            ('SetItemVisibility', 12, False, 38),
            ('SetItemTags', 12, False, 39),
            ('SetItemContent', 12, False, 40),
            ('SetItemPreview', 12, False, 41),
            ('RemoveItemKeyValueTags', 12, False, 42),
            ('AddItemKeyValueTag', 16, False, 43),
            ('AddItemPreviewFile', 16, False, 44),
            ('AddItemPreviewVideo', 12, False, 45),
            ('UpdateItemPreviewFile', 16, False, 46),
            ('UpdateItemPreviewVideo', 16, False, 47),
            ('RemoveItemPreview', 12, False, 48),
            ('SubmitItemUpdate', 12, False, 49),
            ('GetItemUpdateProgress', 16, False, 50),
            ('SetUserItemVote', 12, False, 51),
            ('GetUserItemVote', 8, False, 52),
            ('AddItemToFavorites', 12, False, 53),
            ('RemoveItemFromFavorites', 12, False, 54),
            ('SubscribeItem', 8, False, 55),
            ('UnsubscribeItem', 8, False, 56),
            ('GetNumSubscribedItems', 0, False, 57),
            ('GetSubscribedItems', 8, False, 58),
            ('GetItemState', 8, False, 59),
            ('GetItemInstallInfo', 24, False, 60),
            ('GetItemDownloadInfo', 16, False, 61),
            ('DownloadItem', 12, False, 62),
            ('BInitWorkshopForGameServer', 8, False, 63),
            ('SuspendDownloads', 4, False, 64),
            ('StartPlaytimeTracking', 8, False, 65),
            ('StopPlaytimeTracking', 8, False, 66),
            ('StopPlaytimeTrackingForAllItems', 0, False, 67),
            ('AddDependency', 16, False, 68),
            ('RemoveDependency', 16, False, 69),
            ('AddAppDependency', 12, False, 70),
            ('RemoveAppDependency', 12, False, 71),
            ('GetAppDependencies', 8, False, 72),
            ('DeleteItem', 8, False, 73)
    ]),
    ('AppList', 'STEAMAPPLIST_INTERFACE_VERSION001', [
            ('GetNumInstalledApps', 0, False, 0),
            ('GetInstalledApps', 8, False, 1),
            ('GetAppName', 12, False, 2),
            ('GetAppInstallDir', 12, False, 3),
            ('GetAppBuildId', 4, False, 4)
    ]),
    ('Music', 'STEAMMUSIC_INTERFACE_VERSION001', [
            ('BIsEnabled', 0, False, 0),
            ('BIsPlaying', 0, False, 1),
            ('GetPlaybackStatus', 0, False, 2),
            ('Play', 0, False, 3),
            ('Pause', 0, False, 4),
            ('PlayPrevious', 0, False, 5),
            ('PlayNext', 0, False, 6),
            ('SetVolume', 4, False, 7),
            ('GetVolume', 0, False, 8)
    ]),
    ('MusicRemote', 'STEAMMUSICREMOTE_INTERFACE_VERSION001', [
            ('RegisterSteamMusicRemote', 4, False, 0),
            ('DeregisterSteamMusicRemote', 0, False, 1),
            ('BIsCurrentMusicRemote', 0, False, 2),
            ('BActivationSuccess', 4, False, 3),
            ('SetDisplayName', 4, False, 4),
            ('SetPNGIcon_64x64', 8, False, 5),
            ('EnablePlayPrevious', 4, False, 6),
            ('EnablePlayNext', 4, False, 7),
            ('EnableShuffled', 4, False, 8),
            ('EnableLooped', 4, False, 9),
            ('EnableQueue', 4, False, 10),
            ('EnablePlaylists', 4, False, 11),
            ('UpdatePlaybackStatus', 4, False, 12),
            ('UpdateShuffled', 4, False, 13),
            ('UpdateLooped', 4, False, 14),
            ('UpdateVolume', 4, False, 15),
            ('CurrentEntryWillChange', 0, False, 16),
            ('CurrentEntryIsAvailable', 4, False, 17),
            ('UpdateCurrentEntryText', 4, False, 18),
            ('UpdateCurrentEntryElapsedSeconds', 4, False, 19),
            ('UpdateCurrentEntryCoverArt', 8, False, 20),
            ('CurrentEntryDidChange', 0, False, 21),
            ('QueueWillChange', 0, False, 22),
            ('ResetQueueEntries', 0, False, 23),
            ('SetQueueEntry', 12, False, 24),
            ('SetCurrentQueueEntry', 4, False, 25),
            ('QueueDidChange', 0, False, 26),
            ('PlaylistWillChange', 0, False, 27),
            ('ResetPlaylistEntries', 0, False, 28),
            ('SetPlaylistEntry', 12, False, 29),
            ('SetCurrentPlaylistEntry', 4, False, 30),
            ('PlaylistDidChange', 0, False, 31)
    ]),
    ('HTMLSurface', 'STEAMHTMLSURFACE_INTERFACE_VERSION_004', [
            # Itanium ABI reserves slots 0 (D1) and 1 (D0) for virtual dtors,
            # shifting all subsequent methods by +1 relative to MSVC's vtable.
            ('destructor', 4, False, 0),
            ('Init', 0, False, 2),
            ('Shutdown', 0, False, 3),
            ('CreateBrowser', 8, False, 4),
            ('RemoveBrowser', 4, False, 5),
            ('LoadURL', 12, False, 6),
            ('SetSize', 12, False, 7),
            ('StopLoad', 4, False, 8),
            ('Reload', 4, False, 9),
            ('GoBack', 4, False, 10),
            ('GoForward', 4, False, 11),
            ('AddHeader', 12, False, 12),
            ('ExecuteJavascript', 8, False, 13),
            ('MouseUp', 8, False, 14),
            ('MouseDown', 8, False, 15),
            ('MouseDoubleClick', 8, False, 16),
            ('MouseMove', 12, False, 17),
            ('MouseWheel', 8, False, 18),
            ('KeyDown', 12, False, 19),
            ('KeyUp', 12, False, 20),
            ('KeyChar', 12, False, 21),
            ('SetHorizontalScroll', 8, False, 22),
            ('SetVerticalScroll', 8, False, 23),
            ('SetKeyFocus', 8, False, 24),
            ('ViewSource', 4, False, 25),
            ('CopyToClipboard', 4, False, 26),
            ('PasteFromClipboard', 4, False, 27),
            ('Find', 16, False, 28),
            ('StopFind', 4, False, 29),
            ('GetLinkAtPosition', 12, False, 30),
            ('SetCookie', 28, False, 31),
            ('SetPageScaleFactor', 16, False, 32),
            ('SetBackgroundMode', 8, False, 33),
            ('SetDPIScalingFactor', 8, False, 34),
            ('AllowStartRequest', 8, False, 35),
            ('JSDialogResponse', 8, False, 36),
            ('FileLoadDialogResponse', 8, False, 37)
    ]),
    ('Inventory', 'STEAMINVENTORY_INTERFACE_V002', [
            ('GetResultStatus', 4, False, 0),
            ('GetResultItems', 12, False, 1),
            ('GetResultItemProperty', 20, False, 2),
            ('GetResultTimestamp', 4, False, 3),
            ('CheckResultSteamID', 12, False, 4),
            ('DestroyResult', 4, False, 5),
            ('GetAllItems', 4, False, 6),
            ('GetItemsByID', 12, False, 7),
            ('SerializeResult', 12, False, 8),
            ('DeserializeResult', 16, False, 9),
            ('GenerateItems', 16, False, 10),
            ('GrantPromoItems', 4, False, 11),
            ('AddPromoItem', 8, False, 12),
            ('AddPromoItems', 12, False, 13),
            ('ConsumeItem', 16, False, 14),
            ('ExchangeItems', 28, False, 15),
            ('TransferItemQuantity', 24, False, 16),
            ('SendItemDropHeartbeat', 0, False, 17),
            ('TriggerItemDrop', 8, False, 18),
            ('TradeItems', 36, False, 19),
            ('LoadItemDefinitions', 0, False, 20),
            ('GetItemDefinitionIDs', 8, False, 21),
            ('GetItemDefinitionProperty', 16, False, 22),
            ('RequestEligiblePromoItemDefinitionsIDs', 8, False, 23),
            ('GetEligiblePromoItemDefinitionIDs', 16, False, 24),
            ('StartPurchase', 12, False, 25),
            ('RequestPrices', 0, False, 26),
            ('GetNumItemsWithPrices', 0, False, 27),
            ('GetItemsWithPrices', 12, False, 28),
            ('GetItemPrice', 8, False, 29),
            ('StartUpdateProperties', 0, False, 30),
            ('RemoveProperty', 20, False, 31),
            ('SetProperty_4', 24, False, 35),
            ('SetProperty_3', 28, False, 34),
            ('SetProperty_2', 24, False, 33),
            ('SetProperty', 24, False, 32),
            ('SubmitUpdateProperties', 12, False, 36)
    ]),
    ('Video', 'STEAMVIDEO_INTERFACE_V002', [
            ('GetVideoURL', 4, False, 0),
            ('IsBroadcasting', 4, False, 1),
            ('GetOPFSettings', 4, False, 2),
            ('GetOPFStringForApp', 12, False, 3)
    ]),
    ('ParentalSettings', 'STEAMPARENTALSETTINGS_INTERFACE_VERSION001', [
            ('BIsParentalLockEnabled', 0, False, 0),
            ('BIsParentalLockLocked', 0, False, 1),
            ('BIsAppBlocked', 4, False, 2),
            ('BIsAppInBlockList', 4, False, 3),
            ('BIsFeatureBlocked', 4, False, 4),
            ('BIsFeatureInBlockList', 4, False, 5)
    ]),
    ('UnifiedMessages', 'STEAMUNIFIEDMESSAGES_INTERFACE_VERSION001', [
            ('SendMethod', 20, False, 0),
            ('GetMethodResponseInfo', 16, False, 1),
            ('GetMethodResponseData', 20, False, 2),
            ('ReleaseMethod', 8, False, 3),
            ('SendNotification', 12, False, 4)
    ]),
]

# ---------- generate header
h = []
h.append("// Generated by tools/gen_steam_legacy.py. Do not edit.")
h.append("#pragma once")
h.append('#include "core/common.h"')
h.append("")
h.append("struct SteamLegacyIfaceDesc {")
h.append("    const char* version;")
h.append("    const char* name;")
h.append("    void* vtable;")
h.append("    u32 slot_count;")
h.append("};")
h.append("")
h.append("extern const SteamLegacyIfaceDesc g_steam_legacy_ifaces[];")
h.append("extern const u32 g_steam_legacy_iface_count;")
h.append("")
h.append("// Returns the legacy interface descriptor for an exact interface version string.")
h.append("const SteamLegacyIfaceDesc* steam_legacy_find(const char* version);")
OUT_H.write_text("\n".join(h) + "\n")

# ---------- generate cpp
c = []
c.append("// Generated by tools/gen_steam_legacy.py. Do not edit.")
c.append('#include "generated/steam_legacy_generated.h"')
c.append("#include <string.h>")
c.append("")
c.append('extern "C" {')
stub_id = 0
stub_map = []
for family, ver, entries in IFACES:
    ids = list(range(stub_id, stub_id + len(entries)))
    stub_id += len(entries)
    stub_map.append(ids)
for i in range(stub_id):
    c.append(f"    extern void steam_legacy_stub_{i}();")
c.append("}")
c.append("")
for (family, ver, entries), ids in zip(IFACES, stub_map):
    cname = family + "_" + re.sub(r"[^A-Za-z0-9_]", "_", ver)
    c.append(f"static void* g_steam_legacy_vtbl_{cname}[] = {{")
    for sid in ids:
        c.append(f"    (void*)&steam_legacy_stub_{sid},")
    c.append("};")
    c.append("")
c.append("const SteamLegacyIfaceDesc g_steam_legacy_ifaces[] = {")
for family, ver, entries in IFACES:
    cname = family + "_" + re.sub(r"[^A-Za-z0-9_]", "_", ver)
    c.append(f'    {{"{ver}", "{family}", (void*)g_steam_legacy_vtbl_{cname}, {len(entries)}u}},')
c.append("};")
c.append("const u32 g_steam_legacy_iface_count = (u32)(sizeof(g_steam_legacy_ifaces) / sizeof(g_steam_legacy_ifaces[0]));")
c.append("")
c.append("const SteamLegacyIfaceDesc* steam_legacy_find(const char* version) {")
c.append("    if (!version) return nullptr;")
c.append("    for (u32 i = 0; i < g_steam_legacy_iface_count; i++)")
c.append("        if (strcasecmp(g_steam_legacy_ifaces[i].version, version) == 0)")
c.append("            return &g_steam_legacy_ifaces[i];")
c.append("    return nullptr;")
c.append("}")
OUT_CPP.write_text("\n".join(c) + "\n")

# ---------- generate assembly
a = []
a.append("// Generated by tools/gen_steam_legacy.py. Do not edit.")
a.append("\t.text")
sid = 0
for family, ver, entries in IFACES:
    for name, total, sret, host in entries:
        explicit = total - (4 if sret else 0)
        host_total = 4 + (4 if sret else 0) + explicit
        a.append(f"\t.globl steam_legacy_stub_{sid}")
        a.append(f"\t.type steam_legacy_stub_{sid}, @function")
        a.append(f"steam_legacy_stub_{sid}:")
        a.append("\tpushl %ebp")
        a.append("\tpushl %esi")
        a.append("\tpushl %ebx")
        a.append("\tleal 12(%esp), %ebp")
        a.append("\tmovl (%ebp), %esi")
        a.append("\tmovl %ecx, %eax")
        a.append("\tmovl 4(%eax), %eax")
        a.append("\tmovl (%eax), %edx")
        a.append(f"\tmovl {host * 4}(%edx), %ebx")
        a.append("\tmovl %esp, %ecx")
        a.append(f"\tsubl ${host_total + 15}, %ecx")
        a.append("\tandl $-16, %ecx")
        a.append("\tmovl %ecx, %esp")
        if sret:
            a.append("\tmovl 4(%ebp), %ecx")
            a.append("\tmovl %ecx, 0(%esp)")
            a.append("\tmovl %eax, 4(%esp)")
            base_guest, base_host = 8, 8
        else:
            a.append("\tmovl %eax, 0(%esp)")
            base_guest, base_host = 4, 4
        for off in range(0, explicit, 4):
            a.append(f"\tmovl {base_guest + off}(%ebp), %ecx")
            a.append(f"\tmovl %ecx, {base_host + off}(%esp)")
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
        a.append("\tcall *%ebx")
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
        if sret:
            a.append("\tmovl 4(%ebp), %ecx")
            a.append("\tmovl %ecx, %eax")
        a.append("\tmovl %esi, %ecx")
        a.append("\tleal -12(%ebp), %esp")
        a.append("\tpopl %ebx")
        a.append("\tpopl %esi")
        a.append("\tpopl %ebp")
        a.append(f"\taddl ${total + 4}, %esp")
        a.append("\tpushl %ecx")
        a.append("\tret")
        a.append(f"\t.size steam_legacy_stub_{sid}, .-steam_legacy_stub_{sid}")
        sid += 1
OUT_ASM.write_text("\n".join(a) + "\n")
