# Steamworks SDK headers

`steam_api_flat.h` is from the public Steamworks SDK (via the
`rlabrecque/SteamworksSDK` mirror). It is used only to generate the
guest-callable `steam_api.dll` thunks; the runtime loads the real Steam client
shim (`libsteam_api.so`) at run time.
