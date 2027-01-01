#include "SalsVoice.h"
#include "LegacyAudioQueue.h"
#include "PolishDictionary.h"
#include "PolishGraphemes.h"
#include "PolishNumbers.h"
#include "PolishSpeech.h"

#include <algorithm>
#include <cstring>
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace {

using Bytes = std::vector<std::byte>;

void require(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

void checkAudioQueue()
{
    using Kind = syntalk::LegacyAudioWordKind;
    using Word = syntalk::LegacyAudioWord;
    const std::array words{Word{0, Kind::control}, Word{65536, Kind::speech}, Word{0, Kind::pause},
        Word{65538, Kind::pause}, Word{0, Kind::control}, Word{0, Kind::speech}, Word{0, Kind::pause},
        Word{0, Kind::control}};
    std::vector<std::size_t> controls;
    const auto next = [&](std::size_t start) {
        return syntalk::nextLegacyAudioBuffer(start, words.size(), [&](auto i) { return words[i]; },
            [&](auto i) { controls.push_back(i); });
    };
    const auto full = next(0);
    require(full.bytes == 65536 && full.nextWord == 3, "An empty pause must close a full buffer");
    const auto oversized = next(full.nextWord);
    require(oversized.bytes == 65538 && oversized.nextWord == 4, "An oversized first pause must be accepted");
    const auto empty = next(oversized.nextWord);
    require(empty.bytes == 0 && empty.nextWord == 4 && controls == std::vector<std::size_t>{0, 4},
        "An empty buffer must leave the cursor in place and apply only the leading controls");
}

void replayAudioQueue(std::istream& input)
{
    using Kind = syntalk::LegacyAudioWordKind;
    std::size_t wordCount = 0;
    while (input >> wordCount) {
        std::vector<syntalk::LegacyAudioWord> words(wordCount);
        for (auto& word : words) {
            unsigned kind = 0;
            require(static_cast<bool>(input >> word.bytes >> kind) && kind <= 2, "Invalid audio queue fixture");
            word.kind = static_cast<Kind>(kind);
        }
        std::cout << "plan\n";
        for (std::size_t first = 0;;) {
            const auto buffer = syntalk::nextLegacyAudioBuffer(first, words.size(), [&](auto i) { return words[i]; },
                [](auto i) { std::cout << "apply " << i << '\n'; });
            std::cout << "buffer " << buffer.bytes << ' ' << buffer.nextWord << '\n';
            if (!buffer.bytes) break;
            first = buffer.nextWord;
        }
    }
    require(input.eof(), "Invalid plan size in audio queue fixture");
}

Bytes load(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    require(input.good(), "Could not open voice fixture");
    const auto size = input.tellg();
    require(size > 0, "Empty voice fixture");
    Bytes bytes(static_cast<std::size_t>(size));
    input.seekg(0);
    require(static_cast<bool>(input.read(reinterpret_cast<char*>(bytes.data()), size)),
        "Could not read voice fixture");
    return bytes;
}

std::uint32_t appendPcmHash(std::uint32_t hash, std::span<const std::int16_t> pcm);

enum class ReplayMode { boundaries, audio, units, sources, directSources, comparePcm, stream };

void replayPlans(const std::filesystem::path& directory, std::istream& input, ReplayMode mode,
    std::string_view profile = "baseline", std::uint16_t pitch = 160, bool traceUnits = false,
    std::span<const std::int16_t> recording = {}, bool traceDestination = false)
{
    const std::array voices{syntalk::prepareSalsVoice(syntalk::parseSalsVoice(load(directory / "pln_22.als"))),
        syntalk::prepareSalsVoice(syntalk::parseSalsVoice(load(directory / "pln_11.als")))};
    const auto dictionaryBytes = load(directory / "client.exp");
    const syntalk::PolishDictionary dictionary(
        std::string_view(reinterpret_cast<const char*>(dictionaryBytes.data()), dictionaryBytes.size()));
    const auto* activeDictionary = profile == "null-dictionary" ? nullptr : &dictionary;
    syntalk::PolishSpeechOptions options;
    if (mode == ReplayMode::directSources) options.legacyAudioQueue = false;
    if (profile == "digits" || profile == "digits-no-dictionary" || profile == "digits-separators" ||
            profile == "digits-no-count" || profile == "digits-no-calendar") {
        options.separateDigits = true;
        options.useExternalDictionary = profile != "digits-no-dictionary";
        options.readSeparators = profile == "digits-separators";
        if (profile == "digits-no-count") options.repetitions = syntalk::PolishRepetitionReading::ordinary;
        if (profile == "digits-no-calendar") options.convertDates = options.convertTimes = false;
    }
    else if (profile == "no-address") options.convertAddresses = false;
    else if (profile == "no-abbreviation") options.convertAbbreviations = false;
    else if (profile == "no-emoticons") options.convertEmoticons = false;
    else if (profile == "no-colloquial") options.colloquialPronunciation = false;
    else if (profile == "twelve-hour" || profile == "colloquial-time" || profile == "colloquial-twelve-hour") {
        options.clock.twelveHour = profile != "colloquial-time";
        options.clock.colloquial = profile != "twelve-hour";
    }
    else if (profile == "separators") options.readSeparators = true;
    else if (profile == "separate-words") options.fluentSpeech = false;
    else if (profile == "separators-no-dictionary" || profile == "punctuation-no-dictionary" ||
            profile == "punctuation-separators-no-dictionary") {
        options.useExternalDictionary = false;
        options.readSeparators = profile != "punctuation-no-dictionary";
        options.readPunctuation = profile != "separators-no-dictionary";
    }
    else if (profile == "punctuation") options.readPunctuation = true;
    else if (profile == "no-count") options.repetitions = syntalk::PolishRepetitionReading::ordinary;
    else if (profile == "no-dictionary") options.useExternalDictionary = false;
    else require(profile == "baseline" || profile == "null-dictionary", "Unknown speech profile");
    const bool traceSources = mode == ReplayMode::sources || mode == ReplayMode::directSources;
    std::string hex;
    while (std::getline(input, hex)) {
        std::vector<std::size_t> cuts;
        if (const auto split = hex.find(' '); split != std::string::npos) {
            require(mode == ReplayMode::sources || mode == ReplayMode::audio || mode == ReplayMode::stream,
                "Only audio and source replay support fragment boundaries");
            std::istringstream offsets(hex.substr(split + 1));
            for (std::size_t cut; offsets >> cut;) cuts.push_back(cut);
            require(offsets.eof() && !cuts.empty(), "Invalid fragment offsets");
            hex.resize(split);
        }
        require(hex.size() % 2 == 0, "Invalid source text encoding in plan fixture");
        std::string text;
        for (std::size_t offset = 0; offset < hex.size(); offset += 2) {
            text.push_back(static_cast<char>(std::stoul(hex.substr(offset, 2), nullptr, 16)));
        }
        if (mode == ReplayMode::comparePcm) {
            std::string expected;
            require(static_cast<bool>(std::getline(input, expected)), "Missing reference PCM");
            const auto pcm = syntalk::synthesizePolishPhrase(voices, text, pitch, activeDictionary, options);
            constexpr std::string_view digits = "0123456789abcdef";
            std::string actual;
            actual.reserve(pcm.size() * 4);
            for (const auto byte : std::as_bytes(std::span(pcm))) {
                const auto value = std::to_integer<unsigned>(byte);
                actual.push_back(digits[value >> 4]);
                actual.push_back(digits[value & 15]);
            }
            std::cout << (actual == expected ? "equal" : "different") << '\n';
        } else if (mode != ReplayMode::boundaries) {
            std::size_t sampleCount = 0;
            std::uint32_t pcmHash = 2166136261u;
            std::vector<std::pair<std::uint32_t, std::size_t>> bookmarks;
            const syntalk::PolishUnitSink units = mode == ReplayMode::units ? syntalk::PolishUnitSink(
                [&](auto id, auto count, bool) { std::cerr << id << ',' << count << ' '; return true; }) :
                syntalk::PolishUnitSink{};
            std::vector<std::pair<std::uint16_t, std::size_t>> unitMarkers;
            const syntalk::PolishUnitSink recordUnit = traceUnits ? syntalk::PolishUnitSink([&](auto id, auto, bool) {
                unitMarkers.emplace_back(id, sampleCount);
                return true;
            }) : syntalk::PolishUnitSink{};
            std::vector<std::array<std::size_t, 3>> sources;
            std::vector<std::pair<std::size_t, std::size_t>> markers;
            syntalk::PolishSpeechState speech;
            syntalk::LegacyQueueState queue;
            std::size_t base = 0;
            const syntalk::PolishSourceMarkerSink sourceMarker = mode == ReplayMode::sources || mode == ReplayMode::stream ?
                syntalk::PolishSourceMarkerSink([&](std::size_t offset) {
                    markers.emplace_back((mode == ReplayMode::stream ? 0 : base) + offset, sampleCount);
                    return true;
                }) : syntalk::PolishSourceMarkerSink{};
            const auto receive = [&](std::span<const std::int16_t> pcm) {
                sampleCount += pcm.size();
                pcmHash = appendPcmHash(pcmHash, pcm);
                return true;
            };
            const auto recordBookmark = [&](std::uint32_t id) {
                bookmarks.emplace_back(id, sampleCount);
                return true;
            };
            const auto playRecording = [&](std::size_t start, std::size_t length) {
                const auto name = std::string_view(text).substr(start, length);
                return !name.ends_with("mono-22050") || receive(recording);
            };
            std::vector<std::pair<std::uint32_t, std::size_t>> destination;
            const syntalk::PolishDestinationSink recordDestination = traceDestination ?
                syntalk::PolishDestinationSink([&](auto code) {
                    destination.emplace_back(code, sampleCount);
                    return true;
                }) : syntalk::PolishDestinationSink{};
            syntalk::PolishSpeechStream stream(voices, activeDictionary, pitch, options);
            const auto render = [&](std::size_t length) {
                if (mode == ReplayMode::stream) {
                    require(stream.feed(std::string_view(text).substr(base, length), length == std::string_view::npos,
                        receive, recordBookmark, sourceMarker, recordUnit,
                        recording.empty() ? std::function<bool(std::size_t, std::size_t)>{} : playRecording,
                        recordDestination),
                        "Stream rendering aborted");
                    return;
                }
                require(syntalk::streamPolishPhrase(voices, std::string_view(text).substr(base), pitch, activeDictionary,
                    receive, options, recordBookmark, nullptr, [&](std::size_t start, std::size_t size) {
                        if (traceSources) sources.push_back({base + start, size, sampleCount});
                        return true;
                    }, [&](std::size_t start, std::size_t length) { return playRecording(base + start, length); },
                    {}, traceSources ? recordUnit : units,
                    cuts.empty() ? nullptr : &speech, length, nullptr, nullptr, {}, 1.0f,
                    cuts.empty() ? nullptr : &queue, sourceMarker, recordDestination), "Plan rendering aborted");
            };
            for (const auto cut : cuts) {
                require(cut > base && cut < text.size(), "Invalid fragment boundary");
                render(cut - base);
                base = cut;
            }
            render(std::string_view::npos);
            if (mode == ReplayMode::units) std::cerr << '\n';
            std::cout << sampleCount << ' ' << std::hex << pcmHash << std::dec;
            for (const auto& [bookmark, position] : bookmarks) std::cout << ' ' << bookmark << ',' << position;
            for (const auto& [start, length, position] : sources)
                std::cout << ' ' << start << ',' << length << ',' << position;
            for (const auto& [start, position] : markers) std::cout << " @" << start << ',' << position;
            for (const auto& [id, position] : unitMarkers) std::cout << " #" << id << ',' << position;
            for (const auto& [code, position] : destination) std::cout << " !" << code << ',' << position;
        } else {
            const auto plans = syntalk::scanPolishPlanBoundaries(voices.front(), text, activeDictionary, options);
            for (const auto& plan : plans) std::cout << plan.sourceEnd << ' ';
        }
        if (mode != ReplayMode::comparePcm) std::cout << '\n';
    }
}

void putU32(Bytes& data, std::size_t offset, std::uint32_t value)
{
    for (unsigned index = 0; index < 4; ++index) {
        data.at(offset + index) = static_cast<std::byte>((value >> (index * 8)) & 0xffu);
    }
}

void rejects(std::span<const std::byte> bytes, std::string_view message)
{
    try {
        (void)syntalk::parseSalsVoice(bytes);
    } catch (const std::runtime_error& error) {
        require(error.what() == message, error.what());
        return;
    }
    throw std::runtime_error("Invalid voice fixture was accepted");
}

void checkBankVersion(const Bytes& original, syntalk::SalsVoice (*parse)(std::span<const std::byte>),
    bool checksEveryVersion)
{
    constexpr auto versionOffset = 36;
    constexpr auto versionEnd = 60;
    require(original.size() >= versionEnd &&
        std::memcmp(original.data() + versionOffset, "VER \x10\0\0\0", 8) == 0,
        "Expected a 16-byte version record in the voice fixture");
    const auto expected = parse(original).version;
    const auto setRiffSize = [&](Bytes& bank) {
        if (std::memcmp(original.data() + 4, "    ", 4) != 0) {
            putU32(bank, 4, static_cast<std::uint32_t>(bank.size() - 8));
        }
    };
    const auto rejectsVersion = [parse](const Bytes& bank) {
        try {
            (void)parse(bank);
        } catch (const std::runtime_error&) {
            return;
        }
        throw std::runtime_error("Bank version validation accepted an incompatible fixture");
    };
    for (std::size_t component = 0; component < expected.size(); ++component) {
        auto wrong = original;
        wrong[versionOffset + 8 + 2 * component] ^= std::byte{1};
        rejectsVersion(wrong);
    }
    auto missing = original;
    missing.erase(missing.begin() + versionOffset, missing.begin() + versionEnd);
    setRiffSize(missing);
    rejectsVersion(missing);

    auto repeated = original;
    repeated.insert(repeated.begin() + versionEnd, original.begin() + versionOffset, original.begin() + versionEnd);
    setRiffSize(repeated);
    require(parse(repeated).version == expected, "Repeating the bank version changed the selected version");
    repeated[versionEnd + 8] ^= std::byte{1};
    if (checksEveryVersion) rejectsVersion(repeated);
    else require(parse(repeated).version == expected, "An alternate bank must use its first version record");
}

std::uint32_t appendPcmHash(std::uint32_t hash, std::span<const std::int16_t> pcm)
{
    for (const auto sample : pcm) {
        const auto bits = std::bit_cast<std::uint16_t>(sample);
        hash = (hash ^ (bits & 0xffu)) * 16777619u;
        hash = (hash ^ (bits >> 8)) * 16777619u;
    }
    return hash;
}

void checkBankFormat(const Bytes& original, syntalk::SalsVoice (*parse)(std::span<const std::byte>),
    const syntalk::PolishDictionary& dictionary, std::uint32_t roundedPauseHash)
{
    require(original.size() >= 36 && std::memcmp(original.data() + 12, "fmt \x10\0\0\0", 8) == 0,
        "Expected a format record at the start of the voice fixture");
    const auto setRiffSize = [&](Bytes& altered) {
        if (std::memcmp(original.data() + 4, "    ", 4) != 0) {
            putU32(altered, 4, static_cast<std::uint32_t>(altered.size() - 8));
        }
    };
    auto alternative = original;
    // Keep the original byte rate while changing the source frequency.
    putU32(alternative, 24, 31999);
    auto voice = syntalk::prepareSalsVoice(parse(alternative));
    require(voice.sourceSampleRate == 31999, "The bank did not retain the recording rate");
    voice.sampleRate = 22050;
    const auto pcm = syntalk::synthesizePolishPhrase(std::span(&voice, 1), "Ola ma kota. Ala, Ola.", 160, &dictionary);
    require(pcm.size() == 61594 && appendPcmHash(2166136261u, pcm) == roundedPauseHash,
        "Changing the bank rate must preserve the voice samples and round the generated pauses");
    const auto explicitPause = syntalk::synthesizePolishPhrase(std::span(&voice, 1), "\\Pau=150\\");
    require(explicitPause.size() == 4799 && std::ranges::all_of(explicitPause, [](auto sample) { return sample == 0; }),
        "Historical millisecond pause must use the neutral bank's recording rate");

    auto repeated = original;
    repeated.insert(repeated.begin() + 36, alternative.begin() + 12, alternative.begin() + 36);
    setRiffSize(repeated);
    require(parse(repeated).sourceSampleRate == 31999, "A format record before the units must be applied");
    repeated = original;
    repeated.insert(repeated.end(), alternative.begin() + 12, alternative.begin() + 36);
    setRiffSize(repeated);
    require(parse(repeated).sourceSampleRate == 22050, "A format record after the units changed the rate");

    constexpr char note[] = "JUNK\x03\0\0\0xyz";
    auto withNote = original;
    const auto bytes = std::as_bytes(std::span(note, sizeof(note) - 1));
    withNote.insert(withNote.begin() + 36, bytes.begin(), bytes.end());
    setRiffSize(withNote);
    require(parse(withNote).sourceSampleRate == 22050, "An unpadded ancillary chunk hid the bank format");

    const auto nextChunk = [&](std::size_t offset) {
        std::uint32_t size = 0;
        for (unsigned index = 0; index < 4; ++index) {
            size |= std::to_integer<std::uint32_t>(original.at(offset + 4 + index)) << (8 * index);
        }
        return offset + 8 + size;
    };
    const auto firstUnit = 60u;
    const auto form = std::string_view(reinterpret_cast<const char*>(original.data() + 8), 4);
    const auto nextUnit = [&](std::size_t offset) {
        const auto next = nextChunk(nextChunk(offset));
        return form == "SALU" ? nextChunk(next) : next;
    };
    const auto secondUnit = nextUnit(firstUnit);
    const auto afterSecondUnit = nextUnit(secondUnit);
    Bytes reordered(original.begin(), original.begin() + firstUnit);
    reordered.insert(reordered.end(), original.begin() + secondUnit, original.begin() + afterSecondUnit);
    reordered.insert(reordered.end(), alternative.begin() + 12, alternative.begin() + 36);
    const auto unitOneStart = reordered.size();
    reordered.insert(reordered.end(), original.begin() + firstUnit, original.begin() + secondUnit);
    reordered.insert(reordered.end(), original.begin() + afterSecondUnit, original.end());
    setRiffSize(reordered);
    require(parse(reordered).sourceSampleRate == 31999, "Use the format of unit 1 after reordering the voice bank");
    reordered.erase(reordered.begin() + unitOneStart, reordered.begin() + unitOneStart + secondUnit - firstUnit);
    setRiffSize(reordered);
    require(parse(reordered).sourceSampleRate == 0, "Use an empty format when unit 1 is absent");
}

void checkAlof(const std::filesystem::path& directory, const std::filesystem::path& olderBank,
    const std::filesystem::path& dictionaryPath)
{
    const auto highBytes = load(directory / "Pln_22.alf");
    checkBankVersion(highBytes, syntalk::parseAlofVoice, false);
    auto high = syntalk::prepareSalsVoice(syntalk::parseAlofVoice(highBytes));
    auto low = syntalk::prepareSalsVoice(syntalk::parseAlofVoice(load(directory / "Pln_08.alf")));
    require(high.sourceSampleRate == 22050 && low.sourceSampleRate == 8000, "Incorrect ALOF recording rate");
    low.sampleRate = 11025;
    std::array voices{std::move(high), std::move(low)};
    const auto dictionaryBytes = load(dictionaryPath);
    const syntalk::PolishDictionary dictionary(
        std::string_view(reinterpret_cast<const char*>(dictionaryBytes.data()), dictionaryBytes.size()));
    checkBankFormat(highBytes, syntalk::parseAlofVoice, dictionary, 0x39adf58d);
    const auto check = [&](std::string_view text, std::uint16_t pitch, std::size_t duration, std::uint32_t expected) {
        const auto tagged = "\\Pit=" + std::to_string(pitch) + "\\" + std::string(text);
        const auto pcm = syntalk::synthesizePolishPhrase(voices, tagged, 160, &dictionary);
        const auto actual = appendPcmHash(2166136261u, pcm);
        if (pcm.size() != duration || actual != expected) {
            std::cerr << "ALOF pitch " << pitch << ": expected " << duration << '/' << std::hex << expected
                      << ", received " << std::dec << pcm.size() << '/' << std::hex << actual << '\n';
        }
        require(pcm.size() == duration && actual == expected,
            "ALOF output differs from SynTalk 1.6.0.8 at pitch " + std::to_string(pitch));
    };
    check("Ala ma kota.", 160, 22692, 0xd5769905);
    check("Ala, Ola. Mama.", 215, 30349, 0x3f7952ce);
    check("Za\xbf\xf3\xb3\xe6 g\xea\x9c" "l\xb9 ja\x9f\xf1.", 300, 14357, 0xc89e932d);
    voices.front() = syntalk::prepareSalsVoice(syntalk::parseAlofVoice(load(olderBank)));
    check("Ala ma kota.", 215, 8445, 0x9c44d6ef);

    try {
        (void)syntalk::parseAlofVoice(std::span(highBytes).first(highBytes.size() - 1));
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("Truncated ALOF voice was accepted");
}

void checkSalu(const std::filesystem::path& directory, const std::filesystem::path& dictionaryPath)
{
    const auto neutral = load(directory / "neutral.salu");
    checkBankVersion(neutral, syntalk::parseSaluVoice, false);
    const std::array voices{syntalk::prepareSalsVoice(syntalk::parseSaluVoice(neutral)),
        syntalk::prepareSalsVoice(syntalk::parseSaluVoice(load(directory / "upper.salu")))};
    require(voices.front().sourceSampleRate == 22050 && voices.back().sourceSampleRate == 11025,
        "Incorrect SALU bank rates");
    const auto dictionaryBytes = load(dictionaryPath);
    const syntalk::PolishDictionary dictionary(
        std::string_view(reinterpret_cast<const char*>(dictionaryBytes.data()), dictionaryBytes.size()));
    checkBankFormat(neutral, syntalk::parseSaluVoice, dictionary, 0x3f16c3b3);
    const auto check = [&](std::string_view text, std::size_t duration, std::uint32_t hash) {
        const auto pcm = syntalk::synthesizePolishPhrase(voices, text, 160, &dictionary);
        require(pcm.size() == duration && appendPcmHash(2166136261u, pcm) == hash,
            "SALU output differs from SynTalk 1.6.0.8");
    };
    check("Ola ma kota.", 22684, 0xf6317ecdu);
    check("\\Pit=300\\Ala, Ola. Mama.", 17221, 0x97c383b8u);
    check("\\Pit=240\\Za\xbf\xf3\xb3\xe6 g\xea\x9c" "l\xb9 ja\x9f\xf1.", 24734, 0xbbd402bdu);
    struct WidthCase { unsigned bits; std::size_t duration; std::uint32_t hash; };
    for (const auto& fixture : {WidthCase{20, 53914, 0xda98a9b3u}, WidthCase{24, 41591, 0xb1f0b39du},
        WidthCase{32, 35437, 0x254c2851u}}) {
        auto altered = neutral;
        altered[34] = static_cast<std::byte>(fixture.bits);
        auto widthVoice = syntalk::prepareSalsVoice(syntalk::parseSaluVoice(altered));
        const auto pcm = syntalk::synthesizePolishPhrase(std::span(&widthVoice, 1), "Ola ma kota. Ala, Ola.", 160,
            &dictionary);
        require(pcm.size() == fixture.duration && appendPcmHash(2166136261u, pcm) == fixture.hash,
            "The SALU format width must set the length without changing the decoded spline");
    }
    auto narrow = neutral;
    std::array<std::uint16_t, 4> boundaryPitches{80, 160, 215, 240};
    constexpr std::string_view vowelTag = "\\Alf=(a)\\";
    for (const unsigned bits : {8u, 12u, 0u}) {
        if (bits) {
            narrow[34] = static_cast<std::byte>(bits);
        } else {
            narrow.erase(narrow.begin() + 12, narrow.begin() + 36);
            putU32(narrow, 4, static_cast<std::uint32_t>(narrow.size() - 8));
        }
        auto alternate = syntalk::prepareSalsVoice(syntalk::parseSaluVoice(narrow));
        require(alternate.sourceSampleRate == (bits ? 22050u : 0u), "Missing SALU format keeps zero declared rate");
        alternate.sampleRate = 22050;
        const auto bank = std::span(&alternate, 1);
        for (const auto pitch : boundaryPitches) {
            const auto stock = syntalk::synthesizePolishPhrase(voices, vowelTag, pitch, &dictionary);
            const auto actual = syntalk::synthesizePolishPhrase(bank, vowelTag, pitch, &dictionary);
            const auto stride = static_cast<std::uint32_t>(pitch * static_cast<double>(0.00625f) * 65536.0);
            const auto expected = ((2452u << 16) + stride - 1) / stride;
            require(actual.size() == expected && std::ranges::equal(stock, std::span(actual).first(stock.size())) &&
                std::ranges::all_of(std::span(actual).subspan(stock.size()), [](auto sample) { return sample == 0; }),
                "A short SALU spline must retain its recorded prefix and use silence for the remaining timeline");
        }
        require(syntalk::synthesizePolishPhrase(bank, "\\Pau=150\\").size() == (bits ? 3307u : 0u) &&
            syntalk::synthesizePolishPhrase(bank, "\\Pau=-6615\\").size() == 6615,
            "Salu must preserve time and sample pause semantics for a short spline");
    }
    auto invalid = neutral;
    invalid.pop_back();
    putU32(invalid, 4, static_cast<std::uint32_t>(invalid.size() - 8));
    try {
        (void)syntalk::parseSaluVoice(invalid);
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("Truncated SALU chunks were accepted");
}

void checkUnitDirectories(const std::filesystem::path& fixtures, const std::filesystem::path& runtime,
    const std::filesystem::path& salu)
{
    const auto dictionaryBytes = load(runtime / "client.exp");
    const syntalk::PolishDictionary dictionary(
        std::string_view(reinterpret_cast<const char*>(dictionaryBytes.data()), dictionaryBytes.size()));
    for (const bool au : {false, true}) {
        std::array<syntalk::SalsVoice, 2> reference{};
        std::array<syntalk::SalsVoice, 2> directories{};
        for (std::size_t slot = 0; slot < directories.size(); ++slot) {
            const auto directory = fixtures / ((au ? std::string("unit-directory-au-") :
                std::string("unit-directory-swav-")) + (slot ? "upper" : "neutral"));
            const std::uint32_t bank = slot ? 11025 : 22050;
            const auto read = [&](std::string_view filename) {
                const auto bytes = load(directory / std::filesystem::path(filename));
                return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            };
            const auto packed = au ? load(salu / (slot ? "upper.salu" : "neutral.salu")) :
                load(runtime / (slot ? "pln_11.als" : "pln_22.als"));
            reference[slot] = au ? syntalk::parseSaluVoice(packed) : syntalk::parseSalsVoice(packed);
            auto loose = syntalk::parseUnitDirectory(bank, read, au);
            require(loose.sampleRate == bank && loose.sourceSampleRate == reference[slot].sourceSampleRate &&
                loose.units.size() == reference[slot].units.size(), "Directory voice bank metadata differs");
            for (const auto& unit : reference[slot].units) {
                const auto found = std::ranges::find(loose.units, unit.id, &syntalk::SalsUnit::id);
                require(found != loose.units.end() && found->name == unit.name && found->flags == unit.flags &&
                    found->duration == unit.duration && found->metadata == unit.metadata &&
                    std::ranges::equal(found->periods, unit.periods, [](const auto& a, const auto& b) {
                        return a.start == b.start && a.length == b.length && a.parameters == b.parameters;
                    }), "A unit from a loose file differs from its packed counterpart");
            }
            reference[slot] = syntalk::prepareSalsVoice(std::move(reference[slot]));
            directories[slot] = syntalk::prepareSalsVoice(std::move(loose));
            const auto malformed = [&](std::string_view filename) {
                auto content = read(filename);
                if (filename == (au ? "a.stp" : "a.spl")) content.pop_back();
                return content;
            };
            bool rejected = false;
            try {
                (void)syntalk::parseUnitDirectory(bank, malformed, au);
            } catch (const std::runtime_error&) {
                rejected = true;
            }
            require(rejected, "Truncated first unit was accepted");
        }
        for (const auto phrase : {"Ola ma kota.", "W Szczebrzeszynie chrz\xb9szcz brzmi w trzcinie.",
                "12,34. 17.10.2026.", "\\Pau=300\\Czy to nasza mama?"}) {
            constexpr std::array<std::uint16_t, 6> pitches{80, 160, 240, 241, 300, 400};
            for (const auto pitch : pitches) {
                require(syntalk::synthesizePolishPhrase(directories, phrase, pitch, &dictionary) ==
                    syntalk::synthesizePolishPhrase(reference, phrase, pitch, &dictionary),
                    "Directory bank synthesis differs from the packed bank");
            }
        }
    }
}

void checkRenderedUnits(const syntalk::SalsVoice& voice, std::uint32_t expected,
    std::span<const std::byte>& reference)
{
    // Reference hashes were captured from the Windows 1.6.0.8 unit renderer.
    std::uint32_t hash = 2166136261u;
    const bool compareBytes = !reference.empty();
    for (const auto& unit : voice.units) {
        std::vector<std::uint32_t> positions(unit.duration * 4);
        for (std::size_t sample = 0; sample < positions.size(); ++sample) {
            positions[sample] = static_cast<std::uint32_t>(sample) << 14;
        }
        std::vector<std::int16_t> pcm(positions.size());
        syntalk::renderSalsUnit(unit, positions, pcm);
        if (compareBytes) {
            const auto payload = std::as_bytes(std::span(pcm));
            require(reference.size() >= payload.size(), "Truncated original PCM fixture");
            require(std::ranges::equal(payload, reference.first(payload.size())),
                "Rendered samples differ from the original PCM fixture");
            reference = reference.subspan(payload.size());
        }
        hash = appendPcmHash(hash, pcm);
    }
    require(hash == expected, "Rendered samples differ from SynTalk 1.6");
}

void checkVoice(std::span<const std::byte> data, std::uint32_t sampleRate,
    std::size_t periodCount, std::uint32_t duration, std::uint16_t initialParameter,
    std::uint32_t rendered, std::span<const std::byte>& reference)
{
    const auto voice = syntalk::parseSalsVoice(data);
    require(voice.sampleRate == sampleRate, "Unexpected sample rate");
    require(voice.units.size() == 94, "Unexpected unit count");
    require(voice.units.front().name == "a" && voice.units.front().id == 1, "Unexpected first unit");
    require(voice.units.back().name == "err", "Unexpected last unit");
    require(voice.units.front().periods.front().parameters.front() == initialParameter,
        "Unexpected first period parameter");

    std::size_t periods = 0;
    std::uint64_t ticks = 0;
    for (const auto& unit : voice.units) {
        periods += unit.periods.size();
        ticks += unit.duration;
    }
    require(periods == periodCount && ticks == duration, "Unexpected period totals");
    require(std::ranges::count_if(voice.units, [](const auto& unit) { return unit.name == "err"; }) == 4,
        "Different unit IDs can share a name");
    checkRenderedUnits(voice, rendered, reference);
    std::cout << sampleRate << " Hz: " << periods << " periods, " << ticks << " ticks, 94 matching renders\n";
}

void checkSentencePlans(const std::filesystem::path& runtime, const std::filesystem::path& fixtures)
{
    const std::array voices{syntalk::prepareSalsVoice(syntalk::parseSalsVoice(load(runtime / "pln_22.als"))),
        syntalk::prepareSalsVoice(syntalk::parseSalsVoice(load(runtime / "pln_11.als")))};
    struct Example { std::string_view label; std::uint16_t pitch; };
    constexpr Example examples[] = {
        {"diacritics", 160}, {"sibilants", 160}, {"numbers", 160}, {"szura-90", 90},
        {"szura-120", 120}, {"szura-240", 240}, {"szura-241", 241}, {"szura-285", 285},
    };
    for (const auto& [label, pitch] : examples) {
        const auto name = std::string(label);
        std::ifstream input(fixtures / (name + "-unit-plan.txt"));
        require(input.good(), "Could not open sentence plan");
        std::vector<syntalk::SalsRenderStep> plan;
        std::vector<syntalk::SalsTimedUnit> timedUnits;
        std::string line;
        while (std::getline(input, line)) {
            std::istringstream row(line);
            unsigned bank, id, flags;
            std::size_t count;
            require(static_cast<bool>(row >> bank >> id >> flags >> count), "Invalid sentence plan step");
            require(bank < voices.size() && id <= 111, "Invalid sentence plan unit");
            syntalk::SalsRenderStep step{voices[bank].sampleRate, std::nullopt, count, {}};
            if (!(flags & 2)) {
                step.unitId = static_cast<std::uint16_t>(id);
                std::uint32_t position;
                while (row >> position) {
                    step.positions.push_back(position);
                }
            }
            timedUnits.push_back({step.unitId, step.unitId ? 0u : step.sampleCount});
            plan.push_back(std::move(step));
        }
        require(!plan.empty(), "Empty sentence plan");
        const auto pcm = syntalk::renderSalsPlan(voices, plan);
        const auto expected = load(fixtures / (name + "-sentence.pcm"));
        require(std::ranges::equal(std::as_bytes(std::span(pcm)), expected), "Sentence PCM differs");
        const auto generatedPlan = syntalk::planSalsWord(voices, timedUnits, pitch);
        const auto generatedPcm = syntalk::renderSalsPlan(voices, generatedPlan);
        require(std::ranges::equal(std::as_bytes(std::span(generatedPcm)), expected), "Sentence timing differs");
        std::string_view text = "szura";
        if (label == "diacritics") text = "Za\xbf\xf3\xb3\xe6 g\xea\x9c" "l\xb9 ja\x9f\xf1.";
        else if (label == "sibilants") text = "Sze\x9c\xe6 szczeni\xb9t szura szczotk\xb9.";
        else if (label == "numbers") text = "W 2026 roku by\xb3y 3 pr\xf3" "by.";
        const auto textPcm = syntalk::synthesizePolishPhrase(voices, text, pitch);
        require(std::ranges::equal(std::as_bytes(std::span(textPcm)), expected),
            std::string("Text synthesis differs from SynTalk 1.6 for ") + name);
        std::cout << name << ": " << pcm.size() << " samples match the original\n";
    }
}

void checkGraphemes()
{
    // Lowercase CP1250 words with the unit IDs captured from the original DLL.
    const auto check = [](std::string_view word, std::vector<std::uint16_t> expected) {
        require(syntalk::polishGraphemeUnits(word) == expected, "Grapheme conversion differs from SynTalk 1.6");
    };
    check("za\xbf\xf3\xb3\xe6", {57, 1, 59, 5, 93, 75});
    check("g\xea\x9c" "l\xb9", {53, 8, 72, 89, 7});
    check("ja\x9f\xf1", {97, 9, 58, 80});
    check("sze\x9c\xe6", {73, 2, 72, 75});
    check("szczeni\xb9t", {73, 76, 2, 80, 15, 65});
    check("szura", {73, 5, 94, 1});
    check("szczotk\xb9", {73, 76, 4, 65, 67, 7});
    check("tysi\xb9" "ce", {65, 6, 72, 15, 74, 2});
    check("dwadzie\x9c" "cia", {51, 55, 1, 61, 10, 72, 75, 9});
    check("by\xb3y", {49, 6, 93, 6});
    check("pr\xf3" "by", {63, 94, 5, 49, 6});
    check("bezinteresowna", {49, 2, 58, 3, 79, 65, 2, 94, 2, 71, 4, 55, 79, 1});
    check("klientka", {67, 90, 96, 10, 79, 65, 67, 1});
    check("trzy\x06", {65, 59, 6, 107});
}

void checkNumbers()
{
    const auto check = [](std::string_view number, std::vector<std::string> expected) {
        require(syntalk::polishIntegerWords(number) == expected, "Integer pronunciation differs from SynTalk 1.6");
    };
    check("007", {"zero", "zero", "siedem"});
    check("-3", {"minus", "trzy"});
    check("2026", {"dwa", "tysi\xb9" "ce", "dwadzie\x9c" "cia", "sze\x9c\xe6"});
    check("1001", {"tysi\xb9" "c", "jeden"});
    check("101000", {"sto", "jeden", "tysi\xea" "cy"});
    check("5000000", {"pi\xea\xe6", "milion\xf3w"});
    check("1002003004", {"jeden", "zero", "zero", "dwa", "zero", "zero", "trzy", "zero", "zero", "cztery"});
    require(syntalk::polishDecimalWords("0", "04", ',') ==
        std::vector<std::string>{"zero", "i", "cztery", "setne"}, "Polish hundredths differ");
    require(syntalk::polishDecimalWords("-001", "05", ',') == syntalk::polishDecimalWords("-1", "05", ','),
        "Leading zeroes must not change the whole-number reading of a comma decimal");
    require(syntalk::polishDecimalWords("0000", "1", ',') == syntalk::polishDecimalWords("0", "1", ','),
        "An all-zero integer in a comma decimal must be read as one zero");
    require(syntalk::polishDecimalWords("12", "05", '.') ==
        std::vector<std::string>{"dwana\x9c" "cie", "kropka", "zero", "pi\xea\xe6"}, "Polish dotted number differs");
    require(syntalk::polishDecimalWords("0", "000001", ',') ==
        std::vector<std::string>{"zero", "i", "jedna", "milionowa"}, "Polish millionths differ");
    require(syntalk::polishDecimalWords("2", "0000001", ',') ==
        std::vector<std::string>{"dwa", "i", "jedna", "dziesi\xea" "ciomilionowa"}, "Tenths of a million lost their scale");
    require(syntalk::polishDecimalWords("2", "00000002", ',') ==
        std::vector<std::string>{"dwa", "i", "dwie", "stumilionowe"}, "Hundredths of a million lost their scale");
    require(syntalk::polishDecimalWords("2", "000000003", ',') ==
        std::vector<std::string>{"dwa", "i", "trzy", "miliardowe"}, "Billionths lost their scale");
    require(syntalk::polishDecimalWords("2", "0000000000", ',') ==
        std::vector<std::string>{"dwa"}, "A zero fraction changed the value");
    require(syntalk::polishDecimalWords("2", "0000000001", ',') ==
        std::vector<std::string>{"dwa", "przecinek", "zero", "zero", "zero", "zero", "zero", "zero", "zero", "zero",
            "zero", "jeden"}, "Long fraction digits were truncated");
    const auto legacy = syntalk::PolishDecimalReading::legacy;
    require(syntalk::polishDecimalWords("2", "000000002", ',', legacy) ==
        std::vector<std::string>{"dwa"}, "The historical parser retains eight fractional digits");
    require(syntalk::polishDecimalWords("2", "000000012", ',', legacy) ==
        std::vector<std::string>{"dwa", "i", "jedna"}, "No historical denominator exists for eight digits");
    require(syntalk::polishDecimalWords("2", "00000101", ',', legacy) ==
        std::vector<std::string>{"dwa", "i", "sto", "jeden"}, "The historical numerator lost its last digit");
    require(syntalk::polishDecimalWords("2", "1234567", ',', legacy) ==
        syntalk::polishDecimalWords("2", "1234567", ','), "Large numerators must use the safe formatter");
}

void checkWordContext(const syntalk::SalsVoice& voice)
{
    const auto check = [&](std::string_view word, bool final, std::vector<std::uint16_t> expected) {
        auto units = syntalk::polishGraphemeUnits(word);
        syntalk::applyPolishWordContext(voice, units);
        syntalk::applyPolishWordStress(voice, units, final);
        if (units != expected) {
            for (const auto id : units) std::cerr << id << ' ';
            std::cerr << "!= ";
            for (const auto id : expected) std::cerr << id << ' ';
            std::cerr << '\n';
        }
        require(units == expected, "Context or stress differs from SynTalk 1.6");
    };
    check("szura", false, {73, 21, 94, 1});
    check("szczeni\xb9t", false, {73, 76, 18, 80, 12, 79, 65});
    check("g\xea\x9c" "l\xb9", false, {53, 24, 72, 89, 7});
    check("d\xb9" "b", false, {51, 20, 77, 49});
    check("szczotk\xb9", true, {73, 76, 4, 4, 65, 67, 7});

    auto finalWord = syntalk::polishGraphemeUnits("szura");
    syntalk::applyPolishWordContext(voice, finalWord);
    syntalk::applyPolishGroupEnding(voice, finalWord);
    syntalk::applyPolishWordStress(voice, finalWord, true);
    require(finalWord == std::vector<std::uint16_t>{73, 5, 5, 94, 33}, "Phrase-final vowel differs");

    std::array words{std::vector<std::uint16_t>{51, 20, 77, 63}, std::vector<std::uint16_t>{3, 35}};
    syntalk::applyPolishWordBoundaries(voice, words);
    require(words.front().back() == 107, "Word boundary pause differs");

    std::array consonants{std::vector<std::uint16_t>{57, 17, 59, 5, 93, 75},
        std::vector<std::uint16_t>{53, 24, 72, 89, 39}};
    syntalk::applyPolishWordBoundaries(voice, consonants);
    require(consonants.front().back() == 61, "Voicing at word boundary differs");
}

} // namespace

int main(int argc, char** argv)
{
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--audio-queue") {
            replayAudioQueue(std::cin);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]).starts_with("--plan-boundaries")) {
            const std::string_view mode = argv[1];
            constexpr std::string_view prefix = "--plan-boundaries-";
            require(mode == "--plan-boundaries" || mode.starts_with(prefix), "Unknown plan replay mode");
            replayPlans(argv[2], std::cin, ReplayMode::boundaries,
                mode.starts_with(prefix) ? mode.substr(prefix.size()) : "baseline");
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--render-plans") {
            replayPlans(argv[2], std::cin, ReplayMode::audio);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]).starts_with("--trace-destination-")) {
            const auto arg = std::string_view(argv[1]).substr(std::string_view("--trace-destination-").size());
            const bool stream = arg.starts_with("stream-");
            replayPlans(argv[2], std::cin, stream ? ReplayMode::stream : ReplayMode::sources,
                stream ? arg.substr(7) : arg, 160, false, {}, true);
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]).starts_with("--trace-recording")) {
            const auto bytes = load(argv[3]);
            require(bytes.size() == 44 + 2205 * 2 && std::memcmp(bytes.data() + 36, "data", 4) == 0,
                "Expected the mono 22050 Hz test recording");
            std::array<std::int16_t, 2205> recording;
            std::memcpy(recording.data(), bytes.data() + 44, recording.size() * sizeof(std::int16_t));
            const bool stream = std::string_view(argv[1]) == "--trace-recording-stream";
            replayPlans(argv[2], std::cin, stream ? ReplayMode::stream : ReplayMode::sources,
                "baseline", 160, true, recording, true);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]).starts_with("--trace-units-")) {
            const auto arg = std::string_view(argv[1]).substr(std::string_view("--trace-units-").size());
            const bool stream = arg.starts_with("stream-");
            replayPlans(argv[2], std::cin, stream ? ReplayMode::stream : ReplayMode::sources,
                stream ? arg.substr(7) : arg, 160, true);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]).starts_with("--render-stream")) {
            constexpr std::string_view prefix = "--render-stream-";
            const auto arg = std::string_view(argv[1]);
            require(arg == "--render-stream" || arg.starts_with(prefix), "Unknown stream replay mode");
            replayPlans(argv[2], std::cin, ReplayMode::stream,
                arg.starts_with(prefix) ? arg.substr(prefix.size()) : "baseline");
            return 0;
        }
        if ((argc == 3 || argc == 4) && std::string_view(argv[1]).starts_with("--compare-pcm-")) {
            const auto pitch = argc == 4 ? std::stoi(argv[3]) : 160;
            require(pitch >= 80 && pitch <= 400, "Invalid source pitch");
            replayPlans(argv[2], std::cin, ReplayMode::comparePcm,
                std::string_view(argv[1]).substr(std::string_view("--compare-pcm-").size()),
                static_cast<std::uint16_t>(pitch));
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--render-plan-units") {
            replayPlans(argv[2], std::cin, ReplayMode::units);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]).starts_with("--render-sources")) {
            constexpr std::string_view prefix = "--render-sources-";
            const auto arg = std::string_view(argv[1]);
            require(arg == "--render-sources" || arg.starts_with(prefix), "Unknown source replay mode");
            replayPlans(argv[2], std::cin, ReplayMode::sources,
                arg.starts_with(prefix) ? arg.substr(prefix.size()) : "baseline");
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--render-direct-sources") {
            replayPlans(argv[2], std::cin, ReplayMode::directSources);
            return 0;
        }
        if (argc == 5 && std::string_view(argv[1]) == "--alof") {
            checkAlof(argv[2], argv[3], argv[4]);
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--salu") {
            checkSalu(argv[2], argv[3]);
            return 0;
        }
        if (argc == 5 && std::string_view(argv[1]) == "--unit-directories") {
            checkUnitDirectories(argv[2], argv[3], argv[4]);
            return 0;
        }
        require(argc >= 2 && argc <= 4, "Expected the voice directory and optional PCM and sentence fixtures");
        checkAudioQueue();
        checkGraphemes();
        checkNumbers();
        const auto directory = std::filesystem::path(argv[1]);
        const auto pcm = argc >= 3 ? load(std::filesystem::path(argv[2])) : Bytes{};
        std::span<const std::byte> reference(pcm);
        const auto original = load(directory / "pln_22.als");
        checkBankVersion(original, syntalk::parseSalsVoice, true);
        const auto voice = syntalk::prepareSalsVoice(syntalk::parseSalsVoice(original));
        require(voice.units.size() == 97 && voice.units[94].id == 87 && voice.units[94].flags == 0x2110 &&
            voice.units[95].id == 88 && voice.units[95].flags == 0x6110 &&
            voice.units[96].id == 112 && voice.units[96].name == "null" && voice.units[96].duration == 0,
            "Derived Polish units differ");
        auto withRecordedAliases = syntalk::parseSalsVoice(original);
        const auto substitute = withRecordedAliases.units.front();
        for (const auto& descriptor : std::span(voice.units).last(3)) {
            auto recorded = substitute;
            recorded.id = descriptor.id;
            recorded.name = descriptor.name;
            withRecordedAliases.units.push_back(std::move(recorded));
        }
        const auto regenerated = syntalk::prepareSalsVoice(std::move(withRecordedAliases));
        for (const std::string_view text : {"\\Alf=(ch chi)\\", "\\Alf=(a null a)\\"}) {
            require(syntalk::synthesizePolishPhrase(std::span(&regenerated, 1), text) ==
                syntalk::synthesizePolishPhrase(std::span(&voice, 1), text), "Recorded unit overrides generated speech");
        }
        require(syntalk::synthesizePolishPhrase(std::span(&voice, 1), "\\Alf=(null)\\").empty(),
            "The historical null unit must emit zero samples");
        checkWordContext(voice);
        const std::array cancelUnits{syntalk::SalsTimedUnit{std::uint16_t{1}, 0},
            syntalk::SalsTimedUnit{std::uint16_t{999}, 0}};
        unsigned stepsVisited = 0;
        const bool finished = syntalk::visitSalsWord(std::span(&voice, 1), cancelUnits, 160,
            [&](const syntalk::SalsRenderStep& step) {
                require(step.unitId == 1 && step.sampleCount > 0, "Invalid first streaming step");
                ++stepsVisited;
                return false;
            });
        require(!finished && stepsVisited == 1, "Cancellation should stop planning before the next unit");
        const std::array cadenceUnits{syntalk::SalsTimedUnit{std::uint16_t{73}, 0},
            syntalk::SalsTimedUnit{std::uint16_t{1}, 0}};
        const auto neutralCadence = syntalk::planSalsWord(std::span(&voice, 1), cadenceUnits, 160);
        std::vector<syntalk::SalsRenderStep> raisedCadence;
        require(syntalk::visitSalsWord(std::span(&voice, 1), cadenceUnits, 160,
            [&](syntalk::SalsRenderStep&& step) { raisedCadence.push_back(std::move(step)); return true; },
            {0.0, 1.0, 215.0}), "Could not render a raised cadence");
        require(raisedCadence.size() == neutralCadence.size(), "The cadence lost phonemes");
        require(raisedCadence[0].positions == neutralCadence[0].positions, "The cadence shifted unvoiced sz");
        require(raisedCadence[1].sampleCount < neutralCadence[1].sampleCount, "The cadence did not raise the vowel");
        const std::array breathCadenceUnits{
            syntalk::SalsTimedUnit{std::uint16_t{1}, 0}, syntalk::SalsTimedUnit{std::uint16_t{85}, 0},
            syntalk::SalsTimedUnit{std::uint16_t{86}, 0}, syntalk::SalsTimedUnit{std::uint16_t{87}, 0},
            syntalk::SalsTimedUnit{std::uint16_t{88}, 0}, syntalk::SalsTimedUnit{std::uint16_t{73}, 0},
            syntalk::SalsTimedUnit{std::uint16_t{1}, 0}};
        const auto neutralBreath = syntalk::planSalsWord(std::span(&voice, 1), breathCadenceUnits, 160);
        std::size_t breathStep = 0;
        require(syntalk::visitSalsWord(std::span(&voice, 1), breathCadenceUnits, 160,
            [&](const syntalk::SalsRenderStep& step) {
                const auto& neutral = neutralBreath.at(breathStep++);
                require(step.unitId == neutral.unitId, "The cadence changed the unit sequence");
                if (!step.voiced) {
                    require(step.positions == neutral.positions, "The cadence changed the phase of a noise unit");
                } else {
                    require(step.positions != neutral.positions, "The cadence did not shift a voiced unit");
                }
                return true;
            }, {0.0, 1.0, 215.0}) && breathStep == breathCadenceUnits.size(),
            "Could not render a cadence across voiced and noise units");
        const std::array finalVowel{syntalk::SalsTimedUnit{std::uint16_t{1}, 0}};
        require(syntalk::visitSalsWord(std::span(&voice, 1), finalVowel, 160,
            [](const syntalk::SalsRenderStep& step) {
                const auto& positions = step.positions;
                const auto center = positions.size() / 2;
                require(positions[1] - positions[0] == 65536 &&
                    positions[center + 1] - positions[center] < 65536 &&
                    positions.back() - positions[positions.size() - 2] > 65536,
                    "The question contour must dip before rising");
                return true;
            }, {0.0, 1.0, 215.0, 0.5, -60.0}), "Could not render a question contour");
        const auto sentence = syntalk::synthesizePolishPhrase(std::span(&voice, 1),
            "Za\xbf\xf3\xb3\xe6 g\xea\x9c" "l\xb9 ja\x9f\xf1.");
        require(sentence.size() == 37099, "Unexpected ordinary sentence duration");
        require(syntalk::synthesizePolishPhrase(std::span(&voice, 1), "Ala ma kota?") ==
            syntalk::synthesizePolishPhrase(std::span(&voice, 1), "Ala ma kota."), "Final question marker differs");
        syntalk::PolishSpeechOptions cadenceOptions;
        cadenceOptions.legacyAudioQueue = false;
        cadenceOptions.symbolsProcessed = true;
        const auto renderCadence = [&](std::string_view text, unsigned level, bool continues = false,
            syntalk::PolishQuestionLead* lead = nullptr, std::size_t spokenLength = std::string_view::npos,
            syntalk::PolishChoiceState* choice = nullptr, syntalk::PolishCadenceContinuation* cadence = nullptr) {
            std::vector<std::vector<std::int16_t>> blocks;
            cadenceOptions.inflection = level;
            cadenceOptions.continuesUtterance = continues;
            require(syntalk::streamPolishPhrase(std::span(&voice, 1), text, 160, nullptr,
                [&](std::span<const std::int16_t> pcm) {
                    blocks.emplace_back(pcm.begin(), pcm.end());
                    return true;
                }, cadenceOptions, {}, lead, {}, {}, {}, {}, nullptr, spokenLength, choice, cadence),
                "Could not render phrase cadence");
            return blocks;
        };
        const auto flatShortEnding = renderCadence("Czy to nasz dom?", 0);
        const auto risingShortEnding = renderCadence("Czy to nasz dom?", 100);
        require(flatShortEnding.size() == risingShortEnding.size() && flatShortEnding.size() > 5 &&
            flatShortEnding[0] == risingShortEnding[0] && flatShortEnding[5] != risingShortEnding[5],
            "A question ending on one stressed vowel must prepare the pitch change on the previous word");
        for (const std::string_view phrase : {"Czy to nasz dom?", "Czy kupimy tego pomidora?",
                "Gdzie jest twój brat?", "To stary dom.", "To stary dom"}) {
            for (const unsigned strength : {0, 50, 100}) {
                const auto whole = renderCadence(phrase, strength);
                auto lead = syntalk::PolishQuestionLead::unknown;
                auto choice = syntalk::PolishChoiceState::initial;
                syntalk::PolishCadenceContinuation cadence;
                const auto firstCut = phrase.find(' ', phrase.find(' ') + 1) + 1;
                const auto secondCut = phrase.rfind(' ') + 1;
                auto first = renderCadence(phrase, strength, false, &lead, firstCut, &choice, &cadence);
                const auto second = renderCadence(phrase.substr(firstCut), strength, false, &lead,
                    secondCut - firstCut, &choice, &cadence);
                const auto last = renderCadence(phrase.substr(secondCut), strength, false, &lead,
                    std::string_view::npos, &choice, &cadence);
                first.insert(first.end(), second.begin(), second.end());
                first.insert(first.end(), last.begin(), last.end());
                require(first == whole && cadence.length == 0, "A sentence split before its cadence must preserve PCM");
            }
        }
        auto questionLead = syntalk::PolishQuestionLead::unknown;
        const auto raisedClause = renderCadence("Gdzie mama, ", 100, true, &questionLead);
        const auto flatClause = renderCadence("Gdzie mama, ", 0, true);
        require(raisedClause.size() == flatClause.size() && raisedClause != flatClause &&
            questionLead == syntalk::PolishQuestionLead::interrogative,
            "A continuation contour must keep the opening of a split question");
        require(renderCadence("zostanie z nami?", 100, false, &questionLead) !=
            renderCadence("zostanie z nami?", 100) && questionLead == syntalk::PolishQuestionLead::unknown,
            "A continuation contour must keep the final shape of an open question");
        for (const std::string_view phrase : {"Czy to nasza mama", "Gdzie czeka nasza mama", "To nasza mama"}) {
            for (const std::string_view mark : {"?", "!", ".", ",", ":", ";", "!?", "\x85?"}) {
                auto text = std::string(phrase) + ' ' + std::string(mark);
                auto lead = syntalk::PolishQuestionLead::unknown;
                const auto expected = renderCadence(text, 100, true, nullptr, phrase.size() + 1);
                require(expected != renderCadence(phrase, 100, true), "A separate mark must set the preceding contour");
                const auto whole = renderCadence(text, 100, true);
                require(std::ranges::equal(expected, std::span(whole).first(expected.size())),
                    "Looking ahead to a mark must preserve the preceding waveform");
                const auto spoken = renderCadence(text, 100, true, &lead, phrase.size() + 1);
                require(spoken == expected, "Only the preceding words should be rendered with lookahead");
                if (mark.find_first_of(".!?") != std::string_view::npos) {
                    renderCadence(mark, 100, true, &lead);
                    require(lead == syntalk::PolishQuestionLead::unknown, "A separate terminal mark must reset the question type");
                }
            }
        }
        for (const std::string_view opening : {"Czym", "Czyj\xb9", "Kt\xf3" "r\xea" "dy", "Odk\xb9" "d",
                "Na czym", "Iloma", "Jacy", "No i gdzie", "No to kto", "Ale z kim",
                "Wi\xea" "c gdzie", "Czyli gdzie", "A zatem dlaczego"}) {
            renderCadence(opening, 100, true, &questionLead);
            require(questionLead == syntalk::PolishQuestionLead::interrogative,
                "An inflected interrogative must keep the open question contour");
            questionLead = syntalk::PolishQuestionLead::unknown;
        }
        for (const std::string_view opening : {"Czy", "No i czy", "Ale czy", "To mama",
                "No to mama", "Czy z kim\x9c", "Czyli mama"}) {
            renderCadence(opening, 100, true, &questionLead);
            require(questionLead == syntalk::PolishQuestionLead::other,
                "A yes-or-no question must keep the rising contour");
            questionLead = syntalk::PolishQuestionLead::unknown;
        }
        renderCadence("No to ", 100, true, &questionLead);
        require(questionLead == syntalk::PolishQuestionLead::unknown,
            "A conversational introduction must leave the following question unresolved");
        const auto afterIntroduction = renderCadence("gdzie mieszka mama?", 100, false, &questionLead);
        require(afterIntroduction == renderCadence("gdzie mieszka mama?", 100),
            "An open question must retain its contour after a split conversational introduction");
        const auto checkQuestionAfterClause = [&](std::string_view introduction, std::string_view question,
            bool open) {
            auto lead = syntalk::PolishQuestionLead::unknown;
            renderCadence(introduction, 100, true, &lead);
            renderCadence(question.substr(0, question.size() - 1), 100, true, &lead);
            const bool actualOpen = lead == syntalk::PolishQuestionLead::interrogative ||
                lead == syntalk::PolishQuestionLead::ambiguousClause;
            if (actualOpen != open)
                throw std::runtime_error("Wrong question type after: " + std::string(introduction) + std::string(question));
        };
        checkQuestionAfterClause("Skoro ju\xbf wraca, ", "gdzie b\xea" "dzie spa\xb3" "a mama?", true);
        checkQuestionAfterClause("Kiedy ju\xbf" " dojedzie, ", "czy mama poczeka?", false);
        checkQuestionAfterClause("Kiedy ju\xbf" " dojedzie, ", "mama poczeka?", false);
        checkQuestionAfterClause("Czy wiesz, ", "gdzie mama poczeka?", false);
        checkQuestionAfterClause("Gdzie, twoim zdaniem, ", "mama poczeka?", true);
        checkQuestionAfterClause("Jak d\xb3" "ugo, twoim zdaniem, ", "mama poczeka?", true);
        checkQuestionAfterClause("Kiedy mama przyjdzie, ", "je\x9c" "li ju\xbf wysz\xb3" "a?", true);
        checkQuestionAfterClause("Przepraszam, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("Olu, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("Panie doktorze, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("W takim razie, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("W ka\xbf" "dym razie, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("S\xb3" "uchaj, ", "z kim mama poczeka?", true);
        checkQuestionAfterClause("No dobrze, ", "w kt\xf3" "rym domu mama poczeka?", true);
        checkQuestionAfterClause("Mimo deszczu, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("Mimo deszczu, ", "czy mama poczeka?", false);
        checkQuestionAfterClause("Po zako\xf1" "czeniu filmu, ", "kiedy zadzwoni nasza mama?", true);
        checkQuestionAfterClause("Bez wzgl\xea" "du na pogod\xea, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("Na tym, ", "gdzie mama poczeka?", true);
        for (const std::string_view prefix : {"Mimo deszczu, ", "Pomimo deszczu, ", "Po zako\xf1" "czeniu filmu, ",
                "Bez wzgl\xea" "du na pogod\xea, ", "Od jutra, ", "Przy takim wietrze, "}) {
            const auto open = "Gdzie poczeka nasza mama?";
            const auto expected = renderCadence(open, 100);
            const auto withPreface = renderCadence(std::string(prefix) + open, 100);
            require(withPreface.size() >= expected.size() &&
                std::ranges::equal(std::span(withPreface).last(expected.size()), expected),
                "A prepositional introduction must keep the ending of the same open question");
        }
        checkQuestionAfterClause("Jad\xb9" "c przez miasto, ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("Sko\xf1" "czywszy prac\xea" ", ", "gdzie mama poczeka?", true);
        checkQuestionAfterClause("Wiedz\xb9" "c, ", "gdzie mama poczeka?", false);
        checkQuestionAfterClause("Przepraszam, ", "czy mama poczeka?", false);
        checkQuestionAfterClause("Olu, ", "mama poczeka?", false);
        checkQuestionAfterClause("Powiesz mi, ", "gdzie mama poczeka?", false);
        checkQuestionAfterClause("Nie wiem, ", "gdzie mama poczeka?", false);
        checkQuestionAfterClause("Dobrze wiesz, ", "gdzie mama poczeka?", false);
        checkQuestionAfterClause("W takim domu, ", "gdzie mama poczeka?", false);
        for (const auto part : {"W ", "takim ", "razie", ",", "gdzie mama poczeka"}) {
            renderCadence(part, 100, true, &questionLead);
        }
        require(questionLead == syntalk::PolishQuestionLead::interrogative,
            "A multiword preface must retain its state through split input");
        questionLead = syntalk::PolishQuestionLead::unknown;
        renderCadence("Kiedy ju\xbf" " dojedzie", 100, true, &questionLead);
        renderCadence(", czy mama poczeka", 100, true, &questionLead);
        require(questionLead == syntalk::PolishQuestionLead::other,
            "The main question must also be recognized when the comma starts a buffer");
        questionLead = syntalk::PolishQuestionLead::unknown;
        require(renderCadence("12,5", 0, true) == renderCadence("12,5", 100, true),
            "A decimal separator must not introduce a continuation contour");
        using Choice = syntalk::PolishChoiceState;
        auto choice = Choice::initial;
        renderCadence("Patrz\xb9" "c na map\xea" ",", 100, true, nullptr, std::string_view::npos, &choice);
        require(choice == Choice::initial,
            "The main yes-no question after a participial preface must start without an earlier option");
        renderCadence("Zaj\xb9" "c czy", 100, true, nullptr, std::string_view::npos, &choice);
        require(choice == Choice::awaitingOption, "A noun with the same ending can still be the first option");
        choice = Choice::initial;
        const auto firstOption = std::string_view("Przyjdzie Ania ");
        const auto alternatives = std::string(firstOption) + "czy nasza mama?";
        const auto firstWithContext = renderCadence(alternatives, 100, true, nullptr, firstOption.size(), &choice);
        require(firstWithContext != renderCadence(firstOption, 100, true) && choice == Choice::firstOption,
            "The first option must rise into the conjunction in the next fragment");
        const auto secondWithContext = renderCadence("czy nasza mama?", 100, false, nullptr, std::string_view::npos, &choice);
        require(secondWithContext != renderCadence("czy nasza mama?", 100) && choice == Choice::initial,
            "The second option must fall and reset the choice state");
        renderCadence("Czy wiesz", 100, true, nullptr, std::string_view::npos, &choice);
        require(choice == Choice::dependent, "A verb introducing a question must carry state through a cut");
        require(renderCadence("czy nasza mama?", 100, false, nullptr, std::string_view::npos, &choice) ==
            renderCadence("czy nasza mama?", 100), "A dependent question must not take the alternative contour");
        for (const auto part : {"Sp\xf3" "jrz ", "jeszcze raz", ","}) {
            renderCadence(part, 100, true, nullptr, std::string_view::npos, &choice);
        }
        require(choice == Choice::initial &&
            renderCadence("czy nasza mama?", 100, false, nullptr, std::string_view::npos, &choice) ==
            renderCadence("czy nasza mama?", 100), "A standalone prompt must leave the following question independent");
        renderCadence("Zerknij czy", 100, true, nullptr, std::string_view::npos, &choice);
        require(choice == Choice::dependent, "A bare prompt without a comma must allow a dependent question");
        renderCadence(". Sp\xf3" "jrz na Ani\xea" ",", 100, true, nullptr, std::string_view::npos, &choice);
        require(choice == Choice::firstOption &&
            renderCadence("czy nasza mama?", 100, false, nullptr, std::string_view::npos, &choice) == secondWithContext,
            "A prompt with a spoken object can introduce a real first choice");
        for (const auto mark : {":", ";"}) {
            renderCadence("Ola czeka", 100, true, nullptr, std::string_view::npos, &choice);
            renderCadence(mark, 100, true, nullptr, std::string_view::npos, &choice);
            require(choice == Choice::initial &&
                renderCadence("czy nasza mama?", 100, false, nullptr, std::string_view::npos, &choice) ==
                renderCadence("czy nasza mama?", 100), "A question after a clause boundary needs its own context");
            renderCadence("Dwie mo\xbf" "liwo\x9c" "ci", 100, true, nullptr, std::string_view::npos, &choice);
            renderCadence(mark, 100, true, nullptr, std::string_view::npos, &choice);
            renderCadence("Przyjdzie Ania ", 100, true, nullptr, std::string_view::npos, &choice);
            require(renderCadence("czy nasza mama?", 100, false, nullptr, std::string_view::npos, &choice) ==
                secondWithContext, "Stated options after a clause boundary must still form an alternative question");
        }
        renderCadence("Ania czy", 100, true, nullptr, std::string_view::npos, &choice);
        require(choice == Choice::awaitingOption, "The conjunction may precede the next option in another fragment");
        renderCadence(". Czy to mama?", 100, false, nullptr, std::string_view::npos, &choice);
        require(choice == Choice::initial, "Question context must end at a sentence boundary");
        require(renderCadence("Tak?", 100) != renderCadence("Tak.", 100),
            "A monosyllable must distinguish a question from a statement");
        const auto pausePrefix = renderCadence("Ola ma kota", 100);
        const auto afterPause = renderCadence("Gdzie dzisiaj poczeka nasza mama?", 100);
        auto expectedPause = pausePrefix;
        expectedPause.emplace_back(6615);
        expectedPause.insert(expectedPause.end(), afterPause.begin(), afterPause.end());
        require(renderCadence("Ola ma kota\\Pau=300\\Gdzie dzisiaj poczeka nasza mama?", 100) == expectedPause &&
            renderCadence("Ola ma kota\\Pau=-6615\\Gdzie dzisiaj poczeka nasza mama?", 100) == expectedPause,
            "A nonzero historical pause must separate the two contours");
        require(renderCadence("Gdzie dzisiaj\\Pau=0\\poczeka nasza mama?", 100) ==
            renderCadence("Gdzie dzisiaj poczeka nasza mama?", 100),
            "A zero historical pause must preserve the open question contour");
        cadenceOptions.legacyAudioQueue = true;
        require(renderCadence("\\Pau=0\\ Ala\r\n\r\nOla.", 100) == renderCadence("Ola.", 100),
            "A discarded plan must not affect the next sentence's pitch");
        require(renderCadence("\\Pau=0\\ Gdzie\nCzy to mama?", 100) == renderCadence("Czy to mama?", 100),
            "A discarded question must not turn a new yes-no question into an open question");
        cadenceOptions.legacyAudioQueue = false;
        renderCadence("Gdzie dzisiaj\\Pau=300\\", 100, true, &questionLead);
        require(questionLead == syntalk::PolishQuestionLead::unknown,
            "A historical pause must reset the question state across buffers");
        for (const std::string_view opening : {"Ola pyta: \"", "Ola pyta: \x84", "Ola pyta: \xab"}) {
            renderCadence(opening, 100, true, &questionLead);
            require(questionLead == syntalk::PolishQuestionLead::unknown,
                "A direct quotation must start its own question contour");
        }
        renderCadence("Gdzie mama czeka: ", 100, true, &questionLead);
        require(questionLead == syntalk::PolishQuestionLead::afterOpenColon,
            "An open question may continue with a list after a colon");
        require(renderCadence("w domu?", 100, false, &questionLead) != renderCadence("w domu?", 100),
            "A fragment naming a place after the colon must keep the open question contour");
        renderCadence("Gdzie mama czeka: ", 100, true, &questionLead);
        require(renderCadence("czy nasza mama?", 100, false, &questionLead) == renderCadence("czy nasza mama?", 100),
            "An initial czy after a colon must start a yes-no question");
        renderCadence("Czy przyjdzie Ola", 100, true, &questionLead);
        renderCadence(";", 100, true, &questionLead);
        require(renderCadence("Gdzie poczeka nasza mama?", 100, false, &questionLead) ==
            renderCadence("Gdzie poczeka nasza mama?", 100), "A semicolon must start a fresh question contour");
        renderCadence("Ola czeka", 100, true, &questionLead, std::string_view::npos, &choice);
        renderCadence("\x18", 100, true, &questionLead, std::string_view::npos, &choice);
        require(choice == Choice::initial && questionLead == syntalk::PolishQuestionLead::unknown &&
            renderCadence("czy to nasza mama?", 100, false, &questionLead, std::string_view::npos, &choice) ==
            renderCadence("czy to nasza mama?", 100), "A separated dash must start a fresh question contour");
        require(renderCadence("Gdzie \x97 tak my\x9c" "l\xea \x97 poczeka nasza mama?", 100) ==
            renderCadence("Gdzie tak my\x9c" "l\xea poczeka nasza mama?", 100),
            "Paired dashes must preserve the main question contour");
        for (const auto* phrase : {"Ola czeka \x97 czy to nasza mama?",
                "Gdzie \x97 tak my\x9c" "l\xea \x97 poczeka nasza mama?"}) {
            const auto dialogue = std::string("\x97 ") + phrase;
            require(renderCadence(dialogue, 100) == renderCadence(phrase, 100),
                "An opening dialogue dash must not pair with a dash inside the sentence");
            const auto dialogueAfterLine = std::string("Wszyscy czekali\r\n") + dialogue;
            const auto lineSpeech = renderCadence(dialogueAfterLine, 100);
            const auto dialogueSpeech = renderCadence(dialogue, 100);
            require(lineSpeech.size() > dialogueSpeech.size() &&
                std::equal(dialogueSpeech.rbegin(), dialogueSpeech.rend(), lineSpeech.rbegin()),
                "A line ending before a dialogue dash must reset the question contour");
        }
        require(renderCadence("Ola czeka \x97 czy to nasza mama?", 0) ==
            renderCadence("Ola czeka czy to nasza mama?", 0), "A typographic dash must preserve neutral speech");
        const auto checkPhrase = [&](std::string_view text, std::size_t duration, std::uint32_t hash) {
            const auto pcm = syntalk::synthesizePolishPhrase(std::span(&voice, 1), text);
            require(pcm.size() == duration && appendPcmHash(2166136261u, pcm) == hash,
                std::string("Phrase differs from SynTalk 1.6: ") + std::string(text));
        };
        checkPhrase("Ala, ma kota.", 27498, 0xa89ca67e);
        checkPhrase("Ala. Ma kota.", 34122, 0x8f75527e);
        checkPhrase("Ola\vOla ma psa.", 29910, 0x67024c9e);
        checkPhrase("i\vwiem.", 11735, 0x5acd2d27);
        checkPhrase("007", 30606, 0x8177a684);
        checkPhrase("1234567890", 112693, 0x07a6edfe);
        checkPhrase("1234567890.12", 143293, 0xac0c0724);
        checkPhrase("1234567890,12", 136669, 0x7a235524);
        checkPhrase("1.2345678901", 138385, 0x966813d2);
        checkPhrase("1.2345678901.", 149409, 0x59bc14d2);
        checkPhrase("Ala? W szkole.", 32978, 0x1778ac08);
        checkPhrase("www.example.pl", 75736, 0x9dfbccaf);
        checkPhrase("a@wp.pl", 53288, 0xfb6f810d);
        checkPhrase("iyiyiyiyiy", 65035, 0x76af7b9b);
        checkPhrase("uuuuuu", 32190, 0xea0a0ca9);
        checkPhrase("11111111", 38642, 0x03c28235);
        checkPhrase("!!!!!!", 46264, 0x2e0d3f67);
        checkPhrase("\\RmS=1\\?!.;@/#", 102274, 0x85651a4b);
        checkPhrase("\\RmS=1\\a\\b", 9803, 0x18aff005);
        checkPhrase("b.", 14929, 0x83ba01c9);
        checkPhrase("kb", 21029, 0x678cde78);
        checkPhrase("KB i cm.", 47250, 0xd7af2869);
        checkPhrase("ABC DEF.", 52772, 0x24550041);
        checkPhrase("chata", 9760, 0xbb4cc2d5);
        checkPhrase("chiny", 9510, 0xb498ca5c);
        checkPhrase("0,22.", 65433, 0xf1caef33);
        checkPhrase("0,0.", 21828, 0xd758f100);
        checkPhrase("0,001.", 56448, 0x1326c04a);
        checkPhrase("0002,05", 38477, 0x184c978d);
        checkPhrase("-001,05", 51505, 0xcc272179);
        checkPhrase("1\xa0" "234,56", 109419, 0xd4a237ae);
        checkPhrase("1\xa0" "24", 44380, 0x829324d2);
        checkPhrase("1\xa0" "2345", 83280, 0xb0acd07a);
        checkPhrase("12.50", 55642, 0xad221da7);
        const auto dictionaryBytes = load(directory / "client.exp");
        const syntalk::PolishDictionary dictionary(
            std::string_view(reinterpret_cast<const char*>(dictionaryBytes.data()), dictionaryBytes.size()));
        {
            syntalk::PolishSpeechOptions legacyQueue;
            legacyQueue.legacyAudioQueue = true;
            std::vector<std::pair<std::size_t, std::size_t>> words;
            std::vector<std::pair<std::uint32_t, std::size_t>> marks;
            std::size_t count = 0;
            std::uint32_t hash = 2166136261u;
            const std::string_view text = "\\Mrk=5\\ \\Pau=0\\ \\Mrk=42\\ Ala. \\Mrk=7\\ Ola.";
            require(syntalk::streamPolishPhrase(std::span(&voice, 1), text, 160, &dictionary, [&](auto pcm) {
                count += pcm.size();
                hash = appendPcmHash(hash, pcm);
                return true;
            }, legacyQueue, [&](auto id) {
                marks.emplace_back(id, count);
                return true;
            }, nullptr, [&](auto start, auto length) {
                words.emplace_back(start, length);
                return true;
            }), "The historical audio queue stopped before the surviving plan");
            require(count == 7338 && hash == 0x7b462350 && marks == decltype(marks){{7, 0}} &&
                words == decltype(words){{text.find("Ola"), 3}}, "PCM or events leaked from a discarded speech plan");
        }
        checkBankFormat(original, syntalk::parseSalsVoice, dictionary, 0xa402648c);
        {
            const auto renderDialog = [&](std::string_view text, std::size_t stride, std::size_t expectedPosition,
                std::size_t expectedSize, std::uint32_t expectedHash) {
                syntalk::PolishSpeechStream stream(std::span(&voice, 1), &dictionary);
                std::vector<std::int16_t> pcm;
                std::vector<std::size_t> calls;
                for (std::size_t start = 0; start < text.size(); start += stride) {
                    require(stream.feed(text.substr(start, stride), start + stride >= text.size(),
                        [&](auto samples) {
                            pcm.insert(pcm.end(), samples.begin(), samples.end());
                            return true;
                        }, {}, {}, {}, {}, {}, [&] {
                            calls.push_back(pcm.size());
                            return true;
                        }), "Could not render a dialog command");
                }
                require(calls == std::vector<std::size_t>{expectedPosition} && pcm.size() == expectedSize &&
                    appendPcmHash(2166136261u, pcm) == expectedHash, "Dialog command differs from SynTalk 1.6");
                require(syntalk::synthesizePolishPhrase(std::span(&voice, 1), text, 160, &dictionary) == pcm,
                    "The dialog command must be silent without a callback");
            };
            for (const std::size_t stride : {1u, 7u, 64u}) {
                renderDialog("\\Dlg\\", stride, 0, 0, 0x811c9dc5);
                renderDialog("Ala \\Dlg\\ ma kota.", stride, 6932, 22692, 0x59bdcf61);
                renderDialog("Ala. \\DLG\\ Ola.", stride, 18362, 25700, 0x356f69f5);
                renderDialog("Ala \\dlg\\", stride, 7338, 7338, 0x858eac74);
            }
        }
        {
            constexpr std::string_view text = "Ala \\Wav=\"test.wav\"\\ Ola.";
            const auto renderRecording = [&](std::size_t stride) {
                syntalk::PolishSpeechStream stream(std::span(&voice, 1), &dictionary);
                std::vector<std::int16_t> pcm;
                std::size_t calls = 0;
                for (std::size_t start = 0; start < text.size(); start += stride) {
                    require(stream.feed(text.substr(start, stride), start + stride >= text.size(),
                        [&](auto samples) {
                            pcm.insert(pcm.end(), samples.begin(), samples.end());
                            return true;
                        }, {}, {}, {}, [&](auto offset, auto length) {
                            require(text.substr(offset, length) == "test.wav" && pcm.empty(),
                                "The recording must precede the speech in its plan");
                            ++calls;
                            pcm.push_back(1);
                            return true;
                        }), "Could not render a recording");
                }
                require(calls == 1 && pcm.size() == 14677 && pcm.front() == 1,
                    "The recording must be played once");
                return pcm;
            };
            const auto whole = renderRecording(text.size());
            require(renderRecording(1) == whole && renderRecording(7) == whole,
                "A split recording command must preserve the output");
        }
        {
            std::vector<std::pair<std::size_t, std::size_t>> markers;
            std::vector<std::pair<std::size_t, std::size_t>> words;
            std::size_t count = 0;
            const auto render = [&](std::string_view text, std::size_t limit,
                                    const syntalk::PolishSpeechOptions& options = {},
                                    std::size_t cut = std::string_view::npos,
                                    const syntalk::PolishDictionary* custom = nullptr) {
                markers.clear();
                words.clear();
                count = 0;
                syntalk::PolishSpeechState speech;
                syntalk::LegacyQueueState queue;
                const auto send = [&](std::size_t base, std::size_t length) {
                    return syntalk::streamPolishPhrase(std::span(&voice, 1), text.substr(base), 160,
                        custom ? custom : &dictionary,
                        [&](auto pcm) {
                            count += pcm.size();
                            return true;
                        }, options, {}, nullptr, [&](auto start, auto size) {
                            words.emplace_back(base + start, size);
                            return true;
                        }, {}, {}, {}, &speech, length, nullptr, nullptr, {}, 1.0f, &queue,
                        limit ? syntalk::PolishSourceMarkerSink([&](auto offset) {
                            markers.emplace_back(base + offset, count);
                            return markers.size() < limit;
                        }) : syntalk::PolishSourceMarkerSink{});
                };
                if (cut == std::string_view::npos) return send(0, cut);
                return send(0, cut) && send(cut, std::string_view::npos);
            };
            const auto checkSplit = [&](std::string_view text, std::size_t cut) {
                require(render(text, 99), "Could not render a source marker reference");
                const auto expected = markers;
                const auto samples = count;
                const auto ranges = words;
                require(render(text, 99, {}, cut) && markers == expected && count == samples,
                    "A fragment boundary changed the original source markers or sample count");
                require(render(text, 0, {}, cut) && count == samples && words == ranges,
                    "Omitting the source marker receiver changed a split token");
            };
            checkSplit("Ala ma kota.", 4);
            checkSplit("Ala ma kota.", 1);
            constexpr std::string_view repeatedPair = "Ala W W W W W W Ola.";
            require(render(repeatedPair, 99) && count == 77427 &&
                markers == decltype(markers){{0, 0}, {0, 7338}, {0, 11738}, {0, 49955}, {0, 64153},
                    {15, 70089}, {16, 70089}},
                "A repeated pair beginning with a space inherits the previous word's marker");
            for (std::size_t cut = 1; cut <= 3; ++cut) {
                syntalk::PolishSpeechOptions absolute;
                absolute.absoluteSourceOffsets = true;
                const auto expected = markers;
                syntalk::LegacyQueueState queue;
                syntalk::PolishSpeechState speech;
                markers.clear();
                count = 0;
                const auto send = [&](std::size_t start, std::size_t length) {
                    return syntalk::streamPolishPhrase(std::span(&voice, 1), repeatedPair.substr(start), 160,
                        &dictionary, [&](auto pcm) { count += pcm.size(); return true; }, absolute, {}, nullptr,
                        {}, {}, {}, {}, &speech, length, nullptr, nullptr, {}, 1.0f, &queue,
                        [&](auto offset) { markers.emplace_back(offset, count); return true; });
                };
                require(send(0, cut) && send(cut, std::string_view::npos) && markers == expected && count == 77427,
                    "The inherited marker must survive a cut at or before the pair");
            }
            const syntalk::PolishDictionary expansions("abc\tala. ola. kot.\nxyz\tala, ola\nxyzzy\tki-ki ma\n"
                "zlone\t!\nzleleven\tala !\nzlthirteen\tala!\n");
            for (const auto cut : {std::string_view::npos, std::size_t{1}}) {
                require(render("W zlone? Ola. Ala.", 99, {}, cut, &expansions) && count == 38744 &&
                    markers == decltype(markers){{0, 0}, {1, 2020}, {2, 2020}, {9, 13044}, {12, 20382}, {14, 31406}},
                    "A standalone mark ending an expansion must consume the following separators");
                require(render("W zleleven . Ola.", 99, {}, cut, &expansions) && count == 29256 &&
                    markers.back() == decltype(markers)::value_type{13, 21918},
                    "The separator scan must resume at the next word on the main input");
                require(render("W zlthirteen? Ola.", 99, {}, cut, &expansions) && count == 29256 &&
                    markers.back() == decltype(markers)::value_type{14, 21918},
                    "A mark attached to the last word of an expansion leaves the next mark for the parser");
                require(render("abc", 99, {}, cut, &expansions) && count == 44036 &&
                    markers == decltype(markers){{0, 0}, {0, 7338}, {0, 18362}, {0, 25700}, {0, 36724}},
                    "Internal sentence boundaries in a dictionary expansion must keep their markers");
                require(render("xyz", 99, {}, cut, &expansions) && count == 20206 &&
                    markers == decltype(markers){{0, 12868}, {0, 12868}},
                    "An attached comma in an expansion suppresses the preceding word marker");
                require(render("xyzzy", 99, {}, cut, &expansions) && count == 17648 && markers.front().second == 0,
                    "An internal hyphen leaves the first word marker intact");
            }
            const syntalk::PolishDictionary conversions("zlnine\t1.2.3.4\nzltwentyfour\t:-)\nzltwentyeight\t\\Mrk=4\\ Ala\n"
                "zleight\t10.12.2024\nzlone\tala 12\nzltwentyone\tiyiyiyiyiy\nzqad\tb-\nzqam\t(Ala)\n");
            const auto checkExpansion = [&](std::string_view text, const syntalk::PolishSpeechOptions& options,
                    std::size_t samples, std::uint32_t hash, const decltype(markers)& expected) {
                const auto pcm = syntalk::synthesizePolishPhrase(std::span(&voice, 1), text, 160, &conversions, options);
                require(pcm.size() == samples && appendPcmHash(2166136261u, pcm) == hash,
                    "A dictionary expansion must use the active conversion settings");
                for (const auto cut : {std::string_view::npos, std::size_t{1}, std::size_t{5}}) {
                    require(render(text, 99, options, cut, &conversions) && count == samples && markers == expected,
                        "A dictionary expansion must keep the original key's source position");
                }
            };
            syntalk::PolishSpeechOptions plain;
            plain.convertAddresses = plain.convertEmoticons = plain.convertAbbreviations = false;
            checkExpansion("Ala zlnine Ola.", plain, 101622, 0x478c9f0b,
                {{0, 0}, {3, 6932}, {4, 6932}, {4, 17876}, {4, 31496}, {4, 33032}, {4, 41166},
                    {4, 54786}, {4, 56322}, {4, 64852}, {4, 78472}, {4, 80008}, {4, 91212}, {10, 94284}, {11, 94284}});
            checkExpansion("Ala zltwentyfour Ola.", plain, 22148, 0xa2ee7df5,
                {{0, 0}, {3, 7338}, {4, 7338}, {4, 11738}, {16, 14810}, {17, 14810}});
            syntalk::PolishSpeechOptions calendar;
            calendar.convertDates = false;
            checkExpansion("Ala zleight Ola.", calendar, 133760, 0xd4e84cb0,
                {{0, 0}, {3, 6932}, {4, 6932}, {4, 21376}, {4, 34996}, {4, 36532}, {4, 54166},
                    {4, 67786}, {4, 69322}, {4, 123350}, {11, 126422}, {12, 126422}});
            syntalk::PolishSpeechOptions raw;
            raw.separateDigits = raw.readSeparators = raw.readPunctuation = true;
            raw.repetitions = syntalk::PolishRepetitionReading::ordinary;
            checkExpansion("Ala zlone Ola.", raw, 91290, 0x9ee09895,
                {{0, 0}, {3, 7338}, {3, 11738}, {3, 25936}, {4, 31872}, {4, 38804}, {4, 57882},
                    {9, 59418}, {9, 63818}, {9, 78016}, {10, 83952}});
            checkExpansion("Ala zltwentyone Ola.", raw, 77234, 0x6acc78db,
                {{0, 0}, {3, 7338}, {3, 11738}, {3, 26342}, {4, 30742},
                    {15, 45362}, {15, 49762}, {15, 63960}, {16, 69896}});
            checkExpansion("Ala zqad Ola.", {}, 31141, 0x9ddc4ce9,
                {{0, 0}, {3, 7338}, {4, 7338}, {4, 11738}, {4, 17867}, {8, 23803}, {9, 23803}});
            checkExpansion("Ala zqam Ola.", {}, 27346, 0x75d897a0,
                {{0, 0}, {3, 6932}, {4, 6932}, {4, 10004}, {8, 20008}, {9, 20008}});
            checkExpansion("Ala \\RmW=1\\\\Pit=230\\\\ zltwentyeight Ola.", {}, 19464, 0x2d0e05d7,
                {{0, 0}, {20, 8468}, {21, 8468}, {22, 8468}, {22, 8468}, {35, 14359}, {36, 14359}});
            checkExpansion("Ala \\RmS=1\\ \\ \\RmS=0\\ Ola.", {}, 44202, 0x89120d5e,
                {{0, 0}, {3, 6932}, {11, 6932}, {13, 21130}, {21, 36864}, {22, 36864}});
            checkExpansion("Ala b Ola.", plain, 18262, 0xede1aa70,
                {{0, 0}, {3, 6932}, {4, 6932}, {5, 10924}, {6, 10924}});
            checkExpansion("Ala \x9c Ola.", {}, 18232, 0xeadca92d,
                {{0, 0}, {3, 6932}, {4, 6932}, {5, 10894}, {6, 10894}});
            for (const std::string_view text : {"Ala\x82 Ola.", "Ala\x85 Ola.", "Ala\xad Ola.", "Ala\xe9 Ola."}) {
                require(render(text, 99) && count == 15806 &&
                    markers == decltype(markers){{0, 0}, {3, 8468}, {4, 8468}, {5, 8468}},
                    "An unnamed CP1250 character must retain its source position without adding a pause");
                checkSplit(text, 3);
                checkSplit(text, 4);
            }
            require(render("12\x82 Ola.", 99) && count == 28044 &&
                markers == decltype(markers){{0, 0}, {0, 17634}, {2, 20706}, {3, 20706}, {4, 20706}},
                "The number must keep its pause before an unnamed CP1250 character");
            require(render("Alaiyiyiyiy Ola.", 99) && count == 81190 &&
                markers == decltype(markers){{0, 0}, {0, 7338}, {0, 11738}, {0, 53375}, {0, 58313},
                    {0, 67916}, {11, 73852}, {12, 73852}},
                "A repetition inside an open word shares the source position of that word");
            require(render("Ala!!!! Ola.", 99) && count == 62824 &&
                markers == decltype(markers){{0, 0}, {3, 7338}, {3, 11738}, {3, 31804}, {3, 51086}, {8, 55486}},
                "A run of sentence marks has a separate source position");
            require(render("Ala/////", 99) && count == 45459 &&
                markers == decltype(markers){{0, 0}, {0, 7338}, {0, 11738}, {0, 31319}, {0, 41059}},
                "A symbol run inside a pending word must share the word's source position");
            require(render("Ala \\Drv=1\\Ala.", 99) && count == 15806 &&
                markers == decltype(markers){{0, 0}, {11, 8468}},
                "The Drv command closes the preceding buffer before the trailing space marker");
            require(render("Ala \\Drv=1\\ \\RmS=1\\W.", 99) && count == 26026 &&
                markers == decltype(markers){{0, 0}, {11, 6932}, {19, 6932}, {20, 11992}},
                "A space after Drv belongs to the next buffer");
            syntalk::PolishSpeechOptions punctuation;
            punctuation.readPunctuation = true;
            require(render("12...", 99, punctuation) && count == 42410 &&
                markers == decltype(markers){{0, 0}, {0, 18040}, {3, 19576}, {3, 23976}, {3, 38010}},
                "The first dot belongs to the number and the second to the punctuation name");
            require(render("12\xa9", 99) && count == 57372 &&
                markers == decltype(markers){{0, 0}, {0, 18040}, {2, 19576}, {2, 23976}, {2, 33152},
                    {2, 41852}, {2, 52972}}, "The number must retain its pause before a dictionary symbol");
            punctuation.useExternalDictionary = false;
            require(render("\\RmS=1\\\\", 99, punctuation) && count == 24647 &&
                markers == decltype(markers){{7, 0}, {7, 4400}, {7, 20247}},
                "RmS must use the built-in backslash name when punctuation is enabled");
            const auto plans = syntalk::scanPolishPlanBoundaries(voice, "12?", &dictionary, punctuation);
            require(plans.size() == 1 && plans.front().sourceEnd == 2,
                "A separate final question mark rewinds the plan cursor by one byte");
            checkSplit(std::string(1025, 'u') + " Ola.", 1);
            checkSplit(std::string(4097, 'a') + " Ola.", 1);
            checkSplit("Ala.\xa0" "W szkole.", 5);
            checkSplit("Ala. \\Pit=160\\ W szkole.", 15);
            checkSplit("Ala \\RmS=1\\W szkole.", 11);
            checkSplit("1,5 \\RmS=1\\W szkole.", 11);
            checkSplit("Ala \\Pau=0\\ \\RmS=1\\W szkole.", 19);
            checkSplit("Ala. ftp://a-b.pl", 8);
            checkSplit("Ala. mailto:a@wp.pl", 11);
            require(render("cdn.", 99) && count == 38682 &&
                markers == decltype(markers){{0, 0}, {0, 9596}, {0, 21392}},
                "Only the outer words of a three-word dictionary replacement retain markers");
            require(render("\xa9" "a", 99) && count == 42600 &&
                markers == decltype(markers){{0, 0}, {0, 4400}, {0, 13576}, {0, 22276}, {0, 32990}, {1, 38926}},
                "A dictionary expansion enclosed in phonetic pauses retains layout markers");
            require(render("\\RmS=1\\?!.;@/#", 99) && count == 102274 &&
                markers == decltype(markers){{7, 0}, {8, 26394}, {9, 45270}, {10, 58890},
                    {11, 73966}, {12, 85638}, {13, 94970}},
                "A character name with multiple words should retain a single marker");
            require(render("abc--def.pl", 99) && count == 42445 &&
                markers == decltype(markers){{0, 0}, {0, 6938}, {0, 6938}, {0, 13846}, {0, 27466}, {0, 38045}},
                "Each silent hyphen in a domain has a source marker");
            require(render("ftp://a-b.pl", 99) && count == 99990 &&
                markers == decltype(markers){{0, 0}, {0, 5936}, {0, 10404}, {0, 16511}, {0, 22610},
                    {3, 27010}, {4, 45091}, {5, 54423}, {6, 65291}, {6, 68965}, {6, 71391}, {6, 85011}, {6, 95590}},
                "FTP scheme punctuation must keep its original source offsets");
            require(render("mailto:a@wp.pl", 99) && count == 86395 &&
                markers == decltype(markers){{0, 0}, {6, 13490}, {7, 34333}, {7, 57796}, {7, 71416}, {7, 81995}},
                "The mailto scheme and address must have separate source offsets");
            checkSplit("W. 1 W szkole. 1 W szkole.", 5);
            require(render("Ala \\RmS=1\\W szkole.", 99) && count == 75841 &&
                markers == decltype(markers){{0, 0}, {11, 6932}, {12, 11992}, {13, 27726},
                    {14, 32282}, {15, 39272}, {16, 46908}, {17, 52118}, {18, 58134}, {19, 61807}},
                "The temporary speed control must close a buffer containing speech");
            require(render("1,5 \\RmS=1\\W szkole.", 99) && count == 114610 &&
                markers == decltype(markers){{0, 0}, {0, 44165}, {3, 45701}, {11, 45701}, {12, 50761},
                    {13, 66495}, {14, 71051}, {15, 78041}, {16, 85677}, {17, 90887}, {18, 96903}, {19, 100576}},
                "The first space after a pause must share the uppercase letter's buffer");
            checkSplit("Ala\rOla.", 3);
            checkSplit("Ala\r\r\n", 3);
            checkSplit("1\xa0" "234 km", 2);
            checkSplit("3 Mar 2026r.", 5);
            checkSplit("192.0.2.1.", 5);
            checkSplit("\\Pau=0\\ Ala !?!?!?!? Ola.", 17);
            require(render(std::string(31, 'u'), 99) &&
                markers == decltype(markers){{0, 0}, {0, 4400}, {0, 44148}, {0, 47820}},
                "Only the first word of the repetition count should have a source marker");
            require(render("192.0.2.1.", 99) && count == 118397 &&
                words == decltype(words){{0, 9}} &&
                markers == decltype(markers){{0, 34175}, {0, 56655}, {0, 78409}, {0, 102973}, {9, 107373}},
                "The address must retain its full word range and the original source markers");
            require(render("Ala? Ola!", 99) &&
                markers == decltype(markers){{0, 0}, {3, 7338}, {3, 16278}, {3, 16278}, {5, 35268}},
                "Source markers must retain repeated offsets and omit the end of a buffer");
            require(render("\\Pau=0\\ Ala\r\n\r\nOla.", 99) &&
                markers == decltype(markers){{15, 0}} && count == 7338,
                "An abandoned plan must not emit any source markers");
            require(render("Ala. \\Pit=160\\ W szkole.", 99) && count == 45044 &&
                markers == decltype(markers){{0, 0}, {3, 7338}, {14, 18362}, {15, 18362},
                    {15, 22762}, {15, 28454}, {16, 32854}, {17, 32854}},
                "A space after a control must end the initial abbreviation context");
            require(render("Ala \\Pnm=9\\ W szkole.", 99) && count == 34020 &&
                markers == decltype(markers){{0, 0}, {11, 7338}, {12, 7338}, {12, 11738},
                    {12, 17430}, {13, 21830}, {14, 21830}},
                "A silent pitch control must close the preceding marker buffer");
            require(render("Ala !?!?!?!? Ola.", 99) && markers == decltype(markers){{0, 0}, {3, 7338},
                {4, 7338}, {4, 11738}, {4, 51839}, {4, 70479}, {4, 97279}, {13, 101679}},
                "A multiword symbol name must retain the original marker flags");
            syntalk::PolishSpeechOptions profile;
            profile.readSeparators = true;
            const syntalk::PolishDictionary custom("zlone\t!\nzlnineteen\ti u a\n");
            require(render("W zlnineteen Ola.", 99, profile, std::string_view::npos, &custom) && count == 72246 &&
                markers[5] == decltype(markers)::value_type{2, 31492},
                "Spoken separators close accent groups inside a dictionary expansion");
            profile.readPunctuation = true;
            require(render("W zlone? Ola.", 99, profile, std::string_view::npos, &custom) && count == 60844 &&
                markers == decltype(markers){{0, 0}, {1, 2020}, {1, 6420}, {1, 21024},
                    {2, 25424}, {2, 29824}, {2, 49106}, {9, 53506}},
                "The final sign of an expansion uses the internal alphabet and skips the following separators");
            require(render("W ! Ola.", 99, profile, std::string_view::npos, &custom) && count == 60844 &&
                markers.back() == decltype(markers)::value_type{4, 53506},
                "The internal alphabet supplies a missing punctuation name");
            profile.readPunctuation = false;
            require(render("Ala    Ola.", 99, profile) && markers == decltype(markers){{0, 0}, {0, 7338},
                {0, 11738}, {0, 31804}, {0, 46002}, {7, 51938}}, "A repeated separator belongs to the open word");
            require(render("Ala\n\n\n\nOla.", 99, profile) && count == 62514 &&
                markers == decltype(markers){{0, 0}, {3, 7338}, {3, 11738}, {3, 31804}, {3, 50776}, {7, 55176}},
                "A repeated line feed after speech must be counted and close its plan");
            require(render("\n\n\n\nOla.", 99, profile) && count == 7338 && markers == decltype(markers){{4, 0}},
                "A leading line feed must close the empty plan before repetition handling");
            profile = {};
            profile.useExternalDictionary = false;
            require(render("[Ala] i Ola.", 99, profile) && markers == decltype(markers){{0, 0}, {1, 0},
                {4, 8468}, {5, 8468}, {6, 8468}, {7, 11228}, {8, 11228}},
                "Silent brackets must keep their offsets with the external dictionary disabled");
            require(render("\xa0\nOla.", 99) && markers == decltype(markers){{2, 0}} && count == 7338,
                "A leading nonbreaking space and line feed must not add audio or source markers");
            require(render("\t\nOla.", 99) && markers == decltype(markers){{0, 0}, {2, 4400}} && count == 11738,
                "An initial tab must keep its own pause without adding one for the following line feed");
            require(render("Ala\n\n", 99) && markers == decltype(markers){{0, 0}, {3, 7338}} && count == 11738,
                "A second trailing line feed must retain the pause and the first line feed's offset");
            require(!render("Ala ma kota.", 2) && count == 6932 && markers.size() == 2,
                "Stopping at a source marker must prevent further audio and events");
        }
        require(dictionary.lookup("Jaws") == "d\xbfo\xb3s" && dictionary.lookup("JAWS") == "d\x9fo\xb3s" &&
            dictionary.lookup("kM").empty(), "External dictionary capitalization differs");
        const auto checkDictionaryPhrase = [&](std::string_view text, std::size_t duration, std::uint32_t hash) {
            const auto samples = syntalk::synthesizePolishPhrase(std::span(&voice, 1), text, 160, &dictionary);
            require(samples.size() == duration && appendPcmHash(2166136261u, samples) == hash,
                std::string("Dictionary phrase differs from SynTalk 1.6: ") + std::string(text));
        };
        const syntalk::PolishDictionary customSymbols("#\tbar\n/\tpies\n?\tala\n");
        const syntalk::PolishDictionary customReadings(
            "abc\twww.example.com\nxyz\ta@example.pl\nxyzzy\tiyiyiyiyiy\n"
            "abcde\t:-)\nfoo\tala # kot\nbar\t!!??!!??\nquux\t!\n");
        const auto checkExpansion = [&](std::string_view text, std::size_t duration, std::uint32_t hash) {
            const auto samples = syntalk::synthesizePolishPhrase(std::span(&voice, 1), text, 160, &customReadings);
            require(samples.size() == duration && appendPcmHash(2166136261u, samples) == hash,
                "A dictionary expansion must follow the original parser");
        };
        checkExpansion("abc", 72433, 0x1f09767b);
        checkExpansion("xyz", 60794, 0x696d77d3);
        checkExpansion("xyzzy", 65035, 0x76af7b9b);
        checkExpansion("abcde", 20871, 0x7d5acb24);
        checkExpansion("foo", 14244, 0xe89ce7a7);
        checkExpansion("Ala bar Ola.", 18362, 0xd19cd674);
        checkExpansion("quux Ola.", 18362, 0xe65b18d0);
        for (const std::string_view text : {"\\RmS=1\\#", "\\RmS=1\\/", "\\RmS=1\\?"}) {
            const auto banks = std::span(&voice, 1);
            require(syntalk::synthesizePolishPhrase(banks, text, 160, &customSymbols) ==
                syntalk::synthesizePolishPhrase(banks, text, 160, &dictionary),
                "The character reader must use the internal alphabet even with a custom dictionary");
        }
        checkDictionaryPhrase("\\RmS=1\\#", 7304, 0x1c1377c8);
        checkDictionaryPhrase("Ala \\Wav=\"a\"\\ Ola.", 14676, 0xb6601ff5);
        checkDictionaryPhrase("2.50, Ala.", 55016, 0x199f4a9a);
        checkDictionaryPhrase("1.5 : Ala.", 65310, 0x344eea5d);
        checkDictionaryPhrase("1.5: Ala.", 66862, 0x7339214c);
        checkDictionaryPhrase("1.5:03 Ala.", 66532, 0x8d000a9e);
        checkDictionaryPhrase("2.50: Ala.", 73097, 0x36e927a3);
        checkDictionaryPhrase("3\xd7" "4.", 23214, 0xfdb2ad39);
        checkDictionaryPhrase("3\xf7" "4.", 23214, 0xfdb2ad39);
        checkDictionaryPhrase("Ala \xd7 Ola.", 15806, 0x1bb34e2e);
        checkDictionaryPhrase("3*4.", 41222, 0x5f2645bb);
        checkDictionaryPhrase("3 * 4.", 41222, 0x5f2645bb);
        checkDictionaryPhrase("co2", 15770, 0x815d7d67);
        checkDictionaryPhrase("i \xdf Ola.", 10098, 0xc9860845);
        checkDictionaryPhrase("i \x7f kot.", 9218, 0xf0e4b734);
        checkDictionaryPhrase("////a@wp.pl", 93022, 0x4aaad895);
        checkDictionaryPhrase("Ala\rOla.", 13450, 0x7a370d3f);
        checkDictionaryPhrase("Ala\r\rOla.", 13450, 0x7a370d3f);
        checkDictionaryPhrase("Ala\r\nOla.", 19076, 0xf0befdf5);
        checkDictionaryPhrase("a\ra\ra\ra\r", 54111, 0xe2581502);
        checkDictionaryPhrase("a\ra\ra\ra\ra\ra\ra\ra\r", 52943, 0x70a905a1);
        checkDictionaryPhrase("a\na\na\na\n", 73083, 0xbd5859d4);
        checkDictionaryPhrase("123\r456", 87223, 0x9785610d);
        checkDictionaryPhrase("8:05 am.", 67499, 0x17203ebe);
        checkDictionaryPhrase("8:05 PM.", 63023, 0x100c4456);
        checkDictionaryPhrase("8:05\tam.", 67499, 0x17203ebe);
        checkDictionaryPhrase("8:05 p.m.", 52326, 0xf4efcf0d);
        const auto checkIy = [&](std::string_view text, syntalk::PolishIyReading reading,
                                 std::size_t duration, std::uint32_t expectedHash) {
            syntalk::PolishSpeechOptions options;
            options.iyReading = reading;
            std::size_t size = 0;
            auto hash = 2166136261u;
            const auto completed = syntalk::streamPolishPhrase(std::span(&voice, 1), text, 160, &dictionary,
                [&](auto samples) {
                    size += samples.size();
                    hash = appendPcmHash(hash, samples);
                    return true;
                }, options);
            require(completed && size == duration && hash == expectedHash, "Unexpected classic ringing audio");
        };
        checkIy("iyiyiyiyiyiyiyiyiy", syntalk::PolishIyReading::ringing, 26316, 0x12699838);
        checkIy("yiyiyiyiyiyiyiyiyi", syntalk::PolishIyReading::ringing, 28018, 0x63135b04);
        checkIy("iyiyiyiyiyiyiyiyiy", syntalk::PolishIyReading::letters, 143699, 0x6b64e3ab);
        checkIy("yiyiyiyiyiyiyiyiyi", syntalk::PolishIyReading::letters, 143157, 0xffa4efde);
        checkIy("iyiyiy@example.pl", syntalk::PolishIyReading::ringing, 68340, 0xc64ef3e0);
        checkIy("iyiyiy@example.pl", syntalk::PolishIyReading::letters, 68340, 0xc64ef3e0);
        checkIy("IYIYIYIY@example.pl", syntalk::PolishIyReading::ringing, 108877, 0xb6073d06);
        checkIy("IYIYIYIY@example.pl", syntalk::PolishIyReading::letters, 108877, 0xb6073d06);
        checkIy("example.pl/iyiy", syntalk::PolishIyReading::ringing, 61948, 0x865ee575);
        checkIy("example.pl/iyiy", syntalk::PolishIyReading::letters, 61948, 0x865ee575);
        const auto renderNvdaIy = [&](std::string_view text, syntalk::PolishIyReading reading, bool markedOnly) {
            syntalk::PolishSpeechOptions options;
            options.legacyAudioQueue = false;
            options.symbolsProcessed = true;
            options.iyReading = reading;
            options.markedIyOnly = markedOnly;
            std::vector<std::int16_t> pcm;
            const auto completed = syntalk::streamPolishPhrase(std::span(&voice, 1), text, 160, &dictionary,
                [&](auto samples) {
                    pcm.insert(pcm.end(), samples.begin(), samples.end());
                    return true;
                }, options);
            require(completed, "Marked NVDA repetition was interrupted");
            return pcm;
        };
        const auto nvdaAddress = renderNvdaIy("iyiyiy example pl", syntalk::PolishIyReading::legacy, false);
        for (const auto reading : {syntalk::PolishIyReading::ringing, syntalk::PolishIyReading::letters}) {
            require(renderNvdaIy("iyiyiy example pl", reading, true) == nvdaAddress,
                "A normalized NVDA address used the standalone repetition setting");
            require(renderNvdaIy("\x17iyiyiyiyiyiyiyiyiy", reading, true) ==
                renderNvdaIy("iyiyiyiyiyiyiyiyiy", reading, false),
                "The marker changed standalone NVDA repetition audio");
        }
        checkDictionaryPhrase("jaws JAWS Jaws", 28755, 0xc35957e8);
        checkDictionaryPhrase("http://a.pl/12", 87215, 0x93979dfc);
        checkDictionaryPhrase("https://example.i.pl", 124686, 0xab20a98f);
        checkDictionaryPhrase("Czytaj jaaaaa potem", 62188, 0xb7749036);
        checkDictionaryPhrase("jaaaaa!", 60049, 0x4c09561a);
        checkDictionaryPhrase("j????. Ola", 70180, 0xea195586);
        checkDictionaryPhrase("np.?", 44750, 0x6ff206eb);
        checkDictionaryPhrase("cdn. ul. pkt.", 62156, 0xe7d59ba2);
        checkDictionaryPhrase("|a|a|a|a", 65883, 0x22b02d8b);
        checkDictionaryPhrase("a\xa0" "a\xa0" "a\xa0" "a\xa0" "koniec.", 65715, 0x8d600b2d);
        checkDictionaryPhrase("2\xa0" "2\xa0" "2\xa0" "2\xa0", 57035, 0x8e4ba083);
        checkDictionaryPhrase("2\v3.", 19736, 0x0bce207f);
        checkDictionaryPhrase("12\x1f" "34.", 50724, 0x3861d5fc);
        checkDictionaryPhrase("12\x01" "34.", 50724, 0x3861d5fc);
        checkDictionaryPhrase("Ala\x0eOla.", 15806, 0x1bb34e2e);
        checkDictionaryPhrase("Ala\x7fOla.", 15806, 0x1bb34e2e);
        checkDictionaryPhrase("Ala\x82Ola.", 15806, 0x1bb34e2e);
        checkDictionaryPhrase("12\xe9 Ola.", 28044, 0x2eb3ce19);
        checkDictionaryPhrase("\xff\nOla.", 11738, 0x7d9de5d0);
        checkDictionaryPhrase("\x1bW szkole.", 14616, 0x8cbd2e71);
        checkDictionaryPhrase("Ala\x01\x01\x01\x01Ola.", 45078, 0x2fffda4d);
        checkDictionaryPhrase("po\xad" "kolacji.", 21198, 0x1b43d8fe);
        checkDictionaryPhrase("10_000 km", 88143, 0xd1d31170);
        checkDictionaryPhrase("Od A1 do B22.", 61197, 0x33b3eb78);
        checkDictionaryPhrase("po i1.", 21882, 0x0d5de409);
        checkDictionaryPhrase("po e1.", 22153, 0x9cee4bcf);
        checkDictionaryPhrase("5.11111111 i dalej.", 77784, 0xfe7dc892);
        checkDictionaryPhrase("-5.111111112", 84405, 0xdc5e7ab5);
        checkDictionaryPhrase("5.1111111", 111002, 0x2ef53196);
        checkDictionaryPhrase("\x8c" "w. Jan i \x9c" "w. Anna.", 56404, 0x1e8dd7d1);
        checkDictionaryPhrase("Ulica \x9c" "w. Jana 5.", 48433, 0x785761c6);
        checkDictionaryPhrase("s\xe6. Jan", 39267, 0x051420ba);
        checkDictionaryPhrase("\xb3" "r. Jan", 22646, 0xe492b395);
        checkDictionaryPhrase("\xe6. Jan", 24192, 0x967f1421);
        checkDictionaryPhrase("OK i VIP.", 40397, 0x8f35a25d);
        checkDictionaryPhrase("Ala (ma kota).", 89516, 0x51cba12c);
        checkDictionaryPhrase("PowerPoint", 20373, 0xbd31c050);
        checkDictionaryPhrase("nie-ma", 27067, 0x8b81fbeb);
        checkDictionaryPhrase("nie - ma", 25844, 0x554599ca);
        checkDictionaryPhrase("nie`ma", 29117, 0xe5ec6441);
        checkDictionaryPhrase("nie ; ma", 25376, 0x1ab0653c);
        checkDictionaryPhrase("a/a/a", 32758, 0xfe384549);
        checkDictionaryPhrase("bez-sensu", 34408, 0xe116420a);
        checkDictionaryPhrase("(1.) Kot", 75186, 0x1b5a34b8);
        checkDictionaryPhrase("1., 2., 3.", 41016, 0xd445ee04);
        checkDictionaryPhrase("Ala [np. 5.] ma kota.", 151507, 0xb02e8349);
        checkDictionaryPhrase("1,2.) Kat", 94762, 0xa8bac9d2);
        checkDictionaryPhrase("1.2.) Kat", 106759, 0x699317ae);
        checkDictionaryPhrase("99.1.1.1A.", 113491, 0x33da823f);
        checkDictionaryPhrase("99.1.1.1:8080a", 113491, 0x33da823f);
        checkDictionaryPhrase("99.1.1.1.x", 129459, 0x36952118);
        checkDictionaryPhrase("99.1.1.1A.pl", 135242, 0xcee15e49);
        checkDictionaryPhrase("http://99.1.1.1a", 168651, 0x63d97d06);
        checkDictionaryPhrase("192.0.2.1a@example.pl", 165303, 0x202ef8d6);
        checkDictionaryPhrase("1a2@example.pl", 82228, 0xa4bb01cc);
        checkDictionaryPhrase("example.pl/test", 65436, 0xc11ed214);
        checkDictionaryPhrase("example.pl:42/test", 65436, 0xc11ed214);
        checkDictionaryPhrase("mailto:user@example.pl/test", 119298, 0xa64727ab);
        checkDictionaryPhrase("news:foo@bar.pl Ola.", 91304, 0x54b74ae0);
        checkDictionaryPhrase("news:abc@wp.pl Ola.", 96623, 0xa1206f48);
        checkDictionaryPhrase("https://example.pl/test", 108306, 0xbb5148b9);
        checkDictionaryPhrase("example.pl_abc", 79221, 0xeb98ed66);
        checkDictionaryPhrase("example.com..ala", 61419, 0xef5efc84);
        checkDictionaryPhrase("example.12.pl", 79058, 0x0038a0f4);
        checkDictionaryPhrase("example.com.zz1", 81193, 0x4d746249);
        checkDictionaryPhrase("x@example.pl", 66326, 0xaf1a8b9c);
        checkDictionaryPhrase("aa.pl", 32587, 0x0d222cd9);
        checkDictionaryPhrase("AB.wp.pl", 62185, 0x39d89a4f);
        checkDictionaryPhrase("aI.wp.pl", 57996, 0xf9940eff);
        checkDictionaryPhrase("WWW.wp.pl", 60476, 0xaeda107f);
        {
            syntalk::PolishSpeechOptions options;
            options.fluentSpeech = false;
            const auto samples = syntalk::synthesizePolishPhrase(std::span(&voice, 1), "Zi.pl", 160, &dictionary, options);
            require(samples.size() == 45135 && appendPcmHash(2166136261u, samples) == 0x432f075f,
                "The second vowel in a domain label should retain its accent with fluent speech disabled");
        }
        checkDictionaryPhrase("Jest ae@wp.pl", 69303, 0xc8b98045);
        checkDictionaryPhrase("Jest ea.pl", 46243, 0xfa9ab327);
        checkDictionaryPhrase("Jest ui.pl", 42569, 0x0b0571f7);
        checkDictionaryPhrase("Jest a.pl", 39811, 0xd09f7860);
        checkDictionaryPhrase("Jest a.b.pl", 59560, 0x1c02b82b);
        checkDictionaryPhrase("io.pl", 32585, 0xfd125516);
        checkDictionaryPhrase("wy.pl", 45430, 0xfcaf7244);
        checkDictionaryPhrase("Jest a+2@wp.pl", 81646, 0xffcc5b50);
        checkDictionaryPhrase("2,000000002", 9670, 0x636800d0);
        checkDictionaryPhrase("2,000000012", 26499, 0xa6cc5bab);
        checkDictionaryPhrase("2,101", 53487, 0x7159d6e8);
        checkDictionaryPhrase("0,1001", 73971, 0x269372bb);
        checkDictionaryPhrase("2,0123456", 114697, 0xb2a6830d);
        checkDictionaryPhrase("przyk@example.pl", 95330, 0x5a03b22f);
        checkDictionaryPhrase("a-@example.pl", 71012, 0x98ae22c5);
        checkDictionaryPhrase("https://ui.pl", 94529, 0xa7273198);
        checkDictionaryPhrase("https://ou2.pl", 103481, 0xf0d1b1f6);
        checkDictionaryPhrase("https://example.com.aO2", 132679, 0x84a01765);
        checkDictionaryPhrase("https://example.pl-abc", 111431, 0x5558cd44);
        checkDictionaryPhrase("example.pl\xe9", 46360, 0x46e9944d);
        checkDictionaryPhrase("http://abc/path.html", 69094, 0x299c8b2d);
        checkDictionaryPhrase("http://abc/test", 97468, 0x7ccfab0e);
        checkDictionaryPhrase("1.2. Kat", 72069, 0x4b08a411);
        checkDictionaryPhrase("1.2.", 35770, 0x1880bd34);
        checkDictionaryPhrase("31.2. Kat", 61488, 0xdf4a964b);
        const auto unspokenSeparators = syntalk::synthesizePolishPhrase(std::span(&voice, 1), "a/a/a");
        require(unspokenSeparators.size() == 14094 &&
            appendPcmHash(2166136261u, unspokenSeparators) == 0x34af5ec1,
            "Unspoken slashes must still close the preceding accent group");
        checkDictionaryPhrase("\\Alf=(o-p003-k-ee-jj)\\", 8302, 0x69a2ee65);
        checkDictionaryPhrase("\\Alf=(a l a)\\ Ala", 13764, 0xad46e2af);
        checkDictionaryPhrase("\\Alf=(p100)\\ Ola.", 19898, 0x979488d0);
        checkDictionaryPhrase("\\Alf=(p100 a)\\ Ola.", 21124, 0x8b09551a);
        checkDictionaryPhrase("\\Alf=()\\ Ala", 11798, 0x874d9395);
        checkDictionaryPhrase("\\Alf=(a-,e)\\ Ala", 14249, 0xd176d6ea);
        checkDictionaryPhrase("\\Alf=(a ) b)\\ Ola.", 18404, 0x403d94d4);
        checkDictionaryPhrase("\\Alf=(a \\ b)\\ Ola.", 143069, 0xe2d6528f);
        checkDictionaryPhrase("\\Alf=(a \\Pau=0\\ a)\\ Ala. Ola.", 146679, 0x0fe2b314);
        checkDictionaryPhrase("Ala.\tOla.", 25700, 0x356f69f5);
        checkDictionaryPhrase("Ala.\r\nOla.", 25700, 0x356f69f5);
        checkDictionaryPhrase("Ala.\t\xa0" "W szkole.", 45044, 0x1d72b271);
        checkDictionaryPhrase("Ala.\vW szkole.", 32978, 0x1778ac08);
        checkDictionaryPhrase("Ala\fW szkole.", 34020, 0x7c9e6871);
        checkDictionaryPhrase("12\fW szkole.", 46258, 0x980d9be6);
        {
            const auto render = [&](std::string_view text) {
                return syntalk::synthesizePolishPhrase(std::span(&voice, 1), text, 160, &dictionary);
            };
            require(render("\\Pau=0\\ Ala. Ola.") == render("Ola.") && render("\\Pau=0\\ Ala Ola.").empty(),
                "A zero pause at the start must discard the first historical plan");
            require(render("Ala.\fOla.") == render("Ala.\nOla.") && render("Ala.\fOla.").size() == 25700,
                "A form feed in a separator run must preserve the preceding sentence pause");
            require(render("Ala\r\n") == render("Ala") && render("Ala\r\n\r\n").size() == 11738 &&
                render("Ala \n").size() == 11738 && render("123\n").size() == 41752,
                "A final line feed flushes a pending word before the end of input");
            require(render("\xa0\nOla.") == render("Ola.") && render("\\Vol=60\\\nOla.") == render("\\Vol=60\\Ola."),
                "Layout and controls alone must not trigger a line pause");
            const auto countedPeriod = render("....\vOla.");
            require(countedPeriod.size() == 50238 && appendPcmHash(2166136261u, countedPeriod) == 0xf6ff84b2,
                "A counted period run must close the prosody group at the plan boundary");
            require(render("\\Pau=0\\ .... Ola.") == render("Ola."),
                "A counted period run must close a plan dropped by an empty pause");
            require(render("\\Pau=0\\ !?!?!?!? Ola.") == render("Ola."),
                "A counted question and exclamation sequence must also close a discarded plan");
            const auto joined = render("Ala \\Pau=0\\ Ola\rOla.");
            require(joined.size() == 20382 && appendPcmHash(2166136261u, joined) == 0xf59e9665,
                "An isolated CR must preserve word spelling and the historical queue");
        }
        for (const bool queued : {false, true}) {
            for (const bool separators : {false, true}) {
                for (const bool symbols : {false, true}) {
                    syntalk::PolishSpeechOptions options;
                    options.legacyAudioQueue = queued;
                    options.readSeparators = separators;
                    options.symbolsProcessed = symbols;
                    const auto checkCuts = [&](std::string_view text, std::size_t first, std::size_t last) {
                        const auto render = [&](std::size_t cut) {
                            syntalk::PolishSpeechState state;
                            syntalk::LegacyQueueState queue;
                            std::vector<std::int16_t> pcm;
                            const auto send = [&](std::string_view fragment, std::size_t length) {
                                require(syntalk::streamPolishPhrase(std::span(&voice, 1), fragment, 160, &dictionary,
                                    [&](auto samples) {
                                        pcm.insert(pcm.end(), samples.begin(), samples.end());
                                        return true;
                                    }, options, {}, nullptr, {}, {}, {}, {}, &state, length, nullptr, nullptr,
                                    {}, 1.0f, queued ? &queue : nullptr), "Could not render a line break");
                            };
                            send(text, cut);
                            if (cut < text.size()) send(text.substr(cut), text.size() - cut);
                            return pcm;
                        };
                        const auto expected = render(text.size());
                        for (auto cut = first; cut <= last; ++cut)
                            require(render(cut) == expected, "A line break changed PCM across a fragment boundary");
                    };
                    for (const std::string_view prefix : {"Ala", "Ala.", "Ala?", "Ala \\Vol=80\\", "\\Pau=0\\ Ala"}) {
                        for (const std::string_view gap : {"\r\n", "\n\n", "\r\n\r\n", " \r\n ", "\r\n\n \r\n"}) {
                            const auto text = std::string(prefix) + std::string(gap) + "Ola.";
                            checkCuts(text, prefix.size(), prefix.size() + gap.size());
                        }
                    }
                    if (queued) {
                        checkCuts("Ala\nAla\n", 3, 4);
                        checkCuts("Ala\r\n", 3, 4);
                        checkCuts("Ala\n\n\n\nOla.", 3, 7);
                        checkCuts("Ala\r\n\r\n\r\n\r\nOla.", 3, 11);
                        checkCuts("Ala    Ola.", 3, 7);
                        checkCuts("Ala.\xa0\nOla.", 4, 6);
                    }
                }
            }
        }
        checkDictionaryPhrase("\\Pit=1234\\ Ala", 122686, 0x25e832e8);
        checkDictionaryPhrase("\\Pnm=1234\\ Ala", 144023, 0x8f176304);
        checkDictionaryPhrase("Ala \\pau=150\\ ma kota", 25999, 0x3eed7169);
        checkDictionaryPhrase("Ala\\PAU=123\\ma kota", 25404, 0xe668b5a1);
        checkDictionaryPhrase("Ala \\pau=-100\\ ma kota", 22792, 0xf486f181);
        checkDictionaryPhrase("Ala \\pau=10\\\\pau=20\\ ma kota", 23353, 0x5e6f4d99);
        checkDictionaryPhrase("Ala \\pau=0\\ Ola", 14270, 0xca62fe2e);
        checkDictionaryPhrase("Ala i \\pau=150\\ kot", 22489, 0x99fd1dbb);
        checkDictionaryPhrase("\\pau=25000\\ Ala", 558588, 0x15fc0964);
        checkDictionaryPhrase("Ala \\pau=25000\\ ma kota. Zebra ma paski.", 614186, 0x3aba4bad);
        checkDictionaryPhrase("\\pau=48000\\ Ala", 1065738, 0x7d8fb374);
        checkDictionaryPhrase("\\pau=99999\\ Ala", 1330338, 0x39eb58b4);
        checkDictionaryPhrase("\\pau=-9999\\ Ala", 17337, 0x5fd4d83c);
        checkDictionaryPhrase("\\pau=200\\ ", 4410, 0x72e677d5);
        checkDictionaryPhrase("\\pau=0\\ Ala", 0, 0x811c9dc5);
        syntalk::PolishSpeechOptions direct;
        direct.legacyAudioQueue = false;
        require(syntalk::synthesizePolishPhrase(std::span(&voice, 1), "\\pau=0\\ Ala", 160, &dictionary, direct) ==
            syntalk::synthesizePolishPhrase(std::span(&voice, 1), "Ala", 160, &dictionary),
            "Direct synthesis must retain speech after a zero pause when explicitly requested");
        std::size_t announcedPause = 0;
        std::size_t receivedPause = 0;
        const auto longPauseCompleted = syntalk::streamPolishPhrase(std::span(&voice, 1), "\\pau=60000\\ Ala",
            160, &dictionary, [&](auto samples) {
                receivedPause += samples.size();
                require(std::ranges::all_of(samples, [](auto sample) { return sample == 0; }),
                    "Audio arrived before the end of the long pause");
                return false;
            }, {}, {}, nullptr, {}, {}, {}, [&](auto id, auto count, bool) {
                require(id == 110 && !announcedPause, "The long pause must announce one explicit pause event");
                announcedPause = count;
                return true;
            });
        require(!longPauseCompleted && announcedPause == 1323000 && receivedPause > 0 &&
            receivedPause < announcedPause, "The long pause must be cancellable before its full duration is delivered");
        checkDictionaryPhrase("Ala \\vol=1\\ ma kota", 22692, 0xbf59128d);
        checkDictionaryPhrase("Ala \\vol=20000\\ ma kota", 22692, 0xc9cc3839);
        checkDictionaryPhrase("Ala \\vol=32768\\ ma kota", 22692, 0xec18cb3e);
        checkDictionaryPhrase("Ala \\vol=65536\\ ma kota", 22692, 0xbf59128d);
        checkDictionaryPhrase("Ala i \\rst\\ kot", 17686, 0x66e957d6);
        checkDictionaryPhrase("Ala i \\rst\\", 11870, 0x2fbb40e3);
        checkDictionaryPhrase("\\RmW=1\\Ala ma kota, a Ola ma psa.", 62554, 0xff310b3f);
        checkDictionaryPhrase("Ala ma \\RmW=1\\kota. \\RmW=0\\Ola ma psa.", 59774, 0xedd7e4d6);
        checkDictionaryPhrase("\\RmW=1\\Ala ma \\Rst\\ kota", 22692, 0x59bdcf61);
        checkDictionaryPhrase("\\RmS=1\\ Ala ma \\RmS=0\\ kota", 79397, 0xc182f9c2);
        checkDictionaryPhrase("\\RmS=1\\\xb9\xe6\xea\xb3\xf1\xf3\x9c\x9f\xbf", 53346, 0x1225851b);
        checkDictionaryPhrase("\\RmS=1\\Ala # & / ma", 118217, 0xed8c4a07);
        checkDictionaryPhrase("\\RmS=1\\uuuuuu iyiyiyiy", 112314, 0xa46e6b19);
        checkDictionaryPhrase("\\RmS=1\\Ala\x84\x99\xa9\xae\xb1\xb5ma", 25507, 0xcdb1d242);
        checkDictionaryPhrase("\\RmS=1\\\x89\x93" "a", 3674, 0x77b50bd1);
        checkDictionaryPhrase("\xb1\xb1\xb1\xb1", 29272, 0xa071ea62);
        checkDictionaryPhrase("****", 46786, 0xaa99ce25);
        checkDictionaryPhrase("((((", 49646, 0xf93c3adb);
        checkDictionaryPhrase("]]]]", 72040, 0x79989835);
        checkDictionaryPhrase("\\RmS=1\\Ala\xa0ma\xa0kota", 48134, 0x8813ef5a);
        checkDictionaryPhrase("po\xa0kolacji.", 21198, 0x1b43d8fe);
        checkDictionaryPhrase("Ala \\Com=\"ABC\"\\ ma kota", 22692, 0x59bdcf61);
        checkDictionaryPhrase("Ala \\Pnm=99\\ ma kota", 22692, 0x59bdcf61);
        checkDictionaryPhrase("Ala i \\Drv=5\\ Ola", 18566, 0xfd442757);
        checkDictionaryPhrase("\\Drv=10\\ Ala", 100054, 0xb4e4928c);
        checkDictionaryPhrase("\\Pro=\\Ala ma kota, a Ola ma psa.", 51606, 0x042059ac);
        checkDictionaryPhrase("Ala \\Pro=0\\ id\xea przez k\xb9t, w\xea" "dk\xea i \xb3\xb9k\xea", 69658, 0x5c416405);
        checkDictionaryPhrase("i\\Pro=1\\ id\xea", 12274, 0xa94ffb9e);
        checkDictionaryPhrase("k\xb9t \\Pro=0\\ id\xea \\Rst\\ id\xea", 27804, 0x66a3c61e);
        checkDictionaryPhrase("Ala W ma", 27830, 0x2c01657a);
        checkDictionaryPhrase("Ala Z ma", 29536, 0x9b8d0a8a);
        checkDictionaryPhrase("ABC W ma", 34258, 0x9f87fc23);
        checkDictionaryPhrase("ABC? W ma", 73530, 0x6f820d8f);
        checkDictionaryPhrase("ABC1 W ma", 59210, 0xea6e2eef);
        checkDictionaryPhrase("W- Zala", 39652, 0x63dd5708);
        checkDictionaryPhrase("Ala. W ma", 26382, 0xd0c4aa51);
        checkDictionaryPhrase(" W szkole.", 26682, 0x9036d82c);
        checkDictionaryPhrase("1... W szkole.", 38120, 0x0da1462a);
        checkDictionaryPhrase("1 234... W szkole.", 85761, 0x72ebf408);
        checkDictionaryPhrase("W. 1 W szkole.", 40140, 0x49767faf);
        checkDictionaryPhrase("ABC. 1 W szkole.", 64358, 0x0d99b8e5);
        checkDictionaryPhrase("Ala. 1 W szkole.", 57524, 0xa8178a4e);
        checkDictionaryPhrase("Jest a@wp.pl", 63274, 0x06fa7242);
        checkDictionaryPhrase("Ala,a@wp.pl", 68604, 0xd4698fcd);
        checkDictionaryPhrase(",.,a@wp.pl", 77096, 0xeb7bc073);
        checkDictionaryPhrase("?a@wp.pl", 81218, 0xb01349d1);
        checkDictionaryPhrase("-a@wp.pl Ola.", 73916, 0x03b8dec6);
        checkDictionaryPhrase("_abc@wp.pl.", 69984, 0x45a84ff7);
        checkDictionaryPhrase("=a@wp.pl Ola.", 78320, 0x0cb99ad8);
        checkDictionaryPhrase("%a@wp.pl Ola.", 78293, 0x960fd2c3);
        checkDictionaryPhrase("abc@wp.pl@wp.pl", 111022, 0x409de5e9);
        checkDictionaryPhrase("Waaaaaa Ola.", 43086, 0xa141668e);
        checkDictionaryPhrase("Jest e@wp.pl", 66944, 0xcc115e83);
        checkDictionaryPhrase("b.a@example.com", 74955, 0xdc71bea3);
        checkDictionaryPhrase("Ala. \\Pit=160\\ W szkole.", 45044, 0x1d72b271);
        checkDictionaryPhrase("Ala. \\Pit=160\\W szkole.", 32978, 0x1778ac08);
        checkDictionaryPhrase("Ala\n\\Pit=160\\ W szkole.", 38420, 0x84cc4671);
        checkDictionaryPhrase("w W z Z", 21540, 0x3fde2a0a);
        checkDictionaryPhrase("XYZ", 35395, 0xe3788da8);
        checkDictionaryPhrase("USB", 26229, 0x07bb68f1);
        checkDictionaryPhrase("zB", 21925, 0xa0061976);
        checkDictionaryPhrase("ABi W ma", 45569, 0xb39c6ecb);
        checkDictionaryPhrase("AiB", 25077, 0x2ec5a605);
        checkDictionaryPhrase("ABCh", 32338, 0xf73a4b7d);
        checkDictionaryPhrase("ABD\xbf", 32868, 0xd3925f1a);
        checkDictionaryPhrase("ABio", 8414, 0x685bfb45);
        checkDictionaryPhrase("iAB", 5348, 0xc539801d);
        const std::string longWord = "pseudoprzeciwwskazaniowozaleznypseudoprzeciwwskazaniowozaleznypse";
        checkDictionaryPhrase(longWord, 123834, 0xc73eeca4);
        checkDictionaryPhrase(longWord + "u", 128636, 0x161f978c);
        checkDictionaryPhrase("a " + longWord + "u i dalej.", 140681, 0xf1103a95);
        checkDictionaryPhrase("Ala \\pit=200\\ ma \\rst\\ kota", 21492, 0xb34d775b);
        checkDictionaryPhrase("Ala i \\pit=200\\ kot", 16224, 0x436c1a20);
        checkDictionaryPhrase("Ala \\spd=41\\ ma kota", 37685, 0x0f6276fd);
        checkDictionaryPhrase("Ala \\nonsense=42\\ ma kota", 116482, 0x985d2934);
        checkDictionaryPhrase("Ala \\mrk=42\\ ma kota", 22692, 0x59bdcf61);
        const auto highVoice = syntalk::prepareSalsVoice(syntalk::parseSalsVoice(load(directory / "pln_11.als")));
        const std::array voices{voice, highVoice};
        const auto speedChange = syntalk::synthesizePolishPhrase(voices, "Ala. \\Spd=121\\ W szkole.", 160, &dictionary);
        require(speedChange.size() == 32983 && appendPcmHash(2166136261u, speedChange) == 0xd2c7f2bc,
            "The speed tag must switch banks and preserve the abbreviation context");
        for (const auto id : std::array<std::uint16_t, 6>{71, 72, 73, 74, 75, 76}) {
            const std::array consonant{syntalk::SalsTimedUnit{id, 0}};
            const auto plan = syntalk::planSalsWord(voices, consonant, 160);
            require(plan.size() == 1 && !plan.front().voiced, "Expected one unvoiced recording");
            const auto neutral = syntalk::renderSalsPlan(voices, plan);
            for (const float factor : {0.5f, 1.0f, 2.5f}) {
                auto rendered = neutral;
                syntalk::shiftUnvoicedPitch(voices, plan.front(), 160, factor, rendered);
                require(rendered.front() == neutral.front() && rendered.back() == neutral.back() &&
                    (rendered == neutral) == (factor == 1.0f), "Independent pitch must preserve unvoiced unit edges");
            }
        }
        auto alternateRateVoices = voices;
        alternateRateVoices[0].sourceSampleRate = 16000;
        for (const auto pitch : std::array<std::uint16_t, 4>{160, 240, 241, 400}) {
            const auto timePause = syntalk::synthesizePolishPhrase(alternateRateVoices, "\\Pau=150\\", pitch);
            const auto samplePause = syntalk::synthesizePolishPhrase(alternateRateVoices, "\\Pau=-6615\\", pitch);
            require(timePause.size() == 2400 && samplePause.size() == 6615,
                "Historical explicit pauses must keep their units across the bank threshold");
        }
        const auto checkHistoricalPause = [&](std::uint16_t pitch, std::string_view text, std::size_t length) {
            const auto samples = syntalk::synthesizePolishPhrase(voices, text, pitch);
            require(samples.size() == length && std::ranges::all_of(samples, [](auto sample) { return sample == 0; }),
                "Historical pause at pitch " + std::to_string(pitch) + " differs from SynTalk 1.6");
        };
        checkHistoricalPause(128, "\\Alf=(p003 p010 p050 p100)\\", 22016);
        checkHistoricalPause(256, "\\Alf=(p003 p010 p050 p100)\\", 5486);
        checkHistoricalPause(240, "\\Alf=(p003 p010 p050 p100)\\", 11743);
        checkHistoricalPause(241, "\\Alf=(p003 p010 p050 p100)\\", 5830);
        {
            auto adjusted = voices;
            adjusted[0].pauseMs = {20, 60, 190, 490};
            const auto checkAdjusted = [&](std::string_view text, std::uint16_t pitch, std::size_t length,
                std::uint32_t hash) {
                const auto pcm = syntalk::synthesizePolishPhrase(adjusted, text, pitch, &dictionary);
                require(pcm.size() == length && appendPcmHash(2166136261u, pcm) == hash,
                    "Adjusted pause units differ from SynTalk 1.6");
            };
            checkAdjusted("Ala ma kota. Ola ma psa.", 160, 54942, 0x644725d6);
            checkAdjusted("Ala ma kota. Ola ma psa.", 240, 36629, 0x7b954d1c);
            checkAdjusted("Ala ma kota. Ola ma psa.", 241, 32964, 0xf3a07080);
            checkAdjusted("Ala ma kota. Ola ma psa.", 400, 19859, 0xf363dbba);
            checkAdjusted("Ala. \\Pit=241\\ Ola. \\Pit=160\\ Ala.", 160, 34004, 0x0680b555);
            checkAdjusted("Ala \\Pau=150\\ Ola.", 160, 17577, 0x0ca41e46);
            checkAdjusted("W szkole. 12,5.", 160, 88159, 0xf275a34d);
            checkAdjusted("\\Alf=(p003 p010 p050 p100)\\", 160, 16720, 0x8cb0e645);
            checkAdjusted("\\Alf=(p003 p010 p050 p100)\\", 240, 11146, 0xf1a55055);
        }
        {
            const auto banks = std::span(&voice, 1);
            for (const std::string_view text : {"forum.example.pl:8080/1.2.3", "Ala. Ola ma kota. Adam.",
                    "\\Pau=0\\ Ala !?!?!?!? Ola.", "Ala \\Mrk=4\\ma kota.", "W domu. 1 234,56 z.",
                    "Ala. 0,12345678901234567890 Ola.", "Ala \\Com=\"Ala. Ola ma kota.\"\\ Ola.",
                    "\\Ctx=\"Ala. Ola ma kota. W domu.\"\\ Ola.", "\\Eng=Jan. Ola ma kota\\ Ola.",
                    "\\Alf=(a p050 . a a a a p050)\\ Ola.", "Ala. \\Alf=(a a. Ola ma kota)\\ Ola.",
                    "\\Alf=(a a. Ola ma kota\\ Ola.", "Ala W. 1.2.3.4. Ola.", "Ala Z. 1234567890. Ola.",
                    "\\RmW=1\\! Ala. Ala ma kota.", "Ala. \\Pro=0\\?!!!!  a@wp.pl",
                    "\\Pau=0\\ Ala. a.b@example.com", "\\Mrk=4\\ Ala. ...a.b@example.com Ola.",
                    "Ala. \\RmW=1\\\nAla. Ala ma kota."}) {
                syntalk::PolishSpeechStream stream(banks, &dictionary);
                std::vector<std::int16_t> streamed;
                std::vector<std::uint32_t> ids;
                const auto receive = [&](auto samples) {
                    streamed.insert(streamed.end(), samples.begin(), samples.end());
                    return true;
                };
                const auto record = [&](auto id) {
                    ids.push_back(id);
                    return true;
                };
                for (std::size_t i = 0; i < text.size(); ++i) {
                    require(stream.feed(text.substr(i, 1), false, receive, record), "Could not feed speech");
                }
                if (text.starts_with("Ala. Ola")) require(!streamed.empty(), "A complete sentence was held until the end");
                require(stream.feed({}, true, receive, record) && !stream.feed("Ola", true, receive),
                    "An ended stream must reject new text");
                require(streamed == syntalk::synthesizePolishPhrase(banks, text, 160, &dictionary),
                    "Streaming without lookahead changed PCM");
                if (text.find("Mrk=") != text.npos)
                    require(ids == decltype(ids){4}, "Streaming must preserve the bookmark once");
            }
            // A limited lookahead can end inside a token even when the host
            // supplies the same bytes again in the following fragment.
            const auto checkSplit = [&](std::string_view token, std::size_t count, std::size_t lookahead,
                    std::size_t step, bool literalDigits = false, std::string_view prefix = "Ala. ",
                    std::string_view suffix = {}, syntalk::PolishSpeechOptions options = {},
                    const syntalk::PolishDictionary* custom = nullptr) {
                std::string text(prefix);
                while (text.size() < prefix.size() + count) text += token;
                text.resize(prefix.size() + count);
                text += suffix;
                text += " Ola.";
                const auto render = [&](std::size_t stride) {
                    if (literalDigits) {
                        options.separateDigits = true;
                        options.legacyDigitConversion = false;
                    }
                    if (token == "iy" || token == "yi") options.iyReading = syntalk::PolishIyReading::ringing;
                    syntalk::PolishSpeechState speech;
                    syntalk::LegacyQueueState queue;
                    std::vector<std::int16_t> pcm;
                    std::vector<std::pair<std::uint32_t, std::size_t>> events;
                    for (std::size_t start = 0; start < text.size(); start += stride) {
                        const auto length = std::min(stride, text.size() - start);
                        const auto input = std::string_view(text).substr(start, length + lookahead);
                        options.continuesUtterance = start + input.size() < text.size();
                        require(syntalk::streamPolishPhrase(banks, input, 119, custom ? custom : &dictionary, [&](auto samples) {
                            pcm.insert(pcm.end(), samples.begin(), samples.end());
                            return true;
                        }, options, {}, nullptr, {}, {}, {}, {}, &speech, length, nullptr, nullptr, {}, 1.0f,
                            &queue, {}, [&](std::uint32_t code) {
                                events.emplace_back(code, pcm.size());
                                return true;
                            }), "Bounded rendering failed");
                    }
                    return std::pair{std::move(pcm), std::move(events)};
                };
                require(render(step) == render(text.size()), "A split token changed PCM or destination markers");
            };
            // The bookmark and the spaces occupy all but the last parser step.
            // Pau=0 must not discard the next plan if the cut is inside the tag.
            for (const std::size_t spaces : {2045, 2046, 2047}) {
                for (const std::size_t cut : {2058, 2059, 2064, 2065}) {
                    checkSplit(" ", spaces, 192, cut, false, "Ala. \\Mrk=4\\", "\\Pau=0\\ Ala.");
                }
            }
            const syntalk::PolishDictionary expansions("zlone\t!\nzlfour\t!!\nzlsixteen\tala. ola, kot\n"
                "zltwentynine\tala \t ma . ola wraz z kotem\n");
            checkSplit("zlone", 5, 512, 1, false, "W ", "?", {}, &expansions);
            checkSplit("zlone", 5, 4, 3, false, "W ", " .\t", {}, &expansions);
            for (const std::string_view key : {"zlfour", "zlsixteen", "zltwentynine"}) {
                for (const std::size_t preview : {0, 4}) {
                    for (const std::size_t stride : {1, 7}) {
                        checkSplit(key, key.size(), preview, stride, false, "W ", " \\RmW=1\\", {}, &expansions);
                    }
                }
            }
            for (const std::string_view token : {"u", "iy", "yi", "3", "2a", "01"}) {
                checkSplit(token, 278, 192, 91);
            }
            checkSplit("ab", 7, 4, 1);
            checkSplit("2a", 9, 5, 1);
            checkSplit("01", 10, 8, 1, true);
            checkSplit("03", 9, 6, 1);
            checkSplit("2a", 8, 8, 1, false, "Ala ");
            checkSplit("3", 9, 8, 1, false, "Ala ");
            checkSplit("u", 10, 8, 3, false, "Ala ");
            checkSplit("iy", 10, 8, 1, false, "Ala ");
            checkSplit("yi", 23, 16, 3, false, "Ala ");
            checkSplit("iy", 129, 16, 7, false, "Ola i ");
            checkSplit("yi", 400, 192, 177, false, "na ");
            checkSplit("iy", 301, 192, 7, false, "W szkole ");
            checkSplit("u", 800, 192, 91, false, "Ala ");
            checkSplit("2a", 1600, 512, 177, false, "W szkole ");
            checkSplit("3", 8001, 192, 4096, false, "Ala ");
            checkSplit("ab", 9, 4, 7, false, "Ala. ", "xyz");
            checkSplit("2a", 8, 4, 1, false, "Ala. ", "xyz");
            checkSplit("3", 5, 4, 1, false, "Ala. ", "xyz");
            checkSplit("01", 11, 4, 7, false, "Ala. ", "z");
            checkSplit("zx", 8, 4, 1, false, "W szkole ", "xyz");
            checkSplit("ab", 5, 4, 1, false, "na ", "xyz");
            checkSplit("u", 9, 4, 1, false, "W szkole ", "xyz");
            checkSplit("w ", 34, 512, 3, false, "W szkole ", " \\Mrk=4\\");
            checkSplit("w ", 34, 4, 3, false, "W szkole ", " \\Pau=0\\");
            checkSplit("b", 196, 192, 3, false, "Ala. ", " \\Rst\\\\RmW=1\\");
            checkSplit("Ala ", 36, 16, 3, false, "W szkole ", " \\RmW=1\\\\Rst\\");
            checkSplit("12:31 PM. i", 11, 512, 3, false, "Ala. \\Mrk=4\\\\Pit=82\\ ");
            checkSplit("example.com", 11, 512, 1, false, "Ala. \\Spd=42\\ ");
            checkSplit("\\Alf=(p100 p100 p100 p100)\\", 27, 512, 7, false, "\\Pit=160\\ ");
            {
                constexpr std::string_view text = "Ala. W szkole \\Wav=\"test.wav\"\\ Ola.";
                syntalk::PolishSpeechOptions options;
                options.absoluteSourceOffsets = true;
                syntalk::PolishSpeechState speech;
                syntalk::LegacyQueueState queue;
                std::vector<std::int16_t> bufferedSamples;
                std::size_t recordings = 0;
                for (std::size_t start = 0; start < text.size(); ++start) {
                    const auto input = text.substr(start, 5);
                    options.continuesUtterance = start + input.size() < text.size();
                    require(syntalk::streamPolishPhrase(banks, input, 160, &dictionary, [&](auto samples) {
                        bufferedSamples.insert(bufferedSamples.end(), samples.begin(), samples.end());
                        return true;
                    }, options, {}, nullptr, {}, [&](std::size_t offset, std::size_t length) {
                        require(text.substr(offset, length) == "test.wav" && bufferedSamples.size() == 18362,
                            "A buffered recording must precede its plan and keep its absolute position");
                        ++recordings;
                        return true;
                    }, {}, {}, &speech, 1, nullptr, nullptr, {}, 1.0f, &queue), "Buffered speech failed");
                    if (start == 15) require(bufferedSamples.size() == 18362, "The first closed plan must be available early");
                }
                require(recordings == 1 && bufferedSamples == syntalk::synthesizePolishPhrase(banks, text, 160, &dictionary),
                    "Preview bytes were lost or spoken twice");
            }
            const auto checkShortWindow = [&](std::string_view text, std::size_t step,
                    const syntalk::PolishSpeechOptions& options = {}) {
                checkSplit(text, text.size(), 4, step, false, "", {}, options);
            };
            checkShortWindow("Ala. a@wp.pl", 1);
            checkShortWindow("W https://www.gov.pl/temat", 3);
            checkShortWindow("Ala. 12:05 AM", 1);
            checkShortWindow("Ala. -2024.12.31", 1);
            checkShortWindow("Ala w 1234567", 7);
            checkShortWindow("Ala. W 12.04.2026", 1);
            checkShortWindow("i \\Mrk=4\\", 1);
            checkShortWindow("W \\Alf=(a p050 a)\\", 1);
            checkShortWindow("W \\Pau=0\\", 1);
            checkShortWindow("Ala \\Pau=100\\", 1);
            checkShortWindow("Ala \\Pau=0\\ w szkole.", 3);
            checkShortWindow("Ala \\Mrk=4\\ w szkole.", 3);
            checkShortWindow("na \\Pit=160\\ Z Warszawy.", 7);
            syntalk::PolishSpeechOptions formal;
            formal.fluentSpeech = false;
            formal.colloquialPronunciation = false;
            checkShortWindow("Ala W szkole", 7, formal);
            checkShortWindow("Ala ABC W szkole", 1, formal);
            checkShortWindow("W cm w szkole.", 1, formal);
            syntalk::PolishSpeechOptions marks;
            marks.readSeparators = marks.readPunctuation = true;
            checkShortWindow("Ala \\RmW=1\\", 1, marks);
            checkShortWindow("Ala \\Pau=100\\", 1, marks);
            checkShortWindow("W \\Rst\\\\RmW=1\\", 3, marks);
            checkShortWindow("Ala \\RmW=1\\\\Rst\\ w szkole.", 7, marks);
            auto spaced = marks;
            spaced.fluentSpeech = false;
            checkShortWindow("Ala \\Rst\\", 1, spaced);
            checkShortWindow("W \\Rst\\", 1, spaced);
            auto literal = formal;
            literal.separateDigits = true;
            literal.repetitions = syntalk::PolishRepetitionReading::ordinary;
            literal.convertAbbreviations = literal.convertAddresses = literal.convertEmoticons = false;
            literal.convertDates = literal.convertTimes = literal.useExternalDictionary = false;
            checkShortWindow("Ala. http://example.pl/a?b=1", 1, literal);
            checkShortWindow("Ala http://example.pl/a?b=1", 7, literal);
            checkShortWindow("Ala. user+tag@example.com", 2, literal);
            checkShortWindow("1.2.3.4:8080", 1, literal);
            checkShortWindow("Ala. ABC W szkole", 1, literal);
            checkShortWindow("Ala iyiyiyiyiyiyiyiy w szkole.", 1, literal);
            for (const std::string_view token : {"u", "2a", "3", "iy", "yi"}) {
                std::string text = "Ala ";
                while (text.size() < 804) text += token;
                text += " Ola.";
                syntalk::PolishSpeechOptions options;
                options.absoluteSourceOffsets = true;
                options.iyReading = syntalk::PolishIyReading::ringing;
                syntalk::LegacyQueueState queue;
                syntalk::PolishSpeechState speech;
                std::vector<std::pair<std::size_t, std::size_t>> ranges;
                for (std::size_t start = 0; start < text.size(); start += 91) {
                    const auto input = std::string_view(text).substr(start, 91 + 192);
                    const auto length = std::min<std::size_t>(91, input.size());
                    options.continuesUtterance = start + input.size() < text.size();
                    require(syntalk::streamPolishPhrase(banks, input, 160, &dictionary, [](auto) { return true; },
                        options, {}, nullptr, [&](std::size_t offset, std::size_t length) {
                            ranges.emplace_back(offset, length);
                            return true;
                        }, {}, {}, {}, &speech, length, nullptr, nullptr, {}, 1.0f, &queue), "Word event failed");
                }
                require(ranges.size() >= 3 && ranges.front() == decltype(ranges)::value_type{0, 3} &&
                    ranges.back() == decltype(ranges)::value_type{805, 3},
                    std::string("Lost a word beside a split token: ") + std::string(token) + " (" +
                    std::to_string(ranges.size()) + " ranges, last offset " +
                    std::to_string(ranges.empty() ? 0 : ranges.back().first) + ")");
                std::size_t next = 4;
                for (const auto& [offset, length] : std::span(ranges).subspan(1, ranges.size() - 2)) {
                    require(offset == next, "Split word ranges must be contiguous");
                    next += length;
                }
                require(next == 804, "Split word ranges must cover the entire token");
            }
            std::string longText;
            for (int i = 0; i < 600; ++i) longText += "Ala ";
            longText += "W szkole";
            syntalk::PolishSpeechStream longStream(banks, &dictionary);
            std::vector<std::int16_t> streamed;
            const auto receive = [&](auto samples) {
                streamed.insert(streamed.end(), samples.begin(), samples.end());
                return true;
            };
            require(longStream.feed(longText, false, receive) && !streamed.empty(),
                "The parser limit must release a complete plan without sentence punctuation");
            require(longStream.feed({}, true, receive) &&
                streamed == syntalk::synthesizePolishPhrase(banks, longText, 160, &dictionary),
                "A plan released at the iteration limit must preserve the complete waveform");
            syntalk::PolishSpeechStream cancelled(banks, &dictionary);
            const auto stop = [](auto) { return false; };
            require(!cancelled.feed("Ala. Ola ma kota.", false, stop) && !cancelled.feed("Ola", true, stop),
                "A cancelled stream must not emit further audio");
        }
        const auto checkHistoricalPitch = [&](std::string_view text, std::size_t duration, std::uint32_t hash) {
            const auto samples = syntalk::synthesizePolishPhrase(voices, text, 160, &dictionary);
            require(samples.size() == duration && appendPcmHash(2166136261u, samples) == hash,
                std::string("Historical pitch phrase differs from SynTalk 1.6: ") + std::string(text));
        };
        checkHistoricalPitch("\\RmS=1\\Ala ma kota", 76530, 0x9aae18a6);
        checkHistoricalPitch("\\Pit=240\\Ala \\RmS=1\\W szkole.", 73531, 0xc852b483);
        checkHistoricalPitch("\\Pit=241\\Ala. \\RmS=1\\W szkole.", 54502, 0xf19c26c1);
        checkHistoricalPitch("\\Pit=81\\Ala. \\RmS=1\\W szkole.", 173077, 0xe7b4e673);
        checkHistoricalPitch("\\Pit=400\\Ala. \\RmS=1\\W szkole.", 31670, 0x5745beb6);
        checkHistoricalPitch("\\Pit=240\\Ala \\RmS=1\\W. \\RmS=0\\Ala.", 46374, 0x02db1dbc);
        for (const auto pitch : std::array<std::uint16_t, 4>{80, 160, 241, 400}) {
            const auto reset = syntalk::synthesizePolishPhrase(voices, "\\Rst\\Ala ma kota.", pitch, &dictionary);
            require(reset.size() == 22692 && appendPcmHash(2166136261u, reset) == 0x59bdcf61,
                "The reset command must restore the original speed regardless of host pitch");
        }
        checkHistoricalPitch("\\RmS=1\\\xa5\xc6\xca\xa3\xd1\xd3\x8c\x8f\xaf", 47420, 0xac74c5de);
        checkHistoricalPitch("Ala \\pit=241\\ ma kota", 17396, 0xa202178a);
        checkHistoricalPitch("\\pit=241\\ Ala Ola", 9986, 0xd87522c3);
        checkHistoricalPitch("Ala \\pit=200\\ ma kota. Zebra ma paski.", 51736, 0x212c4a44);
        std::size_t sampleCount = 0;
        std::vector<std::pair<std::uint32_t, std::size_t>> bookmarks;
        const auto completed = syntalk::streamPolishPhrase(std::span(&voice, 1),
            "\\mrk=1\\Ala \\mrk=42\\ ma kota\\mrk=2\\", 160, &dictionary,
            [&](std::span<const std::int16_t> pcm) { sampleCount += pcm.size(); return true; }, {},
            [&](std::uint32_t id) { bookmarks.emplace_back(id, sampleCount); return true; });
        require(completed && bookmarks == decltype(bookmarks){{1, 0}, {42, 6932}},
            "The original queue must omit a final bookmark with no following audio");
        for (const auto& [tag, expected] : std::array<std::pair<std::string_view, std::uint32_t>, 6>{{
            {"\\Mrk=-1\\", 1048575}, {"\\Mrk=65535\\", 0xffffffffu}, {"\\Mrk=65536\\", 0},
            {"\\Mrk=234567\\", 4294939719u}, {"\\Mrk=1048576\\", 0}, {"\\Mrk=1048577\\", 2097153}
        }}) {
            sampleCount = 0;
            bookmarks.clear();
            require(syntalk::streamPolishPhrase(std::span(&voice, 1), "Ala " + std::string(tag) + " W szkole.",
                160, &dictionary, [&](auto pcm) { sampleCount += pcm.size(); return true; }, {},
                [&](auto id) { bookmarks.emplace_back(id, sampleCount); return true; }) &&
                bookmarks == decltype(bookmarks){{expected, 7338}} && sampleCount == 34020,
                "The bookmark value or position differs from SynTalk 1.6");
        }
        {
            std::string_view text = "Ala \\Mrk=4\\ma kota.";
            syntalk::LegacyQueueState queue;
            syntalk::PolishSpeechState speech;
            sampleCount = 0;
            bookmarks.clear();
            for (const auto length : {11u, 8u}) {
                require(syntalk::streamPolishPhrase(std::span(&voice, 1), text, 160, &dictionary,
                    [&](auto pcm) { sampleCount += pcm.size(); return true; }, {},
                    [&](auto id) { bookmarks.emplace_back(id, sampleCount); return true; },
                    nullptr, {}, {}, {}, {}, &speech, length, nullptr, nullptr, {}, 1.0f, &queue),
                    "Could not render a split bookmark");
                text.remove_prefix(length);
            }
            require(bookmarks == decltype(bookmarks){{4, 6932}} && sampleCount == 22692,
                "A bookmark immediately before a fragment boundary was lost");
        }
        checkDictionaryPhrase("17.10.2026", 114101, 0xcc0a9e2a);
        checkDictionaryPhrase("12:34", 48782, 0x26223392);
        checkDictionaryPhrase("12:34:56", 94920, 0x9f718aa1);
        checkDictionaryPhrase("00:0001:02", 112536, 0x9f584e8f);
        checkDictionaryPhrase("23:005:011", 126767, 0xf01b5fb4);
        checkDictionaryPhrase("1:005:01", 99485, 0xf6607364);
        const auto checkSpeechOptions = [&](std::string_view text, syntalk::PolishSpeechOptions options,
            std::size_t duration, std::uint32_t hash) {
            std::vector<std::int16_t> pcm;
            const auto rendered = syntalk::streamPolishPhrase(std::span(&voice, 1), text, 160, &dictionary,
                [&](auto samples) { pcm.insert(pcm.end(), samples.begin(), samples.end()); return true; }, options);
            require(rendered && pcm.size() == duration && appendPcmHash(2166136261u, pcm) == hash,
                std::string("Speech option output differs from SynTalk 1.6: ") + std::string(text));
        };
        syntalk::PolishSpeechOptions ordinaryRepetitions{};
        ordinaryRepetitions.repetitions = syntalk::PolishRepetitionReading::ordinary;
        syntalk::PolishSpeechOptions initialVolume;
        initialVolume.initialVolume = 0;
        checkSpeechOptions("Ala ma kota.", initialVolume, 22692, 0xcbf82e5a);
        checkSpeechOptions("Ala \\Vol=20000\\ Ola. \\Rst\\ Ala.", initialVolume, 34168, 0x81d03c80);
        initialVolume.initialVolume = 32768;
        checkSpeechOptions("Ala ma kota.", initialVolume, 22692, 0xf56e302a);
        checkSpeechOptions("Ala \\Vol=20000\\ Ola. \\Rst\\ Ala.", initialVolume, 34168, 0x3629fbb3);
        initialVolume.initialVolume = 0x87654321;
        checkSpeechOptions("Ala ma kota.", initialVolume, 22692, 0xad1b20e9);
        checkSpeechOptions("Ala \\Vol=20000\\ Ola. \\Rst\\ Ala.", initialVolume, 34168, 0x3500caf3);
        checkSpeechOptions("aaaa", ordinaryRepetitions, 13470, 0x714cbff7);
        checkSpeechOptions("AAAA", ordinaryRepetitions, 29640, 0xa1c0c9e5);
        checkSpeechOptions("\xb9\xb9\xb9\xb9", ordinaryRepetitions, 15848, 0x5281607d);
        checkSpeechOptions("uououououo", ordinaryRepetitions, 30280, 0x7ece4bfa);
        checkSpeechOptions("iyiyiyiyiyiyiyiyiy", ordinaryRepetitions, 26316, 0x12699838);
        checkSpeechOptions("\\RmS=1\\a\ra\ra\ra\r\\RmS=0\\ Ala.", ordinaryRepetitions, 62985, 0x0dd6c633);
        ordinaryRepetitions.readSeparators = true;
        checkSpeechOptions("\\RmS=1\\ \r \r \r \r", ordinaryRepetitions, 63505, 0xa40a5493);
        syntalk::PolishSpeechOptions spokenSeparators{};
        spokenSeparators.readSeparators = true;
        checkSpeechOptions("1\xa0" "234", spokenSeparators, 61103, 0xe282c1ef);
        checkSpeechOptions("12...\tOla", spokenSeparators, 37938, 0xe6a55ae2);
        checkSpeechOptions("\n \n \n \n Ala.", spokenSeparators, 7338, 0x858eac74);
        checkSpeechOptions("\\RmS=1\\\n\n\n\n", spokenSeparators, 47838, 0x393440eb);
        syntalk::PolishSpeechOptions individualRepetitions{};
        individualRepetitions.repetitions = syntalk::PolishRepetitionReading::individual;
        checkSpeechOptions("aaaa", individualRepetitions, 19304, 0x5e68e6e5);
        const auto checkClock = [&](std::string_view text, syntalk::PolishClockFormat format,
            std::size_t duration, std::uint32_t hash) {
            syntalk::PolishSpeechOptions options{};
            options.clock = format;
            checkSpeechOptions(text, options, duration, hash);
        };
        checkClock("00:00", {false, true}, 36892, 0xdf22281e);
        checkClock("13:25", {false, true}, 45794, 0x5716c2a1);
        checkClock("8:00:02", {true, false}, 38194, 0x0e0bda38);
        checkClock("8:01:01", {true, false}, 59755, 0x69019af8);
        checkClock("8:30", {true, false}, 32676, 0xfb6d225b);
        checkClock("8:59:59", {true, false}, 50881, 0x3a8b5236);
        checkClock("23:58", {true, false}, 59603, 0x0ff5f088);
        checkClock("23:58", {true, true}, 44911, 0xe69e90de);
        checkClock("11:30", {true, true}, 33305, 0x70ce0bde);
        syntalk::PolishSpeechOptions separatedWords{};
        separatedWords.fluentSpeech = false;
        checkSpeechOptions("http://a.pl", separatedWords, 100415, 0x20e41b7a);
        checkSpeechOptions("a.b@example.pl", separatedWords, 85938, 0x5defdef7);
        checkSpeechOptions("12' Ola", {}, 45638, 0x95290197);
        checkSpeechOptions("Ala\x91Ola", {}, 15806, 0x1bb34e2e);
        checkSpeechOptions("Ala ma kota", separatedWords, 25764, 0x10242f61);
        checkSpeechOptions("kot domu", separatedWords, 18106, 0x619776ba);
        checkSpeechOptions("Ala i Ola", separatedWords, 20744, 0x160fa2da);
        checkSpeechOptions("\\Rst\\ Ala i Ola", separatedWords, 18566, 0xfd442757);
        checkSpeechOptions("\\RmW=0\\ Ala i Ola", separatedWords, 18566, 0xfd442757);
        checkSpeechOptions("\\RmW=0\\ Ala i Ola \\RmW=1\\ i Adam", separatedWords, 33142, 0x21857176);
        checkSpeechOptions("Ala\nOla", separatedWords, 20612, 0xffd6bdf5);
        checkSpeechOptions("Ala. Ola", separatedWords, 27236, 0x72c729f5);
        syntalk::PolishSpeechOptions digits{};
        digits.separateDigits = true;
        checkSpeechOptions("123", digits, 29144, 0x1cf53e84);
        checkSpeechOptions("-123", digits, 39362, 0xc4f43f7a);
        checkSpeechOptions("1 234 567", digits, 74809, 0x2bca1efe);
        checkSpeechOptions("1\xa0" "234\xa0" "567", digits, 71737, 0x98f32efe);
        checkSpeechOptions("1\xa0" "23", digits, 30680, 0x931f5e84);
        checkSpeechOptions("1\xa0" "234.00", digits, 73632, 0xc7140e08);
        checkSpeechOptions("1\xa0" "234\xa0" "567\xa0" "890,12", digits, 137707, 0x00926f8c);
        checkSpeechOptions("12.50 cm", digits, 77045, 0x290e8022);
        checkSpeechOptions("8.2.3.4", digits, 82036, 0xf9326e03);
        checkSpeechOptions("2,42", digits, 38090, 0xd50d0456);
        checkSpeechOptions("1.2.2024", digits, 100692, 0xe6df0312);
        checkSpeechOptions("23:58", digits, 63836, 0xa16d8737);
        checkSpeechOptions("11111111", digits, 38642, 0x03c28235);
        checkSpeechOptions("1 234,56", digits, 71413, 0x35d7b697);
        checkSpeechOptions("1234567890,12", digits, 137707, 0x00926f8c);
        syntalk::PolishSpeechOptions writtenDates{};
        writtenDates.convertDates = false;
        checkSpeechOptions("17.10.2026", writtenDates, 120847, 0x6f0bbabd);
        checkSpeechOptions("1 Jan 2024", writtenDates, 75792, 0x85dd0de7);
        checkSpeechOptions("12:34", writtenDates, 48782, 0x26223392);
        syntalk::PolishSpeechOptions systemDate{};
        systemDate.systemDate = syntalk::parsePolishDateFormat(L"d.MM.yyyy");
        require(systemDate.systemDate.has_value(), "Windows day-first date picture was rejected");
        checkSpeechOptions("1.2.2024", systemDate, 100692, 0xe6df0312);
        checkSpeechOptions("1.2.2024. Mowa.", systemDate, 120962, 0x5d299469);
        checkSpeechOptions("1.13.2024", systemDate, 115260, 0x4a144f92);
        checkSpeechOptions("31.04.2024", systemDate, 135698, 0xf5b8b187);
        checkSpeechOptions("1 Jan 2024", systemDate, 75792, 0x85dd0de7);
        checkSpeechOptions("12:34", systemDate, 48782, 0x26223392);
        checkSpeechOptions("8.2.3.4", systemDate, 82036, 0xf9326e03);
        checkSpeechOptions("1..2024", systemDate, 79476, 0x2e70d83a);
        checkSpeechOptions("1..2024", {}, 79476, 0x2e70d83a);
        checkSpeechOptions("1....2", {}, 33174, 0x8cca647f);
        syntalk::PolishSpeechOptions nasalVowels{};
        nasalVowels.colloquialPronunciation = false;
        checkSpeechOptions("k\xb9t", nasalVowels, 8822, 0x42317e92);
        checkSpeechOptions("id\xea", nasalVowels, 8850, 0xa9944bb6);
        checkSpeechOptions("i\\Rst\\ id\xea", nasalVowels, 12274, 0xa94ffb9e);
        checkSpeechOptions("pi\xea\xe6", nasalVowels, 9852, 0x64ad54cd);
        checkSpeechOptions("17.10.2026", nasalVowels, 113704, 0x28a9aeca);
        checkSpeechOptions("567", nasalVowels, 46042, 0xfe9f9026);
        syntalk::PolishSpeechOptions ordinaryAbbreviations{};
        ordinaryAbbreviations.convertAbbreviations = false;
        checkSpeechOptions("ABC DEF.", ordinaryAbbreviations, 14254, 0x5a36e312);
        checkSpeechOptions("kb i cm.", ordinaryAbbreviations, 14336, 0x86470432);
        checkSpeechOptions("np.", ordinaryAbbreviations, 17950, 0x7a6fbb18);
        checkSpeechOptions("USB", ordinaryAbbreviations, 7300, 0x14545d5e);
        checkSpeechOptions("ABi", ordinaryAbbreviations, 7090, 0x6e3d03f5);
        auto rawConsonants = ordinaryAbbreviations;
        rawConsonants.useExternalDictionary = false;
        checkSpeechOptions("b", rawConsonants, 2456, 0x3a2a4d4b);
        checkSpeechOptions("Ala s. Ola.", rawConsonants, 28126, 0xbbc06b8c);
        checkSpeechOptions("s b c a d. Z domu.", rawConsonants, 38220, 0x62519abd);
        checkSpeechOptions("s. \x9c. \xe6. \xf1. \xa5.", rawConsonants, 57998, 0x02cadcfa);
        for (const auto& [text, count, hash] : std::array{
                std::tuple{"Ala! Ola.", 70176u, 0xfcdd9f2bu},
                std::tuple{"\\Pro=0\\! Ola.", 55500u, 0x124f128cu},
                std::tuple{"Hej! Czy \\Pro=0\\ id\xea \\Pro=1\\ w domu?", 101768u, 0x426b1c37u}}) {
            const auto lowPitchPcm = syntalk::synthesizePolishPhrase(std::span(&voice, 1), text, 80, &dictionary);
            require(lowPitchPcm.size() == count && appendPcmHash(2166136261u, lowPitchPcm) == hash,
                "A named punctuation mark must retain its full audio at the lowest pitch");
        }
        syntalk::PolishSpeechOptions noDictionary{};
        noDictionary.useExternalDictionary = false;
        checkSpeechOptions("np. itp. itd.", noDictionary, 57615, 0xdc1e1d92);
        checkSpeechOptions("Ala ??? Ola", noDictionary, 25700, 0x356f69f5);
        checkSpeechOptions("\xe6 \xf3 \xb3", noDictionary, 10060, 0x33535c6c);
        checkSpeechOptions("www.test.pl", noDictionary, 65775, 0x23308b46);
        checkSpeechOptions("@@@@", noDictionary, 40944, 0x653ce23a);
        checkSpeechOptions("\\RmS=1\\a\\b", noDictionary, 9803, 0x18aff005);
        for (const bool legacyQueue : {false, true}) {
            auto punctuation = noDictionary;
            punctuation.legacyAudioQueue = legacyQueue;
            checkSpeechOptions("Ala? W szkole.", punctuation, 32978, 0x1778ac08);
            checkSpeechOptions("Ala!\r\nZ domu.", punctuation, 30542, 0x36569330);
            checkSpeechOptions("Ala?Adam W szkole.", punctuation, 53560, 0xeafeeaf1);
            checkSpeechOptions("Ala?\\RmW=1\\ W szkole.", punctuation, 49652, 0x766b3271);
            checkSpeechOptions("Ala?\xa0W szkole.", punctuation, 45044, 0x1d72b271);
            checkSpeechOptions("12' Ola", punctuation, 28044, 0x2eb3ce19);
            checkSpeechOptions("12` Ola", punctuation, 28044, 0x2eb3ce19);
            checkSpeechOptions("12\x92 Ola", punctuation, 28044, 0x2eb3ce19);
            checkSpeechOptions("12< Ola", punctuation, 29580, 0xffc2ce19);
            checkSpeechOptions("1_234", punctuation, 93350, 0x4ef47fd8);
            checkSpeechOptions("12,5_ Ola", punctuation, 94086, 0x5a21e6a4);
            punctuation.readSeparators = true;
            checkSpeechOptions("Ala?\t W szkole.", punctuation, 55976, 0x774358a7);
            punctuation.readSeparators = false;
            punctuation.readPunctuation = true;
            checkSpeechOptions("Ala?W szkole.", punctuation, 57554, 0x860c0023);
            checkSpeechOptions("Ala! Z domu.", punctuation, 47600, 0x415e6e7d);
            checkSpeechOptions("Ala [W] szkole.", punctuation, 136120, 0x1e5ffe91);
            checkSpeechOptions("Ala / Ola", punctuation, 34344, 0x7df3203d);
            checkSpeechOptions("Ala = Ola", punctuation, 40853, 0xc6f50929);
            checkSpeechOptions("Ala'Ola", punctuation, 42200, 0x95745f5c);
            checkSpeechOptions("12' Ola", punctuation, 54438, 0xd8701097);
            checkSpeechOptions("Ala\\Ola", punctuation, 40451, 0x0130b68f);
            checkSpeechOptions("\\", punctuation, 24647, 0x98c2667f);
        }
        syntalk::PolishSpeechOptions noContextAbbreviations{};
        noContextAbbreviations.contextualAbbreviations = false;
        checkSpeechOptions("Ala W ma", noContextAbbreviations, 14952, 0x7042bca2);
        checkSpeechOptions("Ala Z ma", noContextAbbreviations, 15446, 0x698b46a4);
        checkSpeechOptions("Ala ABA ma", noContextAbbreviations, 38281, 0x109cb3df);
        syntalk::PolishSpeechOptions ordinaryAddresses{};
        ordinaryAddresses.convertAddresses = false;
        checkSpeechOptions("www.example.pl", ordinaryAddresses, 87414, 0xda3117ab);
        checkSpeechOptions("test@example.org", ordinaryAddresses, 58469, 0x9ed90ff4);
        checkSpeechOptions("10.0.0.1", ordinaryAddresses, 90112, 0x8709aa0e);
        checkSpeechOptions("1.2.2024", ordinaryAddresses, 100692, 0xe6df0312);
        checkSpeechOptions(":-)", {}, 20871, 0x7d5acb24);
        checkSpeechOptions("Ala :) Ola", {}, 38213, 0x76bba373);
        checkSpeechOptions(":-(", {}, 19598, 0x5a4234bb);
        checkSpeechOptions("Ala [:| Ola", {}, 34418, 0xb0bfdb98);
        checkSpeechOptions(":-|? Ola", {}, 62118, 0x88633401);
        checkSpeechOptions("1|2", {}, 22150, 0x401a297f);
        checkSpeechOptions("Ala\nOla", {}, 19076, 0xf0befdf5);
        checkSpeechOptions("Ala\r\nOla", {}, 19076, 0xf0befdf5);
        checkSpeechOptions("Ala\n", {}, 7338, 0x858eac74);
        checkSpeechOptions("1.\nOla", {}, 24218, 0xbc1b8e9b);
        checkSpeechOptions(":-|\nOla", {}, 38588, 0x7ba02bf1);
        syntalk::PolishSpeechOptions noEmoticons{};
        noEmoticons.convertEmoticons = false;
        checkSpeechOptions(":-)", noEmoticons, 68307, 0x1713779d);
        checkSpeechOptions("Ala [:| Ola", noEmoticons, 77125, 0x63d260fa);
        systemDate.systemDate = syntalk::parsePolishDateFormat(L"M/d/yyyy");
        require(systemDate.systemDate.has_value(), "Windows month-first date picture was rejected");
        checkSpeechOptions("1/2/2024", systemDate, 98741, 0xec4bfb6e);
        checkSpeechOptions("13/2/2024", systemDate, 102486, 0x7b1e10ec);
        checkSpeechOptions("01/02/024", systemDate, 98741, 0xec4bfb6e);
        systemDate.systemDate = syntalk::parsePolishDateFormat(L"yyyy-MM-dd");
        require(systemDate.systemDate.has_value(), "Windows year-first date picture was rejected");
        checkSpeechOptions("2024-01-02", systemDate, 98741, 0xec4bfb6e);
        checkSpeechOptions("2024-1-2:05", systemDate, 137287, 0x0b3d32aa);
        checkSpeechOptions("2024.01.02", systemDate, 122674, 0x38b11647);
        require(!syntalk::parsePolishDateFormat(L"dddd, MMMM d, yyyy") &&
            !syntalk::parsePolishDateFormat(L"d/M-d") && !syntalk::parsePolishDateFormat(L"d/M/yyyy."),
            "An unsupported date picture was accepted");
        syntalk::PolishSpeechOptions writtenTimes{};
        writtenTimes.convertTimes = false;
        checkSpeechOptions("23:58", writtenTimes, 80201, 0x72c84f11);
        checkSpeechOptions("8:05", writtenTimes, 48996, 0x21eea264);
        checkSpeechOptions("17.10.2026", writtenTimes, 114101, 0xcc0a9e2a);
        syntalk::PolishSpeechOptions spokenPunctuation{};
        spokenPunctuation.readPunctuation = true;
        checkSpeechOptions("Ala, Ola", spokenPunctuation, 41262, 0x91131ccf);
        checkSpeechOptions("Ala... Ola", spokenPunctuation, 37510, 0x73cab3db);
        checkSpeechOptions("12| Ola", spokenPunctuation, 49022, 0xe25b69b3);
        checkSpeechOptions("12,34", spokenPunctuation, 65666, 0x0ddb620c);
        syntalk::PolishSpeechOptions spokenSpaces{};
        spokenSpaces.readSeparators = true;
        checkSpeechOptions("Ala  ma kota", spokenSpaces, 93310, 0xd1081fa3);
        checkSpeechOptions("Ala    Ola", spokenSpaces, 59276, 0xaa0bed43);
        checkSpeechOptions("Ala. Ola", spokenSpaces, 25700, 0x356f69f5);
        checkSpeechOptions("\nAla\n", spokenSpaces, 7338, 0x858eac74);
        spokenSpaces.readPunctuation = true;
        checkSpeechOptions("Ala, Ola", spokenSpaces, 64802, 0x98798f10);
        const auto countIY = syntalk::synthesizePolishPhrase(std::span(&voice, 1),
            "iyiyiyiyiyiyiyiyiy", 160, &dictionary);
        const auto originalIY = std::span(countIY);
        syntalk::PolishSpeechOptions nvdaSymbols{};
        nvdaSymbols.legacyAudioQueue = false;
        nvdaSymbols.symbolsProcessed = true;
        std::vector<std::int16_t> nvdaIY;
        const auto completedIY = syntalk::streamPolishPhrase(std::span(&voice, 1), "iyiyiyiyiyiyiyiyiy",
            160, &dictionary, [&](auto samples) {
                nvdaIY.insert(nvdaIY.end(), samples.begin(), samples.end());
                return true;
            }, nvdaSymbols);
        require(completedIY && originalIY.size() == 69408 && std::ranges::equal(originalIY, nvdaIY),
            "NVDA changed the historic iy repetition");
        checkDictionaryPhrase("1 Jan 2024", 102828, 0x9dd06491);
        checkDictionaryPhrase("31.02.2026", 130744, 0xebe07872);
        checkDictionaryPhrase("1.2.2024.", 105362, 0x122cccfb);
        checkDictionaryPhrase("test!?", 55826, 0xeb3695da);
        checkDictionaryPhrase("2,1001", 73245, 0x557c924f);
        checkDictionaryPhrase("1.234.567,00", 134326, 0xa16d06ae);
        checkDictionaryPhrase("123. ABC", 63590, 0x52fa35f0);
        checkDictionaryPhrase("Ala ... Ola", 25700, 0x356f69f5);
        checkDictionaryPhrase("Ala\x85 Ola", 15806, 0x1bb34e2e);
        checkDictionaryPhrase("Anna i; Marek", 42267, 0xf36d4d97);
        checkDictionaryPhrase("(1 XII 2024)", 150816, 0x86505339);
        checkDictionaryPhrase("========", 43539, 0x47f6f0fe);
        checkDictionaryPhrase("a!!!!b", 57951, 0xbd044588);
        checkDictionaryPhrase("--------", 38458, 0xe6f6b0bd);
        checkDictionaryPhrase("5%", 27264, 0x6d65a77f);
        checkDictionaryPhrase("1\x96" "3 grudnia", 37064, 0x9cde9088);
        checkDictionaryPhrase("11111111", 38642, 0x03c28235);
        checkDictionaryPhrase("aaaaaaa", 34222, 0xc642aa47);
        checkDictionaryPhrase("abababab", 60240, 0xd5d185fe);
        checkDictionaryPhrase("?!?!?!?!", 94577, 0xa1b7df7b);
        checkDictionaryPhrase("Ala !?!?!?!? Ola.", 109017, 0xe6a852fe);
        checkDictionaryPhrase("Ala ?!?!?!?!\r\nOla.", 109253, 0x6b16f9af);
        checkDictionaryPhrase("\\RmS=1\\!!!!\\RmS=0\\ Ala.", 56616, 0x790ebdf2);
        checkDictionaryPhrase("\\RmS=1\\!!!! Ola.\\RmS=0\\ Mama.", 101375, 0x14d70a88);
        checkDictionaryPhrase("a a a a a", 73519, 0x9473ea68);
        checkDictionaryPhrase("\xaf\xaf\xaf\xaf\xaf\xaf\xaf\xaf", 28104, 0xc1722505);
        checkDictionaryPhrase("....!", 42900, 0x9829236b);
        checkDictionaryPhrase("\n\n\n\n", 0, 0x811c9dc5);
        checkDictionaryPhrase("Ala\n\nma kota", 27498, 0xa89ca67e);
        checkDictionaryPhrase("krotko ........ i dalej", 67091, 0x98be519a);
        checkDictionaryPhrase("iyiyiyiyi koza", 77578, 0xcd53e260);
        checkDictionaryPhrase("uouououoi koza", 71919, 0x7f7b448a);
        checkDictionaryPhrase("00000000i koza", 49158, 0x5092999e);
        checkDictionaryPhrase("1...... kot", 62207, 0xe28cd403);
        checkDictionaryPhrase("ma.??? kot", 24336, 0x8acd70f9);
        checkDictionaryPhrase("1.?!", 58562, 0xec958e7c);
        checkDictionaryPhrase("1, ma", 18480, 0xec10002e);
        checkDictionaryPhrase("5\x85 dom", 19545, 0xe4a227d3);
        checkDictionaryPhrase("5() dom", 74939, 0x4500d969);
        checkDictionaryPhrase("5[] dom", 116627, 0x8802e248);
        checkDictionaryPhrase("Ala\xab\xbb dom", 14222, 0x9535c089);
        checkDictionaryPhrase("Ala\x84\x94 dom", 46360, 0x1591f390);
        checkDictionaryPhrase("Ala\x93\x94 dom", 55258, 0x2edd9bd6);
        checkDictionaryPhrase("1; ma", 33556, 0xcb04e3dc);
        checkDictionaryPhrase("np.????", 73616, 0x2f9c212b);
        checkDictionaryPhrase("abczzzzzzzz", 41994, 0xc7eed520);
        checkDictionaryPhrase("testabababab", 69984, 0x34d21fa7);
        checkDictionaryPhrase("10.0.0.1", 93728, 0xed62e49f);
        checkDictionaryPhrase("https://example.com/", 105003, 0x5df63a41);
        checkDictionaryPhrase("https://example.pl#tekst koniec.", 138570, 0xf70ba79c);
        checkDictionaryPhrase("https://example.pl#one/two koniec.", 152886, 0x05b4f725);
        checkDictionaryPhrase("https://example.invalid/a", 113051, 0x83013925);
        checkDictionaryPhrase("example.de", 47103, 0xc330a93a);
        checkDictionaryPhrase("example.cn", 48332, 0x595217e9);
        checkDictionaryPhrase("a@b.pl", 47626, 0x36b8bbe3);
        checkDictionaryPhrase("example.io", 44433, 0xcc50b985);
        checkDictionaryPhrase("example.ai", 44301, 0x082e7eed);
        checkDictionaryPhrase("abc@ex.io", 58745, 0xf2a58af6);
        checkDictionaryPhrase("https://example.pl,", 112706, 0x5fac0239);
        checkDictionaryPhrase("ftp://user:pass@example.com/path", 175578, 0xb5cbf516);
        checkDictionaryPhrase("https://foo.co.uk/a", 119135, 0xa6fe3120);
        checkDictionaryPhrase("ftp://test.de/a", 116975, 0x213cdca2);
        checkDictionaryPhrase("example.de.pl", 71302, 0x337574b6);
        checkDictionaryPhrase("123@example.org", 84867, 0xa38951a4);
        checkDictionaryPhrase("alfa_beta@example.org", 75997, 0xe867dfa9);
        checkDictionaryPhrase("a_1@example.com", 93992, 0x46a821e8);
        checkDictionaryPhrase("user.12@example.org", 108644, 0x1d94db01);
        checkDictionaryPhrase("alfa1@example.org", 86567, 0x50ffce0b);
        checkDictionaryPhrase("alfa-beta1@example.org", 117080, 0x01758ab0);
        checkDictionaryPhrase("user:pass@example.com", 91217, 0xc605ff9f);
        checkDictionaryPhrase("a:a@wp.pl", 74951, 0xeca2e88b);
        checkDictionaryPhrase("a.b@wp.pl \\RmW=1\\ Ola.", 90378, 0x3588e7bc);
        checkDictionaryPhrase("\\RmW=1\\a..b@wp.pl \\Rst\\ Ola.", 89114, 0x68b4313c);
        checkDictionaryPhrase("a!b@wp.pl \\RmW=1\\ Ola.", 90378, 0x3588e7bc);
        checkDictionaryPhrase("user:foo.bar@wp.pl \\RmW=1\\ Ola.", 127854, 0xb2cba227);
        checkDictionaryPhrase("Ala. \\Mrk=4\\\\Pit=82\\ 12:31 PM. i Ola.", 38067, 0x92c4808e);
        checkDictionaryPhrase("Ala a ! ! ! Ola.", 78456, 0x26228f40);
        checkDictionaryPhrase("Ala i ? Ola.", 47138, 0x5b38efe6);
        checkDictionaryPhrase("Ala bez !", 33546, 0x3d3e1cd9);
        checkDictionaryPhrase("Ala nie ! Ola.", 40205, 0x18f50706);
        checkDictionaryPhrase("Ala a ! ! ! \\Pit=241\\\\Spd=42\\\\Pit=99\\\\Spd=81\\\\ W domu.", 108857, 0xf523d62b);
        checkDictionaryPhrase("a:1u@wp.pl", 85889, 0xcc50263b);
        checkDictionaryPhrase("u=12@wp.pl", 86986, 0xa85fe995);
        checkDictionaryPhrase("y!1@wp.pl", 93021, 0x6175acc5);
        checkDictionaryPhrase("uwu=12.5(a@wp.pl", 141690, 0xab5d8696);
        checkDictionaryPhrase("Ci\xb9g?!a@wp.pl", 110332, 0x639d5fd4);
        checkDictionaryPhrase("\x8c.a@wp.pl", 69188, 0xcda410f6);
        checkDictionaryPhrase("\xbf\xf3\xb3w@wp.pl", 60686, 0x6b3f84e7);
        checkDictionaryPhrase("ala:@example.pl", 66500, 0x5807d91f);
        checkDictionaryPhrase("ala:ha2lo@example.pl", 111175, 0x9b19159a);
        checkDictionaryPhrase("ala:haslo!@example.pl", 107389, 0x2e79a16c);
        checkDictionaryPhrase("ala:ha(lo@example.pl", 98329, 0x962eaec0);
        checkDictionaryPhrase("ala:ha%20lo@example.pl", 133816, 0x2853713c);
        checkDictionaryPhrase("ala%20ola@example.pl koniec.", 125943, 0xcac3b982);
        checkDictionaryPhrase("ala%2Zola@example.pl koniec.", 120181, 0xb49370f1);
        checkDictionaryPhrase("ala%FAola@example.pl koniec.", 89902, 0x30375081);
        checkDictionaryPhrase("ala(kot)@example.pl koniec.", 88074, 0xabac812d);
        checkDictionaryPhrase("ala$kot:haslo@example.pl koniec.", 114867, 0xcdc7382e);
        checkDictionaryPhrase("ftp://ala%20ola:haslo@example.pl/test koniec.", 239767, 0x398adc61);
        checkDictionaryPhrase("https://ala:2@example.pl/test", 152328, 0x88d33369);
        checkDictionaryPhrase("Uwaga!adres@example.pl. Ola.", 110411, 0x11c830ed);
        checkDictionaryPhrase("Ala (adres@example.pl) Kot.", 121153, 0xee3c76bc);
        checkDictionaryPhrase("Ala?test@example.pl", 87266, 0xd9767e31);
        checkDictionaryPhrase("Ala,123@example.pl", 114250, 0xa4eda418);
        checkDictionaryPhrase("Ala (123@example.pl", 112443, 0x07e9f7a2);
        checkDictionaryPhrase("Ala (123@example.pl) Kot.", 154031, 0x50419010);
        checkDictionaryPhrase("https://example.pl/a) Kot.", 115618, 0xa23e1fad);
        checkDictionaryPhrase("https://example.pl) Kot.", 149894, 0x5e7db0cf);
        checkDictionaryPhrase("https://example.pl/a?b=c? Kot.", 142012, 0xd6f61c01);
        checkDictionaryPhrase("https://example.pl/a> Kot.", 161652, 0x8de54f9f);
        checkDictionaryPhrase("http://user:pass@example.com/alpha", 185769, 0x718c2915);
        checkDictionaryPhrase("klientabababab", 73790, 0x28678d19);
        require(!syntalk::synthesizePolishPhrase(std::span(&voice, 1), "2,1234567", 160, &dictionary).empty(),
            "Long fraction should be read digit by digit");
        checkVoice(original, 22050, 137057, 234454, 33, 0xa1aa23cc, reference);
        checkVoice(load(directory / "pln_11.als"), 11025, 61095, 116446, 25, 0x5c9ab525, reference);
        require(reference.empty(), "PCM fixture contains extra samples");

        rejects(std::span(original).first(original.size() - 1), "Invalid RIFF/SALS header");
        auto bad = original;
        putU32(bad, 0x58, 0xffffffffu);
        rejects(bad, "Truncated SALS chunk body");
        bad = original;
        putU32(bad, 0x5c, 0xffffffffu);
        rejects(bad, "Invalid SALS period count");
        putU32(bad, 0x5c, 614);
        putU32(bad, 0x60, 1);
        rejects(bad, "Invalid SALS period timeline");
        if (argc == 4) {
            const auto fixtures = std::filesystem::path(argv[3]);
            checkSentencePlans(directory, fixtures);
        }
        std::cout << sizeof(void*) * 8 << "-bit SALS tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
