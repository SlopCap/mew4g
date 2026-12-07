#pragma once

#include <ctype.h>

#include "core/common.h"

// Windows/DOS wildcard matching, shared by FindFirstFile and PathMatchSpec so
// the two APIs cannot disagree. "?" matches one character or no character at a
// period or at the end of a name; "*" matches any run of characters; a trailing
// ".*" is optional, so "*.*" and "name.*" also match extensionless names.
//
// The DOS rules matter for enumeration: the engine lists its package
// directories with "*.*", which on Windows matches *every* entry, including
// extensionless names such as subdirectories, and recurses into them.
inline bool win32_wildcard_match(const char* pat, const char* name) {
    const char* star_pat = nullptr;
    const char* star_name = nullptr;
    while (*pat || *name) {
        if (*pat == '*' || *pat == '<') {
            bool dos_star = (*pat == '<');
            while (*pat == '*' || *pat == '<') {
                if (*pat == '*')
                    dos_star = false;
                pat++;
            }
            if (!*pat && !dos_star)
                return true;
            if (dos_star) {
                // DOS_STAR ('<') matches zero or more chars up to the final dot.
                const char* last_dot = nullptr;
                for (const char* q = name; *q; q++)
                    if (*q == '.')
                        last_dot = q;
                if (!*pat)
                    return last_dot == nullptr;
                star_pat = pat;
                star_name = name;
                continue;
            }
            star_pat = pat;
            star_name = name;
            continue;
        }
        if (*pat == '?' || *pat == '>') {
            if (!*name) {
                pat++;
                continue;
            }
            // Only the final dot terminates a '?' / DOS_QM run.
            if (*name == '.') {
                bool has_later_dot = false;
                for (const char* q = name + 1; *q; q++) {
                    if (*q == '.') {
                        has_later_dot = true;
                        break;
                    }
                }
                if (!has_later_dot) {
                    while (*pat == '?' || *pat == '>')
                        pat++;
                    continue;
                }
            }
            pat++;
            name++;
            continue;
        }
        if (*pat == '"') {
            // DOS_DOT ('"') matches a literal '.' or end-of-name.
            if (*name == '.') {
                pat++;
                name++;
                continue;
            }
            if (!*name) {
                pat++;
                continue;
            }
        }
        // "name.*", "*.*", and "name.?" also match a name with no extension.
        if (*pat == '.' && !*name) {
            const char* q = pat + 1;
            while (*q == '*' || *q == '?' || *q == '<' || *q == '>')
                q++;
            if (!*q)
                return true;
        }
        if (*pat && *name && tolower((u8)*pat) == tolower((u8)*name)) {
            pat++;
            name++;
            continue;
        }
        if (star_pat && *star_name) {
            star_name++;
            name = star_name;
            pat = star_pat;
            continue;
        }
        return false;
    }
    return true;
}

// PathMatchSpec uses a different dialect from FindFirstFile: "?" matches
// exactly one character, the DOS zero-character rule does not apply, and the
// literal mask "*.*" is special-cased to match every path. Keeping the two
// matchers separate preserves both documented behaviours.
inline bool shlwapi_wildcard_match(const char* pat, const char* name) {
    if (pat[0] == '*' && pat[1] == '.' && pat[2] == '*' && pat[3] == 0)
        return true;
    const char* star_pat = nullptr;
    const char* star_name = nullptr;
    while (*name) {
        if (*pat == '*') {
            while (*pat == '*')
                pat++;
            if (!*pat)
                return true;
            star_pat = pat;
            star_name = name;
        } else if (*pat == '?' || tolower((u8)*pat) == tolower((u8)*name)) {
            pat++;
            name++;
        } else if (star_pat) {
            star_name++;
            name = star_name;
            pat = star_pat;
        } else {
            return false;
        }
    }
    while (*pat == '*')
        pat++;
    return *pat == 0;
}
