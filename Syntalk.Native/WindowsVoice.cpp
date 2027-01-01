#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "PolishDictionary.h"
#include "PolishNumbers.h"
#include "PolishSpeech.h"
#include "PolishText.h"
#include "LegacyAudioQueue.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <new>
#include <stdexcept>
#include <utility>

namespace {

using AudioSink = int (__cdecl*)(const std::int16_t*, unsigned, void*);
using BookmarkSink = int (__cdecl*)(std::uint32_t, void*);
using WordSink = int (__cdecl*)(unsigned, unsigned, void*);
using DialogSink = int (__cdecl*)(void*);
using SentenceSink = int (__cdecl*)(unsigned start, unsigned end, int terminated, void*);
using UnitSink = int (__cdecl*)(unsigned id, unsigned samples, int stressed, void*);
using PitchTransform = int (__cdecl*)(std::int16_t* samples, unsigned count, void*);
using SpeechState = syntalk::PolishSpeechState;
using CadenceState = syntalk::PolishCadenceContinuation;
// Keep the V6 layout at two 32-bit fields. A buffer uses at most 17 bits.
struct QueueState {
    std::int32_t bufferedBytes;
    std::uint32_t parserIterations;
    static constexpr unsigned speedShift = 17;
    static constexpr unsigned byteMask = (1u << speedShift) - 1;
    // The Windows API limits lookahead to 512 bytes. C++ accepts a full token.
    static constexpr unsigned lookaheadShift = 11;
    static constexpr unsigned lookaheadMask = 0x3ffu << lookaheadShift;
    static constexpr unsigned repetitionFlag = 1u << 26;
    static constexpr unsigned digitsFlag = 1u << 25;
    static constexpr unsigned pairFlag = 1u << 24;
    static constexpr unsigned discardFlag = 1u << 23;
    static constexpr unsigned iyFlag = 1u << 22;
    static constexpr unsigned leadingYFlag = 1u << 21;
    static constexpr unsigned integerFlag = 1u << 24;
    static constexpr unsigned pendingPairFlag = 1u << 21;
    // The pair and ringing modes are mutually exclusive.
    static constexpr unsigned phaseHighFlag = pairFlag;
    static constexpr unsigned continuationFlags = repetitionFlag | digitsFlag | pairFlag | discardFlag |
        iyFlag | leadingYFlag;

    [[nodiscard]] syntalk::LegacyQueueState expand() const {
        const auto cursor = parserIterations & ~(lookaheadMask | continuationFlags);
        const auto consumed = (parserIterations & lookaheadMask) >> lookaheadShift;
        if ((parserIterations & (integerFlag | digitsFlag)) == (integerFlag | digitsFlag)) {
            syntalk::LegacyQueueState result{parserIterations & discardFlag ? -1 : 0, cursor,
                static_cast<std::uint16_t>(consumed)};
            if (parserIterations & pendingPairFlag) result.pendingPair = static_cast<unsigned>(bufferedBytes);
            else result.pendingInteger = static_cast<unsigned>(bufferedBytes);
            return result;
        }
        if (parserIterations & repetitionFlag) {
            // A counted run begins with a pause, closing any open PCM buffer.
            // Its only lookahead debt can be the second byte of a pair.
            syntalk::LegacyQueueState result{parserIterations & discardFlag ? -1 : 0, cursor,
                static_cast<std::uint16_t>(consumed >> 1), consumed & 1u};
            result.pendingRepetition = static_cast<unsigned>(bufferedBytes);
            result.repeatingPair = (parserIterations & pairFlag) != 0;
            return result;
        }
        syntalk::LegacyQueueState result{bufferedBytes < 0 ? bufferedBytes :
            static_cast<std::int32_t>(bufferedBytes & byteMask), cursor,
            static_cast<std::uint16_t>(bufferedBytes < 0 ? 0 : bufferedBytes >> speedShift), consumed};
        result.continuingDigits = (parserIterations & digitsFlag) != 0;
        result.continuingIy = (parserIterations & iyFlag) != 0;
        if (result.continuingIy) {
            result.ringingStartsWithY = (parserIterations & leadingYFlag) != 0;
            result.ringingPhase = (bufferedBytes & byteMask) |
                (parserIterations & phaseHighFlag ? 1u << speedShift : 0u);
            result.bufferedBytes = parserIterations & discardFlag ? -1 : 0;
        }
        return result;
    }

    static QueueState from(const syntalk::LegacyQueueState& state) {
        auto cursor = state.parserIterations | (static_cast<unsigned>(state.consumedLookahead) << lookaheadShift);
        if (state.pendingInteger || state.pendingPair) {
            cursor |= integerFlag | digitsFlag | (static_cast<unsigned>(state.planSpeed) << lookaheadShift);
            if (state.bufferedBytes < 0) cursor |= discardFlag;
            if (state.pendingPair) cursor |= pendingPairFlag;
            return {static_cast<std::int32_t>(state.pendingPair ? state.pendingPair : state.pendingInteger), cursor};
        }
        if (state.pendingRepetition) {
            cursor |= repetitionFlag | (static_cast<unsigned>(state.planSpeed) << (lookaheadShift + 1));
            if (state.repeatingPair) cursor |= pairFlag;
            if (state.bufferedBytes < 0) cursor |= discardFlag;
            return {static_cast<std::int32_t>(state.pendingRepetition), cursor};
        }
        if (state.continuingDigits) cursor |= digitsFlag;
        if (state.continuingIy) {
            // The ringing word has its own SALS cursor. The largest Q16.16
            // stride is 400 * 0.00625 * 65536, which fits in 18 bits.
            cursor |= iyFlag;
            if (state.ringingStartsWithY) cursor |= leadingYFlag;
            if (state.ringingPhase > byteMask) cursor |= phaseHighFlag;
            if (state.bufferedBytes < 0) cursor |= discardFlag;
            return {static_cast<std::int32_t>((state.ringingPhase & byteMask) |
                (state.planSpeed << speedShift)), cursor};
        }
        if (state.bufferedBytes < 0) return {state.bufferedBytes, cursor};
        return {state.bufferedBytes | (state.planSpeed << speedShift), cursor};
    }
};
struct LegacySpeechState {
    std::uint32_t pitch;
    std::uint32_t gain;
    syntalk::PolishSpeechOverride fluent;
    syntalk::PolishSpeechOverride colloquial;
    std::uint32_t readCharacters;

