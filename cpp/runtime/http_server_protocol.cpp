#include "http_server_protocol.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <initializer_list>
#include <stdexcept>

namespace thesis::http_server {
void validate_response_limits(const Response &response, size_t bodyLimit, size_t headerLimit) {
  if (response.body.size() > bodyLimit) throw std::length_error("HTTP handler response body limit");
  size_t used = 0;
  for (const auto &field : response.headers) {
    if (field.first.size() > headerLimit - used) throw std::length_error("HTTP response header limit");
    used += field.first.size();
    if (field.second.size() > headerLimit - used) throw std::length_error("HTTP response header limit");
    used += field.second.size();
    if (headerLimit - used < 4) throw std::length_error("HTTP response header limit");
    used += 4;
  }
}
namespace {

bool alpha(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool digit(char c) { return c >= '0' && c <= '9'; }

char ascii_lower(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
}

bool iequal(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
      [](char x, char y) { return ascii_lower(x) == ascii_lower(y); });
}

bool matches(std::string_view name, std::initializer_list<std::string_view> choices) {
  return std::any_of(choices.begin(), choices.end(),
                     [name](auto choice) { return iequal(name, choice); });
}

bool ows(char c) { return c == ' ' || c == '\t'; }

std::string_view trim(std::string_view text) {
  while (!text.empty() && ows(text.front())) text.remove_prefix(1);
  while (!text.empty() && ows(text.back())) text.remove_suffix(1);
  return text;
}

void skip_ows(std::string_view &text) {
  while (!text.empty() && ows(text.front())) text.remove_prefix(1);
}

bool token_char(char c) {
  return alpha(c) || digit(c) ||
      std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
}

bool token(std::string_view text) {
  return !text.empty() && std::all_of(text.begin(), text.end(), token_char);
}

bool field_char(unsigned char c) {
  return c == '\t' || (c >= ' ' && c != 0x7f);
}

bool field_value(std::string_view text) {
  return std::all_of(text.begin(), text.end(), field_char);
}

int hex(char c) {
  if (digit(c)) return c - '0';
  c = ascii_lower(c);
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

// Parse the entire digit sequence, distinguishing malformed syntax from values
// above the caller's cap without relying on machine integer wrapping.
struct Number {
  std::size_t value = 0;
  bool valid = false;
  bool too_large = false;
};

Number number(std::string_view text, unsigned base, std::size_t cap) {
  Number result;
  for (char c : text) {
    const int d = hex(c);
    if (d < 0 || static_cast<unsigned>(d) >= base) return {};
    const auto unit = static_cast<std::size_t>(d);
    if (unit > cap || result.value > (cap - unit) / base) result.too_large = true;
    if (!result.too_large) result.value = result.value * base + unit;
  }
  result.valid = !text.empty();
  return result;
}

bool ipv4(std::string_view text) {
  for (int part = 0; part < 4; ++part) {
    const auto dot = text.find('.');
    if ((dot == text.npos) != (part == 3)) return false;
    const auto octet = text.substr(0, dot);
    const auto parsed = number(octet, 10, 255);
    if (!parsed.valid || parsed.too_large || (octet.size() > 1 && octet.front() == '0'))
      return false;
    if (part != 3) text.remove_prefix(dot + 1);
  }
  return true;
}

// Count 16-bit groups on each side of a possible :: compression marker.
int ipv6_groups(std::string_view side, bool allow_ipv4) {
  if (side.empty()) return 0;
  int groups = 0;
  for (;;) {
    const auto colon = side.find(':');
    const auto group = side.substr(0, colon);
    if (group.find('.') != group.npos) {
      if (colon != side.npos || !allow_ipv4 || !ipv4(group)) return -1;
      groups += 2;
    } else {
      if (group.empty() || group.size() > 4 || !number(group, 16, 0xffff).valid)
        return -1;
      ++groups;
    }
    if (groups > 8) return -1;
    if (colon == side.npos) return groups;
    side.remove_prefix(colon + 1);
  }
}

bool ipv6(std::string_view host) {
  const auto compression = host.find("::");
  if (compression == host.npos) return ipv6_groups(host, true) == 8;
  const int before = ipv6_groups(host.substr(0, compression), false);
  const int after = ipv6_groups(host.substr(compression + 2), true);
  return before >= 0 && after >= 0 && before + after < 8;
}

bool dns_host(std::string_view host) {
  if (!host.empty() && host.back() == '.') host.remove_suffix(1);
  if (host.empty() || host.size() > 253) return false;
  for (;;) {
    const auto dot = host.find('.');
    const auto label = host.substr(0, dot);
    if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-' ||
        !std::all_of(label.begin(), label.end(),
                     [](char c) { return alpha(c) || digit(c) || c == '-'; }))
      return false;
    if (dot == host.npos) return true;
    host.remove_prefix(dot + 1);
  }
}

bool host_value(std::string_view value) {
  if (value.empty()) return false;
  std::string_view port;
  if (value.front() == '[') {
    const auto close = value.find(']');
    if (close == value.npos || !ipv6(value.substr(1, close - 1))) return false;
    const auto suffix = value.substr(close + 1);
    if (suffix.empty()) return true;
    if (suffix.front() != ':') return false;
    port = suffix.substr(1);
  } else {
    const auto colon = value.find(':');
    if (!dns_host(value.substr(0, colon))) return false;
    if (colon == value.npos) return true;
    port = value.substr(colon + 1);
  }
  const auto parsed = number(port, 10, 65535);
  return parsed.valid && !parsed.too_large;
}

bool origin_target(std::string_view target) {
  if (target.empty() || target.front() != '/') return false;
  for (std::size_t i = 0; i < target.size(); ++i) {
    const char c = target[i];
    if (c == '%') {
      if (target.size() - i < 3 || hex(target[i + 1]) < 0 || hex(target[i + 2]) < 0)
        return false;
      i += 2;
    } else if (!alpha(c) && !digit(c) &&
               std::string_view("-._~!$&'()*+,;=:@/?").find(c) == target.npos) {
      return false;
    }
  }
  return true;
}

template<class Visit>
bool token_list(std::string_view text, Visit visit) {
  for (;;) {
    const auto comma = text.find(',');
    const auto item = trim(text.substr(0, comma));
    if (!token(item) || !visit(item)) return false;
    if (comma == text.npos) return true;
    text.remove_prefix(comma + 1);
  }
}

bool read_token(std::string_view &text) {
  const auto end = std::find_if_not(text.begin(), text.end(), token_char);
  const auto size = static_cast<std::size_t>(end - text.begin());
  text.remove_prefix(size);
  return size != 0;
}

bool read_quoted(std::string_view &text) {
  text.remove_prefix(1); // Opening quote.
  while (!text.empty()) {
    const char c = text.front();
    text.remove_prefix(1);
    if (c == '"') return true;
    if (!field_char(static_cast<unsigned char>(c))) return false;
    if (c == '\\') {
      if (text.empty() || !field_char(static_cast<unsigned char>(text.front()))) return false;
      text.remove_prefix(1);
    }
  }
  return false;
}

bool chunk_extensions(std::string_view text) {
  while (!text.empty()) {
    skip_ows(text);
    if (text.empty() || text.front() != ';') return false;
    text.remove_prefix(1);
    skip_ows(text);
    if (!read_token(text)) return false;
    auto assignment = text;
    skip_ows(assignment);
    if (assignment.empty() || assignment.front() != '=') continue;
    assignment.remove_prefix(1);
    skip_ows(assignment);
    if (assignment.empty()) return false;
    if (!(assignment.front() == '"' ? read_quoted(assignment) : read_token(assignment)))
      return false;
    text = assignment;
  }
  return true;
}

bool framing_field(std::string_view name) {
  return matches(name, {"Content-Length", "Transfer-Encoding", "Connection", "Trailer",
                        "Upgrade", "Keep-Alive", "Proxy-Connection", "TE"});
}

bool forbidden_trailer(std::string_view name) {
  return framing_field(name) || matches(name, {
      "Host", "Expect", "Authorization", "Proxy-Authorization", "Content-Encoding",
      "Content-Type", "Content-Range", "Range", "Cookie", "Cache-Control",
      "If-Match", "If-None-Match", "If-Modified-Since", "If-Unmodified-Since", "If-Range"});
}

std::string_view reason(int status) {
  switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 205: return "Reset Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Content Too Large";
    case 414: return "URI Too Long";
    case 415: return "Unsupported Media Type";
    case 417: return "Expectation Failed";
    case 422: return "Unprocessable Content";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 505: return "HTTP Version Not Supported";
    default: return {};
  }
}

} // namespace

