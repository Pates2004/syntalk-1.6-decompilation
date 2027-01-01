#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <utility>

namespace syntalk {

constexpr unsigned char lowerPolish(unsigned char letter)
{
    if (letter >= 'A' && letter <= 'Z') return static_cast<unsigned char>(letter + ('a' - 'A'));
    switch (letter) {
    case 0x8c: return 0x9c;
    case 0x8f: return 0x9f;
    case 0xa3: return 0xb3;
    case 0xa5: return 0xb9;
    case 0xaf: return 0xbf;
    case 0xc6: return 0xe6;
    case 0xca: return 0xea;
    case 0xd1: return 0xf1;
    case 0xd3: return 0xf3;
    default: return letter;
    }
}

constexpr bool isPolishLetter(unsigned char letter)
{
    constexpr std::string_view polish = "\x9c\x9f\xb3\xb9\xbf\xe6\xea\xf1\xf3";
    letter = lowerPolish(letter);
    return (letter >= 'a' && letter <= 'z') || polish.find(static_cast<char>(letter)) != std::string_view::npos;
}

template<typename Character>
bool startsWithTag(std::basic_string_view<Character> text, std::string_view prefix)
{
    return std::ranges::equal(text.substr(0, prefix.size()), prefix, [](Character a, unsigned char b) {
        return static_cast<unsigned>(a) <= 0xff && lowerPolish(static_cast<unsigned char>(a)) == b;
    });
}

template<typename Character>
std::size_t readingControlLength(std::basic_string_view<Character> text, std::string_view prefix)
{
    if (!startsWithTag(text, prefix)) return 0;
    const auto end = text.find(static_cast<Character>('\\'), prefix.size());
    return end == prefix.size() || end == prefix.size() + 1 ? end + 1 : 0;
}

template<typename Character>
std::size_t phoneticTagEnd(std::basic_string_view<Character> text)
{
    constexpr std::string_view prefix = "\\alf=(";
    if (!startsWithTag(text, prefix)) return text.npos;
    const auto delimiter = text.find(static_cast<Character>('\\'), prefix.size());
    return delimiter != text.npos && delimiter > prefix.size() && text[delimiter - 1] == ')' ?
        delimiter - 1 : text.npos;
}

template<typename Character>
std::pair<std::size_t, int> readNumericControl(std::basic_string_view<Character> text,
    std::size_t maxLength, bool allowZero)
{
    constexpr std::size_t prefixLength = 5;
    using View = std::basic_string_view<Character>;
    const auto end = text.find(static_cast<Character>('\\'), prefixLength);
    if (end == text.npos || end == prefixLength || end - prefixLength > maxLength) return {};
    constexpr Character whitespace[]{' ', '\t', '\r', '\n'};
    auto parameter = text.substr(prefixLength, end - prefixLength);
    const auto first = parameter.find_first_not_of(View(whitespace, std::size(whitespace)));
    if (first == parameter.npos) return allowZero ? std::pair{end + 1, 0} : std::pair<std::size_t, int>{};
    parameter.remove_prefix(first);
    const bool negative = parameter.front() == '-';
    if (negative || parameter.front() == '+') parameter.remove_prefix(1);
    // The original accumulates digits in a 32-bit register, including long Mrk parameters.
    std::uint32_t number = 0;
    for (const auto digit : parameter) {
        if (digit < '0' || digit > '9') break;
        number = number * 10 + (digit - '0');
    }
    if (!number && !allowZero) return {};
    return {end + 1, std::bit_cast<std::int32_t>(negative ? 0u - number : number)};
}

inline constexpr std::array ignoredTags{
    std::string_view("\\chr="), std::string_view("\\eng="), std::string_view("\\pra="),
    std::string_view("\\prn="), std::string_view("\\prt="), std::string_view("\\rpit="),
    std::string_view("\\rprn="), std::string_view("\\rspd="), std::string_view("\\vce="),
};

template<typename Character>
std::size_t ignoredTagLength(std::basic_string_view<Character> text)
{
    for (const auto prefix : ignoredTags) {
        if (!startsWithTag(text, prefix)) continue;
        const auto end = text.find(static_cast<Character>('\\'), prefix.size());
        return end == text.npos ? 0 : end + 1;
    }
    if (startsWithTag(text, "\\pnm=")) {
        const auto end = text.find(static_cast<Character>('\\'), 5);
        return end != text.npos && end - 5 <= 3 ? end + 1 : 0;
    }
    if (startsWithTag(text, "\\drv=")) {
        // These tags advance past one parameter byte even when the value is empty.
        return readingControlLength(text, "\\drv=") ? std::min(text.size(), std::size_t{7}) : 0;
    }
    if (startsWithTag(text, "\\com=\"") || startsWithTag(text, "\\ctx=\"")) {
        const auto end = text.find(static_cast<Character>('"'), 6);
        return end != text.npos && end > 6 && end + 1 < text.size() && text[end + 1] == '\\' ? end + 2 : 0;
    }
    return 0;
}

// A period or a space inside an unfinished control parameter is not a
// sentence boundary. The first backslash terminates Alf and the plain
// parameters, whereas Com, Ctx and enabled Wav can contain backslashes inside quotes.
inline bool unfinishedControl(std::string_view text, bool acceptLinkedAudio)
{
    if (startsWithTag(text, "\\com=\"") || startsWithTag(text, "\\ctx=\"") ||
            (acceptLinkedAudio && startsWithTag(text, "\\wav=\""))) {
        const auto quote = text.find('"', 6);
        return quote == text.npos || quote + 1 == text.size();
    }
    if (text.find('\\', 1) != text.npos) return false;
    constexpr std::array prefixes{
        std::string_view("\\alf=("), std::string_view("\\mrk="), std::string_view("\\vol="),
        std::string_view("\\pau="), std::string_view("\\pit="), std::string_view("\\spd="),
        std::string_view("\\rms="), std::string_view("\\rmw="), std::string_view("\\pro="),
        std::string_view("\\pnm="), std::string_view("\\drv="), std::string_view("\\com=\""),
        std::string_view("\\ctx=\""), std::string_view("\\rst\\"), std::string_view("\\dlg\\"),
    };
    const auto matches = [&](std::string_view prefix) {
        return startsWithTag(text, prefix.substr(0, text.size()));
    };
    return (acceptLinkedAudio && matches("\\wav=\"")) ||
        std::ranges::any_of(prefixes, matches) || std::ranges::any_of(ignoredTags, matches);
}

} // namespace syntalk
