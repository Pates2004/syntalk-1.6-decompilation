#include "SalsVoice.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace syntalk {
namespace {

constexpr std::uint16_t voicelessUnit = 0x2000;
constexpr std::uint16_t breathUnit = 85; // The h/hi source recordings also back the voiceless ch/chi aliases.

struct UnvoicedPitchReference {
    std::uint16_t unit;
    double lowerPitch;
    double higherPitch;
    double lowerWeight;
    double higherWeight;
};

// Select source recordings and blending strengths per consonant. The high bank
// can make some sibilants excessively bright even after duration matching.
constexpr std::array unvoicedPitchReferences{
    UnvoicedPitchReference{71, 80, 215, 0.50, 0.65},  // s
    UnvoicedPitchReference{72, 123, 270, 1, 1},       // ś
    UnvoicedPitchReference{73, 80, 200, 0.50, 0.85},  // sz
    UnvoicedPitchReference{74, 80, 400, 1, 1},        // c
    UnvoicedPitchReference{75, 123, 270, 1, 1},       // ć
    UnvoicedPitchReference{76, 80, 185, 0.70, 0.60},  // cz
};

double smoothstep(double progress)
{
    const double position = std::clamp(progress, 0.0, 1.0);
    return position * position * (3.0 - 2.0 * position);
}

double smoothPitch(double from, double to, double progress)
{
    return from + (to - from) * smoothstep(progress);
}

std::int32_t coefficient(const SalsPeriod& period, std::size_t firstWord)
{
    const auto bits = static_cast<std::uint32_t>(period.parameters[firstWord]) |
        (static_cast<std::uint32_t>(period.parameters[firstWord + 1]) << 16);
    return std::bit_cast<std::int32_t>(bits);
}

std::uint32_t multiplyQ16(std::int32_t left, std::int32_t right)
{
    const auto product = static_cast<std::int64_t>(left) * right;
    return static_cast<std::uint32_t>(product >> 16);
}

std::int16_t evaluatePeriod(const SalsPeriod& period, std::int32_t position)
{
    const auto quadratic = static_cast<std::uint32_t>(coefficient(period, 3)) +
        multiplyQ16(position, coefficient(period, 5));
    const auto linear = static_cast<std::uint32_t>(coefficient(period, 1)) +
        multiplyQ16(position, std::bit_cast<std::int32_t>(quadratic));
    const auto sample = (static_cast<std::uint32_t>(period.parameters[0]) << 16) +
        multiplyQ16(position, std::bit_cast<std::int32_t>(linear));
    return std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(sample >> 16));
}

// Keep the attack and release of the source recording at the ends. Stretch the
// spacing of the overlapping grains so the new spectrum keeps the old duration.
std::vector<double> fitNoiseDuration(std::span<const std::int16_t> source, std::size_t length)
{
    const auto grain = std::min({std::size_t{448}, source.size(), length});
    std::vector<double> result(length);
    if (grain < 2) return result;
    std::ranges::copy(source.first(grain), result.begin());
    const auto hop = grain / 2;
    const auto steps = (length - grain + hop - 1) / hop;
    if (!steps) return result;
    std::size_t previousEnd = grain;
    for (std::size_t step = 1; step <= steps; ++step) {
        const auto start = (step * (length - grain) + steps / 2) / steps;
        const auto target = (step * (source.size() - grain) + steps / 2) / steps;
        const auto overlap = previousEnd - start;
        for (std::size_t i = 0; i < overlap; ++i) {
            const auto weight = smoothstep(static_cast<double>(i + 1) / (overlap + 1));
            result[start + i] = std::lerp(result[start + i], static_cast<double>(source[target + i]), weight);
        }
        std::ranges::copy(source.subspan(target + overlap, grain - overlap), result.begin() + previousEnd);
        previousEnd = start + grain;
    }
    return result;
}

double energy(std::span<const double> samples)
{
    double sum = 0;
    for (const auto sample : samples) sum += sample * sample;
    return sum;
}

} // namespace

void renderSalsUnit(const SalsUnit& unit, std::span<const std::uint32_t> positions,
    std::span<std::int16_t> output)
{
    if (positions.size() != output.size()) {
        throw std::invalid_argument("SALS source positions and output sizes differ");
    }
    if ((unit.flags & 2) != 0) {
        std::ranges::fill(output, std::int16_t{0});
        return;
    }
    auto period = unit.periods.begin();
    for (std::size_t index = 0; index < positions.size(); ++index) {
        const auto position = positions[index];
        if (index && position < positions[index - 1]) {
            throw std::invalid_argument("SALS source positions must be nondecreasing");
        }
        const auto tick = position >> 16;
        while (period != unit.periods.end() && tick >= static_cast<std::uint64_t>(period->start) + period->length) {
            ++period;
        }
        if (period == unit.periods.end() || tick < period->start) {
            throw std::out_of_range("SALS source position is outside the unit");
        }
        const auto offset = position - (period->start << 16);
        output[index] = evaluatePeriod(*period, std::bit_cast<std::int32_t>(offset));
    }
}

