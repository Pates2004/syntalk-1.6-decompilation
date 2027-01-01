#include "SalsVoice.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace syntalk {
namespace {

using Bytes = std::span<const std::byte>;
constexpr std::size_t periodSize = 20;

std::uint16_t readU16(Bytes bytes, std::size_t offset)
{
    return static_cast<std::uint16_t>(std::to_integer<unsigned>(bytes[offset]) |
        (std::to_integer<unsigned>(bytes[offset + 1]) << 8));
}

std::uint32_t readU32(Bytes bytes, std::size_t offset)
{
    return readU16(bytes, offset) |
        (static_cast<std::uint32_t>(readU16(bytes, offset + 2)) << 16);
}

std::string_view text(Bytes bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::uint32_t parseSwavRate(Bytes bytes)
{
    if (bytes.size() != 16 || readU16(bytes, 0) != 1 || readU16(bytes, 2) != 1 ||
        readU16(bytes, 12) != 2 || readU16(bytes, 14) != 16) {
        throw std::runtime_error("Unsupported SWAV sample format");
    }
    const auto sampleRate = readU32(bytes, 4);
    if ((sampleRate != 11025 && sampleRate != 22050) || readU32(bytes, 8) != sampleRate * 2) {
        throw std::runtime_error("Unsupported SWAV sample rate");
    }
    return sampleRate;
}

std::uint32_t readBankRate(Bytes bytes)
{
    if (bytes.size() != 16) throw std::runtime_error("Invalid voice format chunk");
    // Bank payloads have their own representation. Only the rate is used to size generated pauses.
    const auto rate = readU32(bytes, 4);
    if (rate > 524288) throw std::runtime_error("Voice rate exceeds the supported pause buffer");
    return rate;
}

SalsUnit parseUnitInfo(Bytes bytes, bool alof = false)
{
    if (bytes.size() != (alof ? 12u : 16u) || bytes[0] == std::byte{0}) {
        throw std::runtime_error("Invalid SALS unit metadata");
    }
    const auto name = text(bytes.first(8));
    return {std::string(name.substr(0, name.find('\0'))), readU16(bytes, 8),
        readU16(bytes, 10), alof ? 0u : readU32(bytes, 12), 0, {}};
}

void parsePeriods(Bytes bytes, SalsUnit& unit)
{
    if (bytes.size() < 4 || (bytes.size() - 4) % periodSize != 0) {
        throw std::runtime_error("Invalid SALS period data size");
    }
    const auto count = readU32(bytes, 0);
    if (count == 0 || count != (bytes.size() - 4) / periodSize) {
        throw std::runtime_error("Invalid SALS period count");
    }

    bytes = bytes.subspan(4);
    unit.periods.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto record = bytes.subspan(index * periodSize, periodSize);
        SalsPeriod period{readU32(record, 0), readU16(record, 4), {}};
        if (period.start != unit.duration || period.length == 0 ||
            period.length > std::numeric_limits<std::uint32_t>::max() - unit.duration) {
            throw std::runtime_error("Invalid SALS period timeline");
        }
        for (std::size_t parameter = 0; parameter < period.parameters.size(); ++parameter) {
            period.parameters[parameter] = readU16(record, 6 + parameter * 2);
        }
        unit.periods.push_back(period);
        unit.duration += period.length;
    }
}

struct VoiceChunk {
    std::string_view tag;
    Bytes body;
};

VoiceChunk readChunk(Bytes& chunks, bool wordAligned = true)
{
    if (chunks.size() < 8) throw std::runtime_error("Truncated SALS chunk header");
    const auto tag = text(chunks.first(4));
    const auto size = readU32(chunks, 4);
    chunks = chunks.subspan(8);
    const auto padding = wordAligned ? size & 1u : 0u;
    if (size > chunks.size() || padding > chunks.size() - size) {
        throw std::runtime_error("Truncated SALS chunk body");
    }
    const auto body = chunks.first(size);
    chunks = chunks.subspan(static_cast<std::size_t>(size) + padding);
    return {tag, body};
}

bool usesRiffPadding(Bytes chunks)
{
    // The historical banks allow odd auxiliary chunks without padding. Also accept standard RIFF padding.
    while (chunks.size() >= 8) {
        const auto size = readU32(chunks, 4);
        if (size > chunks.size() - 8) return true;
        chunks = chunks.subspan(8 + size);
    }
    return !chunks.empty();
}

constexpr std::array<std::uint16_t, 4> synthesisVersion{1, 6, 2, 2};
constexpr std::array<std::uint16_t, 4> alofVersion{1, 1, 2, 3};
constexpr std::array<std::uint16_t, 4> saluVersion{1, 6, 1, 8};

std::array<std::uint16_t, 4> readVoiceVersion(Bytes bytes)
{
    if (bytes.size() != 16) throw std::runtime_error("Invalid voice version chunk");
    return {readU16(bytes, 0), readU16(bytes, 2), readU16(bytes, 4), readU16(bytes, 6)};
}

struct UnitDescriptor {
    std::string_view name;
    std::uint16_t id;
    std::uint16_t flags;
};

// SynTalk 1.6 directory manifest. Some unit IDs deliberately reuse the same filename.
constexpr UnitDescriptor unitManifest[] = {
    {"a", 1, 0x0004}, {"e", 2, 0x0004}, {"i", 3, 0x0004}, {"o", 4, 0x0004},
    {"u", 5, 0x0004}, {"y", 6, 0x0004}, {"an", 7, 0x8004}, {"en", 8, 0x8004},
    {"ia", 9, 0x0004}, {"ie", 10, 0x0004}, {"io", 12, 0x0004}, {"iu", 13, 0x0004},
    {"err", 14, 0x0004}, {"ian", 15, 0x8004}, {"ien", 16, 0x8004}, {"aa", 17, 0x0004},
    {"ee", 18, 0x0004}, {"ii", 19, 0x0004}, {"oo", 20, 0x0004}, {"uu", 21, 0x0004},
    {"yy", 22, 0x0004}, {"aan", 23, 0x8004}, {"een", 24, 0x8004}, {"iaa", 25, 0x0004},
    {"iee", 26, 0x0004}, {"ioo", 28, 0x0004}, {"iuu", 29, 0x0004}, {"err", 30, 0x0004},
    {"iaan", 31, 0x8004}, {"ieen", 32, 0x8004}, {"a_", 33, 0x0004}, {"e_", 34, 0x0004},
    {"i_", 35, 0x0004}, {"o_", 36, 0x0004}, {"u_", 37, 0x0004}, {"y_", 38, 0x0004},
    {"aan", 39, 0x8004}, {"een", 40, 0x8004}, {"ia_", 41, 0x0004}, {"ie_", 42, 0x0004},
    {"i_", 43, 0x0004}, {"io_", 44, 0x0004}, {"iu_", 45, 0x0004}, {"err", 46, 0x0004},
    {"iaan", 47, 0x8004}, {"ieen", 48, 0x8004}, {"b", 49, 0x1050}, {"bi", 50, 0x5050},
    {"d", 51, 0x1090}, {"di", 52, 0x5090}, {"g", 53, 0x1030}, {"gi", 54, 0x5030},
    {"w", 55, 0x1110}, {"wi", 56, 0x5110}, {"z", 57, 0x1110}, {"zi", 58, 0x5110},
    {"rz", 59, 0x1110}, {"dz", 60, 0x1410}, {"dzi", 61, 0x5410}, {"drz", 62, 0x1410},
    {"p", 63, 0x2050}, {"pi", 64, 0x6050}, {"t", 65, 0x2090}, {"ti", 66, 0x6090},
    {"k", 67, 0x2030}, {"ki", 68, 0x6030}, {"f", 69, 0x2110}, {"fi", 70, 0x6110},
    {"s", 71, 0x2110}, {"si", 72, 0x6110}, {"sz", 73, 0x2110}, {"c", 74, 0x2410},
    {"ci", 75, 0x6410}, {"cz", 76, 0x2410}, {"m", 77, 0x8010}, {"mi", 78, 0xc010},
    {"n", 79, 0x8010}, {"ni", 80, 0xc010}, {"ng", 81, 0x8010}, {"nn", 82, 0x8010},
    {"m_", 83, 0x8010}, {"n_", 84, 0x8010}, {"h", 85, 0x0110}, {"hi", 86, 0x4110},
    {"l", 89, 0x0210}, {"li", 90, 0x4210}, {"ll", 91, 0x0210}, {"ll_", 92, 0x0210},
    {"lll", 93, 0x0210}, {"r", 94, 0x0810}, {"ri", 95, 0x4810}, {"j", 96, 0x0008},
    {"jj", 97, 0x0008}, {"err", 111, 0x0001},
};

void parseSwavUnit(Bytes file, std::uint32_t bank, SalsUnit& unit)
{
    if (file.size() < 12 || text(file.first(4)) != "RIFF" ||
        readU32(file, 4) != file.size() - 8 || text(file.subspan(8, 4)) != "SWAV") {
        throw std::runtime_error("Invalid RIFF/SWAV unit header");
    }
    bool hasFormat = false;
    bool hasVersion = false;
    bool hasMaximum = false;
    auto chunks = file.subspan(12);
    while (!chunks.empty()) {
        const auto [tag, body] = readChunk(chunks);
        if (tag == "fmt ") {
            if (hasFormat || parseSwavRate(body) != bank) throw std::runtime_error("Invalid SWAV sample rate");
            hasFormat = true;
        } else if (tag == "VER ") {
            if (hasVersion || body.size() != 16) throw std::runtime_error("Invalid SWAV version record");
            for (std::size_t index = 0; index < synthesisVersion.size(); ++index) {
                if (readU16(body, index * 2) != synthesisVersion[index]) {
                    throw std::runtime_error("Unsupported SWAV version");
                }
            }
            hasVersion = true;
        } else if (tag == "maxe") {
            if (hasMaximum || body.size() != 4) throw std::runtime_error("Invalid SWAV maximum record");
            unit.metadata = readU32(body, 0);
            hasMaximum = true;
        } else if (tag == "data") {
            if (!unit.periods.empty() || body.size() > 4 + 65535 * periodSize) {
                throw std::runtime_error("Invalid SWAV data record");
            }
            parsePeriods(body, unit);
        }
    }
    if (!hasFormat || !hasVersion || !hasMaximum || unit.periods.empty() || unit.duration >= 65536) {
        throw std::runtime_error("Incomplete SWAV unit");
    }
    unit.periods.push_back({unit.duration++, 1, {}});
}

void setCoefficient(SalsPeriod& period, std::size_t offset, double value)
{
    if (std::abs(value) >= 32767.0) value = std::copysign(32766.0, value);
    const auto fixed = static_cast<std::uint32_t>(static_cast<std::int32_t>(value * 65536.0));
    period.parameters[offset] = static_cast<std::uint16_t>(fixed);
    period.parameters[offset + 1] = static_cast<std::uint16_t>(fixed >> 16);
}

Bytes saluAudio(Bytes bytes)
{
    const auto bigEndian = [&](std::size_t offset) {
        return (static_cast<std::uint32_t>(std::to_integer<unsigned>(bytes[offset])) << 24) |
            (static_cast<std::uint32_t>(std::to_integer<unsigned>(bytes[offset + 1])) << 16) |
            (static_cast<std::uint32_t>(std::to_integer<unsigned>(bytes[offset + 2])) << 8) |
            std::to_integer<unsigned>(bytes[offset + 3]);
    };
    if (bytes.size() < 24 || text(bytes.first(4)) != ".snd" || bigEndian(12) != 1 || bigEndian(20) != 1) {
        throw std::runtime_error("Unsupported SALU audio format");
    }
    const auto offset = bigEndian(4);
    const auto length = bigEndian(8);
    if (offset < 24 || offset > bytes.size() || length > bytes.size() - offset || length > 65536) {
        throw std::runtime_error("Invalid SALU audio length");
    }
    return bytes.subspan(offset, length);
}

std::uint16_t decodeMuLaw(std::byte value)
{
    const auto code = std::to_integer<unsigned>(~value);
    const auto exponent = (code >> 4) & 7;
    const auto magnitude = static_cast<int>(((132 + 8 * (code & 15)) << exponent) - 132);
    return static_cast<std::uint16_t>(code & 128 ? -magnitude : magnitude);
}

void parseSaluSteps(Bytes bytes, Bytes audio, SalsUnit& unit)
{
    if (bytes.size() < 16 || text(bytes.first(4)) != "step" || readU32(bytes, 4) != bytes.size() - 8) {
        throw std::runtime_error("Invalid SALU step chunk");
    }
    unit.metadata = readU32(bytes, 8);
    const auto count = readU32(bytes, 12);
    auto encoded = bytes.subspan(16);
    if (count < 2 || count > encoded.size() || count > audio.size()) {
        throw std::runtime_error("Invalid SALU step count");
    }
    unit.periods.reserve(count);
    std::size_t duration = 0;
    for (std::size_t index = 0; index < count; ++index) {
        unsigned length = 0;
        unsigned byte = 255;
        while (byte == 255) {
            if (encoded.empty()) throw std::runtime_error("Truncated SALU step");
            byte = std::to_integer<unsigned>(encoded.front());
            encoded = encoded.subspan(1);
            if (byte > audio.size() - duration - length) throw std::runtime_error("Invalid SALU step timeline");
            length += byte;
        }
        if (!length || length > 65535) throw std::runtime_error("Invalid SALU step length");
        unit.periods.push_back({static_cast<std::uint32_t>(duration), static_cast<std::uint16_t>(length),
            {decodeMuLaw(audio[duration])}});
        duration += length;
    }
    if (!encoded.empty() || duration != audio.size()) throw std::runtime_error("Incomplete SALU step timeline");
    unit.duration = static_cast<std::uint32_t>(duration);

    // SALU stores nonuniform knots. Fit a natural cubic spline through the decoded samples at those knots.
    const auto sample = [&](std::size_t index) {
        return std::bit_cast<std::int16_t>(unit.periods[index].parameters[0]);
    };
    std::vector<double> factors(count);
    std::vector<double> curvature(count);
    for (std::size_t index = 1; index + 1 < count; ++index) {
        const auto previous = unit.periods[index - 1].length;
        const auto current = unit.periods[index].length;
        const auto inverse = 1.0 / (2 * (previous + current) - previous * factors[index - 1]);
        const auto difference = static_cast<double>(sample(index + 1) - sample(index)) / current -
            static_cast<double>(sample(index) - sample(index - 1)) / previous;
        factors[index] = current * inverse;
        curvature[index] = (difference - previous * curvature[index - 1]) * inverse;
    }
    for (std::size_t index = count - 2; index > 0; --index) {
        curvature[index] -= curvature[index + 1] * factors[index];
    }
    for (std::size_t index = 0; index + 1 < count; ++index) {
        auto& period = unit.periods[index];
        const auto reciprocal = 1.0 / period.length;
        const auto left = curvature[index];
        const auto right = curvature[index + 1];
        setCoefficient(period, 1, (sample(index + 1) - sample(index)) * reciprocal - period.length * (left + left + right));
        setCoefficient(period, 3, 3.0 * left);
        setCoefficient(period, 5, (right - left) * reciprocal);
    }
}

void convertAlofSamples(Bytes bytes, SalsUnit& unit)
{
    // The original reader consumes pairs of bytes even for older 8-bit ALOF files.
    const auto count = bytes.size() / 2;
    if (count < 8) return;
    if (count > 65536) throw std::runtime_error("ALOF unit is too long");
    const auto sample = [&](std::size_t index) {
        return std::bit_cast<std::int16_t>(readU16(bytes, index * 2));
    };

    // Cubic spline through each sample and an extra endpoint equal to the first sample.
    // The two endpoint curvatures are zero. Eliminate and back-substitute the tridiagonal system.
    std::vector<double> factors(count);
    std::vector<double> curvature(count + 1);
    for (std::size_t index = 1; index < count; ++index) {
        factors[index] = 1.0 / (4.0 - factors[index - 1]);
        const auto difference = sample(index - 1) - 2 * sample(index) + sample((index + 1) % count);
        curvature[index] = (difference - curvature[index - 1]) * factors[index];
    }
    for (std::size_t index = count - 1; index > 0; --index) {
        curvature[index] -= curvature[index + 1] * factors[index];
    }
    unit.periods.reserve(count);
    for (std::size_t index = 0; index < count; ++index) {
        const auto value = sample(index);
        const auto next = sample((index + 1) % count);
        const auto left = curvature[index];
        const auto right = curvature[index + 1];
        SalsPeriod period{static_cast<std::uint32_t>(index), 1, {std::bit_cast<std::uint16_t>(value)}};
        setCoefficient(period, 1, next - value - (left + left + right));
        setCoefficient(period, 3, 3.0 * left);
        setCoefficient(period, 5, right - left);
        unit.periods.push_back(period);
    }
    unit.duration = static_cast<std::uint32_t>(count);
}

} // namespace

