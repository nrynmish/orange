#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace tether {

    // ASCII whitespace off both ends, line breaks included.
    inline std::string trim(const std::string& text) {
        const size_t begin = text.find_first_not_of(" \t\r\n");
        if (begin == std::string::npos)
            return {};
        const size_t end = text.find_last_not_of(" \t\r\n");
        return text.substr(begin, end - begin + 1);
    }

    // Every run of whitespace becomes one space, and the ends are dropped.
    inline std::string flatten(const std::string& text) {
        std::string out;
        for (const char c : trim(text)) {
            const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
            if (!space)
                out += c;
            else if (!out.empty() && out.back() != ' ')
                out += ' ';
        }
        return out;
    }

    inline std::string lower(std::string text) {
        std::transform(
            text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return text;
    }

    inline std::string upper(std::string text) {
        std::transform(
            text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return text;
    }

    // Equality ignoring case.
    inline bool iequals(const std::string& a, const std::string& b) {
        return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
                   return std::tolower(x) == std::tolower(y);
               });
    }

} // namespace tether