void renderSalsStep(std::span<const SalsVoice> voices, const SalsRenderStep& step,
    std::span<std::int16_t> output)
{
    if (output.size() != step.sampleCount) throw std::invalid_argument("Invalid SALS output span");
    if (step.unitId) {
        const auto voice = std::ranges::find(voices, step.sampleRate, &SalsVoice::sampleRate);
        if (voice == voices.end()) {
            throw std::invalid_argument("Unknown SALS voice bank");
        }
        const auto unit = std::ranges::find(voice->units, *step.unitId, &SalsUnit::id);
        if (unit == voice->units.end()) {
            throw std::invalid_argument("Unknown SALS unit ID");
        }
        const bool silence = (unit->flags & 2) != 0;
        if ((!silence && step.positions.size() != step.sampleCount) || (silence && !step.positions.empty())) {
            throw std::invalid_argument("Invalid SALS render step");
        }
        if (!silence) {
            renderSalsUnit(*unit, step.positions, output);
            return;
        }
    } else if (!step.positions.empty()) {
        throw std::invalid_argument("SALS pause cannot have source positions");
    }
    std::ranges::fill(output, std::int16_t{0});
}

void shiftUnvoicedPitch(std::span<const SalsVoice> voices, const SalsRenderStep& step,
    std::uint16_t pitch, float factor, std::span<std::int16_t> output)
{
    if (factor == 1.0f || output.size() < 4 || step.voiced || !step.unitId) return;
    const auto reference = std::ranges::find(unvoicedPitchReferences, *step.unitId, &UnvoicedPitchReference::unit);
    if (reference == unvoicedPitchReferences.end()) return;

    const bool raised = factor > 1.0f;
    const double targetPitch = raised ? reference->higherPitch : reference->lowerPitch;
    const auto target = std::clamp(std::lround(pitch * targetPitch / 160.0), 80L, 400L);
    if (target == pitch) return;
    const auto bank = std::ranges::find(voices, target > 240 ? 11025u : 22050u, &SalsVoice::sampleRate);
    if (bank == voices.end() || std::ranges::find(bank->units, *step.unitId, &SalsUnit::id) == bank->units.end()) return;

    const auto strength = raised ? reference->higherWeight * smoothstep((factor - 1.0) / 1.5) :
        reference->lowerWeight * smoothstep((1.0 - factor) / 0.5);
    const auto fade = std::min<std::size_t>(176, output.size() / 2);
    const std::array unit{SalsTimedUnit{step.unitId, 0}};
    (void)visitSalsWord(voices, unit, static_cast<std::uint16_t>(target), [&](const SalsRenderStep& source) {
        if (source.sampleCount < 2) return true;
        std::vector<std::int16_t> recorded(source.sampleCount);
        renderSalsStep(voices, source, recorded);
        const auto fitted = fitNoiseDuration(recorded, output.size());
        double originalEnergy = 0;
        for (const auto sample : output) originalEnergy += static_cast<double>(sample) * sample;
        const auto fittedEnergy = energy(fitted);
        if (fittedEnergy == 0 || originalEnergy == 0) return true;
        const auto gain = std::sqrt(originalEnergy / fittedEnergy);
        for (std::size_t i = 0; i < output.size(); ++i) {
            const auto fromEdge = std::min(i, output.size() - i - 1);
            const auto weight = strength * smoothstep(static_cast<double>(fromEdge) / (fade - 1));
            const auto sample = output[i] * std::sqrt(1.0 - weight) + fitted[i] * gain * std::sqrt(weight);
            output[i] = static_cast<std::int16_t>(std::clamp(std::lround(sample), -32768L, 32767L));
        }
        return true;
    });
}

std::vector<std::int16_t> renderSalsPlan(std::span<const SalsVoice> voices,
    std::span<const SalsRenderStep> plan)
{
    std::vector<std::int16_t> pcm;
    for (const auto& step : plan) {
        if (step.sampleCount > pcm.max_size() - pcm.size()) {
            throw std::invalid_argument("SALS output is too large");
        }
        const auto start = pcm.size();
        pcm.resize(start + step.sampleCount);
        renderSalsStep(voices, step, std::span(pcm).subspan(start));
    }
    return pcm;
}