    [[nodiscard]] SpeechState expand() const { return {pitch, gain, fluent, colloquial, readCharacters}; }
    static LegacySpeechState from(const SpeechState& state) {
        return {state.pitch, state.gain, state.fluent, state.colloquial, state.readCharacters};
    }
};
using SentenceStateSink = int (__cdecl*)(unsigned, unsigned, int, const LegacySpeechState*, void*);
using SentenceStateSinkV2 = int (__cdecl*)(unsigned, unsigned, int, const SpeechState*, void*);
constexpr unsigned maxTextLength = 8192;
constexpr unsigned iyRinging = 1u << 19;
constexpr unsigned iyLetters = 1u << 20;
constexpr unsigned markedIyOnly = 1u << 21;
constexpr unsigned legacyAudioQueue = 1u << 22;
// Selects the original ConvertSequence=No behavior. Flag 2 reads each repeated symbol aloud.
constexpr unsigned preserveRepetitions = 1u << 23;
constexpr unsigned legacyUnicodeConversion = 1u << 24;
constexpr unsigned absoluteWordOffsets = 1u << 25;
constexpr unsigned maximumSpeechFlags = (legacyUnicodeConversion << 1) - 1;
constexpr unsigned maxLookaheadLength = 512;
static_assert(sizeof(LegacySpeechState) == 5 * sizeof(std::uint32_t));
static_assert(sizeof(SpeechState) == 6 * sizeof(std::uint32_t));
static_assert(sizeof(CadenceState) == 40);
static_assert(sizeof(QueueState) == 8);

bool validState(const SpeechState* state)
{
    return !state || ((!state->pitch || (state->pitch >= 80 && state->pitch <= 400)) &&
        state->gain <= 65536 && state->fluent <= syntalk::PolishSpeechOverride::disabled &&
        state->colloquial <= syntalk::PolishSpeechOverride::disabled && state->readCharacters <= 1 &&
        state->abbreviationContext <= syntalk::PolishAbbreviationContext::afterLineBreak);
}

std::optional<syntalk::PolishDateFormat> windowsShortDate()
{
    std::array<wchar_t, 64> picture{};
    const int size = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SSHORTDATE, picture.data(),
        static_cast<int>(picture.size()));
    return size > 1 ? syntalk::parsePolishDateFormat(
        std::wstring_view(picture.data(), static_cast<std::size_t>(size - 1))) : std::nullopt;
}

std::string readFile(const std::filesystem::path& path)
{
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Missing voice data");
    const auto length = input.tellg();
    if (length <= 0 || length > 16 * 1024 * 1024) throw std::runtime_error("Invalid voice data size");
    std::string contents(static_cast<std::size_t>(length), '\0');
    input.seekg(0);
    if (!input.read(contents.data(), length)) throw std::runtime_error("Could not read voice data");
    return contents;
}

syntalk::SalsVoice readVoice(const std::filesystem::path& path, std::uint32_t bank)
{
    // For loose source data, the optional directory uses the bank's stem.
    // A real bank file takes precedence when both layouts are present.
    if (!std::filesystem::exists(path)) {
        const auto directory = path.parent_path() / path.stem();
        if (std::filesystem::is_directory(directory)) {
            const bool au = !std::filesystem::exists(directory / L"a.spl");
            return syntalk::prepareSalsVoice(syntalk::parseUnitDirectory(bank,
                [&](std::string_view file) { return readFile(directory / std::filesystem::path(file)); }, au));
        }
    }
    const auto contents = readFile(path);
    const auto bytes = std::as_bytes(std::span(contents));
    auto voice = [&] {
        if (contents.size() >= 12) {
            const auto form = std::string_view(contents).substr(8, 4);
            if (form == "ALOF") return syntalk::parseAlofVoice(bytes);
            if (form == "SALU") return syntalk::parseSaluVoice(bytes);
        }
        return syntalk::parseSalsVoice(bytes);
    }();
    // The slot controls the pitch stride. The recording rate still determines the native pause lengths.
    voice.sampleRate = bank;
    return syntalk::prepareSalsVoice(std::move(voice));
}

struct Runtime {
    std::array<syntalk::SalsVoice, 2> voices;
    syntalk::PolishDictionary dictionary;

    explicit Runtime(const std::filesystem::path& path)
        : voices{readVoice(path / L"pln_22.als", 22050), readVoice(path / L"pln_11.als", 11025)},
          dictionary(readFile(path / L"client.exp"))
    {
    }
};

