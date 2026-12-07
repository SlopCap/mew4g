#pragma once

// Register the steam_api.dll built-in bridge. exe_dir is the host directory of
// the guest executable; libsteam_api.so is searched there and in the game dir.
void steam_api_init(const char* exe_dir);