SalsVoice parseSalsVoice(Bytes file)
{
    if (file.size() < 12 || text(file.first(4)) != "RIFF" ||
        readU32(file, 4) != file.size() - 8 || text(file.subspan(8, 4)) != "SALS") {
        throw std::runtime_error("Invalid RIFF/SALS header");
    }

    SalsVoice voice{};
    std::unordered_set<std::uint16_t> ids;
    bool hasVersion = false;
    bool hasPendingUnit = false;
    bool hasFormatUnit = false;
    std::uint32_t recordingRate = 0;
    auto chunks = file.subspan(12);
    const bool wordAligned = usesRiffPadding(chunks);
    while (!chunks.empty()) {
        const auto [tag, body] = readChunk(chunks, wordAligned);

        if (tag == "fmt " && !hasFormatUnit) {
            recordingRate = readBankRate(body);
        } else if (tag == "VER ") {
            if (body.size() != 16) {
                throw std::runtime_error("Invalid SALS version chunk");
            }
            voice.version = readVoiceVersion(body);
            if (voice.version != synthesisVersion) {
                throw std::runtime_error("Unsupported SALS version");
            }
            hasVersion = true;
        } else if (tag == "info") {
            if (hasPendingUnit) {
                throw std::runtime_error("SALS unit is missing period data");
            }
            auto unit = parseUnitInfo(body);
            if (!ids.insert(unit.id).second) {
                throw std::runtime_error("Duplicate SALS unit identifier");
            }
            voice.units.push_back(std::move(unit));
            hasPendingUnit = true;
        } else if (tag == "data") {
            if (!hasPendingUnit) {
                throw std::runtime_error("SALS period data is missing unit metadata");
            }
            parsePeriods(body, voice.units.back());
            if (voice.units.back().id == 1) {
                voice.sampleRate = recordingRate;
                voice.sourceSampleRate = recordingRate;
                hasFormatUnit = true;
            }
            hasPendingUnit = false;
        }
    }
    if (!hasVersion || voice.units.empty() || hasPendingUnit) {
        throw std::runtime_error("Incomplete SALS voice");
    }
    return voice;
}

