#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace syntalk {

enum class PolishDecimalReading : unsigned char { legacy, fullPrecision };

struct VulgarFraction {
    wchar_t glyph;
    unsigned numerator;
    unsigned denominator;
};

inline constexpr std::array<VulgarFraction, 18> vulgarFractions{{
    {L'\u00bc', 1, 4}, {L'\u00bd', 1, 2}, {L'\u00be', 3, 4},
    {L'\u2150', 1, 7}, {L'\u2151', 1, 9}, {L'\u2152', 1, 10},
    {L'\u2153', 1, 3}, {L'\u2154', 2, 3},
    {L'\u2155', 1, 5}, {L'\u2156', 2, 5}, {L'\u2157', 3, 5}, {L'\u2158', 4, 5},
    {L'\u2159', 1, 6}, {L'\u215a', 5, 6},
    {L'\u215b', 1, 8}, {L'\u215c', 3, 8}, {L'\u215d', 5, 8}, {L'\u215e', 7, 8},
}};
// Reserved at the UTF-16 input boundary. The following byte is 'A' plus the table index.
inline constexpr char vulgarFractionMarker = '\x0e';

// Expands one normalized ASCII integer token into the original CP1250 words.
[[nodiscard]] std::vector<std::string> polishIntegerWords(std::string_view token);
[[nodiscard]] std::vector<std::string> polishDecimalWords(std::string_view integer,
    std::string_view fractional, char separator, PolishDecimalReading reading = PolishDecimalReading::fullPrecision);
[[nodiscard]] std::vector<std::string> polishVulgarFractionWords(const VulgarFraction& fraction,
    bool characterName);

} // namespace syntalk