Parser::Parser(Limits limits) : limits_(limits) {}

bool Parser::idle() const { return state_ == State::request_line && header_bytes_ == 0; }

Request Parser::take_request() {
  if (state_ != State::complete) throw std::logic_error("HTTP request is not complete");
  auto result = std::move(request_);
  *this = Parser(limits_);
  return result;
}

int Parser::parse_request_line() {
  const std::string_view line(line_);
  const auto first = line.find(' ');
  if (first == line.npos) return 400;
  const auto second = line.find(' ', first + 1);
  if (second == line.npos) return 400;
  const auto method = line.substr(0, first);
  const auto target = line.substr(first + 1, second - first - 1);
  const auto version = line.substr(second + 1);
  if (!token(method)) return 400;
  if (version.size() != 8 || version.substr(0, 5) != "HTTP/" || version[6] != '.' ||
      !digit(version[5]) || !digit(version[7])) return 400;
  if (version != "HTTP/1.1") return 505;
  if (method == "CONNECT") return 501; // This server does not establish tunnels.
  if (!origin_target(target) && !(method == "OPTIONS" && target == "*")) return 400;
  request_.method = method;
  request_.target = target;
  return 0;
}

int Parser::parse_field(bool trailer) {
  const std::string_view line(line_);
  const auto colon = line.find(':');
  if (colon == line.npos) return 400;
  const auto name = line.substr(0, colon);
  const auto value = line.substr(colon + 1);
  if (!token(name) || !field_value(value) || (trailer && forbidden_trailer(name))) return 400;
  (trailer ? request_.trailers : request_.headers).emplace_back(name, trim(value));
  return 0;
}