syntalk::PolishSpeechOptions speechOptions(unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags)
{
    using Reading = syntalk::PolishRepetitionReading;
    const auto repetitions = flags & preserveRepetitions ? Reading::ordinary :
        flags & 2 ? Reading::individual : Reading::count;
    return {
        wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection,
        (flags & 1) != 0, repetitions,
        {(flags & 4) != 0, (flags & 8) != 0},
        (flags & 16) == 0,
        (flags & 32) == 0, (flags & 64) == 0,
        (flags & 128) != 0,
        (flags & 256) != 0,
        (flags & 512) != 0,
        (flags & 1024) != 0,
        (flags & 2048) != 0 ? windowsShortDate() : std::nullopt,
        (flags & 4096) == 0,
        (flags & 8192) == 0, (flags & 16384) == 0,
        (flags & 32768) == 0,
        (flags & 65536) != 0,
        (flags & 131072) == 0,
        (flags & 262144) == 0,
        flags & iyLetters ? syntalk::PolishIyReading::letters :
            flags & iyRinging ? syntalk::PolishIyReading::ringing : syntalk::PolishIyReading::legacy,
        (flags & markedIyOnly) != 0,
        (flags & legacyAudioQueue) != 0,
        (flags & legacyUnicodeConversion) != 0,
        syntalk::PolishDecimalReading::fullPrecision,
        false,
        false, // SAPI places recordings at their written position.
        false, // The host decides whether to enable Dlg and Wav.
        65535,
        true, // FF represents a paragraph boundary in the Windows adapters.
    };
}

struct SourceRange {
    unsigned start;
    unsigned end;
};

struct PendingRange {
    std::size_t position;
    SourceRange range;
};

struct WindowsQueue {
    syntalk::LegacyQueueState speech;
    // A counted run can span many windows. Only the word endpoints need
    // the original UTF-16 mapping after the corresponding bytes are gone.
    std::vector<PendingRange> pending;
    unsigned textBase = 0;
};

std::size_t legacyEncodingTagLength(std::wstring_view text, bool& readCharacters,
    bool acceptLinkedAudio, bool acceptSettingsDialog)
{
    using syntalk::startsWithTag;
    if (startsWithTag(text, "\\rst\\")) {
        readCharacters = false;
        return 5;
    }
    if (const auto size = syntalk::readingControlLength(text, "\\rms=")) {
        readCharacters = text[5] != L'0';
        return size;
    }
    if (const auto size = syntalk::readingControlLength(text, "\\rmw=")) return size;
    if (syntalk::readingControlLength(text, "\\pro=")) return std::min(text.size(), std::size_t{7});
    if (acceptSettingsDialog && startsWithTag(text, "\\dlg\\")) return 5;
    if (acceptLinkedAudio && startsWithTag(text, "\\wav=\"")) {
        const auto end = text.find(L'"', 6);
        return end != text.npos && end > 6 && end + 1 < text.size() && text[end + 1] == L'\\' ? end + 2 : 0;
    }
    if (const auto end = syntalk::phoneticTagEnd(text); end != text.npos) return end + 2;
    if (startsWithTag(text, "\\pit=") || startsWithTag(text, "\\spd=")) {
        return syntalk::readNumericControl(text, 3, false).first;
    }
    if (startsWithTag(text, "\\mrk=")) return syntalk::readNumericControl(text, text.npos, false).first;
    if (startsWithTag(text, "\\vol=")) return syntalk::readNumericControl(text, 5, false).first;
    if (startsWithTag(text, "\\pau=")) return syntalk::readNumericControl(text, 5, true).first;
    return syntalk::ignoredTagLength(text);
}

// Compose the Polish letters that have a canonical two-character representation.
wchar_t composePolishLetter(wchar_t base, wchar_t mark)
{
    using namespace std::literals;
    constexpr auto letters = L"AaCcEeNnOoSsZzZz"sv;
    constexpr auto accents = L"\u0328\u0328\u0301\u0301\u0328\u0328\u0301\u0301"
        L"\u0301\u0301\u0301\u0301\u0301\u0301\u0307\u0307"sv;
    constexpr auto composed = L"\u0104\u0105\u0106\u0107\u0118\u0119\u0143\u0144"
        L"\u00d3\u00f3\u015a\u015b\u0179\u017a\u017b\u017c"sv;
    for (auto index = letters.find(base); index != letters.npos; index = letters.find(base, index + 1)) {
        if (accents[index] == mark) return composed[index];
    }
    return 0;
}