const SalsVoice& selectVoiceBank(std::span<const SalsVoice> voices, std::uint16_t pitch)
{
    if (pitch < 80 || pitch > 400) {
        throw std::invalid_argument("SALS source pitch is out of range");
    }
    const std::uint32_t bank = pitch > 240 ? 11025 : 22050;
    const auto voice = std::ranges::find(voices, bank, &SalsVoice::sampleRate);
    if (voice == voices.end()) {
        throw std::invalid_argument("Missing voice bank");
    }
    return *voice;
}

bool visitSalsWord(std::span<const SalsVoice> voices,
    std::span<const SalsTimedUnit> units, std::uint16_t pitch,
    const std::function<bool(SalsRenderStep&&)>& visit, SalsPitchContour contour, std::uint32_t* sourcePhase)
{
    const auto& voice = selectVoiceBank(voices, pitch);
    const auto bank = voice.sampleRate;
    const double relativePitch = pitch * static_cast<double>(0.00625f);
    const auto stride = static_cast<std::uint32_t>(relativePitch * (bank == 11025 ? 32768.0 : 65536.0));
    const auto unitFor = [&](auto id) { return std::ranges::find(voice.units, id, &SalsUnit::id); };
    const double pitchChange = std::exp2(contour.cents / 1200.0) - 1.0;
    const double accentChange = std::exp2(contour.accentCents / 1200.0) - 1.0;
    std::uint64_t total = 0;
    if (contour.cents != 0.0 && contour.end > 0.0) {
        for (const auto& entry : units) {
            if (!entry.unitId) continue;
            const auto unit = unitFor(*entry.unitId);
            if (unit == voice.units.end()) throw std::invalid_argument("Invalid SALS unit in contour");
            total += static_cast<std::uint64_t>(unit->duration) << 16;
        }
    }

    std::uint64_t consumed = 0;
    std::uint64_t position = sourcePhase ? *sourcePhase : 0;
    std::uint64_t neutralPosition = position;
    for (const auto& entry : units) {
        if (!entry.unitId) {
            if (!visit({bank, std::nullopt, entry.pauseSamples, {}})) return false;
            position = neutralPosition = 0;
            continue;
        }
        const auto unit = unitFor(*entry.unitId);
        if (unit == voice.units.end() || unit->duration > 65536 || entry.pauseSamples != 0) {
            throw std::invalid_argument("Invalid SALS unit in word");
        }
        const auto end = static_cast<std::uint64_t>(unit->duration) << 16;
        SalsRenderStep step{bank, unit->id, 0, {}, (unit->flags & (voicelessUnit | 2)) == 0 &&
            unit->id != breathUnit && unit->id != breathUnit + 1};
        // The contour still advances over consonants. Unvoiced noise has no F0 to shift.
        if (total && step.voiced) {
            const auto sourceProgress = (contour.end - contour.start) / static_cast<double>(total);
            while (position < end) {
                step.positions.push_back(static_cast<std::uint32_t>(position));
                const double progress = contour.start + sourceProgress * (consumed + position);
                const auto accent = contour.accentPosition;
                const auto change = progress < accent
                    ? smoothPitch(0.0, accentChange, progress / accent)
                    : smoothPitch(accentChange, pitchChange, (progress - accent) / (1.0 - accent));
                position += static_cast<std::uint32_t>(stride * (1.0 + change) + 0.5);
            }
        } else {
            // An unvoiced onset retains the source phase it would have without intonation.
            if (total) position = neutralPosition;
            for (; position < end; position += stride) step.positions.push_back(static_cast<std::uint32_t>(position));
        }
        step.sampleCount = step.positions.size();
        if (!visit(std::move(step))) return false;
        position -= end;
        if (total) {
            if (neutralPosition < end) neutralPosition += (end - neutralPosition + stride - 1) / stride * stride;
            neutralPosition -= end;
        }
        consumed += end;
    }
    if (sourcePhase) *sourcePhase = static_cast<std::uint32_t>(position);
    return true;
}

std::vector<SalsRenderStep> planSalsWord(std::span<const SalsVoice> voices,
    std::span<const SalsTimedUnit> units, std::uint16_t pitch)
{
    std::vector<SalsRenderStep> plan;
    plan.reserve(units.size());
    (void)visitSalsWord(voices, units, pitch, [&](SalsRenderStep&& step) {
        plan.push_back(std::move(step));
        return true;
    });
    return plan;
}

} // namespace syntalk
