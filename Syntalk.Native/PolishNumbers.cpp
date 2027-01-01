#include "PolishNumbers.h"

#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace syntalk {
namespace {

using Words = std::vector<std::string>;
using Table = std::array<std::string_view, 10>;

constexpr Table digits = {"zero", "jeden", "dwa", "trzy", "cztery", "pi\xea\xe6", "sze\x9c\xe6",
    "siedem", "osiem", "dziewi\xea\xe6"};
constexpr Table teens = {"dziesi\xea\xe6", "jedena\x9c" "cie", "dwana\x9c" "cie", "trzyna\x9c" "cie",
    "czterna\x9c" "cie", "pietna\x9c" "cie", "szesna\x9c" "cie", "siedemna\x9c" "cie",
    "osiemna\x9c" "cie", "dziewietna\x9c" "cie"};
constexpr Table tens = {"", "", "dwadzie\x9c" "cia", "trzydzie\x9c" "ci", "czterdzie\x9c" "ci",
    "pie\xf1" "dziesi\xb9t", "sze\x9c" "dziesi\xb9t", "siedemdziesi\xb9t", "osiemdziesi\xb9t",
    "dziewie\xf1" "dziesi\xb9t"};
constexpr Table hundreds = {"", "sto", "dwie\x9c" "cie", "trzysta", "czterysta", "pie\xf1" "cet",
    "sze\x9c" "set", "siedemset", "osiemset", "dziewie\xf1" "cet"};
constexpr std::array<std::array<std::string_view, 3>, 9> denominators{{
    {"dziesi\xb9ta", "dziesi\xb9te", "dziesi\xb9tych"},
    {"setna", "setne", "setnych"},
    {"tysi\xea" "czna", "tysi\xea" "czne", "tysi\xea" "cznych"},
    {"dziesi\xea" "ciotysi\xea" "czna", "dziesi\xea" "ciotysi\xea" "czne", "dziesi\xea" "ciotysi\xea" "cznych"},
    {"stutysi\xea" "czna", "stutysi\xea" "czne", "stutysi\xea" "cznych"},
    {"milionowa", "milionowe", "milionowych"},
    {"dziesi\xea" "ciomilionowa", "dziesi\xea" "ciomilionowe", "dziesi\xea" "ciomilionowych"},
    {"stumilionowa", "stumilionowe", "stumilionowych"},
    {"miliardowa", "miliardowe", "miliardowych"},
}};

void triplet(Words& words, unsigned value)
{
    if (value >= 100) {
        words.emplace_back(hundreds[value / 100]);
        value %= 100;
    }
    if (10 <= value && value < 20) {
        words.emplace_back(teens[value - 10]);
        return;
    }
    if (value >= 20) {
        words.emplace_back(tens[value / 10]);
        value %= 10;
    }
    if (value != 0) words.emplace_back(digits[value]);
}

void group(Words& words, unsigned value, const std::array<std::string_view, 3>& forms)
{
    if (value == 0) return;
    if (value != 1) triplet(words, value);
    const auto last = value % 10;
    const auto lastTwo = value % 100;
    const bool few = last >= 2 && last <= 4 && !(lastTwo >= 12 && lastTwo <= 14);
    words.emplace_back(forms[value == 1 ? 0 : few ? 1 : 2]);
}

} // namespace

std::vector<std::string> polishIntegerWords(std::string_view token)
{
    Words words;
    if (token.starts_with('-')) {
        words.emplace_back("minus");
        token.remove_prefix(1);
    }
    if (token.empty() || !std::ranges::all_of(token, [](char c) { return c >= '0' && c <= '9'; })) {
        throw std::invalid_argument("Expected one ASCII integer token");
    }
    if (token.front() == '0' || token.size() > 9) {
        for (const auto digit : token) words.emplace_back(digits[digit - '0']);
        return words;
    }
    unsigned value = 0;
    for (const auto digit : token) value = value * 10 + static_cast<unsigned>(digit - '0');
    group(words, value / 1000000, {"milion", "miliony", "milion\xf3w"});
    group(words, value / 1000 % 1000, {"tysi\xb9" "c", "tysi\xb9" "ce", "tysi\xea" "cy"});
    triplet(words, value % 1000);
    return words;
}

