#include "PolishGraphemes.h"
#include "SalsVoice.h"

#include <algorithm>
#include <cstddef>
#include <stdexcept>

namespace syntalk {
namespace {

constexpr std::uint16_t vowelFlag = 0x0004;
constexpr std::uint16_t consonantFlag = 0x0010;
constexpr std::uint16_t voicedFlag = 0x1000;
constexpr std::uint16_t voicelessFlag = 0x2000;

bool within(std::uint16_t id, unsigned first, unsigned last)
{
    return first <= id && id <= last;
}

std::uint16_t flags(const SalsVoice& voice, std::uint16_t id)
{
    const auto unit = std::ranges::find(voice.units, id, &SalsUnit::id);
    return unit == voice.units.end() ? 0 : unit->flags;
}

void unvoice(std::uint16_t& id) { if (within(id, 49, 62)) id += 14; }
void voiceConsonant(std::uint16_t& id) { if (within(id, 63, 76)) id -= 14; }

std::size_t endVowel(std::vector<std::uint16_t>& units, std::size_t index)
{
    auto& id = units[index];
    if (within(id, 1, 16)) {
        id += 32;
    } else if (within(id, 17, 22)) {
        const auto repeated = static_cast<std::uint16_t>(id + 16);
        id -= 16;
        units.insert(units.begin() + static_cast<std::ptrdiff_t>(index + 1), repeated);
        ++index;
    }
    return index;
}

std::size_t stressVowel(std::vector<std::uint16_t>& units, std::size_t index, bool phraseFinal)
{
    auto& id = units[index];
    if (phraseFinal && (within(id, 1, 6) || within(id, 17, 22))) {
        if (id > 16) id -= 16;
        const auto repeated = id;
        units.insert(units.begin() + static_cast<std::ptrdiff_t>(index), repeated);
        return index + 1;
    }
    if (within(id, 1, 16)) {
        id += 16;
    } else if (within(id, 33, 38)) {
        const auto repeated = static_cast<std::uint16_t>(id - 32);
        units.insert(units.begin() + static_cast<std::ptrdiff_t>(index), repeated);
        return index + 1;
    } else if (within(id, 39, 48)) {
        id -= 16;
    }
    return index;
}

} // namespace

void applyPolishWordContext(const SalsVoice& voice, std::vector<std::uint16_t>& units, bool colloquial)
{
    for (std::size_t index = 0; index + 1 < units.size(); ++index) {
        const auto left = units[index];
        const auto right = units[index + 1];
        const auto leftFlags = flags(voice, left);
        const auto rightFlags = flags(voice, right);
        if ((leftFlags & rightFlags & consonantFlag) != 0) {
            if ((leftFlags & voicedFlag) && (rightFlags & voicelessFlag)) {
                unvoice(units[index]);
            } else if ((leftFlags & voicelessFlag) && (rightFlags & voicedFlag)) {
                if (right == 59 || right == 55 || right == 56) {
                    unvoice(units[index + 1]);
                } else {
                    voiceConsonant(units[index]);
                }
            }
        }
        if ((leftFlags & rightFlags & vowelFlag) != 0) {
            index = endVowel(units, index);
            if (index + 2 < units.size()) {
                index = stressVowel(units, index + 1, false) - 1;
            }
        }
        if ((left == 77 || left == 93) && left == right) {
            units.insert(units.begin() + static_cast<std::ptrdiff_t>(index + 1), 106);
            ++index;
        } else if (colloquial && (leftFlags & 0x8004) == 0x8004 && (rightFlags & consonantFlag) != 0) {
            std::uint16_t nasal = 0;
            if ((rightFlags & 0x00a0) != 0) nasal = 79;
            else if ((rightFlags & 0x4400) == 0x4400) nasal = 80;
            else if ((rightFlags & 0x0400) != 0) nasal = 79;
            else if ((rightFlags & 0x0040) != 0) nasal = 77;
            if ((rightFlags & 0x0200) != 0 || nasal != 0) {
                units[index] = static_cast<std::uint16_t>(left - ((left == 7 || left == 15) ? 3 : 6));
            }
            if (nasal != 0) {
                units.insert(units.begin() + static_cast<std::ptrdiff_t>(index + 1), nasal);
                ++index;
            }
        }
    }
    if (colloquial && units.size() > 1) {
        auto& last = units.back();
        if (last == 8 || last == 16 || last == 40 || last == 48) last -= 6;
    }
}

std::pair<std::size_t, std::size_t> applyPolishWordStress(const SalsVoice& voice,
    std::vector<std::uint16_t>& units, bool phraseFinal)
{
    std::size_t stressed = units.size();
    for (std::size_t index = units.size(); index > 0; --index) {
        if (!(flags(voice, units[index - 1]) & vowelFlag)) continue;
        const bool secondVowel = stressed != units.size();
        stressed = index - 1;
        if (secondVowel) break;
    }
    if (stressed == units.size()) return {};
    return {stressed, stressVowel(units, stressed, phraseFinal) + 1};
}

std::size_t countPolishVowels(const SalsVoice& voice, std::span<const std::uint16_t> units)
{
    return static_cast<std::size_t>(std::ranges::count_if(units,
        [&](auto id) { return (flags(voice, id) & vowelFlag) != 0; }));
}

void devoicePolishEnding(const SalsVoice& voice, std::vector<std::uint16_t>& units)
{
    if (!units.empty() && (flags(voice, units.back()) & voicedFlag) != 0) unvoice(units.back());
}

void applyPolishGroupEnding(const SalsVoice& voice, std::vector<std::uint16_t>& units)
{
    if (units.empty()) {
        return;
    }
    if ((flags(voice, units.back()) & vowelFlag) != 0) {
        endVowel(units, units.size() - 1);
    } else {
        switch (units.back()) {
        case 77: units.back() = 83; break;
        case 79: units.back() = 84; break;
        case 91: case 93: units.back() = 92; break;
        default: break;
        }
    }
}

void applyPolishWordBoundaries(const SalsVoice& voice, std::span<std::vector<std::uint16_t>> words,
    std::span<const PolishWordMode> modes, bool fluentSpeech)
{
    if (!modes.empty() && modes.size() != words.size()) {
        throw std::invalid_argument("Invalid Polish word boundary flags");
    }
    std::size_t previousIndex = words.size();
    for (std::size_t index = 0; index < words.size(); ++index) {
        auto& word = words[index];
        if (word.empty()) continue;
        if (previousIndex != words.size()) {
            auto& previous = words[previousIndex];
            const auto first = word.front();
            const auto last = previous.size() - 1;
            const auto lastFlags = flags(voice, previous[last]);
            const auto firstFlags = flags(voice, first);
            const auto previousMode = modes.empty() ? PolishWordMode::ordinary : modes[previousIndex];
            const bool layoutBreak = previousMode == PolishWordMode::lineBreak;
            // A p100 in an explicit transcription is a unit, not an end-of-sentence boundary.
            const bool sentenceEnd = previous.front() == 109 && previousMode != PolishWordMode::phonetic &&
                previousMode != PolishWordMode::addressSeparator;
            if (!layoutBreak && !sentenceEnd && previous.front() != 110 &&
                (!fluentSpeech || (firstFlags & vowelFlag) || (firstFlags & lastFlags & 0x8010) == 0x8010)) {
                previous.push_back(107);
            }
            if (previousMode != PolishWordMode::phonetic && (lastFlags & firstFlags & consonantFlag) != 0) {
                if ((lastFlags & voicedFlag) && (firstFlags & voicelessFlag)) {
                    // This call targets the consonant before any newly inserted pause.
                    unvoice(previous[last]);
                } else if ((lastFlags & voicelessFlag) && (firstFlags & voicedFlag) &&
                    first != 59 && first != 55 && first != 56) {
                    voiceConsonant(previous[last]);
                }
            }
        }
        previousIndex = index;
    }
}

} // namespace syntalk
