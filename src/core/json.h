// Reading JSON that comes from outside. The JSON library copies and writes values recursively,
// so a message with thousands of nested brackets would overflow the stack and end the program:
// the nesting is limited before anything is built.
#pragma once
#include <string_view>

#include <json.hpp>

namespace fd {

inline constexpr int kMaxJsonDepth = 32;  // FeliDesk's own messages need less than 8

// Never throws on bad input: what is invalid or too deeply nested comes back as "discarded".
inline nlohmann::json parseJson(std::string_view text) {
    int depth = 0;
    bool quoted = false;
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\')
                ++i;
            else if (c == '"')
                quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '[' || c == '{') {
            if (++depth > kMaxJsonDepth) return nlohmann::json(nlohmann::json::value_t::discarded);
        } else if (c == ']' || c == '}') {
            --depth;  // an unmatched one stops the parser right there
        }
    }
    return nlohmann::json::parse(text.begin(), text.end(), nullptr, false);
}

}  // namespace fd