SalsVoice parseAlofVoice(Bytes file)
{
    // Some original ALOF files have spaces in the outer RIFF size field.
    if (file.size() < 12 || text(file.first(4)) != "RIFF" || text(file.subspan(8, 4)) != "ALOF" ||
        (readU32(file, 4) != file.size() - 8 && text(file.subspan(4, 4)) != "    ")) {
        throw std::runtime_error("Invalid RIFF/ALOF header");
    }
    SalsVoice voice{};
    std::unordered_set<std::uint16_t> ids;
    std::optional<Bytes> samples;
    bool hasVersion = false;
    bool hasFormatUnit = false;
    std::uint32_t recordingRate = 0;
    auto chunks = file.subspan(12);
    const bool wordAligned = usesRiffPadding(chunks);
    while (!chunks.empty()) {
        const auto [tag, body] = readChunk(chunks, wordAligned);
        if (tag == "fmt " && !hasFormatUnit) {
            recordingRate = readBankRate(body);
        } else if (tag == "VER " && !hasVersion) {
            voice.version = readVoiceVersion(body);
            if (voice.version != alofVersion) throw std::runtime_error("Unsupported ALOF version");
            hasVersion = true;
        } else if (tag == "data") {
            if (samples) throw std::runtime_error("ALOF unit is missing metadata");
            samples = body;
        } else if (tag == "info") {
            if (!samples) throw std::runtime_error("ALOF unit is missing samples");
            auto unit = parseUnitInfo(body, true);
            if (!ids.insert(unit.id).second) throw std::runtime_error("Duplicate ALOF unit identifier");
            convertAlofSamples(*samples, unit);
            samples.reset();
            if (unit.id == 1) {
                voice.sampleRate = recordingRate;
                voice.sourceSampleRate = recordingRate;
                hasFormatUnit = true;
            }
            if (!unit.periods.empty()) voice.units.push_back(std::move(unit));
        }
    }
    if (!hasVersion || voice.units.empty() || samples) {
        throw std::runtime_error("Incomplete ALOF voice");
    }
    return voice;
}

