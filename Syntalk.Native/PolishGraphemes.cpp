#include "PolishGraphemes.h"

namespace syntalk {
namespace {

constexpr std::uint16_t noUnit = 113;

std::uint16_t basicUnit(unsigned char letter)
{
    constexpr std::uint16_t alphabet[] = {1, 49, 74, 51, 2, 69, 53, 85, 3, 97, 67, 89,
        77, 79, 4, 63, 67, 94, 71, 65, 5, 55, 55, 67, 6, 57};
    if (letter >= 'a' && letter <= 'z') {
        return alphabet[letter - 'a'];
    }
    switch (letter) {
    case 0x04: case '!': case '.': case '?': return 109;
    case 0x05: case '\t': case '\n': case '\r': case ',': case ':': case ';': return 108;
    case 0x06: case '(': case ')': case '<': case '>': case '{': case '}': return 107;
    case 0x07: return 106;
    case 0x08: return 110;
    case 0x9c: return 72; // s acute
    case 0x9f: return 58; // z acute
    case 0xb3: return 93; // l stroke
    case 0xb9: return 7;  // a ogonek
    case 0xbf: return 59; // z dot above
    case 0xe6: return 75; // c acute
    case 0xea: return 8;  // e ogonek
    case 0xf1: return 80; // n acute
    case 0xf3: return 5;  // o acute
    default: return noUnit;
    }
}

std::uint16_t iVowel(unsigned char letter, bool allowAcuteO)
{
    switch (letter) {
    case 'a': return 9;
    case 'e': return 10;
    case 'o': return 12;
    case 'u': return 13;
    case 0xf3: return allowAcuteO ? 13 : noUnit;
    case 0xb9: return 15;
    case 0xea: return 16;
    default: return noUnit;
    }
}

bool canSoften(unsigned char letter)
{
    return std::string_view("bcdfghklmnprstvwz").find(static_cast<char>(letter)) != std::string_view::npos;
}

bool usesTransition(unsigned char letter)
{
    return letter != 'c' && letter != 'n' && letter != 's' && letter != 'z';
}

} // namespace

std::vector<std::uint16_t> polishGraphemeUnits(std::string_view word)
{
    std::vector<std::uint16_t> units;
    units.reserve(word.size());
    for (std::size_t index = 0; index < word.size(); ++index) {
        const auto following = [&]() -> unsigned char {
            return index + 1 < word.size() ? static_cast<unsigned char>(word[index + 1]) : 0;
        };
        auto letter = static_cast<unsigned char>(word[index]);
        auto next = following();
        auto unit = basicUnit(letter);
        auto after = noUnit;
        bool transition = false;
        bool glide = false;

        if (letter == 'c' && next == 'h') {
            letter = 'h';
            unit = 87;
            ++index;
            next = following();
        } else if (letter == 'd' && next == 'z') {
            letter = 'z';
            unit = 60;
            ++index;
            next = following();
        }
        if (next == 'i' && canSoften(letter)) {
            ++index;
            ++unit;
            const auto follow = following();
            after = iVowel(follow, true);
            if (follow == 'y') {
                unit = 111;
                ++index;
            } else if (after != noUnit || follow == 'i') {
                ++index;
                if (follow == 'i') after = 3;
            } else {
                after = 3;
            }
            transition = usesTransition(letter) && after != 3;
        } else if ((letter == 'c' || letter == 's' || letter == 'r') && next == 'z') {
            unit = letter == 'c' ? 76 : letter == 's' ? 73 : 59;
            ++index;
        } else if (letter == 'd' && (next == 0x9f || next == 0xbf)) {
            unit = next == 0x9f ? 61 : 62;
            ++index;
        } else if (letter == 'i' || letter == 'j') {
            const auto vowel = next == 'i' ? (letter == 'i' ? 19 : 3) : iVowel(next, false);
            if (next == 'y') {
                unit = 111;
                ++index;
            } else if (vowel != noUnit) {
                if (letter == 'i') {
                    unit = static_cast<std::uint16_t>(vowel);
                } else {
                    after = static_cast<std::uint16_t>(vowel);
                }
                ++index;
            }
        } else if (letter == 'n' && (next == 'k' || next == 'g' || next == 'n')) {
            unit = next == 'n' ? 82 : 81;
        } else if (letter == 'q' || letter == 'x') {
            after = letter == 'q' ? 5 : 71;
        } else if (letter == 'a' || letter == 'e' || letter == 'o' || letter == 'u') {
            transition = next == 'i';
            glide = next == 'u' && letter != 'u';
        } else if (letter == 0xb3 && next == 'u') {
            unit = 91;
        }
        if (unit != noUnit) units.push_back(unit);
        if (transition) units.push_back(96);
        if (glide) units.push_back(91);
        if (after != noUnit) units.push_back(after);
    }
    return units;
}

} // namespace syntalk