std::string encodeText(const wchar_t* text, unsigned length, unsigned spokenLength,
    std::vector<SourceRange>* sourceRanges, bool useLegacyUnicodeConversion = false)
{
    std::wstring normalized;
    normalized.reserve(length);
    for (unsigned index = 0; index < length;) {
        auto character = text[index];
        auto end = index + 1;
        const auto previousSize = normalized.size();
        if (end < length && end != spokenLength) {
            const auto next = text[end];
            if (!useLegacyUnicodeConversion &&
                    character >= 0xd800 && character <= 0xdbff && next >= 0xdc00 && next <= 0xdfff) {
                character = L' ';
                ++end;
            } else if (next == L'\u0301' || next == L'\u0307' || next == L'\u0328') {
                if (const auto letter = composePolishLetter(character, next)) {
                    character = letter;
                    ++end;
                }
            }
        }
        switch (character) {
        case L'\0': case L'\u200b': normalized.push_back(L' '); break;
        // Join controls do not separate the text passed to the Polish parser.
        case L'\u200c': case L'\u200d': case L'\u2060': break;
        case L'\uf8f0': normalized.push_back(L'\x1c'); break;
        case L'\uf8f1': normalized.push_back(L'\x1d'); break;
        case L'\uf8f3': normalized.push_back(L'\x19'); break;
        case L'\uf8f4': normalized.push_back(L'\x1a'); break;
        case L'\uf8f5': normalized.push_back(L'\x1b'); break;
        case L'\uf8f6': normalized.push_back(L'\x18'); break;
        case L'\uf8f7': normalized.push_back(syntalk::standaloneIyMarker); break;
        case L'\u2063': normalized.push_back(L'\x1e'); break;
        case L'\u202f': normalized.push_back(L'\u00a0'); break;
        case L'\u2212': normalized.push_back(L'-'); break;
        case L'\u00b9': normalized.push_back(L'1'); break;
        case L'\u00b2': normalized.push_back(L'2'); break;
        case L'\u00b3': normalized.push_back(L'3'); break;
        // The SAPI 4 conversion treated the pound sign as a capital L.
        case L'\u00a3': normalized.push_back(L'L'); break;
        case L'\u2103': case L'\u2109':
            if (useLegacyUnicodeConversion) normalized.push_back(character);
            else normalized.append(character == L'\u2103' ? L"\u00b0" L"C" : L"\u00b0" L"F");
            break;
        case syntalk::vulgarFractionMarker:
            normalized.push_back(useLegacyUnicodeConversion ? character : L' ');
            break;
        default:
            if (!useLegacyUnicodeConversion && character >= syntalk::vulgarFractions.front().glyph &&
                    character <= syntalk::vulgarFractions.back().glyph) {
                const auto fraction = std::ranges::find(syntalk::vulgarFractions, character,
                    &syntalk::VulgarFraction::glyph);
                if (fraction != syntalk::vulgarFractions.end()) {
                    normalized.push_back(syntalk::vulgarFractionMarker);
                    normalized.push_back(L'A' + static_cast<wchar_t>(fraction - syntalk::vulgarFractions.begin()));
                    break;
                }
            }
            normalized.push_back(character);
            break;
        }
        if (sourceRanges) sourceRanges->insert(sourceRanges->end(), normalized.size() - previousSize, {index, end});
        index = end;
    }
    if (normalized.empty()) return {};
    std::string bytes(normalized.size(), '\0');
    const auto flags = useLegacyUnicodeConversion ? 0u : WC_NO_BEST_FIT_CHARS;
    const auto fallback = useLegacyUnicodeConversion ? nullptr : " ";
    const int written = WideCharToMultiByte(1250, flags, normalized.data(),
        static_cast<int>(normalized.size()), bytes.data(), static_cast<int>(bytes.size()), fallback, nullptr);
    if (written == 0) throw std::runtime_error("Could not encode text for the Polish voice");
    bytes.resize(static_cast<std::size_t>(written));
    return bytes;
}

} // namespace

extern "C" int __cdecl SynTalkOpen(const wchar_t* directory, void** handle) noexcept
{
    if (!handle || !directory || !*directory) return 1;
    *handle = nullptr;
    try {
        *handle = new Runtime(directory);
        return 0;
    } catch (...) {
        return 2;
    }
}

extern "C" void __cdecl SynTalkClose(void* handle) noexcept
{
    delete static_cast<Runtime*>(handle);
}

extern "C" unsigned __cdecl SynTalkCountedRepetitionEnd(const wchar_t* text, unsigned length) noexcept
{
    if (!text || !length || length > maxTextLength) return 0;
    try {
        std::vector<SourceRange> source;
        const auto encoded = encodeText(text, length, length, &source);
        const auto after = syntalk::countablePolishRepetitionEnd(encoded);
        return after ? source[after - 1].end : 0;
    } catch (...) {
        return 0;
    }
}

extern "C" int __cdecl SynTalkContainsZeroPause(const wchar_t* text, unsigned length,
    int acceptLinkedAudio, int acceptSettingsDialog) noexcept
{
    if (!text || length < 7) return 0;
    std::wstring_view remaining(text, length);
    bool readCharacters = false;
    while (true) {
        const auto next = remaining.find(L'\\');
        if (next == remaining.npos) return 0;
        remaining.remove_prefix(next);
        if (syntalk::startsWithTag(remaining, "\\pau=")) {
            const auto [size, value] = syntalk::readNumericControl(remaining, 5, true);
            if (size && value == 0) return 1;
            remaining.remove_prefix(size ? size : 1);
        } else {
            const auto size = legacyEncodingTagLength(remaining, readCharacters,
                acceptLinkedAudio != 0, acceptSettingsDialog != 0);
            remaining.remove_prefix(size ? size : 1);
        }
    }
}

extern "C" unsigned __cdecl SynTalkTaggedRepetitionCut(const wchar_t* text, unsigned length, unsigned cut,
    int hasMoreText) noexcept
{
    if (!text || cut == 0 || cut >= length || length > maxTextLength) return 0;
    try {
        std::vector<SourceRange> source;
        const auto encoded = encodeText(text, length, length, &source);
        const auto boundary = static_cast<std::size_t>(
            std::ranges::lower_bound(source, cut, {}, &SourceRange::start) - source.begin());
        if (boundary < 2) return 0;
        const auto separator = encoded.find_last_of(" \t\r\n\f\\\xa0", boundary - 1);
        const auto first = separator == encoded.npos ? 0 : separator + 1;
        const auto countEnd = syntalk::countablePolishRepetitionEnd(std::string_view(encoded).substr(first));
        if (!countEnd || first + countEnd < boundary - 2) return 0;
        const auto after = source[first + countEnd - 1].end;
        if (!hasMoreText) return length;
        // If the repetition fills this window, leave it for the next chunk when possible.
        if (after == length) return first ? source[first].start : length;
        const std::wstring_view input(text, length);
        const auto contextEnd = std::min<unsigned>(length, after + 192);
        const auto split = input.find_last_of(L" \t\r\n\f", contextEnd - 1);
        if (split != input.npos && split >= after) return static_cast<unsigned>(split + 1);
        // The text immediately after the repetition may be an unbroken word or a tag.
        // Keep it intact by splitting at the boundary the renderer already recognized.
        return after;
    } catch (...) {
        return 0;
    }
}