SalsVoice parseSaluVoice(Bytes file)
{
    if (file.size() < 12 || text(file.first(4)) != "RIFF" ||
        readU32(file, 4) != file.size() - 8 || text(file.subspan(8, 4)) != "SALU") {
        throw std::runtime_error("Invalid RIFF/SALU header");
    }

    SalsVoice voice{};
    std::unordered_set<std::uint16_t> ids;
    std::optional<SalsUnit> unit;
    std::optional<Bytes> audio;
    bool hasVersion = false;
    std::uint32_t recordingRate = 0;
    unsigned sampleBytes = 1;
    auto chunks = file.subspan(12);
    while (!chunks.empty()) {
        // The original SALU writer does not pad odd-length chunks.
        const auto [tag, body] = readChunk(chunks, false);
        if (tag == "fmt ") {
            recordingRate = readBankRate(body);
            sampleBytes = std::max<unsigned>(1, readU16(body, 14) / 8);
        } else if (tag == "VER " && !hasVersion) {
            voice.version = readVoiceVersion(body);
            if (voice.version != saluVersion) throw std::runtime_error("Unsupported SALU version");
            hasVersion = true;
        } else if (tag == "info") {
            if (unit) throw std::runtime_error("Incomplete SALU unit");
            unit = parseUnitInfo(body, true);
            if (!ids.insert(unit->id).second) throw std::runtime_error("Duplicate SALU unit identifier");
        } else if (tag == "data") {
            if (!unit || audio) throw std::runtime_error("Unexpected SALU audio chunk");
            audio = saluAudio(body);
        } else if (tag == "stps") {
            if (!unit || !audio) throw std::runtime_error("SALU unit is missing audio or metadata");
            parseSaluSteps(body, *audio, *unit);
            // SynTalk divides the decoded PCM byte count by the bank's declared bytes per sample.
            const auto playbackDuration = unit->duration * 2 / sampleBytes;
            if (playbackDuration > 65536) throw std::runtime_error("SALU playback exceeds its Q16.16 timeline");
            if (playbackDuration > unit->duration) {
                // Preserve the planned length and phase. There is no recorded signal beyond the final knot span.
                const auto tail = static_cast<std::uint16_t>(playbackDuration - unit->duration);
                unit->periods.push_back({unit->duration, tail, {}});
            }
            unit->duration = playbackDuration;
            if (unit->id == 1) {
                voice.sampleRate = recordingRate;
                voice.sourceSampleRate = recordingRate;
            }
            voice.units.push_back(std::move(*unit));
            unit.reset();
            audio.reset();
        }
    }
    if (!hasVersion || voice.units.empty() || unit) {
        throw std::runtime_error("Incomplete SALU voice");
    }
    return voice;
}

