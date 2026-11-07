#include "thesis/utf8.h"

#include <cstdio>

namespace thesis {

Chars decode(const std::string &text) {
  Chars out;
  out.reserve(text.size());
  size_t i = 0;
  const size_t n = text.size();
  auto cont = [&](size_t k) -> bool {
    return k < n && (static_cast<unsigned char>(text[k]) & 0xC0) == 0x80;
  };
  while (i < n) {
    unsigned char b = static_cast<unsigned char>(text[i]);
    uint32_t cp = 0xFFFD;
    size_t width = 1;
    if (b < 0x80) {
      cp = b;
    } else if ((b & 0xE0) == 0xC0 && cont(i + 1)) {
      cp = ((b & 0x1Fu) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
      width = 2;
    } else if ((b & 0xF0) == 0xE0 && cont(i + 1) && cont(i + 2)) {
      cp = ((b & 0x0Fu) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6) |
           (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
      width = 3;
    } else if ((b & 0xF8) == 0xF0 && cont(i + 1) && cont(i + 2) && cont(i + 3)) {
      cp = ((b & 0x07u) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12) |
           ((static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6) |
           (static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
      width = 4;
    }
    out.push_back(cp);
    i += width;
  }
  return out;
}

std::string encode(uint32_t cp) {
  std::string s;
  if (cp < 0x80) {
    s.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
  return s;
}

std::string slice(const Chars &cs, size_t begin, size_t end) {
  std::string out;
  for (size_t i = begin; i < end && i < cs.size(); ++i) out += encode(cs[i]);
  return out;
}

std::string sliceFrom(const Chars &cs, size_t start) {
  return slice(cs, start, cs.size());
}

static bool printable(uint32_t cp) {
  if (cp == 0x7F) return false;
  if (cp < 0x20) return false;
  if (cp >= 0x80 && cp < 0xA0) return false;
  return true;
}

std::string debugQuote(const std::string &text) {
  Chars cs = decode(text);
  std::string out = "\"";
  for (uint32_t cp : cs) {
    switch (cp) {
      case '"': out += "\\\""; break;
      case '\'': out += "\\'"; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (printable(cp)) {
          out += encode(cp);
        } else {
          char buf[16];
          std::snprintf(buf, sizeof(buf), "\\u{%x}", cp);
          out += buf;
        }
    }
  }
  out += "\"";
  return out;
}

std::pair<std::string, std::string> splitFirst(const std::string &text, char sep) {
  size_t at = text.find(sep);
  if (at == std::string::npos) return {text, std::string()};
  return {text.substr(0, at), text.substr(at + 1)};
}

}  // namespace thesis
