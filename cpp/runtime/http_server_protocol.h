#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace thesis::http_server {

// Field names retain their wire spelling. Values have surrounding OWS removed.
using Headers = std::vector<std::pair<std::string, std::string>>;

struct Request {
  std::string method;
  std::string target;
  Headers headers;
  Headers trailers;
  std::string body;
  bool keep_alive = true;
};

struct Limits {
  std::size_t max_header_bytes = 32 * 1024; // Request line, fields and CRLFs.
  std::size_t max_body_bytes = 8 * 1024 * 1024; // Decoded body.
  std::size_t max_trailer_bytes = 8 * 1024; // Fields and CRLFs.
  std::size_t max_chunk_line_bytes = 1024; // Each size line, including CRLF.
  std::size_t max_chunk_metadata_bytes = 1024 * 1024; // Size lines and chunk CRLFs.
};

enum class ParseEvent { need_more, continue_100, request, error };

struct ParseResult {
  ParseEvent event;
  std::size_t consumed;
  int status; // HTTP status on error, zero otherwise.
};

class Parser {
public:
  explicit Parser(Limits limits = {});

  // Stops at the first event and never retains the unconsumed suffix. Feed that
  // suffix again after handling continue_100 or taking a completed request.
  // An error is terminal. Close the connection even if input remains.
  ParseResult feed(std::string_view bytes);
  Request take_request(); // Requires event == request; resets for the next request.
  bool idle() const; // True at a request boundary, for distinguishing incomplete EOF.

private:
  enum class State {
    request_line, headers, fixed_body, chunk_line, chunk_body,
    chunk_delimiter, trailers, complete, failed
  };

  int parse_request_line();
  int parse_field(bool trailer);
  int finish_headers(bool &expect_continue);
  int parse_chunk_line();

  Limits limits_;
  State state_ = State::request_line;
  Request request_;
  std::string line_;
  bool on_cr_ = false;
  std::size_t header_bytes_ = 0;
  std::size_t trailer_bytes_ = 0;
  std::size_t chunk_line_bytes_ = 0;
  std::size_t chunk_metadata_bytes_ = 0;
  std::size_t remaining_ = 0;
  int error_status_ = 0;
};

struct Response {
  int status = 200;
  Headers headers;
  std::string body;
};

/// Shared bounded response policy for native and fake service drivers.
void validate_response_limits(const Response &response, size_t body_limit,
                              size_t header_limit = 32 * 1024);

// Serializes a final response. The serializer owns wire framing and connection
// headers. Invalid status or header fields throw std::invalid_argument.
std::string serialize_response(const Response &response, bool keep_alive,
                               bool head_request = false);

inline constexpr std::string_view continue_response = "HTTP/1.1 100 Continue\r\n\r\n";

} // namespace thesis::http_server