SalsVoice parseUnitDirectory(std::uint32_t bank,
    const std::function<std::string(std::string_view)>& readFile, bool au)
{
    SalsVoice voice{bank, synthesisVersion, {}, bank};
    voice.units.reserve(std::size(unitManifest));
    for (const auto& descriptor : unitManifest) {
        const auto shared = std::ranges::find(voice.units, descriptor.name, &SalsUnit::name);
        SalsUnit unit{std::string(descriptor.name), descriptor.id, descriptor.flags, 0, 0, {}};
        if (shared != voice.units.end()) {
            unit.metadata = shared->metadata;
            unit.duration = shared->duration;
            unit.periods = shared->periods;
        } else if (au) {
            const auto payload = readFile(unit.name + ".au");
            const auto steps = readFile(unit.name + ".stp");
            parseSaluSteps(std::as_bytes(std::span(steps)), saluAudio(std::as_bytes(std::span(payload))), unit);
        } else {
            const auto payload = readFile(unit.name + ".spl");
            parseSwavUnit(std::as_bytes(std::span(payload)), bank, unit);
        }
        voice.units.push_back(std::move(unit));
    }
    return voice;
}

SalsVoice prepareSalsVoice(SalsVoice voice)
{
    const auto setGeneratedUnit = [&](SalsUnit unit) {
        const auto existing = std::ranges::find(voice.units, unit.id, &SalsUnit::id);
        if (existing == voice.units.end()) voice.units.push_back(std::move(unit));
        else *existing = std::move(unit);
    };
    // SynTalk derives ch and chi from h and hi with different contextual flags.
    struct Alias { std::uint16_t from, to, flags; std::string_view name; };
    constexpr Alias aliases[] = {{85, 87, 0x2110, "ch"}, {86, 88, 0x6110, "chi"}};
    for (const auto& alias : aliases) {
        const auto source = std::ranges::find(voice.units, alias.from, &SalsUnit::id);
        if (source == voice.units.end()) throw std::runtime_error("Missing SALS unit required for alias");
        auto unit = *source;
        unit.id = alias.to;
        unit.name = alias.name;
        unit.flags = alias.flags;
        setGeneratedUnit(std::move(unit));
    }
    setGeneratedUnit({"null", 112, 0x0001, 0, 0, {}});
    return voice;
}

} // namespace syntalk