int Parser::finish_headers(bool &expect_continue) {
  bool host_seen = false;
  bool expect_seen = false;
  bool invalid_expectation = false;
  bool connection_close = false;
  const std::string *length = nullptr;
  const std::string *encoding = nullptr;
  for (const auto &[name, value] : request_.headers) {
    if (iequal(name, "Host")) {
      if (host_seen || !host_value(value)) return 400;
      host_seen = true;
    } else if (iequal(name, "Content-Length")) {
      if (length) return 400;
      length = &value;
    } else if (iequal(name, "Transfer-Encoding")) {
      if (encoding) return 400;
      encoding = &value;
    } else if (iequal(name, "Connection")) {
      if (!token_list(value, [&](auto option) {
            if (iequal(option, "close")) connection_close = true;
            return !matches(option, {"Host", "Content-Length", "Transfer-Encoding", "Expect"});
          })) return 400;
    } else if (iequal(name, "Expect")) {
      if (expect_seen || !iequal(value, "100-continue")) invalid_expectation = true;
      expect_seen = true;
    }
  }
  if (!host_seen || (length && encoding)) return 400;
  request_.keep_alive = !connection_close;
  if (encoding) {
    bool chunked = false;
    bool unsupported = false;
    if (!token_list(*encoding, [&](auto coding) {
          if (chunked) return false; // Chunked must be final and occur exactly once.
          chunked = iequal(coding, "chunked");
          unsupported |= !chunked;
          return true;
        }) || !chunked) return 400;
    if (unsupported) return 501;
    state_ = State::chunk_line;
  } else if (length) {
    const auto parsed = number(*length, 10, limits_.max_body_bytes);
    if (!parsed.valid) return 400;
    if (parsed.too_large) return 413;
    remaining_ = parsed.value;
    state_ = remaining_ == 0 ? State::complete : State::fixed_body;
  } else {
    state_ = State::complete;
  }
  if (invalid_expectation) return 417;
  expect_continue = expect_seen && state_ != State::complete;
  return 0;
}

int Parser::parse_chunk_line() {
  const std::string_view line(line_);
  const auto digits_end = line.find_first_not_of("0123456789abcdefABCDEF");
  const auto size = number(line.substr(0, digits_end), 16,
                           limits_.max_body_bytes - request_.body.size());
  if (!size.valid || (digits_end != line.npos && !chunk_extensions(line.substr(digits_end))))
    return 400;
  if (size.too_large) return 413;
  remaining_ = size.value;
  state_ = remaining_ == 0 ? State::trailers : State::chunk_body;
  return 0;
}

