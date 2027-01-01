#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace syntalk {

struct SalsPeriod {
    std::uint32_t start;
    std::uint16_t length;
    std::array<std::uint16_t, 7> parameters;
};

struct SalsUnit {
    std::string name;
    std::uint16_t id;
    std::uint16_t flags;
    std::uint32_t metadata;
    std::uint32_t duration;
    std::vector<SalsPeriod> periods;
};

// The historical settings dialog regenerates these four units in the
// primary bank. Explicit Pau tags use a separate sample count.
struct SalsPauseDurations {
    std::uint32_t p003 = 30;
    std::uint32_t p010 = 70;
    std::uint32_t p050 = 200;
    std::uint32_t p100 = 500;
};

struct SalsVoice {
    std::uint32_t sampleRate;
    std::array<std::uint16_t, 4> version;
    std::vector<SalsUnit> units;
    std::uint32_t sourceSampleRate;
    SalsPauseDurations pauseMs{};
};

struct SalsRenderStep {
    std::uint32_t sampleRate;
    std::optional<std::uint16_t> unitId;
    std::size_t sampleCount;
    std::vector<std::uint32_t> positions;
    bool voiced = false;
};

struct SalsTimedUnit {
    std::optional<std::uint16_t> unitId;
    std::size_t pauseSamples;
    bool stressed = false;
};

struct SalsPitchContour {
    double start = 0.0;
    double end = 0.0;
    double cents = 0.0;
    double accentPosition = 0.0;
    double accentCents = 0.0;
};

[[nodiscard]] SalsVoice parseSalsVoice(std::span<const std::byte> file);
[[nodiscard]] SalsVoice parseAlofVoice(std::span<const std::byte> file);
[[nodiscard]] SalsVoice parseSaluVoice(std::span<const std::byte> file);
[[nodiscard]] SalsVoice parseUnitDirectory(std::uint32_t bank,
    const std::function<std::string(std::string_view)>& readFile, bool au);
[[nodiscard]] SalsVoice prepareSalsVoice(SalsVoice voice);
[[nodiscard]] const SalsVoice& selectVoiceBank(std::span<const SalsVoice> voices, std::uint16_t pitch);

// Positions are nondecreasing source offsets in unsigned Q16.16 units.
void renderSalsUnit(const SalsUnit& unit, std::span<const std::uint32_t> positions,
    std::span<std::int16_t> output);

void renderSalsStep(std::span<const SalsVoice> voices, const SalsRenderStep& step,
    std::span<std::int16_t> output);

void shiftUnvoicedPitch(std::span<const SalsVoice> voices, const SalsRenderStep& step,
    std::uint16_t pitch, float factor, std::span<std::int16_t> output);

[[nodiscard]] std::vector<std::int16_t> renderSalsPlan(std::span<const SalsVoice> voices,
    std::span<const SalsRenderStep> plan);

// Recreates the original source positions for one word after contextual unit selection.
[[nodiscard]] std::vector<SalsRenderStep> planSalsWord(std::span<const SalsVoice> voices,
    std::span<const SalsTimedUnit> units, std::uint16_t pitch);

[[nodiscard]] bool visitSalsWord(std::span<const SalsVoice> voices,
    std::span<const SalsTimedUnit> units, std::uint16_t pitch,
    const std::function<bool(SalsRenderStep&&)>& visit, SalsPitchContour contour = {},
    std::uint32_t* sourcePhase = nullptr);

} // namespace syntalk
