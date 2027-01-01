#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace syntalk {

struct SalsVoice;

enum class PolishWordMode : std::uint8_t { ordinary, spelled, phonetic, lineBreak, addressSeparator };

// Matches the ordinary-word path for lowercase CP1250 text, after normalization.
[[nodiscard]] std::vector<std::uint16_t> polishGraphemeUnits(std::string_view token);

// Applies the ordinary-word rules. Phrase boundaries and stress are determined by the caller.
void applyPolishWordContext(const SalsVoice& voice, std::vector<std::uint16_t>& units, bool colloquial = true);
[[nodiscard]] std::size_t countPolishVowels(const SalsVoice& voice, std::span<const std::uint16_t> units);
void devoicePolishEnding(const SalsVoice& voice, std::vector<std::uint16_t>& units);
void applyPolishGroupEnding(const SalsVoice& voice, std::vector<std::uint16_t>& units);
void applyPolishWordBoundaries(const SalsVoice& voice, std::span<std::vector<std::uint16_t>> words,
    std::span<const PolishWordMode> modes = {}, bool fluentSpeech = true);
std::pair<std::size_t, std::size_t> applyPolishWordStress(const SalsVoice& voice,
    std::vector<std::uint16_t>& units, bool phraseFinal);

} // namespace syntalk