namespace {

int render(const void* handle, const wchar_t* text, unsigned length, AudioSink sink,
    void* context, const syntalk::PolishSpeechOptions& options, BookmarkSink bookmark = nullptr,
    unsigned* questionLead = nullptr, WordSink wordBoundary = nullptr, WordSink linkedAudio = nullptr,
    DialogSink settingsDialog = nullptr, UnitSink unitBoundary = nullptr, SpeechState* state = nullptr,
    unsigned spokenLength = 0, CadenceState* cadence = nullptr, PitchTransform changePitch = nullptr,
    float independentPitchFactor = 1.0f, QueueState* legacyQueueState = nullptr,
    WindowsQueue* fullQueue = nullptr) noexcept
{
    if (!spokenLength) spokenLength = length;
    if (!handle || !text || spokenLength > maxTextLength || spokenLength > length ||
        length - spokenLength > maxLookaheadLength || !sink) return 1;
    if (length == 0) return 0;
    const auto& runtime = *static_cast<const Runtime*>(handle);
    try {
        std::vector<SourceRange> sourceRanges;
        const bool hasLookahead = spokenLength < length;
        const auto encodedText = encodeText(text, length, spokenLength,
            wordBoundary || linkedAudio || hasLookahead ? &sourceRanges : nullptr,
            options.legacyUnicodeConversion);
        const auto encodedLength = hasLookahead ? static_cast<std::size_t>(
            std::ranges::lower_bound(sourceRanges, spokenLength, {}, &SourceRange::start) - sourceRanges.begin())
            : encodedText.size();
        const auto cadenceState = questionLead ? *questionLead : 0;
        auto lead = static_cast<syntalk::PolishQuestionLead>(cadenceState & syntalk::questionLeadMask);
        auto choice = static_cast<syntalk::PolishChoiceState>(cadenceState >> syntalk::choiceStateShift);
        auto nextState = state ? *state : SpeechState{};
        auto nextCadence = cadence ? *cadence : CadenceState{};
        auto queueState = fullQueue ? fullQueue->speech :
            legacyQueueState ? legacyQueueState->expand() : syntalk::LegacyQueueState{};
        queueState.canDeferWords = fullQueue != nullptr;
        // V6 only has room for a cursor. In V7 a recording name and a
        // relative word range must still belong to the current fragment.
        queueState.bufferOpenPlans = fullQueue && !linkedAudio &&
            (!wordBoundary || options.absoluteSourceOffsets) && (hasLookahead || !queueState.pendingPlan.empty());
        const auto byteBase = queueState.sourceBase + queueState.pendingPlan.size();
        const auto textBase = fullQueue ? fullQueue->textBase : 0u;
        if (options.absoluteSourceOffsets && length > UINT_MAX - textBase) return 1;
        constexpr unsigned blockSize = 1024;
        std::array<std::int16_t, blockSize> block{};
        std::size_t filled = 0;
        const auto flush = [&] {
            if (filled == 0) return true;
            const auto count = static_cast<unsigned>(filled);
            filled = 0;
            return sink(block.data(), count, context) != 0;
        };
        const auto sourceRange = [&](std::size_t position) {
            if (position >= byteBase) {
                const auto& range = sourceRanges.at(position - byteBase);
                return SourceRange{textBase + range.start, textBase + range.end};
            }
            const auto& pending = fullQueue->pending;
            const auto found = std::ranges::find(pending, position, &PendingRange::position);
            // A caller can enable word events partway through an utterance.
            return found == pending.end() ? SourceRange{textBase, textBase} : found->range;
        };
        const auto textRangeCallback = [&](WordSink callback, bool absolute) -> std::function<bool(std::size_t, std::size_t)> {
            if (!callback) return {};
            return [&, callback, absolute](std::size_t start, std::size_t size) {
                if (absolute) {
                    const auto first = sourceRange(start).start;
                    const auto last = sourceRange(start + size - 1).end;
                    return first >= last || (flush() && callback(first, last - first, context) != 0);
                }
                const auto sourceStart = sourceRanges[start].start;
                const auto sourceEnd = std::min(spokenLength, sourceRanges[start + size - 1].end);
                return flush() && callback(sourceStart, sourceEnd - sourceStart, context) != 0;
            };
        };
        std::function<bool()> openSettings;
        if (settingsDialog) openSettings = [&] { return settingsDialog(context) != 0; };
        syntalk::PolishUnitSink recordUnit;
        if (unitBoundary) recordUnit = [&](std::uint16_t id, std::size_t samples, bool stressed) {
            // The Windows phoneme callback uses a single silence ID for all pauses.
            if (id >= 106 && id <= 110) id = 0;
            return flush() && unitBoundary(id, static_cast<unsigned>(samples), stressed, context) != 0;
        };
        std::function<void(std::span<std::int16_t>)> pitchVoiced;
        if (changePitch) pitchVoiced = [&](std::span<std::int16_t> region) {
            if (!changePitch(region.data(), static_cast<unsigned>(region.size()), context)) {
                throw std::runtime_error("Could not change voiced pitch");
            }
        };
        const bool finished = syntalk::streamPolishPhrase(runtime.voices, encodedText,
            160, &runtime.dictionary, [&](std::span<const std::int16_t> samples) {
                while (!samples.empty()) {
                    const auto count = std::min(samples.size(), block.size() - filled);
                    std::ranges::copy(samples.first(count), block.begin() + static_cast<std::ptrdiff_t>(filled));
                    filled += count;
                    samples = samples.subspan(count);
                    if (filled == block.size() && !flush()) return false;
                }
                return true;
            }, options, [&](std::uint32_t id) { return !bookmark || (flush() && bookmark(id, context)); },
            questionLead ? &lead : nullptr, textRangeCallback(wordBoundary, options.absoluteSourceOffsets),
            textRangeCallback(linkedAudio, false), openSettings,
            recordUnit, state ? &nextState : nullptr, encodedLength, questionLead ? &choice : nullptr,
            cadence ? &nextCadence : nullptr, pitchVoiced, independentPitchFactor,
            legacyQueueState || fullQueue ? &queueState : nullptr);
        if (!finished || !flush()) return 3;
        if (questionLead) {
            *questionLead = static_cast<unsigned>(lead) | (static_cast<unsigned>(choice) << syntalk::choiceStateShift);
        }
        if (state) *state = nextState;
        if (cadence) *cadence = nextCadence;
        if (legacyQueueState) *legacyQueueState = QueueState::from(queueState);
        if (fullQueue) {
            if (options.absoluteSourceOffsets && (queueState.sourceBase || !queueState.pendingPlan.empty())) {
                std::vector<PendingRange> pending;
                if (wordBoundary) {
                    // A buffered plan can contain an arbitrary number of
                    // words. Preserve the UTF-16 mapping until it is parsed.
                    const auto end = queueState.sourceBase + queueState.pendingPlan.size();
                    for (auto position = queueState.sourceBase; position < end; ++position)
                        pending.push_back({position, sourceRange(position)});
                    for (const auto& word : queueState.pendingWords) {
                        if (!word.sourceLength) continue;
                        const auto last = word.sourceStart + word.sourceLength - 1;
                        pending.push_back({word.sourceStart, sourceRange(word.sourceStart)});
                        pending.push_back({last, sourceRange(last)});
                    }
                    if (queueState.pendingRepetition || queueState.pendingInteger || queueState.pendingPair ||
                        !queueState.pendingPrefix.empty()) {
                        const auto first = queueState.pendingTokenStart;
                        pending.push_back({first, sourceRange(first)});
                    }
                }
                fullQueue->pending = std::move(pending);
                fullQueue->textBase = textBase + spokenLength;
            } else {
                fullQueue->pending.clear();
                fullQueue->textBase = 0;
            }
            fullQueue->speech = std::move(queueState);
        }
        return 0;
    } catch (...) {
        return 2;
    }
}

} // namespace