std::vector<std::string> polishDecimalWords(std::string_view integer, std::string_view fractional,
    char separator, PolishDecimalReading reading)
{
    if (fractional.empty() || !std::ranges::all_of(fractional, [](char c) { return c >= '0' && c <= '9'; })) {
        throw std::invalid_argument("Expected decimal digits after Polish number separator");
    }
    if (separator == '.') {
        auto words = polishIntegerWords(integer);
        words.emplace_back("kropka");
        for (auto& word : polishIntegerWords(fractional)) words.push_back(std::move(word));
        return words;
    }
    if (separator != ',') throw std::invalid_argument("Unsupported Polish fraction separator");
    const bool negative = integer.starts_with('-');
    if (negative) integer.remove_prefix(1);
    if (integer.empty()) throw std::invalid_argument("Expected digits before decimal comma");
    if (integer.size() <= 9) {
        const auto significant = integer.find_first_not_of('0');
        integer.remove_prefix(significant == std::string_view::npos ? integer.size() - 1 : significant);
    }
    auto words = polishIntegerWords(integer);
    if (negative) words.emplace(words.begin(), "minus");
    // SynTalk 1.6 keeps only the first eight places. Its denominator table
    // ends at millionths and its numerator formatter has two three-digit groups.
    const auto fullFraction = fractional;
    if (reading == PolishDecimalReading::legacy) fractional = fractional.substr(0, 8);
    const auto first = fractional.find_first_not_of('0');
    if (first == std::string_view::npos) return words;
    if (reading == PolishDecimalReading::legacy && fractional.size() - first > 6) {
        // The original can index outside the hundreds table here.
        // Use the full-precision path for such inputs.
        fractional = fullFraction;
        reading = PolishDecimalReading::fullPrecision;
    }
    if (fractional.size() > denominators.size()) {
        words.emplace_back("przecinek");
        for (const char digit : fractional) words.emplace_back(digits[digit - '0']);
        return words;
    }

    const auto numerator = fractional.substr(fractional.find_first_not_of('0'));
    auto numeratorWords = polishIntegerWords(numerator);
    const auto last = numerator.back();
    const bool singular = numerator == "1" || (numerator.size() > 3 && numerator.ends_with("001"));
    const bool few = last >= '2' && last <= '4' &&
        (numerator.size() < 2 || numerator[numerator.size() - 2] != '1');
    if (singular) numeratorWords.back() = "jedna";
    if (last == '2' && few) numeratorWords.back() = "dwie";
    words.emplace_back("i");
    for (auto& word : numeratorWords) words.push_back(std::move(word));
    if (reading != PolishDecimalReading::legacy || fractional.size() <= 6)
        words.emplace_back(denominators[fractional.size() - 1][singular ? 0 : few ? 1 : 2]);
    return words;
}

std::vector<std::string> polishVulgarFractionWords(const VulgarFraction& fraction, bool characterName)
{
    if (fraction.denominator == 2 && !characterName) return {"p\xf3\xb3"};
    constexpr std::array<std::array<std::string_view, 3>, 9> forms{{
        {"druga", "drugie", "drugich"},
        {"trzecia", "trzecie", "trzecich"},
        {"czwarta", "czwarte", "czwartych"},
        {"pi\xb9ta", "pi\xb9te", "pi\xb9tych"},
        {"sz\xf3sta", "sz\xf3ste", "sz\xf3stych"},
        {"si\xf3" "dma", "si\xf3" "dme", "si\xf3" "dmych"},
        {"\xf3sma", "\xf3sme", "\xf3smych"},
        {"dziewi\xb9ta", "dziewi\xb9te", "dziewi\xb9tych"},
        denominators.front(),
    }};
    const auto numerator = fraction.numerator;
    const auto form = numerator == 1 ? 0u : numerator <= 4 ? 1u : 2u;
    const auto count = numerator == 1 ? "jedna" : numerator == 2 ? "dwie" : digits[numerator];
    return {std::string(count), std::string(forms[fraction.denominator - 2][form])};
}

} // namespace syntalk
