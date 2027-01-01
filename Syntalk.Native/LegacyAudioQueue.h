#pragma once

#include "PolishGraphemes.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace syntalk {

inline constexpr std::size_t legacyAudioBufferBytes = 65536;
inline constexpr std::uint32_t legacyPlanIterationLimit = 2048;
inline constexpr std::uint32_t legacyQueueSeparatorPending = 1u << 31;
inline constexpr std::uint32_t legacyQueueTerminalMarkShift = 29;
inline constexpr std::uint32_t legacyQueueTerminalMarkMask = 3u << legacyQueueTerminalMarkShift;
inline constexpr std::uint32_t legacyQueueHasContent = 1u << 28;
inline constexpr std::uint32_t legacyQueueUppercaseLead = 1u << 27;
inline constexpr std::uint32_t legacyQueueCursorFlags =
    legacyQueueSeparatorPending | legacyQueueTerminalMarkMask | legacyQueueHasContent |
    legacyQueueUppercaseLead;

struct LegacyQueueState {
    // A negative value abandons the current plan; positive values keep its open buffer size.
    std::int32_t bufferedBytes = 0;
    // The high bits record the open plan's content and separators already handled before a fragment boundary.
    std::uint32_t parserIterations = 0;
    // RmS uses the speed at the start of the open plan, even after an inline pitch change.
    std::uint16_t planSpeed = 0;
    // Bytes already spoken as part of a token starting in an earlier fragment.
    std::size_t consumedLookahead = 0;
    // The destination receives an end marker only after a nonempty speech buffer.
    bool emittedSpeech = false;
    // A separator at the end of an expansion can terminate the entire input.
    bool endedByReplacement = false;
    std::size_t sourceBase = 0;
    // Bounded lookahead can end inside a run of letters or digits.
    std::size_t pendingRepetition = 0;
    bool repeatingPair = false;
    bool continuingDigits = false;
    // Decimal digits with a leading 1 to preserve zeros until the parser
    // can decide whether to read a number or a sequence of digits.
    std::uint32_t pendingInteger = 0;
    // At most seven bytes of an unconfirmed two-character repetition.
    std::uint32_t pendingPair = 0;
    bool continuingIy = false;
    bool ringingStartsWithY = false;
    std::uint32_t ringingPhase = 0;
    // Keep incomplete words until their pronunciation and initial sound are known.
    std::string pendingPrefix;
    bool markedIyNext = false;
    // The destination protocol uses absolute positions even for a token
    // whose first byte was supplied in a previous call.
    std::size_t pendingTokenStart = 0;
    // The following token can affect stress and the placement of silent
    // layout. Keep the preceding units until that token is known.
    struct DeferredWord {
        std::vector<std::uint16_t> units;
        std::size_t offset;
        bool space;
        bool clitic;
        std::size_t sourceStart = 0;
        std::size_t sourceLength = 0;
        bool suppressSourceMarker = false;
        PolishWordMode mode = PolishWordMode::ordinary;
        int control = 0;
        int controlValue = 0;
    };
    std::vector<DeferredWord> pendingWords;
    bool canDeferWords = true;
    // Hosts that commit speech per fragment can opt out of plan buffering.
    bool bufferOpenPlans = true;
    // Uncommitted prosody can depend on a rhythm command later in the plan.
    // Keep only bytes supplied for speech, never the caller's preview.
    std::string pendingPlan;
    std::size_t nextPlanScan = 0;
    // A repetition at the next token can inherit the previous word's marker.
    std::size_t pendingWordMarker = std::string_view::npos;
};

enum class LegacyAudioWordKind { speech, pause, control };

struct LegacyAudioWord {
    std::size_t bytes;
    LegacyAudioWordKind kind;
};

struct LegacyAudioBuffer {
    std::size_t bytes;
    std::size_t nextWord;
    bool endedWithPause;
    bool blockedByLimit;
};

// Measure a buffer before emitting PCM or events. Control changes may affect the next measurement.
template<typename InspectWord, typename ApplyControl>
LegacyAudioBuffer nextLegacyAudioBuffer(std::size_t first, std::size_t wordCount,
    const InspectWord& inspectWord, const ApplyControl& applyControl, std::size_t bytes = 0,
    bool hasPrefix = false)
{
    auto index = first;
    bool endedWithPause = false;
    bool blockedByLimit = false;
    for (; index < wordCount; ++index) {
        const auto word = inspectWord(index);
        if (word.kind == LegacyAudioWordKind::control) {
            if (bytes != 0) break;
            applyControl(index);
            continue;
        }
        // The first word is accepted in full, even if it is longer than the buffer limit.
        if ((hasPrefix || bytes || index != first) && word.bytes > legacyAudioBufferBytes - bytes) {
            blockedByLimit = true;
            break;
        }
        bytes += word.bytes;
        if (word.kind == LegacyAudioWordKind::pause || bytes > legacyAudioBufferBytes) {
            endedWithPause = word.kind == LegacyAudioWordKind::pause;
            ++index;
            break;
        }
    }
    // A zero-size buffer leaves the cursor in place. A complete plan then abandons its remaining words.
    return {bytes, bytes ? index : first, endedWithPause, blockedByLimit};
}

} // namespace syntalk