extern "C" int __cdecl SynTalkRender(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, void* context) noexcept
{
    return render(handle, text, length, sink, context, syntalk::PolishSpeechOptions{.legacyUnicodeConversion = false});
}

extern "C" int __cdecl SynTalkRenderWithBookmarks(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context) noexcept
{
    return render(handle, text, length, sink, context,
        syntalk::PolishSpeechOptions{.legacyUnicodeConversion = false}, bookmark);
}

extern "C" WindowsQueue* __cdecl SynTalkCreateQueue() noexcept
{
    return new (std::nothrow) WindowsQueue{};
}

extern "C" void __cdecl SynTalkCloseQueue(WindowsQueue* queue) noexcept
{
    delete queue;
}

extern "C" void __cdecl SynTalkResetQueue(WindowsQueue* queue) noexcept
{
    if (queue) *queue = {};
}

static int renderWithQueue(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead, WordSink wordBoundary,
    WordSink linkedAudio, DialogSink settingsDialog, UnitSink unitBoundary, SpeechState* state, CadenceState* cadence,
    PitchTransform changePitch, float independentPitchFactor, QueueState* legacyQueueState,
    WindowsQueue* fullQueue) noexcept
{
    const auto queue = legacyQueueState ? legacyQueueState->expand() : syntalk::LegacyQueueState{};
    if (wordPauseMs > 1000 || sentencePauseMs > 1000 || paragraphPauseMs > 1000 || inflection > 100 ||
        flags > (fullQueue ? maximumSpeechFlags | absoluteWordOffsets : maximumSpeechFlags) ||
        !(independentPitchFactor >= 0.125f && independentPitchFactor <= 8.0f) ||
        !validState(state) ||
        queue.bufferedBytes < -1 || queue.bufferedBytes > static_cast<std::int32_t>(syntalk::legacyAudioBufferBytes) ||
        (fullQueue && fullQueue->speech.pendingRepetition > INT32_MAX - maxTextLength) ||
        queue.pendingRepetition > INT32_MAX - maxTextLength ||
        queue.pendingInteger > 1999999999u ||
        queue.pendingPair > 0x7ffffu ||
        (queue.planSpeed && (queue.planSpeed < 40 || queue.planSpeed > 200)) ||
        (queue.parserIterations & ~syntalk::legacyQueueCursorFlags) >= syntalk::legacyPlanIterationLimit ||
        (questionLead && ((*questionLead & syntalk::questionLeadMask) >
            static_cast<unsigned>(syntalk::PolishQuestionLead::adverbialPreface) ||
            (*questionLead >> syntalk::choiceStateShift) > static_cast<unsigned>(syntalk::PolishChoiceState::perceptualPrompt)))) {
        return 1;
    }
    if (cadence && cadence->length && (cadence->length > 15435 || cadence->accent >= cadence->length ||
        cadence->remaining > INT64_MAX || cadence->onset < -static_cast<std::int64_t>(cadence->length) ||
        cadence->onset > static_cast<std::int64_t>(cadence->remaining) || cadence->cents < -23500 ||
        cadence->cents > 21500 || cadence->accentCents < -6000 || cadence->accentCents > 10000)) return 1;
    auto options = speechOptions(wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection, flags);
    options.absoluteSourceOffsets = (flags & absoluteWordOffsets) != 0;
    return render(handle, text, length, sink, context, options, bookmark, questionLead, wordBoundary, linkedAudio,
        settingsDialog, unitBoundary, state, spokenLength, cadence, changePitch, independentPitchFactor,
        legacyQueueState, fullQueue);
}