ParseResult Parser::feed(std::string_view bytes) {
  std::size_t used = 0;
  const auto fail = [&](int status) -> ParseResult {
    state_ = State::failed;
    error_status_ = status;
    return {ParseEvent::error, used, status};
  };
  if (state_ == State::failed) return {ParseEvent::error, 0, error_status_};
  if (state_ == State::complete) return {ParseEvent::request, 0, 0};
  while (used < bytes.size()) {
    if (state_ == State::fixed_body || state_ == State::chunk_body) {
      const auto count = std::min(remaining_, bytes.size() - used);
      request_.body.append(bytes.data() + used, count);
      used += count;
      remaining_ -= count;
      if (remaining_ != 0) continue;
      if (state_ == State::fixed_body) {
        state_ = State::complete;
        return {ParseEvent::request, used, 0};
      }
      state_ = State::chunk_delimiter;
      continue;
    }

    const char c = bytes[used++];
    if (state_ == State::request_line || state_ == State::headers) {
      if (header_bytes_ == limits_.max_header_bytes)
        return fail(state_ == State::request_line ? 414 : 431);
      ++header_bytes_;
    } else if (state_ == State::trailers) {
      if (trailer_bytes_ == limits_.max_trailer_bytes) return fail(431);
      ++trailer_bytes_;
    } else {
      if (chunk_metadata_bytes_ == limits_.max_chunk_metadata_bytes) return fail(413);
      ++chunk_metadata_bytes_;
      if (state_ == State::chunk_line) {
        if (chunk_line_bytes_ == limits_.max_chunk_line_bytes) return fail(413);
        ++chunk_line_bytes_;
      }
    }

    if (!on_cr_) {
      if (c == '\r') on_cr_ = true;
      else if (c == '\n' || state_ == State::chunk_delimiter) return fail(400);
      else line_.push_back(c);
      continue;
    }
    if (c != '\n') return fail(400);
    on_cr_ = false;
    int status = 0;
    bool expect_continue = false;
    switch (state_) {
      case State::request_line:
        status = parse_request_line();
        state_ = State::headers;
        break;
      case State::headers:
        status = line_.empty() ? finish_headers(expect_continue) : parse_field(false);
        break;
      case State::chunk_line:
        status = parse_chunk_line();
        chunk_line_bytes_ = 0;
        break;
      case State::chunk_delimiter:
        state_ = State::chunk_line;
        break;
      case State::trailers:
        if (line_.empty()) state_ = State::complete;
        else status = parse_field(true);
        break;
      default:
        throw std::logic_error("invalid HTTP parser state");
    }
    line_.clear();
    if (status != 0) return fail(status);
    if (expect_continue) return {ParseEvent::continue_100, used, 0};
    if (state_ == State::complete) return {ParseEvent::request, used, 0};
  }
  return {ParseEvent::need_more, used, 0};
}

// Generate IMF-fixdate without depending on the process locale.
static std::string date_value() {
  static constexpr const char *weekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static constexpr const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  const auto now = std::time(nullptr);
  std::tm utc{};
#ifdef _WIN32
  if (::gmtime_s(&utc, &now) != 0) return {};
#else
  if (!::gmtime_r(&now, &utc)) return {};
#endif
  char date[40];
  const int count = std::snprintf(date, sizeof(date), "%s, %02d %s %04d %02d:%02d:%02d GMT",
      weekdays[utc.tm_wday], utc.tm_mday, months[utc.tm_mon], utc.tm_year + 1900,
      utc.tm_hour, utc.tm_min, utc.tm_sec);
  return count == 29 ? std::string(date, 29) : std::string{};
}

std::string serialize_response(const Response &response, bool keep_alive, bool head_request) {
  if (response.status < 200 || response.status > 599)
    throw std::invalid_argument("invalid final HTTP response status");
  std::string wire = "HTTP/1.1 " + std::to_string(response.status) + ' ';
  wire += reason(response.status);
  wire += "\r\n";
  const auto date = date_value();
  if (!date.empty()) wire += "Date: " + date + "\r\n";
  for (const auto &[name, value] : response.headers) {
    if (!token(name) || !field_value(value) || framing_field(name) || iequal(name, "Date"))
      throw std::invalid_argument("invalid or reserved HTTP response header");
    wire += name;
    wire += ": ";
    wire += trim(value);
    wire += "\r\n";
  }
  const bool omit_length = response.status == 204 || response.status == 304;
  if (!omit_length) {
    wire += "Content-Length: ";
    wire += std::to_string(response.status == 205 ? 0 : response.body.size());
    wire += "\r\n";
  }
  wire += keep_alive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
  if (!head_request && !omit_length && response.status != 205) wire += response.body;
  return wire;
}

} // namespace thesis::http_server
