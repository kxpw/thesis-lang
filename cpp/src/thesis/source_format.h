#pragma once

#include <string>

namespace thesis {

// Preserve source text; normalize block indentation and whitespace outside literals/comments.
// Parse errors are reported as ThesisError. Never reads imports or writes files.
std::string formatSource(const std::string &source, const std::string &file);

}  // namespace thesis
