#pragma once

#include "LegacyAudioQueue.h"
#include "PolishCalendar.h"
#include "PolishNumbers.h"
#include "SalsVoice.h"

#include <span>
#include <string>
#include <string_view>

namespace syntalk {

class PolishDictionary;

enum class PolishQuestionLead : unsigned {
    unknown, interrogative, other, preposition, introductoryClause, ambiguousLead, ambiguousClause,
    afterAmbiguousClause, conversationalPreface, prefaceIn, prefaceInSuch, prefaceInAny, prefaceAddressTitle, afterOpenColon,
    adverbialPreface
};

enum class PolishChoiceState : unsigned {
    initial, firstOption, dependent, awaitingOption, alternative, introductoryClause, ambiguousLead, ambiguousClause,
    prefaceIn, prefaceInSuch, prefaceInAny, perceptualPrompt
};

inline constexpr unsigned choiceStateShift = 8;
inline constexpr unsigned questionLeadMask = (1u << choiceStateShift) - 1;
// The historical queue reports the bank unit ID, including pauses 106 through 110.
// The ID is zero for added silence without a corresponding unit in the voice.
using PolishUnitSink = std::function<bool(std::uint16_t id, std::size_t samples, bool stressed)>;
using PolishSourceMarkerSink = std::function<bool(std::size_t offset)>;
// Raw destination codes in playback order, including bookmarks and the final 0x5ffff.
using PolishDestinationSink = std::function<bool(std::uint32_t code)>;

// Positions are measured in neutral bank samples, relative to the next fragment.
struct PolishCadenceContinuation {
    std::int64_t onset = 0;
    std::uint64_t remaining = 0;
    std::uint32_t length = 0;
    std::uint32_t accent = 0;
    std::int32_t cents = 0;
    std::int32_t accentCents = 0;
    std::uint32_t mark = 0;
};

enum class PolishSpeechOverride : std::uint32_t { profile, enabled, disabled };
enum class PolishAbbreviationContext : std::uint32_t {
    phraseStart, ordinary, uppercaseLead, afterSentenceSeparator, afterFinalPeriod,
    afterFinalQuestion, afterFinalExclamation, beforeParagraph, beforeLineBreak, afterLineBreak
};

struct PolishSpeechState {
    std::uint32_t pitch = 0;
    std::uint32_t gain = 65536;
    PolishSpeechOverride fluent = PolishSpeechOverride::profile;
    PolishSpeechOverride colloquial = PolishSpeechOverride::profile;
    std::uint32_t readCharacters = 0;
    PolishAbbreviationContext abbreviationContext = PolishAbbreviationContext::phraseStart;
};

using PolishSentenceSink = std::function<bool(std::size_t start, std::size_t end, bool terminated,
    const PolishSpeechState& initialState)>;

struct PolishPlanBoundary {
    std::size_t sourceEnd;
    std::size_t wordEnd;
    bool iterationLimit = false;
    bool endOfInput = false;
    std::size_t separatorEnd = std::string_view::npos;
    // A boundary inside a dictionary expansion belongs to the fragment
    // containing the first byte of the original token.
    std::size_t replacementStart = std::string_view::npos;
};

enum class PolishIyReading : unsigned char { legacy, ringing, letters };
enum class PolishRepetitionReading : unsigned char { count, individual, ordinary };
inline constexpr char standaloneIyMarker = '\x17';

struct PolishSpeechOptions {
    unsigned wordPauseMs = 0;
    unsigned sentencePauseMs = 0;
    unsigned paragraphPauseMs = 0;
    unsigned inflection = 0;
    bool separateDigits = false;
    PolishRepetitionReading repetitions = PolishRepetitionReading::count;
    PolishClockFormat clock;
    bool fluentSpeech = true;
    bool convertDates = true;
    bool convertTimes = true;
    bool readPunctuation = false;
    bool readSeparators = false;
    bool symbolsProcessed = false;
    bool continuesUtterance = false;
    std::optional<PolishDateFormat> systemDate;
    bool colloquialPronunciation = true;
    bool convertAbbreviations = true;
    bool convertAddresses = true;
    bool convertEmoticons = true;
    bool spellCharacters = false;
    bool useExternalDictionary = true;
    bool contextualAbbreviations = true;
    PolishIyReading iyReading = PolishIyReading::legacy;
    bool markedIyOnly = false;
    bool legacyAudioQueue = true;
    // Raw CP1250 has no UTF-16 adapter escape for vulgar fractions.
    bool legacyUnicodeConversion = true;
    PolishDecimalReading decimals = PolishDecimalReading::legacy;
    // ConvertNumber=No still recognizes dates, times and repeated digits.
    bool legacyDigitConversion = true;
    // The historical renderer queues linked audio before the speech in its plan.
    bool legacyLinkedAudioOrder = true;
    // Parse Dlg and Wav even when the host supplies no dialog or recording callback.
    bool legacyControlTags = true;
    // Historical host volume. The mono renderer uses the low 16 bits.
    std::uint32_t initialVolume = 65535;
    // The UTF-16 adapters use FF as a paragraph boundary.
    bool interpretFormFeed = false;
    // Report source markers and word ranges relative to the utterance.
    // A word deferred across a cut can start in a previous fragment.
    bool absoluteSourceOffsets = false;
};

// Length of a countable letter/digit repetition after optional opening punctuation.
[[nodiscard]] std::size_t countablePolishRepetitionEnd(std::string_view text);

[[nodiscard]] bool scanPolishSentences(const SalsVoice& voice, std::string_view text,
    const PolishDictionary* dictionary, const PolishSpeechOptions& options, const PolishSentenceSink& receive,
    bool acceptLinkedAudio, bool acceptSettingsDialog, PolishSpeechState* state = nullptr);

// Text and processing boundaries of the historical renderer.
[[nodiscard]] std::vector<PolishPlanBoundary> scanPolishPlanBoundaries(const SalsVoice& voice,
    std::string_view text, const PolishDictionary* dictionary, const PolishSpeechOptions& options = {});

// Renders ordinary Polish phrases in CP1250 with banks from prepareSalsVoice.
// The default queue preserves the original plan boundaries, pauses and discarded buffers.
[[nodiscard]] std::vector<std::int16_t> synthesizePolishPhrase(std::span<const SalsVoice> voices,
    std::string_view text, std::uint16_t pitch = 160, const PolishDictionary* dictionary = nullptr,
    const PolishSpeechOptions& options = {});

// Returns false when a receiver stops the stream. Requesting source markers selects the
// historical queue and reports its CP1250 byte offsets in PCM order, including repeated
// offsets and silent separators. Word boundaries still describe complete input tokens.
// With a persistent queue, supply the same lookahead bytes at the next call.
// Set continuesUtterance when the supplied text ends before the utterance.
// An open historical plan can wait for more context. Use absoluteSourceOffsets
// for deferred word ranges and linked recordings.
[[nodiscard]] bool streamPolishPhrase(std::span<const SalsVoice> voices, std::string_view text,
    std::uint16_t pitch, const PolishDictionary* dictionary,
    const std::function<bool(std::span<const std::int16_t>)>& receive,
    const PolishSpeechOptions& options = {}, const std::function<bool(std::uint32_t)>& bookmark = {},
    PolishQuestionLead* questionLead = nullptr,
    const std::function<bool(std::size_t, std::size_t)>& wordBoundary = {},
    const std::function<bool(std::size_t, std::size_t)>& linkedAudio = {},
    const std::function<bool()>& settingsDialog = {}, const PolishUnitSink& unitBoundary = {},
    PolishSpeechState* state = nullptr, std::size_t spokenLength = std::string_view::npos,
    PolishChoiceState* choiceState = nullptr, PolishCadenceContinuation* cadence = nullptr,
    const std::function<void(std::span<std::int16_t>)>& changePitch = {}, float independentPitchFactor = 1.0f,
    LegacyQueueState* legacyQueueState = nullptr, const PolishSourceMarkerSink& sourceMarker = {},
    const PolishDestinationSink& destinationMarker = {});

// For callers receiving CP1250 text incrementally without lookahead. Uses the
// historical queue and retains incomplete plans. Keep the banks and dictionary
// alive for the lifetime of the stream. Offsets refer to the entire utterance.
// A false return stops the stream. Start a new stream for the next utterance.
class PolishSpeechStream {
public:
    explicit PolishSpeechStream(std::span<const SalsVoice> voices, const PolishDictionary* dictionary = nullptr,
        std::uint16_t pitch = 160, const PolishSpeechOptions& options = {});

    [[nodiscard]] bool feed(std::string_view fragment, bool final,
        const std::function<bool(std::span<const std::int16_t>)>& receive,
        const std::function<bool(std::uint32_t)>& bookmark = {},
        const PolishSourceMarkerSink& sourceMarker = {}, const PolishUnitSink& unitBoundary = {},
        const std::function<bool(std::size_t, std::size_t)>& linkedAudio = {},
        const PolishDestinationSink& destinationMarker = {}, const std::function<bool()>& settingsDialog = {});

private:
    std::span<const SalsVoice> voices;
    const PolishDictionary* dictionary;
    std::uint16_t pitch;
    PolishSpeechOptions options;
    PolishSpeechState speech;
    LegacyQueueState queue;
    bool finished = false;
};

} // namespace syntalk