extern "C" int __cdecl SynTalkRenderWithLookaheadV6(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength, AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs,
    unsigned sentencePauseMs, unsigned paragraphPauseMs, unsigned inflection, unsigned flags,
    unsigned* questionLead, WordSink wordBoundary, WordSink linkedAudio, DialogSink settingsDialog,
    UnitSink unitBoundary, SpeechState* state, CadenceState* cadence, PitchTransform changePitch,
    float independentPitchFactor, QueueState* legacyQueueState) noexcept
{
    return renderWithQueue(handle, text, length, spokenLength, sink, bookmark, context, wordPauseMs,
        sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio,
        settingsDialog, unitBoundary, state, cadence, changePitch, independentPitchFactor, legacyQueueState, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithLookaheadV7(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength, AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs,
    unsigned sentencePauseMs, unsigned paragraphPauseMs, unsigned inflection, unsigned flags,
    unsigned* questionLead, WordSink wordBoundary, WordSink linkedAudio, DialogSink settingsDialog,
    UnitSink unitBoundary, SpeechState* state, CadenceState* cadence, PitchTransform changePitch,
    float independentPitchFactor, WindowsQueue* queue) noexcept
{
    return renderWithQueue(handle, text, length, spokenLength, sink, bookmark, context, wordPauseMs,
        sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio,
        settingsDialog, unitBoundary, state, cadence, changePitch, independentPitchFactor, nullptr, queue);
}

extern "C" int __cdecl SynTalkRenderWithLookaheadV5(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead, WordSink wordBoundary,
    WordSink linkedAudio, DialogSink settingsDialog, UnitSink unitBoundary, SpeechState* state, CadenceState* cadence,
    PitchTransform changePitch, float independentPitchFactor) noexcept
{
    return SynTalkRenderWithLookaheadV6(handle, text, length, spokenLength, sink, bookmark, context, wordPauseMs,
        sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio, settingsDialog,
        unitBoundary, state, cadence, changePitch, independentPitchFactor, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithLookaheadV4(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength, AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs,
    unsigned sentencePauseMs, unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead,
    WordSink wordBoundary, WordSink linkedAudio, DialogSink settingsDialog, UnitSink unitBoundary, SpeechState* state,
    CadenceState* cadence, PitchTransform changePitch) noexcept
{
    return SynTalkRenderWithLookaheadV5(handle, text, length, spokenLength, sink, bookmark, context, wordPauseMs,
        sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio, settingsDialog,
        unitBoundary, state, cadence, changePitch, 1.0f);
}

extern "C" int __cdecl SynTalkRenderWithLookaheadV3(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength, AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs,
    unsigned sentencePauseMs, unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead,
    WordSink wordBoundary, WordSink linkedAudio, DialogSink settingsDialog, UnitSink unitBoundary, SpeechState* state,
    CadenceState* cadence) noexcept
{
    return SynTalkRenderWithLookaheadV4(handle, text, length, spokenLength, sink, bookmark, context, wordPauseMs,
        sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio, settingsDialog,
        unitBoundary, state, cadence, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithLookaheadV2(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength, AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs,
    unsigned sentencePauseMs, unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead,
    WordSink wordBoundary, WordSink linkedAudio, DialogSink settingsDialog, UnitSink unitBoundary, SpeechState* state) noexcept
{
    return SynTalkRenderWithLookaheadV3(handle, text, length, spokenLength, sink, bookmark, context, wordPauseMs,
        sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio, settingsDialog,
        unitBoundary, state, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithLookahead(const void* handle, const wchar_t* text, unsigned length,
    unsigned spokenLength, AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs,
    unsigned sentencePauseMs, unsigned paragraphPauseMs, unsigned inflection, unsigned flags,
    unsigned* questionLead, WordSink wordBoundary, WordSink linkedAudio, DialogSink settingsDialog,
    UnitSink unitBoundary, LegacySpeechState* state) noexcept
{
    auto expanded = state ? state->expand() : SpeechState{};
    const auto status = SynTalkRenderWithLookaheadV2(handle, text, length, spokenLength, sink, bookmark, context,
        wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary,
        linkedAudio, settingsDialog, unitBoundary, state ? &expanded : nullptr);
    if (status == 0 && state) *state = LegacySpeechState::from(expanded);
    return status;
}

extern "C" int __cdecl SynTalkRenderWithState(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead, WordSink wordBoundary,
    WordSink linkedAudio, DialogSink settingsDialog, UnitSink unitBoundary, LegacySpeechState* state) noexcept
{
    return SynTalkRenderWithLookahead(handle, text, length, length, sink, bookmark, context, wordPauseMs,
        sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio,
        settingsDialog, unitBoundary, state);
}

extern "C" int __cdecl SynTalkRenderWithUnits(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead, WordSink wordBoundary,
    WordSink linkedAudio, DialogSink settingsDialog, UnitSink unitBoundary) noexcept
{
    return SynTalkRenderWithState(handle, text, length, sink, bookmark, context, wordPauseMs, sentencePauseMs,
        paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio, settingsDialog, unitBoundary, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithControls(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead, WordSink wordBoundary,
    WordSink linkedAudio, DialogSink settingsDialog) noexcept
{
    return SynTalkRenderWithUnits(handle, text, length, sink, bookmark, context, wordPauseMs, sentencePauseMs,
        paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio, settingsDialog, nullptr);
}

namespace {

template<typename Receive>
int scanSentences(const void* handle, const wchar_t* text, unsigned length, unsigned flags,
    int linkedAudio, int settingsDialog, Receive receive, SpeechState* state) noexcept
{
    if (!handle || !text || length > maxTextLength || flags > maximumSpeechFlags || !validState(state)) return 1;
    if (!length) return 0;
    try {
        const auto& runtime = *static_cast<const Runtime*>(handle);
        const auto options = speechOptions(0, 0, 0, 0, flags);
        std::vector<SourceRange> sourceRanges;
        const auto encoded = encodeText(text, length, length, &sourceRanges, options.legacyUnicodeConversion);
        return syntalk::scanPolishSentences(runtime.voices.front(), encoded, &runtime.dictionary, options,
            [&](std::size_t start, std::size_t end, bool terminated, const SpeechState& initial) {
                const auto after = end ? sourceRanges[end - 1].end : 0;
                const auto first = start == end ? after : sourceRanges[start].start;
                return receive(first, after, terminated, initial) != 0;
            }, linkedAudio != 0, settingsDialog != 0, state) ? 0 : 3;
    } catch (...) {
        return 2;
    }
}

} // namespace

extern "C" int __cdecl SynTalkScanSentenceStates(const void* handle, const wchar_t* text, unsigned length,
    unsigned flags, int linkedAudio, int settingsDialog, SentenceStateSink receive, void* context,
    LegacySpeechState* state) noexcept
{
    if (!receive) return 1;
    auto expanded = state ? state->expand() : SpeechState{};
    const auto status = scanSentences(handle, text, length, flags, linkedAudio, settingsDialog,
        [&](unsigned start, unsigned end, bool terminated, const SpeechState& initial) {
            const auto prior = LegacySpeechState::from(initial);
            return receive(start, end, terminated, &prior, context);
        }, state ? &expanded : nullptr);
    if (status == 0 && state) *state = LegacySpeechState::from(expanded);
    return status;
}

extern "C" int __cdecl SynTalkScanSentenceStatesV2(const void* handle, const wchar_t* text, unsigned length,
    unsigned flags, int linkedAudio, int settingsDialog, SentenceStateSinkV2 receive, void* context,
    SpeechState* state) noexcept
{
    if (!receive) return 1;
    return scanSentences(handle, text, length, flags, linkedAudio, settingsDialog,
        [&](unsigned start, unsigned end, bool terminated, const SpeechState& initial) {
            return receive(start, end, terminated, &initial, context);
        }, state);
}

extern "C" int __cdecl SynTalkScanSentencesWithState(const void* handle, const wchar_t* text, unsigned length,
    unsigned flags, int linkedAudio, int settingsDialog, SentenceSink receive, void* context,
    LegacySpeechState* state) noexcept
{
    if (!receive) return 1;
    std::pair callback{receive, context};
    return SynTalkScanSentenceStates(handle, text, length, flags, linkedAudio, settingsDialog,
        [](unsigned start, unsigned end, int terminated, const LegacySpeechState*, void* data) {
            const auto& target = *static_cast<std::pair<SentenceSink, void*>*>(data);
            return target.first(start, end, terminated, target.second);
        }, &callback, state);
}

extern "C" int __cdecl SynTalkScanSentences(const void* handle, const wchar_t* text, unsigned length,
    unsigned flags, int linkedAudio, int settingsDialog, SentenceSink receive, void* context) noexcept
{
    return SynTalkScanSentencesWithState(handle, text, length, flags, linkedAudio, settingsDialog, receive, context, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithLinkedAudio(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead, WordSink wordBoundary,
    WordSink linkedAudio) noexcept
{
    return SynTalkRenderWithControls(handle, text, length, sink, bookmark, context,
        wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, linkedAudio,
        nullptr);
}

extern "C" int __cdecl SynTalkRenderWithEvents(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead, WordSink wordBoundary) noexcept
{
    return SynTalkRenderWithLinkedAudio(handle, text, length, sink, bookmark, context,
        wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, wordBoundary, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithContext(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags, unsigned* questionLead) noexcept
{
    return SynTalkRenderWithEvents(handle, text, length, sink, bookmark, context,
        wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection, flags, questionLead, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithOptionsAndBookmarks(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, BookmarkSink bookmark, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags) noexcept
{
    return SynTalkRenderWithContext(handle, text, length, sink, bookmark, context,
        wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection, flags, nullptr);
}

extern "C" int __cdecl SynTalkRenderWithOptions(const void* handle, const wchar_t* text, unsigned length,
    AudioSink sink, void* context, unsigned wordPauseMs, unsigned sentencePauseMs,
    unsigned paragraphPauseMs, unsigned inflection, unsigned flags) noexcept
{
    return SynTalkRenderWithOptionsAndBookmarks(handle, text, length, sink, nullptr, context,
        wordPauseMs, sentencePauseMs, paragraphPauseMs, inflection, flags);
}
