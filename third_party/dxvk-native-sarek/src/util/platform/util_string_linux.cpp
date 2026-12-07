#include "util_string.h"

#include <cstdint>
#include <string>

namespace dxvk::str {

  namespace {

    uint32_t decodeUtf8(const char*& p) {
      const uint8_t* s = reinterpret_cast<const uint8_t*>(p);
      uint32_t cp = s[0];
      int extra = 0;
      if (cp < 0x80) {
        extra = 0;
      } else if ((cp & 0xE0) == 0xC0) {
        cp &= 0x1F;
        extra = 1;
      } else if ((cp & 0xF0) == 0xE0) {
        cp &= 0x0F;
        extra = 2;
      } else if ((cp & 0xF8) == 0xF0) {
        cp &= 0x07;
        extra = 3;
      } else {
        p++;
        return 0xFFFD;
      }
      p++;
      for (int i = 0; i < extra; i++) {
        if ((s[i + 1] & 0xC0) != 0x80) {
          p += i;
          return 0xFFFD;
        }
        cp = (cp << 6) | (s[i + 1] & 0x3F);
        p++;
      }
      if (cp > 0x10FFFF) {
        return 0xFFFD;
      }
      return cp;
    }

    void encodeUtf8(uint32_t cp, std::string& out) {
      if (cp < 0x80) {
        out.push_back(char(cp));
      } else if (cp < 0x800) {
        out.push_back(char(0xC0 | (cp >> 6)));
        out.push_back(char(0x80 | (cp & 0x3F)));
      } else if (cp < 0x10000) {
        out.push_back(char(0xE0 | (cp >> 12)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
      } else {
        out.push_back(char(0xF0 | (cp >> 18)));
        out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(char(0x80 | (cp & 0x3F)));
      }
    }

    void appendUtf16(uint32_t cp, std::wstring& out) {
      if (cp < 0x10000) {
        out.push_back(WCHAR(cp));
      } else {
        cp -= 0x10000;
        out.push_back(WCHAR(0xD800 + (cp >> 10)));
        out.push_back(WCHAR(0xDC00 + (cp & 0x3FF)));
      }
    }

  }

  std::string fromws(const WCHAR *ws) {
    std::string result;
    if (!ws)
      return result;
    for (size_t i = 0; ws[i]; i++) {
      uint32_t cp = uint16_t(ws[i]);
      if (cp >= 0xD800 && cp <= 0xDBFF && ws[i + 1]) {
        uint32_t lo = uint16_t(ws[i + 1]);
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          i++;
        }
      }
      encodeUtf8(cp, result);
    }
    return result;
  }


  void tows(const char* mbs, WCHAR* wcs, size_t wcsLen) {
    if (!wcs || !wcsLen)
      return;
    size_t pos = 0;
    const char* p = mbs;
    while (p && *p && pos + 1 < wcsLen) {
      uint32_t cp = decodeUtf8(p);
      if (cp >= 0x10000 && pos + 2 < wcsLen) {
        cp -= 0x10000;
        wcs[pos++] = WCHAR(0xD800 + (cp >> 10));
        wcs[pos++] = WCHAR(0xDC00 + (cp & 0x3FF));
      } else {
        wcs[pos++] = WCHAR(cp);
      }
    }
    wcs[pos] = 0;
  }


  std::wstring tows(const char* mbs) {
    std::wstring result;
    if (!mbs)
      return result;
    const char* p = mbs;
    while (*p)
      appendUtf16(decodeUtf8(p), result);
    return result;
  }

}
