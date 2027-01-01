#include "PolishSpeech.h"
#include "LegacyAudioQueue.h"
#include "PolishCalendar.h"
#include "PolishDictionary.h"
#include "PolishGraphemes.h"
#include "PolishNumbers.h"
#include "PolishText.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <utility>

namespace syntalk {
namespace {

constexpr std::uint16_t shortPause = 106;
constexpr std::uint16_t parenthesisPause = 107;
constexpr std::uint16_t commaPause = 108;
constexpr std::uint16_t sentencePause = 109;
constexpr std::uint16_t explicitPause = 110;
constexpr unsigned sampleRate = 22050;
constexpr std::uint16_t vowelFlag = 0x0004;
// The original flushes the word buffer when its length first exceeds 64 bytes.
constexpr std::size_t maxWordLength = 65;

bool startsDialogueDash(std::string_view text)
{
    const auto start = text.find_first_not_of(" \t\r\n\xa0");
    if (start == std::string_view::npos) return false;
    const auto dash = static_cast<unsigned char>(text[start]);
    return dash == 0x96 || dash == 0x97 ||
        (dash == '-' && (start + 1 == text.size() || text[start + 1] == ' ' || text[start + 1] == '\t'));
}

bool isDigit(unsigned char c) { return c >= '0' && c <= '9'; }

// FUN_10015860 recognizes C0 controls. FUN_10015900 separates tabs,
// line feeds and carriage returns from the controls skipped by the parser.
bool isSilentControl(unsigned char c)
{
    return (c >= 1 && c < '\t') || c == '\v' || (c > '\r' && c < ' ');
}

bool startsSentenceEnd(std::string_view text)
{
    return !text.empty() && std::string_view(".!?").find(text.front()) != std::string_view::npos &&
        (text.size() == 1 || text[1] == '\f' || text[1] == ' ');
}

bool needsSpelling(std::string_view word)
{
    constexpr std::string_view vowels = "aeiouy\xb9\xea\xf3";
    const auto vowel = [](unsigned char c) {
        return vowels.find(static_cast<char>(lowerPolish(c))) != std::string_view::npos;
    };
    const auto upper = [](unsigned char c) { return lowerPolish(c) != c; };
    if (word.size() == 1) {
        const auto first = lowerPolish(static_cast<unsigned char>(word.front()));
        return first != 'w' && first != 'z' && !vowel(first);
    }
    // SynTalk tests the first byte as signed before entering the abbreviation rules.
    if (static_cast<unsigned char>(word.front()) >= 0x80) return false;
    if (std::ranges::none_of(word, vowel)) return true;

    const auto lowercase = std::ranges::find_if_not(word, upper);
    if (lowercase == word.end()) return true;
    if (word.size() < 3 || lowercase == word.begin()) return false;

    // The historical abbreviation rule allows one lowercase letter in these combinations.
    const auto previous = *std::prev(lowercase);
    const auto letter = static_cast<unsigned char>(*lowercase);
    const bool allowed = letter == 'i' || letter == 'o' || letter == 'u' ||
        (previous == 'C' && letter == 'h') ||
        ((previous == 'C' || previous == 'D' || previous == 'S') && letter == 'z') ||
        (previous == 'D' && (letter == 0xbf || letter == 0x9f));
    return allowed && std::all_of(std::next(lowercase), word.end(), upper);
}

std::string_view nextWord(std::string_view text)
{
    const auto start = std::ranges::find_if(text, isPolishLetter);
    if (start == text.end()) return {};
    const auto end = std::find_if_not(start, text.end(), isPolishLetter);
    return {start, end};
}

std::string_view letterName(unsigned char letter)
{
    constexpr std::array<std::string_view, 26> names{
        "a", "be", "ce", "de", "e", "ef", "gie", "ha", "i", "jot", "ka", "el", "em",
        "en", "o", "pe", "ku", "er", "es", "te", "u", "fa\xb3", "wu", "iks", "igrek", "zet",
    };
    letter = lowerPolish(letter);
    if (letter >= 'a' && letter <= 'z') return names[letter - 'a'];
    switch (letter) {
    case 0x9c: return "e\x9c";
    case 0x9f: return "ziet";
    case 0xb3: return "e\xb3";
    case 0xb9: return "\xb9";
    case 0xbf: return "\xbf" "et";
    case 0xe6: return "ci";
    case 0xea: return "\xea";
    case 0xf1: return "e\xf1";
    case 0xf3: return "u";
    default: return {};
    }
}

bool isWordPause(std::uint16_t id)
{
    return id >= shortPause && id <= sentencePause;
}

bool startsDigitGroup(std::string_view text)
{
    return text.size() >= 4 && static_cast<unsigned char>(text.front()) == 0xa0 &&
        std::ranges::all_of(text.substr(1, 3), isDigit) && (text.size() == 4 || !isDigit(text[4]));
}

bool unfinishedNumber(std::string_view text, const PolishSpeechOptions& options)
{
    const auto digits = text.find_first_not_of("0123456789", text.starts_with('-') ? 1 : 0);
    // Long integers already stream one digit at a time. A short integer
    // can still become a decimal, an address or a calendar expression.
    if (digits == text.npos) return text.starts_with('-') && text.size() <= 10;
    if (digits >= 10) return false;
    const auto tail = text.substr(digits);
    if (tail.find_first_not_of("0123456789.,:/-\xa0") == tail.npos) return true;
    return unfinishedCalendarSuffix(text, options.convertDates, options.convertTimes);
}

// CP1250 encodes narrow and regular no-break space as the same byte.
std::string_view takeInteger(std::string_view& text, std::string& compact, bool groupDigits)
{
    const auto firstDigit = text.starts_with('-') ? 1u : 0u;
    auto end = firstDigit;
    while (end < text.size() && isDigit(text[end])) ++end;
    auto integer = text.substr(0, end);
    if (groupDigits) {
        while (startsDigitGroup(text.substr(end))) {
            if (compact.empty()) compact.assign(integer);
            compact.append(text.substr(end + 1, 3));
            end += 4;
        }
    }
    text.remove_prefix(end);
    return compact.empty() ? integer : std::string_view(compact);
}

const VulgarFraction* takeVulgarFraction(std::string_view& text, bool allowLeadingSpace = false)
{
    const auto offset = allowLeadingSpace && !text.empty() &&
        (text.front() == ' ' || static_cast<unsigned char>(text.front()) == 0xa0) ? 1u : 0u;
    if (text.size() < offset + 2 || text[offset] != vulgarFractionMarker) return nullptr;
    const auto index = static_cast<unsigned>(text[offset + 1] - 'A');
    if (index >= vulgarFractions.size()) return nullptr;
    text.remove_prefix(offset + 2);
    return &vulgarFractions[index];
}

using Units = std::vector<std::uint16_t>;

enum class VoiceControl {
    none, pause, pitch, speed, planSpeed, volume, reset, bookmark, wordRhythm, pronunciation, linkedAudio, settingsDialog, ignored
};

enum class QuestionPrefaceWord { none, standalone, in, such, any, caseNoun, situation, title, vocative };
enum class ChoiceWord { content, filler, conjunction, complementHead, perceptualPrompt, promptModifier };

struct Word {
    Units units;
    bool clitic = false;
    PolishWordMode mode = PolishWordMode::ordinary;
    bool endsPhrase = false;
    char sentenceMark = 0;
    unsigned extraPauseMs = 0;
    bool endsSymbolRepetition = false;
    VoiceControl control = VoiceControl::none;
    int controlValue = 0;
    bool uppercaseCharacter = false;
    PolishQuestionLead questionLead = PolishQuestionLead::unknown;
    std::size_t sourceStart = 0;
    std::size_t sourceLength = 0;
    bool startsQuotedSpeech = false;
    bool modifiesQuestionLead = false;
    QuestionPrefaceWord prefaceWord = QuestionPrefaceWord::none;
    ChoiceWord choiceWord = ChoiceWord::content;
    bool dashName = false;
    bool queueSpace = false;
    bool suppressSourceMarker = false;
    std::size_t markerOffset = std::string_view::npos;
    bool continuedMarker = false;
    std::size_t prefixUnits = 0;
    bool initialRingingY = false;
    bool ringingContinuation = false;
    bool alternatingIy = false;
    bool openRinging = false;
    bool layoutTab = false;
    bool spokenSpace = false;
    bool spelledAddressVowel = false;
    std::size_t deferredOffset = std::string_view::npos;
    bool waitingForToken = false;

    [[nodiscard]] bool isSilentControl() const
    {
        return control != VoiceControl::none && control != VoiceControl::pause && control != VoiceControl::linkedAudio;
    }
};

PolishQuestionLead classifyQuestionLead(std::string_view word)
{
    constexpr std::string_view interrogatives[]{
        "co", "czego", "czemu", "czym",
        "czyj", "czyja", "czyj\xb9", "czyje", "czyjego", "czyjej", "czyjemu", "czyich", "czyim", "czyimi",
        "dlaczego", "dok\xb9" "d", "gdzie", "ile", "iloma", "ilu", "jacy", "jak", "jaka", "jak\xb9",
        "jaki", "jakie", "jakich", "jakiego", "jakiej", "jakiemu", "jakim", "jakimi", "kiedy", "kim", "kogo", "komu",
        "kto", "kt\xf3" "ra", "kt\xf3" "r\xb9", "kt\xf3" "re", "kt\xf3" "r\xea" "dy", "kt\xf3" "rego",
        "kt\xf3" "rej", "kt\xf3" "remu", "kt\xf3" "ry", "kt\xf3" "rych", "kt\xf3" "rym",
        "kt\xf3" "rymi", "kt\xf3" "rzy", "odk\xb9" "d", "sk\xb9" "d",
    };
    constexpr std::string_view prepositions[]{
        "bez", "dla", "do", "ku", "mi\xea" "dzy", "na", "nad", "o", "od", "po", "pod", "ponad", "poza",
        "przed", "przez", "przy", "spod", "u", "w", "we", "wobec", "z", "za", "ze",
    };
    constexpr std::string_view conversationalOpenings[]{
        "a", "ale", "czyli", "i", "no", "to", "wi\xea" "c", "zatem",
    };
    constexpr std::string_view introductoryWords[]{
        "chocia\xbf", "cho\xe6", "gdy", "gdyby", "je\x9c" "li", "je\xbf" "eli", "mimo", "pomimo", "skoro", "zanim",
        // Common adverbial participles that can introduce a separate main question.
        // An ending alone would also match nouns such as zając and miesiąc.
        "b\xea" "d\xb9" "c", "czekaj\xb9" "c", "id\xb9" "c", "jad\xb9" "c", "le\xbf" "\xb9" "c",
        "patrz\xb9" "c", "przechodz\xb9" "c", "przyszed\xb3" "szy", "siedz\xb9" "c", "sko\xf1" "czywszy",
        "spogl\xb9" "daj\xb9" "c", "stoj\xb9" "c", "szukaj\xb9" "c", "wracaj\xb9" "c", "wyszed\xb3" "szy",
        "zako\xf1" "czywszy", "zamkn\xb9" "wszy",
    };
    if (std::ranges::find(conversationalOpenings, word) != std::end(conversationalOpenings)) {
        return PolishQuestionLead::unknown;
    }
    if (std::ranges::find(introductoryWords, word) != std::end(introductoryWords)) {
        return PolishQuestionLead::introductoryClause;
    }
    if (word == "kiedy" || word == "jak") return PolishQuestionLead::ambiguousLead;
    if (std::ranges::find(prepositions, word) != std::end(prepositions)) return PolishQuestionLead::preposition;
    return std::ranges::find(interrogatives, word) != std::end(interrogatives) ?
        PolishQuestionLead::interrogative : PolishQuestionLead::other;
}

QuestionPrefaceWord classifyQuestionPreface(std::string_view word)
{
    using Preface = QuestionPrefaceWord;
    constexpr std::string_view introductions[]{
        "dobrze", "hej", "halo", "przepraszam", "przepraszamy", "prosz\xea", "prosimy", "s\xb3" "uchaj", "s\xb3" "uchajcie",
    };
    constexpr std::string_view titles[]{"droga", "drogi", "panie", "pani", "szanowna", "szanowny"};
    constexpr std::string_view vocatives[]{
        "adamie", "anno", "doktorze", "janie", "kasiu", "kochanie", "kochani", "mamo", "mario",
        "olu", "piotrze", "profesorze", "tato", "tomaszu", "zosiu",
    };
    if (word == "w") return Preface::in;
    if (word == "takim") return Preface::such;
    if (word == "ka\xbf" "dym") return Preface::any;
    if (word == "razie") return Preface::caseNoun;
    if (word == "przypadku" || word == "wypadku") return Preface::situation;
    if (std::ranges::find(introductions, word) != std::end(introductions)) return Preface::standalone;
    if (std::ranges::find(titles, word) != std::end(titles)) return Preface::title;
    if (std::ranges::find(vocatives, word) != std::end(vocatives)) return Preface::vocative;
    return Preface::none;
}

Word makeWord(std::string_view word, bool groupWithNext = false, bool identifyQuestion = false)
{
    constexpr std::array<std::string_view, 22> clitics{
        "a", "bez", "bo", "by", "co", "czy", "dla", "do", "i", "jest", "na", "nie",
        "o", "od", "po", "przy", "to", "u", "we", "za", "ze", "\xbf" "e",
    };
    std::string lower(word);
    for (auto& c : lower) c = static_cast<char>(lowerPolish(static_cast<unsigned char>(c)));
    Word result{polishGraphemeUnits(lower), groupWithNext && std::ranges::find(clitics, lower) != clitics.end()};
    if (identifyQuestion) {
        constexpr std::string_view questionModifiers[]{
            "bardzo", "cz\xea" "sto", "daleko", "d\xb3" "ugo", "dok\xb3" "adnie", "mocno",
            "p\xf3\x9f" "no", "szybko", "wcze\x9c" "nie", "wiele",
        };
        constexpr std::string_view complementHeads[]{
            "wiem", "wiesz", "wie", "wiemy", "wiecie", "wiedz\xb9", "wiedzia\xb3" "e\x9c", "wiedzia\xb3" "a\x9c",
            "pami\xea" "tam", "pami\xea" "tasz", "pami\xea" "ta", "pami\xea" "tacie", "pami\xea" "taj",
            "powiedz", "powie", "powiesz", "powiedzcie", "powiedzie\xe6", "powiedzia\xb3", "powiedzia\xb3" "a",
            "zapytaj", "zapytasz", "zapytam", "zapytamy", "zapyta", "zapyta\xb3", "zapyta\xb3" "a", "spyta\xb3",
            "pyta", "pytam", "pytasz", "pytamy", "pytaj\xb9", "pytali", "pyta\xb3" "a", "pyta\xb3" "e\x9c",
            "sprawd\x9f", "sprawdzisz", "sprawdz\xea", "sprawdzi\xb3" "e\x9c", "sprawdzi\xb3" "a\x9c",
            "zgadnij", "zgadniesz", "zastanawiam", "zastanawiasz", "zdecyduj", "decydujesz",
            "ustal", "ustalisz", "ustalili", "zobacz", "wida\xe6", "zobaczymy",
            "\xbf" "e", "\xbf" "eby", "\xbf" "eby\x9c",
        };
        constexpr std::string_view perceptualPrompts[]{
            "sp\xf3" "jrz", "sp\xf3" "jrzcie", "zerknij", "zerknijcie", "patrz", "patrzcie",
            "popatrz", "popatrzcie", "pos\xb3" "uchaj", "pos\xb3" "uchajcie", "przyjrzyj", "przyjrzyjcie",
        };
        constexpr std::string_view promptModifiers[]{
            "jeszcze", "raz", "uwa\xbf" "nie", "dok\xb3" "adnie", "tylko", "prosz\xea", "si\xea",
        };
        result.questionLead = classifyQuestionLead(lower);
        result.modifiesQuestionLead = std::ranges::find(questionModifiers, lower) != std::end(questionModifiers);
        result.prefaceWord = classifyQuestionPreface(lower);
        if (lower == "czy") result.choiceWord = ChoiceWord::conjunction;
        else if (result.questionLead == PolishQuestionLead::unknown) result.choiceWord = ChoiceWord::filler;
        else if (std::ranges::find(complementHeads, lower) != std::end(complementHeads)) {
            result.choiceWord = ChoiceWord::complementHead;
        } else if (std::ranges::find(perceptualPrompts, lower) != std::end(perceptualPrompts)) {
            result.choiceWord = ChoiceWord::perceptualPrompt;
        } else if (std::ranges::find(promptModifiers, lower) != std::end(promptModifiers)) {
            result.choiceWord = ChoiceWord::promptModifier;
        }
    }
    return result;
}

bool appendVoiceControl(std::string_view& text, std::vector<Word>& words, bool& readCharacters, bool& groupClitics)
{
    if (startsWithTag(text, "\\rst\\")) {
        readCharacters = false;
        groupClitics = true;
        Word word{};
        word.control = VoiceControl::reset;
        words.push_back(std::move(word));
        text.remove_prefix(5);
        return true;
    }

    if (startsWithTag(text, "\\pro=")) {
        constexpr std::size_t prefixLength = 5;
        const auto end = text.find('\\', prefixLength);
        if (end == std::string_view::npos || end - prefixLength > 1) return false;
        Word word{};
        word.control = VoiceControl::pronunciation;
        word.controlValue = text[prefixLength] != '0';
        words.push_back(std::move(word));
        text.remove_prefix(std::min(text.size(), prefixLength + 2));
        return true;
    }

    const bool changesWordRhythm = startsWithTag(text, "\\rmw=");
    if (const auto length = readingControlLength(text, changesWordRhythm ? "\\rmw=" : "\\rms=")) {
        const bool enabled = text[5] != '0';
        if (changesWordRhythm) {
            groupClitics = !enabled;
            Word word{};
            word.control = VoiceControl::wordRhythm;
            word.controlValue = enabled;
            words.push_back(std::move(word));
        } else {
            readCharacters = enabled;
        }
        text.remove_prefix(length);
        return true;
    }

    constexpr std::array tags{
        std::pair{"\\pau=", VoiceControl::pause}, std::pair{"\\pit=", VoiceControl::pitch},
        std::pair{"\\spd=", VoiceControl::speed}, std::pair{"\\vol=", VoiceControl::volume},
        std::pair{"\\mrk=", VoiceControl::bookmark},
    };
    const auto tag = std::ranges::find_if(tags, [&](const auto& entry) { return startsWithTag(text, entry.first); });
    if (tag == tags.end()) return false;
    std::size_t maxLength = 5;
    if (tag->second == VoiceControl::pitch || tag->second == VoiceControl::speed) maxLength = 3;
    if (tag->second == VoiceControl::bookmark) maxLength = std::string_view::npos;
    const auto [length, value] = readNumericControl(text, maxLength, tag->second == VoiceControl::pause);
    if (!length) return false;

    Word word{};
    word.control = tag->second;
    word.controlValue = value;
    if (word.control == VoiceControl::pause) word.units.push_back(explicitPause);
    words.push_back(std::move(word));
    text.remove_prefix(length);
    return true;
}

std::size_t explicitPauseSamples(int value, std::uint32_t recordingRate)
{
    // SynTalk 1.6 accepts milliseconds or a negative number of PCM samples.
    if (value < 0) return static_cast<std::size_t>(-value);
    constexpr int maxMilliseconds = 60000;
    return static_cast<std::size_t>(static_cast<std::uint64_t>(std::min(value, maxMilliseconds)) * recordingRate / 1000);
}

std::size_t wordPauseSamples(std::uint16_t unit, std::uint16_t pitch, const SalsVoice& voice)
{
    const auto& pauses = voice.pauseMs;
    const auto duration = unit == shortPause ? pauses.p003 : unit == parenthesisPause ? pauses.p010 :
        unit == commaPause ? pauses.p050 : pauses.p100;
    // FUN_1000c900 clamps the duration, rounds to samples and clears the low four bits.
    const auto milliseconds = std::clamp(duration, 1u, 10000u);
    const auto aligned = ((static_cast<std::uint64_t>(milliseconds) * voice.sourceSampleRate + 500u) / 1000u) & ~15ull;
    // SynTalk stores the multiplier as a float, then truncates the wide division result.
    const float multiplier = pitch * 0.00625f;
    return static_cast<std::size_t>(aligned / static_cast<double>(multiplier));
}

std::uint32_t voiceControlGain(std::uint32_t value)
{
    const auto level = static_cast<std::uint16_t>(value);
    if (level >= 60000) return 65536;
    const int steps = ((level >> 8) - 255) * 30 / 255;
    return static_cast<std::uint32_t>(65536 * std::pow(10.0, steps * 0.05));
}

bool applySpeechState(const Word& word, PolishSpeechState& state, int planSpeed = 80, std::uint16_t hostPitch = 160)
{
    switch (word.control) {
    case VoiceControl::ignored:
        return true;
    case VoiceControl::pitch:
        state.pitch = std::clamp(word.controlValue, 80, 400);
        return true;
    case VoiceControl::speed:
        state.pitch = 2 * std::clamp(word.controlValue, 40, 200);
        return true;
    case VoiceControl::planSpeed:
        state.pitch = 2 * std::clamp(planSpeed + word.controlValue, 40, 200);
        return true;
    case VoiceControl::volume:
        state.gain = voiceControlGain(word.controlValue);
        return true;
    case VoiceControl::reset:
        // FUN_100127e0 resets the engine to speed 80 even after a host PitchSet.
        state.pitch = hostPitch == 160 ? 0 : 160;
        state.gain = 65536;
        state.fluent = PolishSpeechOverride::enabled;
        state.colloquial = PolishSpeechOverride::enabled;
        return true;
    case VoiceControl::wordRhythm:
        state.fluent = word.controlValue ? PolishSpeechOverride::disabled : PolishSpeechOverride::enabled;
        return true;
    case VoiceControl::pronunciation:
        state.colloquial = word.controlValue ? PolishSpeechOverride::enabled : PolishSpeechOverride::disabled;
        return true;
    default:
        return false;
    }
}

Word makePhoneticWord(const SalsVoice& voice, std::string_view transcription)
{
    Word word{{}, false, PolishWordMode::phonetic};
    const auto isUnitCharacter = [](unsigned char ch) { return isPolishLetter(ch) || isDigit(ch) || ch == '_'; };
    while (word.units.size() < 255) {
        const auto next = std::ranges::find_if_not(transcription, isUnitCharacter);
        const auto length = next == transcription.end() ? transcription.size() :
            static_cast<std::size_t>(next - transcription.begin());
        const auto name = transcription.substr(0, length);
        if (name == "p003") word.units.push_back(shortPause);
        else if (name == "p010") word.units.push_back(parenthesisPause);
        else if (name == "p050") word.units.push_back(commaPause);
        else if (name == "p100") word.units.push_back(sentencePause);
        else {
            const auto unit = std::ranges::find(voice.units, name, &SalsUnit::name);
            word.units.push_back(unit == voice.units.end() ? 111 : unit->id);
        }
        if (next == transcription.end()) break;
        transcription.remove_prefix(length + 1);
    }
    return word;
}

std::size_t repeatedTokenSize(std::string_view text, std::size_t& count, bool readSeparators = false,
    std::size_t continuedWidth = 0)
{
    if (text.size() < (continuedWidth ? continuedWidth : 4)) return 0;
    const auto first = static_cast<unsigned char>(text.front());
    constexpr std::string_view whitespace = " \t\r\n\xa0";
    const auto space = [&](char c) { return whitespace.find(c) != std::string_view::npos; };
    if (continuedWidth == 1 || (!continuedWidth &&
            std::ranges::all_of(text.substr(1, 3), [&](char c) { return c == text.front(); }))) {
        const auto end = text.find_first_not_of(text.front());
        count = end == std::string_view::npos ? text.size() : end;
        const bool speakable = readSeparators || !space(text.front());
        return speakable && (continuedWidth || count >= (isDigit(first) ? 8u : 4u)) ? 1 : 0;
    }
    if ((!continuedWidth && text.size() < 8) || (isDigit(first) && isDigit(text[1])) ||
        (space(text.front()) && space(text[1]) && !readSeparators)) return 0;
    const auto pair = text.substr(0, 2);
    count = 1;
    while (text.substr(count * 2, 2) == pair) ++count;
    return continuedWidth || count >= 4 ? 2 : 0;
}

std::size_t alternatingIyLength(std::string_view text)
{
    const auto first = lowerPolish(static_cast<unsigned char>(text.front()));
    if (first != 'i' && first != 'y') return 0;
    auto expected = first;
    std::size_t length = 0;
    while (length < text.size() && lowerPolish(static_cast<unsigned char>(text[length])) == expected) {
        expected = expected == 'i' ? 'y' : 'i';
        ++length;
    }
    if (length < 2) return 0;
    if (length < text.size()) {
        const auto next = static_cast<unsigned char>(text[length]);
        if (isPolishLetter(next) || isDigit(next) || next == '_' || next == '@') return 0;
    }
    return length;
}

std::size_t threeDotSpan(std::string_view text)
{
    std::size_t end = 1;
    for (unsigned count = 1; count < 3; ++count) {
        end = text.find_first_not_of(' ', end);
        if (end == std::string_view::npos || text[end++] != '.') return 0;
    }
    const auto next = text.find_first_not_of(' ', end);
    return next != std::string_view::npos && text[next] == '.' ? 0 : end;
}

std::size_t periodSuffix(std::string_view text, bool readSeparators = false)
{
    const auto length = std::min(text.find_first_not_of(".!? \t\r\n"), text.size());
    return readSeparators || text.substr(0, length).find_first_of(".!?") != std::string_view::npos ? length : 0;
}

std::size_t legacyPlanSeparatorSuffix(std::string_view text)
{
    std::size_t length = 0;
    while (length < text.size()) {
        const auto ch = static_cast<unsigned char>(text[length]);
        if (!(ch > 0 && ch <= ' ') && std::string_view(".!?").find(ch) == std::string_view::npos) break;
        ++length;
    }
    return length;
}

std::size_t directPlanSeparatorSuffix(std::string_view text)
{
    // Keep an explicit paragraph boundary supplied by the adapter.
    return legacyPlanSeparatorSuffix(text.substr(0, text.find('\f')));
}

PolishAbbreviationContext contextAfterPlanSeparator(std::string_view text)
{
    // A nonbreaking space remains on the input tape and consumes the leading context.
    return text.starts_with('\xa0') ? PolishAbbreviationContext::ordinary : PolishAbbreviationContext::phraseStart;
}

std::string_view builtinPunctuationName(unsigned char character);

std::string_view repeatedSymbolName(char c)
{
    if (c == '.') return "kropka";
    if (c == ',') return "przecinek";
    if (c == '-') return "minus";
    if (c == ' ') return "spacja";
    if (c == '\t') return "tabulacja";
    if (c == '\n') return "nowa linia";
    if (c == '|') return "pa\xb3" "ka";
    const auto letter = static_cast<unsigned char>(c);
    if (isPolishLetter(letter)) {
        if (lowerPolish(letter) != letter) return {};
        switch (letter) {
        case 0xb9: return "\xb9";
        case 0xe6: return "\xe6" "e";
        case 0xea: return "\xea";
        case 0xf3: return "u";
        default: return letterName(letter);
        }
    }
    // Both RmS and the repetition reader use the internal character table.
    // A symbol with a prose dictionary entry may have no spoken name here.
    return builtinPunctuationName(letter);
}

void appendSpokenPunctuation(std::vector<Word>& words, char symbol)
{
    words.push_back({{commaPause}});
    words.push_back(makeWord(symbol == '.' ? "kropka" : "przecinek"));
    words.push_back({{commaPause}, false, PolishWordMode::ordinary, symbol == '.'});
}

std::size_t appendEmoticon(std::string_view text, std::vector<Word>& words)
{
    using Reading = std::pair<std::string_view, std::string_view>;
    constexpr std::array readings{
        Reading{":-)", "u\x9c" "miechlnik"}, Reading{":)", "u\x9c" "miechlnik"},
        Reading{":-(", "smutecznik"}, Reading{";-)", "przymr\xf3\xbf" "lnik"},
        Reading{";)", "przymr\xf3\xbf" "lnik"}, Reading{"[:|", "pochmurnik"},
        Reading{":-O", "wykrzyklnik"}, Reading{":-|", "pow\x9c" "ci\xb9glnik"},
        Reading{":-V", "recytalnik"},
    };
    for (const auto& [symbol, reading] : readings) {
        if (!text.starts_with(symbol)) continue;
        if (text.size() > symbol.size() && std::string_view(" .!?\t\r\n\f").find(text[symbol.size()]) ==
                std::string_view::npos) continue;
        words.push_back(makeWord(reading));
        return symbol.size();
    }
    return 0;
}

void markSentence(std::vector<Word>& words, char mark, const PolishSpeechOptions& options)
{
    if (options.inflection || options.sentencePauseMs) {
        words.push_back({{}, false, PolishWordMode::ordinary, false, mark, options.sentencePauseMs});
    }
}

std::size_t dottedAddressLength(std::string_view text)
{
    std::size_t end = 0;
    for (unsigned group = 0; group < 4; ++group) {
        const auto first = end;
        while (end < text.size() && isDigit(text[end])) ++end;
        if (end == first) return 0;
        if (group < 3) {
            if (end == text.size() || text[end] != '.') return 0;
            ++end;
        }
    }
    return end;
}

bool isAsciiLetter(unsigned char value)
{
    return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z');
}

std::size_t domainNameLength(std::string_view host)
{
    const auto alphanumeric = [](unsigned char c) { return isAsciiLetter(c) || isDigit(c); };
    std::size_t start = 0;
    while (start < host.size() && alphanumeric(host[start])) {
        auto end = start + 1;
        while (end < host.size() && (alphanumeric(host[end]) || host[end] == '-')) ++end;
        while (host[end - 1] == '-') --end;
        if (end < host.size() && host[end] == '.' && end + 1 < host.size() && alphanumeric(host[end + 1])) {
            start = end + 1;
        } else {
            return isAsciiLetter(host[start]) ? end : 0;
        }
    }
    return 0;
}

std::size_t appendInternetAddress(std::string_view text, const PolishDictionary* dictionary, std::vector<Word>& words,
    bool symbolsProcessed, bool groupClitics, std::size_t sourceStart, bool allowLocalPunctuation)
{
    constexpr std::array suffixes{".arpa", ".com", ".edu", ".gov", ".int", ".mil", ".nato", ".net", ".org"};
    constexpr std::array schemes{"http://", "https://", "ftp://", "mailto:", "news:"};
    const auto scheme = std::ranges::find_if(schemes, [text](std::string_view prefix) { return text.starts_with(prefix); });
    const std::string_view prefix = scheme == schemes.end() ? std::string_view{} : *scheme;
    const auto schemeLength = prefix.size();
    const bool web = prefix == "http://" || prefix == "https://";
    const auto token = text.substr(0, text.find_first_of(" \t\r\n\v\f<>\"[]{}"));
    const auto atInToken = token.find('@');
    const auto localInToken = token.substr(0, atInToken);
    const bool hasLocalPart = !symbolsProcessed && !web && atInToken != std::string_view::npos;
    // FUN_1001ee20 accepts punctuation in the user name. The host scanner
    // stops at the same characters when they occur after the @.
    // Parentheses and the password separator belong to the address even
    // when the adapter reports separate word ranges at sentence breaks.
    const auto localSeparators = allowLocalPunctuation ? "!?;,():" : "():";
    const bool scanAcrossLocalPunctuation = hasLocalPart &&
        localInToken.find_first_of(localSeparators, schemeLength) != std::string_view::npos;
    auto address = scanAcrossLocalPunctuation ? token :
        text.substr(0, text.find_first_of(web ? " \t\r\n\v\f()[]{}<>\"" : " \t\r\n\v\f,;()[]{}<>\""));
    while (!address.empty() && std::string_view(".!?").find(address.back()) != std::string_view::npos) {
        address.remove_suffix(1);
    }
    auto authority = address.substr(schemeLength);
    const auto firstHostByte = scanAcrossLocalPunctuation ? atInToken - schemeLength + 1 : 0;
    authority = authority.substr(0, authority.find_first_of("/?#,;()", firstHostByte));
    auto authorityEnd = schemeLength + authority.size();
    if (authorityEnd < address.size() && std::string_view(",;()").find(address[authorityEnd]) != std::string_view::npos) {
        address = address.substr(0, authorityEnd);
    }
    const auto at = web ? std::string_view::npos : authority.find('@');
    auto host = at == std::string_view::npos ? authority : authority.substr(at + 1);
    std::string_view user;
    std::string_view password;
    if (at != std::string_view::npos) {
        user = authority.substr(0, at);
        const auto userByte = [scanAcrossLocalPunctuation](unsigned char c) {
            // FUN_1001ec00 checks two ASCII alphabets, even in Polish text.
            return isAsciiLetter(c) || isDigit(c) || std::string_view("._+-$&='*()").find(c) != std::string_view::npos ||
                (scanAcrossLocalPunctuation && std::string_view("!?;,").find(c) != std::string_view::npos);
        };
        const auto validLocalPart = [](std::string_view value, auto acceptsByte) {
            constexpr std::string_view hexDigits = "0123456789ABCDEFabcdef";
            for (std::size_t index = 0; index < value.size(); ++index) {
                if (acceptsByte(value[index])) continue;
                if (value[index] != '%' || index + 2 >= value.size() ||
                    hexDigits.find(value[index + 1]) == std::string_view::npos ||
                    hexDigits.find(value[index + 2]) == std::string_view::npos) return false;
                index += 2;
            }
            return true;
        };
        if (const auto split = user.find(':'); split != std::string_view::npos) {
            password = user.substr(split + 1);
            user = user.substr(0, split);
            if (!validLocalPart(password, [](unsigned char c) {
                return isAsciiLetter(c) || isDigit(c) || std::string_view(".$_+-!*'(),;?&=").find(c) != std::string_view::npos;
            })) return 0;
        }
        if (user.empty() || !validLocalPart(user, userByte)) return 0;
    }
    const auto hostWithPort = host;
    const auto domainEnd = domainNameLength(host);
    const auto dottedEnd = domainEnd ? 0 : dottedAddressLength(host);
    host = host.substr(0, domainEnd ? domainEnd : dottedEnd);
    const auto dot = host.rfind('.');
    const auto candidate = text.substr(0, text.find_first_of(" \t\r\n"));
    const auto firstDot = candidate.find('.', schemeLength);
    if (host.empty() || (dot == std::string_view::npos && (!web || firstDot >= candidate.size() - 1))) {
        return 0;
    }
    const auto tld = dot == std::string_view::npos ? std::string_view{} : host.substr(dot + 1);
    // SynTalk 1.6 country-code table. Match complete two-letter entries.
    constexpr std::string_view countries =
        " ad ae af ag ai al am an ao aq ar as at au aw az ba bb bd be bf bg bh bi bj bm bn bo br bs bt bv bw by bz"
        " ca cc cf cg ch ci ck cl cm cn co cr cs cu cv cx cy cz de dj dk dm do dz ec ee eg eh er es et fi fj fk fm fo fr fx"
        " ga gb gd ge gf gh gi gl gm gn gp gq gr gs gt gu gw gy hk hm hn hr ht hu ic id ie il in io iq ir is it jm jo jp"
        " ke kg kh ki km kn kp kr kw ky kz la lb lc li lk lr ls lt lu lv ly ma mc md mg mh mk ml mm mn mo mp mq mr ms mt mu"
        " mv mw mx my mz na nc ne nf ng ni nl no np nr nu nz om pa pe pf pg ph pk pl pm pn pr pt pw py qa re ro ru rw"
        " sa sb sc sd se sg sh si sj sk sl sm sn so sr st su sv sy sz tc td tf tg th tj tk tm tn to tp tr tt tv tw tz"
        " ua ug um us uy uz va vc ve vg vi vn vu wf wk ws ye yt yu za zm zr zw ";
    bool country = false;
    if (tld.size() == 2) {
        const char entry[] = {' ', tld[0], tld[1], ' '};
        country = countries.find(std::string_view(entry, sizeof(entry))) != std::string_view::npos;
    }
    bool genericSuffix = false;
    for (const std::string_view suffix : suffixes) {
        const auto occurrence = host.find(suffix);
        if (occurrence == std::string_view::npos) continue;
        const auto rest = host.substr(occurrence + suffix.size());
        genericSuffix = rest.empty() || (rest.starts_with('.') && rest.find('.', 1) == std::string_view::npos);
        break;
    }
    if (!dottedEnd && !web && !country && !genericSuffix) return 0;
    auto consumed = host.size();
    if (consumed < hostWithPort.size() && hostWithPort[consumed] == ':') {
        const auto port = hostWithPort.substr(++consumed);
        const auto digits = std::ranges::find_if_not(port, isDigit);
        if (digits == port.begin()) return 0;
        consumed += static_cast<std::size_t>(digits - port.begin());
    }
    if (consumed < hostWithPort.size()) {
        authorityEnd = schemeLength + (at == std::string_view::npos ? 0 : at + 1) + consumed;
    }
    address = address.substr(0, authorityEnd);
    if (web && !symbolsProcessed) {
        // The authority and the unspoken path use different character sets.
        // A slash is accepted between path components, but not inside the query.
        const auto scanComponent = [&text](std::size_t position) {
            constexpr std::string_view extra = "$-_.+!*'(),~{}%^[]@#&`=;";
            while (position < text.size()) {
                const auto c = static_cast<unsigned char>(text[position]);
                if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || isDigit(c) ||
                    extra.find(c) != std::string_view::npos)) break;
                ++position;
            }
            return position;
        };
        auto end = authorityEnd;
        while (end < text.size() && text[end] == '/') end = scanComponent(end + 1);
        if (end < text.size() && text[end] == '?') end = scanComponent(end + 1);
        address = text.substr(0, end);
    } else if (web && address.size() < text.size() && text[address.size()] == '?') {
        address = text.substr(0, address.size() + 1);
    }
    // HTTP consumes its path and query in the scan above. Other forms leave them in the text.
    // A numeric port is consumed without speaking it.
    const bool separateScheme = !prefix.empty() && !web;
    if (!prefix.empty()) {
        if (web) {
            words.push_back(makeWord("hatete"));
            words.push_back(makeWord(prefix == "http://" ? "pe" : "pees"));
            words.back().suppressSourceMarker = true;
        } else if (prefix == "ftp://") {
            words.push_back({{commaPause}});
            for (const auto letter : {"ef", "te", "pe"}) words.push_back(makeWord(letter));
            words.push_back({{commaPause}});
        } else {
            words.push_back(makeWord(prefix.substr(0, prefix.size() - 1)));
        }
        words.push_back(makeWord("dwukropek"));
        if (separateScheme) words.back().markerOffset = sourceStart + text.find(':');
        if (prefix.ends_with("//")) {
            const auto slash = dictionary ? dictionary->lookup("/") : std::string_view{};
            words.push_back(makeWord(slash.empty() ? "slesz" : slash));
            if (separateScheme) words.back().markerOffset = sourceStart + schemeLength - 2;
            words.push_back(makeWord(slash.empty() ? "slesz" : slash));
            if (separateScheme) words.back().markerOffset = sourceStart + schemeLength - 1;
            else words.back().suppressSourceMarker = true;
        }
    }
    const auto firstAuthorityWord = words.size();
    const auto addressNeedsSpelling = [](std::string_view value) {
        if (value.size() <= 2 || std::ranges::any_of(value, isDigit)) return true;
        constexpr std::string_view vowels = "aeiouAEIOU";
        unsigned consonants = 0;
        for (const auto letter : value) {
            if (!isPolishLetter(letter) || vowels.find(letter) != std::string_view::npos) consonants = 0;
            else if (++consonants == 4) return true;
        }
        return false;
    };
    const auto appendSpelled = [&words, dictionary, groupClitics](std::string_view value,
            bool followedByAddressWord, bool passwordPart = false) {
        constexpr std::string_view vowels = "aeiouy";
        for (std::size_t index = 0; index < value.size(); ++index) {
            const auto c = static_cast<char>(lowerPolish(static_cast<unsigned char>(value[index])));
            if (isDigit(c)) words.push_back(makeWord(polishIntegerWords(std::string_view(&c, 1)).front()));
            else if (isPolishLetter(c)) words.push_back(makeWord(letterName(c)));
            else if (c == '.') words.push_back(makeWord("kropka"));
            else if (c == '_') words.push_back(makeWord("podkre\x9c" "lenie"));
            else {
                constexpr std::string_view symbols = "+-!?;,()=&$'*%";
                constexpr std::string_view names[]{"plus", "minus", "wykrzyknik", "znak zapytania",
                    "\x9c" "rednik", "przecinek", "lewy nawias", "prawy nawias", "r\xf3" "wna si\xea", "ampersant",
                    "dolar", "apostrof", "gwiastka", "procent"};
                const auto symbol = symbols.find(c);
                if (symbol == std::string_view::npos) continue;
                const auto name = c == '&' && dictionary ? dictionary->lookup(value.substr(index, 1)) : std::string_view{};
                words.push_back(makeWord(name.empty() ? names[symbol] : name));
            }
            auto& word = words.back();
            // FUN_1001f940 flags every spelled component as a continuation,
            // including the spoken names of punctuation and digits.
            word.suppressSourceMarker = true;
            const auto next = index + 1 < value.size()
                ? static_cast<char>(lowerPolish(static_cast<unsigned char>(value[index + 1]))) : '\0';
            if (groupClitics && followedByAddressWord && std::string_view("aiou").find(c) != std::string_view::npos &&
                    (index + 1 == value.size() || isPolishLetter(next))) {
                word.clitic = true;
                // The password ends just before the domain. Its last vowel
                // participates in the domain's accent group. A user name
                // instead ends before the spoken @.
                if (!passwordPart || index + 1 != value.size()) word.mode = PolishWordMode::phonetic;
                if (isPolishLetter(next)) {
                    if (c == 'a' && (next == 'e' || vowels.find(next) == std::string_view::npos)) word.units = {17};
                    if (c == 'i' && (next == 'e' || vowels.find(next) == std::string_view::npos)) word.units = {19};
                }
            }
            if (groupClitics && vowels.find(c) != std::string_view::npos && index + 1 < value.size()) {
                const bool linkedSymbol = std::string_view("._-+").find(next) != std::string_view::npos ||
                    (c != 'y' && std::string_view("!?;,()$&='*%").find(next) != std::string_view::npos);
                if (isDigit(next) || linkedSymbol) {
                    word.mode = PolishWordMode::phonetic;
                    word.clitic = true;
                    if (c == 'y' && (isDigit(next) || next == '+')) {
                        const bool voicelessEnding = std::string_view("029").find(next) != std::string_view::npos;
                        word.units = {19, 53, 94, 2, static_cast<std::uint16_t>(voicelessEnding ? 53 : 67)};
                    } else if (c != 'e' && (next == '+' || std::string_view("2356").find(next) != std::string_view::npos)) {
                        // The original uses the linked variant before these spoken names.
                        word.units.front() += 16;
                    }
                }
            }
            if (c == 'e' || (groupClitics &&
                    ((c == 'a' && index + 1 < value.size() && word.mode == PolishWordMode::ordinary) ||
                        ((c == 'o' || c == 'u') && isPolishLetter(next))))) {
                word.mode = PolishWordMode::phonetic;
                if (c == 'e') {
                    word.units.push_back(34);
                    word.spelledAddressVowel = true;
                }
                else if (c == 'o') word.units = next != 'e' && vowels.find(next) != std::string_view::npos ? Units{4} : Units{20};
                else if (c == 'u') word.units = std::string_view("aiouy").find(next) != std::string_view::npos ? Units{5} : Units{21};
                else if (c == 'a') word.units = std::string_view("aeiouy!?;,()=&.%").find(next) != std::string_view::npos ?
                    Units{1} : Units{17};
            }
        }
    };
    const auto appendLocalWords = [&words](std::string_view value, bool hasCompoundPunctuation, bool beforeAt = false) {
        bool continuation = false;
        while (!value.empty()) {
            const auto end = value.find_first_of(hasCompoundPunctuation ? "._+-!?,;()$&='*%" : "._+-()$&='*%");
            if (end != 0) {
                // FUN_10016290 marks words after the first part of a name as
                // continuations. The separating punctuation has its own marker.
                words.push_back(makeWord(value.substr(0, end)));
                words.back().suppressSourceMarker = continuation;
                continuation = true;
            }
            if (end == std::string_view::npos) break;
            const auto separator = value[end];
            const bool beforeHost = beforeAt && end + 1 == value.size();
            if (separator == '.' || (hasCompoundPunctuation && std::string_view("!?").find(separator) != std::string_view::npos)) {
                // FUN_10016290 emits an internal separator. FUN_100165e0
                // adds its boundary pause using the rhythm of the whole plan.
                words.push_back({{sentencePause}, false, PolishWordMode::addressSeparator});
                if (beforeHost) words.back().units.push_back(parenthesisPause);
            } else if (hasCompoundPunctuation && std::string_view(",;").find(separator) != std::string_view::npos) {
                words.push_back({{commaPause}});
            } else if (separator == '(' || separator == ')') {
                words.push_back({{parenthesisPause}});
            } else {
                // FUN_10016210 emits a separate, zero-byte record even when
                // this separator has no voiced units.
                words.emplace_back();
            }
            value.remove_prefix(end + 1);
        }
    };
    if (!user.empty() && addressNeedsSpelling(user)) {
        appendSpelled(user, true);
    } else {
        appendLocalWords(user, scanAcrossLocalPunctuation, scanAcrossLocalPunctuation);
    }
    if (at != std::string_view::npos) words.push_back(makeWord("ma\xb3" "pa"));
    if (!password.empty()) {
        words.push_back(makeWord("dwukropek"));
        if (addressNeedsSpelling(password)) appendSpelled(password, true, true);
        else appendLocalWords(password, true);
    }
    while (!host.empty()) {
        const auto end = host.find('.');
        auto label = host.substr(0, end);
        if (std::ranges::any_of(label, isDigit) || (label.size() > 2 && addressNeedsSpelling(label))) {
            appendSpelled(label, end != std::string_view::npos);
        } else if (label == "www") {
            words.push_back(makeWord("wuwu"));
            words.push_back(makeWord("wu"));
            words.back().suppressSourceMarker = true;
        } else if (label == "pl") {
            words.push_back(makeWord("peel"));
        } else if (label == "com") {
            words.push_back(makeWord("kom"));
        } else if (label.size() <= 2 && std::ranges::all_of(label, isPolishLetter)) {
            // FUN_1001faf0 tests the literal label against its table first.
            // FUN_1001f940 then folds each letter before looking up its name.
            std::string folded(label);
            for (auto& letter : folded) letter = static_cast<char>(lowerPolish(letter));
            label = folded;
            constexpr std::string_view vowels = "aeiouy";
            const bool endsInVowel = vowels.find(label.back()) != std::string_view::npos;
            const bool finalPair = label.size() == 2 && end == std::string_view::npos;
            for (std::size_t index = 0; index < label.size(); ++index) {
                const char c = label[index];
                auto word = makeWord(letterName(c));
                word.suppressSourceMarker = true;
                word.clitic = label.size() == 2 && index == 0 && vowels.find(c) != std::string_view::npos;
                if (groupClitics && label.size() == 2 && !finalPair && index == 0 && endsInVowel &&
                        std::string_view("aiou").find(c) != std::string_view::npos) {
                    word.mode = PolishWordMode::phonetic;
                    if (label.back() == 'e') word.units.front() += 16;
                } else if (groupClitics && label.size() == 1 && end != std::string_view::npos &&
                        std::string_view("aiou").find(c) != std::string_view::npos) {
                    // A spelled single vowel stays unaccented before the next domain label.
                    word.mode = PolishWordMode::phonetic;
                    word.clitic = true;
                } else if (index == 0 && finalPair) {
                    if (c == 'e') word.units = {2, 34};
                    if (c == 'a' && endsInVowel) word.units = {17};
                    if (c == 'i' && endsInVowel) word.units = {19};
                    if (c == 'u' && endsInVowel) word.units = {static_cast<std::uint16_t>(label.back() == 'y' ? 5 : 21)};
                    if (c == 'y' && endsInVowel) word.units = {19, 53, 94, 2, 67};
                    if (label == "za") word.units = {57, 18, 65};
                    if (c == 'e' || (endsInVowel && vowels.find(c) != std::string_view::npos) || label == "za") {
                        word.mode = PolishWordMode::phonetic;
                        word.clitic = false;
                    }
                } else if (index == 1 && vowels.find(c) != std::string_view::npos) {
                    if (groupClitics || finalPair || c == 'e' || c == 'y')
                        word.mode = PolishWordMode::phonetic;
                    if (c == 'e') {
                        word.units.push_back(34);
                        word.spelledAddressVowel = true;
                    }
                    if (c == 'y' && !finalPair) word.units = {19, 53, 94, 2, 67};
                    if (finalPair) {
                        switch (c) {
                        case 'a': word.units = {1, 33}; break;
                        case 'i': word.units = {3, 35}; break;
                        case 'o': word.units = {4, 36}; break;
                        case 'u': word.units = {5, 37}; break;
                        case 'y': word.units = {3, 3, 53, 94, 2, 67}; break;
                        default: break;
                        }
                    }
                }
                if (!finalPair && index == 0 && c == 'e') {
                    word.mode = PolishWordMode::phonetic;
                    word.units = {2, 34};
                    word.spelledAddressVowel = true;
                    word.clitic = false;
                }
                words.push_back(std::move(word));
            }
        } else {
            appendLocalWords(label, false);
        }
        if (end == std::string_view::npos) break;
        words.push_back(makeWord("kropka"));
        host.remove_prefix(end + 1);
    }
    words.push_back({{commaPause}});
    if (separateScheme) {
        for (auto& word : std::span(words).subspan(firstAuthorityWord))
            word.markerOffset = sourceStart + schemeLength;
    }
    return address.size();
}

struct SentenceSource {
    const PolishSentenceSink& receive;
    PolishSpeechState state;
    PolishSpeechState initialState;
    std::size_t start = std::string_view::npos;
    std::size_t end = 0;
    bool active = true;

    SentenceSource(const PolishSentenceSink& sink, PolishSpeechState initial) : receive(sink), state(initial) {}

    void addWord(std::size_t first, std::size_t after)
    {
        if (start == std::string_view::npos) {
            start = first;
            initialState = state;
        }
        end = after;
    }

    void finish(std::size_t boundary, bool terminated)
    {
        if (active && (start != std::string_view::npos || terminated)) {
            active = receive(start == std::string_view::npos ? boundary : start, boundary, terminated, initialState);
        }
        start = std::string_view::npos;
        end = 0;
    }
};

struct LegacyPlanState {
    std::vector<PolishPlanBoundary>& boundaries;
    std::size_t iterations = 0;
    bool endsInput = false;
    bool endedByReplacement = false;
    std::optional<std::size_t> iterationsAtCut;
    bool separatorPending = false;
    bool cutInSeparatorSuffix = false;
    char pendingTerminalMark = '\0';
    char consumedTerminalMark = '\0';
    bool trackMarkers = false;
    bool scanningStream = false;
    bool completeTokensAcrossFragments = false;
    bool canDeferWords = false;
    bool pendingClitic = false;
    bool incompleteRhythm = false;
    bool markedIyNext = false;
    std::size_t undecidedWord = std::string_view::npos;
    bool uppercaseLead = false;
    bool uppercaseLeadAtCut = false;
    bool hasContent = false;
    bool contentAtCut = false;
    std::size_t consumedLookahead = 0;
    std::size_t consumedLookaheadAtCut = 0;
    std::size_t pendingRepetition = 0;
    bool repeatingPair = false;
    bool continuingDigits = false;
    std::uint32_t pendingInteger = 0;
    std::uint32_t pendingPair = 0;
    std::string pendingPrefix;
    bool continuingIy = false;
    bool ringingStartsWithY = false;
    std::size_t pendingTokenStart = 0;
    std::size_t sourceBase = 0;
    std::size_t pendingWordMarker = std::string_view::npos;
    std::size_t pendingWordMarkerAtCut = std::string_view::npos;

    void holdToken(std::size_t start, std::size_t consumed, std::span<const Word> words,
        std::size_t*& spokenWords, std::size_t deferredWords)
    {
        // A split token takes just one parser iteration. Words beyond the
        // cut supply the context for stress and word boundaries.
        --iterations;
        if (!pendingRepetition && !continuingDigits && !continuingIy && !pendingInteger && !pendingPair)
            pendingTokenStart = sourceBase + start;
        consumedLookaheadAtCut = consumed;
        if (spokenWords) {
            *spokenWords = words.size() - deferredWords;
            spokenWords = nullptr;
        }
        iterationsAtCut = iterations;
        contentAtCut = hasLineContent(words.first(words.size() - deferredWords));
        uppercaseLeadAtCut = uppercaseLead;
    }

    [[nodiscard]] bool hasLineContent(std::span<const Word> words) const
    {
        // SynTalk 1.6.0.8, 0x10015f10. A line feed after only layout or controls
        // closes the plan without adding a pause. A tab can itself produce PCM.
        const auto first = boundaries.empty() ? 0 : boundaries.back().wordEnd;
        return hasContent || std::ranges::any_of(words.subspan(first), [](const Word& word) {
            return !word.queueSpace && !word.layoutTab && !word.isSilentControl();
        });
    }
};

void appendWords(const SalsVoice& voice, std::string_view text, const PolishDictionary* dictionary,
    std::vector<Word>& words, bool inReplacement = false, const PolishSpeechOptions& options = {},
    bool trackSource = false, bool acceptLinkedAudio = false, bool acceptSettingsDialog = false,
    SentenceSource* sentences = nullptr, PolishSpeechState* state = nullptr,
    std::size_t spokenLength = std::string_view::npos, std::size_t* spokenWords = nullptr,
    LegacyPlanState* plans = nullptr, std::size_t replacementSource = std::string_view::npos);

// Record the original input once, at the first audible unit of a token's expansion.
struct TokenSource {
    std::vector<Word>& words;
    const std::string_view& remaining;
    std::string_view original;
    std::size_t firstWord;
    std::size_t sourceStart;
    bool track;
    SentenceSource* sentences;
    const bool& readCharacters;
    const PolishAbbreviationContext& abbreviationContext;
    PolishAbbreviationContext abbreviationBeforeToken;
    std::size_t sentenceEnd = 0;
    bool paragraphEnd = false;
    bool trimTerminalMarks = true;
    bool trackMarkers = false;
    bool continuedMarker = false;
    std::size_t spokenPrefix = 0;

    ~TokenSource()
    {
        if ((!track && !sentences && !trackMarkers) || original.size() == remaining.size()) return;
        const auto consumed = original.size() - remaining.size();
        const auto generated = std::span(words).subspan(firstWord);
        if (trackMarkers) {
            for (auto& word : generated) {
                if (word.markerOffset == std::string_view::npos) {
                    word.markerOffset = sourceStart;
                    word.continuedMarker = continuedMarker;
                }
            }
        }
        const auto spoken = track ? std::ranges::find_if(generated, [](const Word& word) {
            return std::ranges::any_of(word.units, [](auto id) { return !isWordPause(id) && id != explicitPause; });
        }) : generated.end();
        if (sentences) {
            for (const auto& word : generated) applySpeechState(word, sentences->state);
            sentences->state.readCharacters = readCharacters;
            sentences->state.abbreviationContext = abbreviationBeforeToken;
            if (spoken != generated.end()) sentences->addWord(sourceStart, sourceStart + consumed);
            sentences->state.abbreviationContext = abbreviationContext;
            if (paragraphEnd) sentences->finish(sentences->start == std::string_view::npos ? sourceStart : sentences->end, true);
            else if (sentenceEnd) {
                constexpr std::string_view closingSigns = ".!?)]}\"'\x92\x94\xbb";
                while (sentenceEnd < original.size() && closingSigns.find(original[sentenceEnd]) != std::string_view::npos)
                    ++sentenceEnd;
                sentences->finish(sourceStart + sentenceEnd, true);
            }
        }
        if (spoken == generated.end()) return;
        spoken->continuedMarker = continuedMarker;
        spoken->sourceStart = sourceStart;
        spoken->sourceLength = spokenPrefix ? spokenPrefix : consumed;
        if (trimTerminalMarks && spoken->sourceLength > 1 && spoken->mode != PolishWordMode::phonetic &&
            !std::ranges::any_of(generated, [](const Word& word) { return word.endsSymbolRepetition; })) {
            // End punctuation can be consumed in the same parser iteration as a word or number.
            const auto last = original[spoken->sourceLength - 1];
            if (last == '.' || last == '!' || last == '?') --spoken->sourceLength;
        }
    }
};

std::string_view spokenCharacter(unsigned char character)
{
    switch (character) {
    case ' ': return "spacja";
    case '\t': return "tabulacja";
    case '\n': return "nowa linia";
    case '(': return "lewy nawias";
    case ')': return "prawy nawias";
    case '[': return "lewy nawias kwadratowy";
    case ']': return "prawy nawias kwadratowy";
    case '{': return "lewa klamra";
    case '}': return "prawa klamra";
    case '<': return "znak mniejszo\x9c" "ci";
    case '>': return "znak wi\xea" "kszo\x9c" "ci";
    case '.': return "kropka";
    case ',': return "przecinek";
    case '-': return "minus";
    case '/': return "slesz";
    case '|': return "pa\xb3" "ka";
    case '\\': return "be e ka es el e es zet";
    case '*': return "gwiastka";
    case '\r': case '\v': case 0xa0: case 0xa7: return {};
    default: return builtinPunctuationName(character);
    }
}

std::string_view builtinPunctuationName(unsigned char character)
{
    switch (character) {
    case '!': return "wykrzyknik";
    case '?': return "znak zapytania";
    case ':': return "dwukropek";
    case ';': return "\x9c" "rednik";
    case '/': return "slesz";
    case '_': return "podkre\x9c" "lenie";
    case '+': return "plus";
    case '=': return "r\xf3" "wna si\xea";
    case '\'': case '`': return "apostrof";
    case '\\': return "bekslesz";
    case '~': return "tylda";
    case '@': return "ma\xb3" "pa";
    case '#': return "hasz";
    case '$': return "dolar";
    case '%': return "procent";
    case '^': return "daszek";
    case '&': return "ampersant";
    case '"': return "cudzys\xb3\xf3" "w";
    case '-': case '|': case '*':
    case '(': case ')': case '[': case ']': case '{': case '}': case '<': case '>':
        return spokenCharacter(character);
    default: return {};
    }
}

void appendCharacterName(const SalsVoice& voice, std::string_view text, std::vector<Word>& words, bool symbolsProcessed)
{
    const auto character = static_cast<unsigned char>(text.front());
    if (isPolishLetter(character)) {
        const auto letter = lowerPolish(character);
        auto word = makeWord(letter == 0xe6 ? "\xe6" "e" : letterName(letter));
        word.uppercaseCharacter = letter != character;
        words.push_back(std::move(word));
    } else if (isDigit(character)) {
        words.push_back(makeWord(polishIntegerWords(text.substr(0, 1)).front()));
    } else if (!symbolsProcessed) {
        // FUN_10017d00 uses the internal alphabet, independent of client.exp.
        const auto reading = spokenCharacter(character);
        if (!reading.empty()) {
            const auto start = words.size();
            appendWords(voice, reading, nullptr, words, true);
            if (character != '\\') {
                for (auto& word : std::span(words).subspan(start + 1)) word.suppressSourceMarker = true;
            }
        }
    }
}

void appendWords(const SalsVoice& voice, std::string_view text, const PolishDictionary* dictionary,
    std::vector<Word>& words, bool inReplacement, const PolishSpeechOptions& options, bool trackSource,
    bool acceptLinkedAudio, bool acceptSettingsDialog, SentenceSource* sentences, PolishSpeechState* state,
    std::size_t spokenLength, std::size_t* spokenWords, LegacyPlanState* plans, std::size_t replacementSource)
{
    bool readCharacters = state && state->readCharacters != 0;
    const bool ordinaryRepetitions = options.repetitions == PolishRepetitionReading::ordinary;
    const bool countRepetitions = options.repetitions == PolishRepetitionReading::count;
    const bool literalDigits = options.separateDigits && !options.legacyDigitConversion;
    const bool externalDictionary = dictionary && options.useExternalDictionary;
    const bool paragraphBreaks = options.interpretFormFeed || options.paragraphPauseMs || options.inflection;
    bool groupClitics = !state || state->fluent == PolishSpeechOverride::profile ?
        options.fluentSpeech : state->fluent == PolishSpeechOverride::enabled;
    auto abbreviationContext = state ? state->abbreviationContext : PolishAbbreviationContext::phraseStart;
    const auto sourceText = text;
    const auto sourceLength = text.size();
    const auto renderEnd = std::min(spokenLength, sourceLength);
    bool directSeparatorAtCut = false;
    bool afterSpokenParagraphPrefix = abbreviationContext == PolishAbbreviationContext::beforeParagraph;
    bool afterSpokenLinePrefix = abbreviationContext == PolishAbbreviationContext::beforeLineBreak;
    if (afterSpokenParagraphPrefix || afterSpokenLinePrefix) abbreviationContext = PolishAbbreviationContext::ordinary;
    if (abbreviationContext == PolishAbbreviationContext::afterLineBreak) {
        text.remove_prefix(std::min(text.find_first_not_of("\r\n"), text.size()));
        if (options.readSeparators && !options.symbolsProcessed)
            text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
        afterSpokenLinePrefix = true;
        abbreviationContext = PolishAbbreviationContext::phraseStart;
    }
    auto attachedMarkAtCut = PolishAbbreviationContext::ordinary;
    const auto contextAtCut = [&] {
        if (attachedMarkAtCut >= PolishAbbreviationContext::afterFinalPeriod) return attachedMarkAtCut;
        return directSeparatorAtCut ? PolishAbbreviationContext::afterSentenceSeparator : abbreviationContext;
    };
    const auto attachedMarkContext = [](char mark) {
        if (mark == '.') return PolishAbbreviationContext::afterFinalPeriod;
        if (mark == '?') return PolishAbbreviationContext::afterFinalQuestion;
        return PolishAbbreviationContext::afterFinalExclamation;
    };
    const auto skipDirectPlanSeparators = [&] {
        const auto first = sourceLength - text.size();
        const auto skipped = directPlanSeparatorSuffix(text);
        if ((spokenWords && first <= spokenLength && first + skipped >= spokenLength) ||
            (options.continuesUtterance && renderEnd == sourceLength && first + skipped == sourceLength))
            directSeparatorAtCut = true;
        text.remove_prefix(skipped);
        abbreviationContext = contextAfterPlanSeparator(text);
    };
    if (abbreviationContext == PolishAbbreviationContext::afterSentenceSeparator) {
        abbreviationContext = PolishAbbreviationContext::phraseStart;
        if (!plans && !options.spellCharacters) {
            if (!options.symbolsProcessed) skipDirectPlanSeparators();
            else if (options.readSeparators) {
                text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
                afterSpokenLinePrefix = true;
            }
        }
    } else if (abbreviationContext >= PolishAbbreviationContext::afterFinalPeriod) {
        if (!text.empty() && std::string_view(".?!").find(text.front()) != std::string_view::npos &&
            attachedMarkContext(text.front()) == abbreviationContext) {
            text.remove_prefix(1);
            afterSpokenParagraphPrefix = text.starts_with('\f');
        }
        abbreviationContext = PolishAbbreviationContext::ordinary;
    }
    if (plans && !inReplacement && plans->consumedLookahead) {
        const auto skipped = std::min(plans->consumedLookahead, text.size());
        text.remove_prefix(skipped);
        // A fragment can end exactly at the start of the repeated pair.
        // Its first byte is still in the preview, so keep the word marker.
        if (renderEnd <= plans->consumedLookahead) {
            plans->consumedLookaheadAtCut = plans->consumedLookahead - renderEnd;
            plans->pendingWordMarkerAtCut = plans->pendingWordMarker;
        }
    }
    if (plans && !inReplacement && plans->separatorPending) {
        const auto skipped = legacyPlanSeparatorSuffix(text);
        plans->cutInSeparatorSuffix = renderEnd <= sourceLength - text.size() + skipped;
        text.remove_prefix(skipped);
    }
    if (plans && !inReplacement && plans->pendingTerminalMark && text.starts_with(plans->pendingTerminalMark))
        text.remove_prefix(1);
    const bool containsVulgarFractions = !options.legacyUnicodeConversion &&
        text.find(vulgarFractionMarker) != std::string_view::npos;
    constexpr auto planIterationLimit = legacyPlanIterationLimit;
    const bool queuedReplacement = replacementSource != std::string_view::npos;
    const auto finishPlan = [&](std::size_t cursor, std::size_t wordsEnd, bool endsInput, bool iterationLimit = false,
        std::size_t separatorEnd = std::string_view::npos) {
        if (!plans) return;
        plans->boundaries.push_back({queuedReplacement ? replacementSource : cursor, wordsEnd, iterationLimit,
            false, queuedReplacement ? replacementSource : separatorEnd});
        plans->iterations = 0;
        plans->hasContent = false;
        plans->endsInput = endsInput && !queuedReplacement;
    };
    bool pendingWordBeforeLine = false;
    std::size_t pendingWordEnd = std::string_view::npos;
    while (!text.empty() && (!sentences || sentences->active)) {
        const auto first = static_cast<unsigned char>(text.front());
        const bool startsNumber = isDigit(first) || (first == '-' && text.size() > 1 && isDigit(text[1]));
        const bool startsFraction = containsVulgarFractions && first == vulgarFractionMarker;
        const bool startsSignedFraction = containsVulgarFractions && first == '-' &&
            text.size() > 1 && text[1] == vulgarFractionMarker;
        const auto tokenStart = sourceLength - text.size();
        const bool continued = plans && !inReplacement && plans->continuingDigits && tokenStart < renderEnd && isDigit(first);
        const bool continuingRun = plans && !inReplacement && plans->pendingRepetition && tokenStart < renderEnd;
        const bool continuingIy = plans && !inReplacement && plans->continuingIy && tokenStart < renderEnd;
        if (plans && plans->iterations == planIterationLimit) {
            finishPlan(tokenStart, words.size(), false, true);
            abbreviationContext = PolishAbbreviationContext::phraseStart;
        }
        if (spokenWords && tokenStart >= spokenLength) {
            // A token belongs to the fragment containing its first byte.
            // Keep the consumed lookahead for the next call.
            if (plans && plans->completeTokensAcrossFragments && tokenStart > spokenLength &&
                    !plans->cutInSeparatorSuffix && !plans->consumedLookaheadAtCut) {
                plans->consumedLookaheadAtCut = tokenStart - spokenLength;
            }
            if (!((plans && (plans->cutInSeparatorSuffix || plans->consumedLookaheadAtCut)) || directSeparatorAtCut ||
                    attachedMarkAtCut >= PolishAbbreviationContext::afterFinalPeriod) &&
                sourceText.substr(spokenLength, tokenStart - spokenLength).find_first_not_of(' ') !=
                std::string_view::npos) return;
            *spokenWords = words.size();
            if (plans) {
                plans->iterationsAtCut = plans->iterations;
                plans->contentAtCut = plans->hasLineContent(words);
                plans->uppercaseLeadAtCut = plans->uppercaseLead;
            }
            if (state) {
                state->readCharacters = readCharacters;
                state->abbreviationContext = contextAtCut();
                if (!plans && first == '\f' && (!words.empty() || afterSpokenParagraphPrefix) &&
                    attachedMarkAtCut == PolishAbbreviationContext::ordinary)
                    state->abbreviationContext = PolishAbbreviationContext::beforeParagraph;
                const auto nextLine = text.find_first_not_of(' ');
                if (!directSeparatorAtCut && nextLine < text.size() &&
                    (text[nextLine] == '\n' || text.substr(nextLine).starts_with("\r\n")) &&
                    (!words.empty() || afterSpokenLinePrefix))
                    state->abbreviationContext = PolishAbbreviationContext::beforeLineBreak;
            }
            state = nullptr;
            spokenWords = nullptr;
        }
        if (plans) ++plans->iterations;
        TokenSource source{words, text, text, words.size(), tokenStart,
            trackSource && (isPolishLetter(first) || startsNumber || startsFraction || startsSignedFraction ||
                options.spellCharacters || readCharacters || startsWithTag(text, "\\alf=(")), sentences,
            readCharacters, abbreviationContext, abbreviationContext};
        source.trackMarkers = plans && plans->trackMarkers && !inReplacement;
        source.continuedMarker = continued || continuingRun || continuingIy;
        const auto needsMoreContext = [&](std::size_t end) {
            return plans && plans->completeTokensAcrossFragments && !inReplacement &&
                tokenStart < renderEnd && tokenStart + end > renderEnd && options.continuesUtterance &&
                (end == text.size() || (end + 1 == text.size() && text[end] == ' '));
        };
        const auto deferPrefix = [&] {
            if (tokenStart < renderEnd) {
                plans->holdToken(tokenStart, 0, words, spokenWords, 0);
                plans->pendingPrefix.assign(text.substr(0, renderEnd - tokenStart));
            }
            text = {};
        };
        const auto endSentence = [&](char mark, std::size_t after) {
            if (sentences) source.sentenceEnd = source.original.size() - text.size() + after;
            if (options.inflection) {
                const auto markStart = after - 1;
                const auto tail = text.substr(markStart);
                const auto marks = tail.substr(0, tail.find_first_not_of(".!?\x85"));
                if (marks.find('?') != std::string_view::npos) mark = '?';
                else if (marks.find('!') != std::string_view::npos) mark = '!';
            }
            markSentence(words, mark, options);
        };
        const auto consumeAttachedTerminalMark = [&] {
            if (text.empty() || std::string_view(".?!").find(text.front()) == std::string_view::npos) return;
            const auto beforeParagraph = text.size() > 1 && text[1] == '\f';
            const auto atEnd = text.size() == 1 && !options.continuesUtterance;
            if (!atEnd && (plans || (!beforeParagraph &&
                    !(text.size() == 1 && (options.symbolsProcessed || options.inflection))))) return;
            const auto acrossCut = spokenWords && !plans && !options.inflection &&
                sourceLength - text.size() == spokenLength;
            if (acrossCut) {
                attachedMarkAtCut = attachedMarkContext(text.front());
            }
            endSentence(text.front(), 1);
            // Cadence and configured silence belong to the word with the attached mark.
            if (acrossCut) *spokenWords = words.size();
            text.remove_prefix(1);
        };
        const auto finishAtSeparator = [&](std::size_t mark, std::size_t firstMark = std::string_view::npos) {
            if (!plans) return;
            if (firstMark == std::string_view::npos) firstMark = mark;
            const auto suffix = sourceText.substr(mark + 1);
            const auto skipped = legacyPlanSeparatorSuffix(suffix);
            const bool endsInput = skipped == suffix.size();
            if (!queuedReplacement && firstMark < renderEnd && renderEnd <= mark + 1 + skipped)
                plans->cutInSeparatorSuffix = true;
            // The separator loop rewinds once even when it stopped on NUL.
            const auto end = mark + 1 + skipped - (endsInput ? 1 : 0);
            finishPlan(end, words.size(), endsInput, false, firstMark + 1);
            if (queuedReplacement && endsInput && skipped) {
                // The separator scan reached the end of the expansion and
                // ended the utterance before returning to the main input.
                plans->endsInput = true;
                plans->endedByReplacement = true;
            }
            text = endsInput ? std::string_view{} : sourceText.substr(end);
        };
        const auto appendReplacement = [&](std::string_view replacement, std::size_t after) {
            // A dictionary entry is another input to the same converter.
            // Keep the reading rules, but start a fresh token and never look
            // up another dictionary entry while consuming the expansion.
            PolishSpeechOptions expansionOptions;
            expansionOptions.separateDigits = options.separateDigits;
            expansionOptions.legacyDigitConversion = options.legacyDigitConversion;
            expansionOptions.decimals = options.decimals;
            expansionOptions.repetitions = options.repetitions;
            expansionOptions.clock = options.clock;
            expansionOptions.systemDate = options.systemDate;
            expansionOptions.convertDates = options.convertDates;
            expansionOptions.convertTimes = options.convertTimes;
            expansionOptions.convertAbbreviations = options.convertAbbreviations;
            expansionOptions.convertAddresses = options.convertAddresses;
            expansionOptions.convertEmoticons = options.convertEmoticons;
            expansionOptions.readPunctuation = options.readPunctuation && !options.symbolsProcessed;
            expansionOptions.readSeparators = options.readSeparators && !options.symbolsProcessed;
            if (plans) {
                const auto firstPlan = plans->boundaries.size();
                // The built-in alphabet becomes available again when the
                // parser has consumed the last byte of the expansion.
                appendWords(voice, replacement, nullptr, words, true, expansionOptions, false, false, false, nullptr, nullptr,
                    std::string_view::npos, nullptr, plans, tokenStart + after);
                for (auto& plan : std::span(plans->boundaries).subspan(firstPlan))
                    plan.replacementStart = tokenStart;
            } else {
                appendWords(voice, replacement, nullptr, words, true, expansionOptions);
            }
        };
        const auto appendFraction = [&](const VulgarFraction& fraction, bool characterName) {
            for (const auto& word : polishVulgarFractionWords(fraction, characterName))
                words.push_back(makeWord(word));
        };
        if (startsFraction && (options.spellCharacters || readCharacters)) {
            if (const auto fraction = takeVulgarFraction(text)) {
                appendFraction(*fraction, true);
                continue;
            }
        }
        if (first == standaloneIyMarker && options.symbolsProcessed) {
            text.remove_prefix(1);
            continue;
        }
        if (options.spellCharacters) {
            if (std::string_view(" \t\r\n\f\xa0").find(first) == std::string_view::npos) {
                appendCharacterName(voice, text, words, false);
            }
            text.remove_prefix(1);
            continue;
        }
        if (first >= 0x18 && first <= 0x1e && options.symbolsProcessed) {
            if (options.inflection && !readCharacters) {
                if (first == 0x1e) {
                    words.push_back({});
                    words.back().startsQuotedSpeech = true;
                } else {
                    // NVDA supplies the tone before processing the names and pauses of the written marks.
                    constexpr std::string_view marks = "-.:;?!";
                    const char mark = marks[first - 0x18];
                    words.push_back({{}, false, PolishWordMode::ordinary, false, mark});
                }
            }
            text.remove_prefix(1);
            continue;
        }
        if (first == '\\') {
            const bool recognizeAudio = acceptLinkedAudio || options.legacyControlTags;
            if (plans && !inReplacement && options.continuesUtterance && unfinishedControl(text, recognizeAudio)) {
                if (plans->scanningStream) return;
                if (plans->canDeferWords && !startsWithTag(text, "\\wav=\"")) {
                    constexpr std::string_view rhythm = "\\rmw=";
                    constexpr std::string_view reset = "\\rst\\";
                    plans->incompleteRhythm = startsWithTag(text, rhythm.substr(0, text.size())) ||
                        startsWithTag(text, reset.substr(0, text.size()));
                    deferPrefix();
                    break;
                }
            }
            constexpr std::string_view dialogTag = "\\dlg\\";
            if ((acceptSettingsDialog || options.legacyControlTags) && startsWithTag(text, dialogTag)) {
                Word word{};
                word.control = VoiceControl::settingsDialog;
                words.push_back(std::move(word));
                text.remove_prefix(dialogTag.size());
                continue;
            }
            constexpr std::string_view audioPrefix = "\\wav=\"";
            if (recognizeAudio && startsWithTag(text, audioPrefix)) {
                const auto end = text.find('"', audioPrefix.size());
                const auto minimumLength = options.legacyControlTags ? 1u : 2u;
                if (end != std::string_view::npos && end >= audioPrefix.size() + minimumLength &&
                    end + 1 < text.size() && text[end + 1] == '\\') {
                    Word word{};
                    word.control = VoiceControl::linkedAudio;
                    word.endsPhrase = true;
                    word.sourceStart = sourceLength - text.size() + audioPrefix.size();
                    word.sourceLength = std::min<std::size_t>(end - audioPrefix.size(), 259);
                    words.push_back(std::move(word));
                    text.remove_prefix(end + 2);
                    if (plans) {
                        const auto after = sourceLength - text.size();
                        const auto historical = options.legacyLinkedAudioOrder;
                        finishPlan(after, words.size(), !historical && text.empty(), false, after);
                    }
                    abbreviationContext = PolishAbbreviationContext::phraseStart;
                    continue;
                }
            }
            if (appendVoiceControl(text, words, readCharacters, groupClitics)) {
                continue;
            }
            if (const auto length = ignoredTagLength(text)) {
                if (plans && (startsWithTag(text, "\\pnm=") || startsWithTag(text, "\\drv="))) {
                    // The original emits a control record even for ignored Pnm and Drv settings.
                    // Its buffer boundary suppresses trailing markers before the tag.
                    Word word;
                    word.control = VoiceControl::ignored;
                    words.push_back(std::move(word));
                }
                text.remove_prefix(length);
                continue;
            }
            const auto end = phoneticTagEnd(text);
            if (end != std::string_view::npos) {
                constexpr std::size_t tagLength = std::string_view("\\Alf=(").size();
                words.push_back(makePhoneticWord(voice, text.substr(tagLength, end - tagLength)));
                text.remove_prefix(end + 2);
                continue;
            }
        }
        if (containsVulgarFractions && !readCharacters && (startsFraction || startsNumber || startsSignedFraction)) {
            auto afterFraction = text;
            std::string compact;
            if (startsSignedFraction) afterFraction.remove_prefix(1);
            const auto integer = startsNumber ?
                takeInteger(afterFraction, compact, !options.readSeparators) : std::string_view{};
            if (const auto fraction = takeVulgarFraction(afterFraction, startsNumber && !options.readSeparators)) {
                if (startsSignedFraction) words.push_back(makeWord("minus"));
                if (!integer.empty()) {
                    if (options.separateDigits) {
                        for (const auto& digit : integer)
                            words.push_back(makeWord(digit == '-' ? "minus" :
                                polishIntegerWords(std::string_view(&digit, 1)).front()));
                    } else {
                        for (const auto& word : polishIntegerWords(integer))
                            words.push_back(makeWord(word));
                    }
                    words.push_back(makeWord("i", groupClitics));
                }
                appendFraction(*fraction, false);
                abbreviationContext = PolishAbbreviationContext::ordinary;
                text = afterFraction;
                consumeAttachedTerminalMark();
                continue;
            }
        }
        std::size_t iyLength = 0;
        const unsigned char beforeIy = tokenStart ? static_cast<unsigned char>(sourceText[tokenStart - 1]) :
            plans && plans->markedIyNext ? standaloneIyMarker : 0;
        if (!inReplacement && !readCharacters && options.iyReading != PolishIyReading::legacy &&
            (continuingIy || (!isPolishLetter(beforeIy) && !isDigit(beforeIy) &&
                (!options.markedIyOnly || beforeIy == standaloneIyMarker) &&
                std::string_view("_/@").find(beforeIy) == std::string_view::npos))) {
            iyLength = alternatingIyLength(text);
            if (continuingIy && !iyLength && (lowerPolish(first) == 'i' || lowerPolish(first) == 'y'))
                iyLength = 1;
        }
        // A leading LF only advances the plan. With content, a run of LFs can be
        // spoken as a repetition before the separator closes the plan.
        const bool countLineFeeds = plans && options.readSeparators && first == '\n' && plans->hasLineContent(words);
        if ((!inReplacement || queuedReplacement) && !startsFraction &&
                (readCharacters || (!ordinaryRepetitions && (first != '\n' || countLineFeeds)))) {
            std::size_t count = 0;
            // The original still counts sequences in its explicit RmS character mode.
            const bool countRun = countRepetitions || ordinaryRepetitions;
            const auto width = continuingRun ? (plans->repeatingPair ? 2u : 1u) : 0u;
            const auto tokenSize = continued ? 0 :
                repeatedTokenSize(text, count, options.readSeparators && countRun, width);
            // A short window can stop before the fourth copy of a pair.
            // Remember only the bytes actually committed by the caller.
            if (countRun && !iyLength && !tokenSize && !inReplacement && !continuingRun && !continued &&
                isPolishLetter(first) && text.size() < 4 && plans && plans->completeTokensAcrossFragments &&
                tokenStart >= renderEnd && options.continuesUtterance &&
                text.find_first_not_of(text.front()) == std::string_view::npos &&
                plans->undecidedWord == std::string_view::npos) {
                plans->undecidedWord = words.size();
            }
            if (countRun && !iyLength && !literalDigits && !tokenSize && !inReplacement &&
                !continuingRun && !continued && text.size() >= 2 && text.size() <= 8 &&
                (isPolishLetter(first) || isDigit(first)) && isPolishLetter(text[1]) &&
                text[0] != text[1]) {
                std::size_t matching = 2;
                while (matching < text.size() && text[matching] == text[matching - 2]) ++matching;
                if (plans && plans->completeTokensAcrossFragments && tokenStart >= renderEnd &&
                    options.continuesUtterance && matching == text.size() &&
                    plans->undecidedWord == std::string_view::npos) {
                    plans->undecidedWord = words.size();
                }
                if (needsMoreContext(matching)) {
                    plans->holdToken(tokenStart, 0, words, spokenWords, 0);
                    const auto pair = first | (static_cast<unsigned char>(text[1]) << 8);
                    plans->pendingPair = pair | (static_cast<unsigned>(renderEnd - tokenStart) << 16);
                    text = {};
                    break;
                }
            }
            const bool spokenRepetition = !options.symbolsProcessed || (tokenSize > 0 &&
                std::ranges::all_of(text.substr(0, tokenSize), [](unsigned char symbol) {
                    return isDigit(symbol) || isPolishLetter(symbol);
                }));
            const bool literalLineBreak = !countRun &&
                text.substr(0, tokenSize).find_first_of("\r\n") != std::string_view::npos;
            if (tokenSize > 0 && !iyLength && spokenRepetition && !literalLineBreak &&
                    (!containsVulgarFractions ||
                        text.substr(0, tokenSize).find(vulgarFractionMarker) == std::string_view::npos) &&
                    !(literalDigits && isDigit(first))) {
                const auto runLength = count * tokenSize;
                const auto symbols = text.substr(0, tokenSize * (countRun ? 1 : count));
                const bool openPair = tokenSize == 2 && runLength + 1 == text.size() && text[runLength] == symbols.front();
                if (countRun && (isPolishLetter(first) || isDigit(first)) &&
                    needsMoreContext(runLength + (openPair ? 1 : 0))) {
                    // The run reaches beyond the supplied context. Keep the
                    // count until its end is visible, including a partial pair.
                    const auto consumed = renderEnd - tokenStart;
                    // This pause is only a placeholder until the count is known.
                    // A count starting with a vowel changes the stress before
                    // the pause, even if the run starts in the lookahead.
                    words.push_back({{commaPause}});
                    words.back().waitingForToken = true;
                    plans->holdToken(tokenStart, (tokenSize - consumed % tokenSize) % tokenSize, words, spokenWords, 1);
                    plans->pendingRepetition += (consumed + tokenSize - 1) / tokenSize;
                    plans->repeatingPair = tokenSize == 2;
                    text = {};
                    break;
                }
                if (countRun) {
                    words.push_back({{commaPause}});
                    words.back().waitingForToken = !inReplacement && plans && plans->completeTokensAcrossFragments &&
                        tokenStart >= renderEnd && options.continuesUtterance &&
                        (runLength == text.size() || (runLength + 1 == text.size() &&
                            (text.back() == ' ' || openPair)));
                    // The original marks only the first word of the count.
                    const auto firstCountWord = words.size();
                    const auto previous = plans && !inReplacement && tokenStart < renderEnd ?
                        std::exchange(plans->pendingRepetition, 0u) : 0u;
                    for (const auto& number : polishIntegerWords(std::to_string(count + previous))) {
                        words.push_back(makeWord(number));
                        words.back().suppressSourceMarker = words.size() > firstCountWord + 1;
                    }
                    words.push_back(makeWord("razy"));
                    words.back().suppressSourceMarker = true;
                    if (tokenSize == 2 && !text.starts_with("\r\n")) {
                        words.push_back(makeWord("sekwencja"));
                        words.back().suppressSourceMarker = true;
                    }
                }
                for (const char c : symbols) {
                    if (isDigit(c)) {
                        words.push_back(makeWord(polishIntegerWords(std::string_view(&c, 1)).front()));
                    } else {
                        const auto name = !countRun && isPolishLetter(c) ?
                            repeatedSymbolName(static_cast<char>(lowerPolish(c))) : repeatedSymbolName(c);
                        if (name.empty()) continue;
                        if (name.find(' ') == std::string_view::npos) words.push_back(makeWord(name));
                        else {
                            const auto firstNameWord = words.size();
                            appendWords(voice, name, nullptr, words, true);
                            for (auto& word : std::span(words).subspan(firstNameWord + 1))
                                word.suppressSourceMarker = true;
                        }
                    }
                }
                if (countRun) {
                    words.push_back({{commaPause}});
                    // A spoken letter or digit keeps the pause before a following clitic.
                    words.back().endsSymbolRepetition = !std::ranges::any_of(symbols, [](unsigned char symbol) {
                        return isPolishLetter(symbol) || isDigit(symbol);
                    });
                    const bool pendingWord = (tokenStart == pendingWordEnd &&
                        std::string_view(".!?\n").find(first) == std::string_view::npos) ||
                        (tokenStart && std::string_view(" \t\r\xa0").find(first) != std::string_view::npos &&
                            isPolishLetter(sourceText[tokenStart - 1]));
                    if (source.trackMarkers && !readCharacters && pendingWord && source.firstWord &&
                        !words[source.firstWord - 1].units.empty()) {
                        // FUN_1001d220 flushes the pending word before expanding the run.
                        // Both use the same source position, including after a standalone CR.
                        const auto offset = words[source.firstWord - 1].markerOffset;
                        for (auto& word : std::span(words).subspan(source.firstWord)) word.markerOffset = offset;
                        if (tokenStart >= renderEnd && tokenStart == renderEnd + plans->consumedLookaheadAtCut)
                            plans->pendingWordMarkerAtCut = plans->sourceBase + offset;
                    } else if (source.trackMarkers && !readCharacters && !source.firstWord &&
                            tokenStart == plans->consumedLookahead && plans->pendingWordMarker != std::string_view::npos) {
                        // The word was already flushed by the preceding fragment.
                        // Its marker is absolute, as are the ranges of deferred words.
                        if (tokenStart == renderEnd) plans->pendingWordMarkerAtCut = plans->pendingWordMarker;
                        source.sourceStart += plans->sourceBase;
                        for (auto& word : std::span(words).subspan(source.firstWord)) {
                            word.markerOffset = 0;
                            word.deferredOffset = plans->pendingWordMarker;
                        }
                    }
                }
                text.remove_prefix(runLength);
                if (plans && countRun && !readCharacters && first == '\n') {
                    words.back().endsPhrase = true;
                    finishAtSeparator(tokenStart + count * tokenSize - 1, tokenStart);
                    abbreviationContext = PolishAbbreviationContext::phraseStart;
                    continue;
                }
                if (plans && spokenWords && countRun && std::string_view(" \t\r\xa0").find(first) != std::string_view::npos &&
                    tokenStart < spokenLength && tokenStart + count * tokenSize > spokenLength) {
                    // The run was already pronounced using the lookahead. Do not speak
                    // its remaining bytes again when the next fragment arrives.
                    plans->consumedLookaheadAtCut = tokenStart + count * tokenSize - spokenLength;
                }
                const bool sentenceRun = std::ranges::all_of(symbols, [](char ch) {
                    return std::string_view(".!?").find(ch) != std::string_view::npos;
                });
                if (countRun && sentenceRun && !readCharacters && !options.symbolsProcessed) {
                    if (plans) {
                        words.back().endsPhrase = true;
                        // The whole run closes this plan, even when the fragment ends
                        // inside it. The next fragment skips the remaining separators.
                        finishAtSeparator(tokenStart + count * tokenSize - 1, tokenStart);
                        abbreviationContext = PolishAbbreviationContext::phraseStart;
                        continue;
                    }
                    if (!text.empty() && std::string_view(".!?").find(text.front()) != std::string_view::npos)
                        endSentence(text.front(), 1);
                    skipDirectPlanSeparators();
                    words.back().endsPhrase = !text.empty();
                    abbreviationContext = PolishAbbreviationContext::phraseStart;
                    continue;
                }
                if (plans && first == '.' && !readCharacters) {
                    finishAtSeparator(tokenStart + count * tokenSize - 1);
                    abbreviationContext = PolishAbbreviationContext::phraseStart;
                    continue;
                }
                if (countRun && tokenSize == 2 && symbols[1] == '\r' &&
                        std::string_view(".!?").find(first) != std::string_view::npos) {
                    text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
                    words.back().endsPhrase = !text.empty();
                }
                if (!readCharacters && first == '.' && !text.empty() &&
                    std::string_view("!?").find(text.front()) != std::string_view::npos) {
                    endSentence(text.front(), 1);
                    text.remove_prefix(1);
                }
                continue;
            }
        }
        if (readCharacters) {
            // These glyphs have dictionary defaults for prose, but no name in historical RmS.
            constexpr std::string_view unnamedCharacters = "\x84\x89\x93\x99\xa9\xae\xb1\xb5";
            if (first == '\\' && (!externalDictionary || dictionary->lookup(text.substr(0, 1)).empty())) {
                if (options.readPunctuation && !options.symbolsProcessed) {
                    words.push_back({{commaPause}});
                    words.push_back(makeWord(builtinPunctuationName(first)));
                    words.push_back({{commaPause}});
                } else {
                    words.emplace_back();
                }
            } else if (unnamedCharacters.find(text.front()) == unnamedCharacters.npos) {
                // FUN_1001a8b0 emits both speed commands before the plan is played.
                // Each command closes a nonempty PCM buffer.
                const bool temporarySpeed = plans && isPolishLetter(first) && lowerPolish(first) != first;
                if (temporarySpeed) words.push_back({.control = VoiceControl::planSpeed, .controlValue = 10});
                appendCharacterName(voice, text, words, options.symbolsProcessed);
                if (temporarySpeed) {
                    words.back().uppercaseCharacter = false;
                    words.push_back({.control = VoiceControl::planSpeed});
                }
            }
            text.remove_prefix(1);
            continue;
        }
        if (isSilentControl(first) || (first == '\f' && !paragraphBreaks)) {
            text.remove_prefix(1);
            continue;
        }
        // A caller can mark a complete fragment as continuing without
        // providing a preview. Its final punctuation must still be parsed.
        if (plans && plans->canDeferWords && !inReplacement && options.continuesUtterance && renderEnd < sourceLength &&
            !continued && !continuingRun && !continuingIy && !readCharacters) {
            const auto delimiter = text.find_first_of(" \t\r\n\v\f<>\"[]{}");
            const bool possibleAddress = options.convertAddresses && delimiter == text.npos &&
                (isAsciiLetter(first) || isDigit(first)) &&
                text.find_first_of(".@:+-_$%") != text.npos;
            const bool number = startsNumber && unfinishedNumber(text, options);
            if (possibleAddress || number) {
                deferPrefix();
                break;
            }
        }
        // A control does not consume the initial context. A space, tab or
        // nonbreaking space that survives separator skipping does consume it.
        if (abbreviationContext == PolishAbbreviationContext::phraseStart &&
            std::string_view("\r\n\f").find(text.front()) == std::string_view::npos) {
            const auto upperEnd = std::ranges::find_if_not(text, [](unsigned char ch) {
                return isPolishLetter(ch) && lowerPolish(ch) != ch;
            });
            std::size_t repetitions = 0;
            const bool beforeRun = upperEnd != text.end() && !ordinaryRepetitions &&
                repeatedTokenSize(text.substr(upperEnd - text.begin()), repetitions) != 0;
            const bool startsWithUppercaseWord = upperEnd != text.begin() &&
                (upperEnd == text.end() || beforeRun ||
                    (!isPolishLetter(*upperEnd) && !isDigit(*upperEnd) && *upperEnd != '-'));
            // FUN_10019850 refreshes the stored case only for a leading word.
            // A number or separator consumes the initial position but leaves
            // the case of the previous plan's leading word in force.
            if (plans && !inReplacement) {
                if (isPolishLetter(first) && (upperEnd == text.end() || (!isDigit(*upperEnd) && *upperEnd != '-') ||
                        beforeRun)) plans->uppercaseLead = startsWithUppercaseWord;
                if (plans->uppercaseLead) abbreviationContext = PolishAbbreviationContext::uppercaseLead;
            }
            if (abbreviationContext == PolishAbbreviationContext::phraseStart)
                abbreviationContext = startsWithUppercaseWord ? PolishAbbreviationContext::uppercaseLead :
                PolishAbbreviationContext::ordinary;
        }
        const bool historicalAddresses = plans && !options.symbolsProcessed;
        const bool mayStartPunctuatedEmail = !options.symbolsProcessed &&
            std::string_view("(),;_$-+*'&=%").find(first) != std::string_view::npos &&
            text.substr(0, text.find_first_of(" \t\r\n\v\f")).find('@') != std::string_view::npos;
        if ((!inReplacement || queuedReplacement) && options.convertAddresses && (isPolishLetter(first) || mayStartPunctuatedEmail ||
                (!literalDigits && isDigit(first)))) {
            const auto used = appendInternetAddress(text, dictionary, words, options.symbolsProcessed,
                groupClitics, tokenStart, historicalAddresses);
            if (used) {
                source.trimTerminalMarks = false;
                text.remove_prefix(used);
                continue;
            }
        }
        if (iyLength) {
            const auto sequence = text.substr(0, iyLength);
            if (options.iyReading == PolishIyReading::ringing) {
                words.push_back(makeWord(sequence));
                words.back().alternatingIy = true;
                if (continuingIy) {
                    words.back().suppressSourceMarker = true;
                    words.back().ringingContinuation = true;
                }
                // A clitic shares the stress group with the ringing word.
                // Its last vowel is only known at the end of the sequence.
                auto previous = source.firstWord;
                while (previous && words[previous - 1].queueSpace) --previous;
                const bool clitic = previous ? words[previous - 1].clitic : plans && plans->pendingClitic;
                // A short word can share an audio buffer with surrounding
                // spaces. Both banks exceed 65536 bytes for 64 iy pairs
                // even at pitch 400.
                constexpr std::size_t ringingContext = 128;
                words.back().openRinging = plans && plans->completeTokensAcrossFragments && options.continuesUtterance &&
                    (iyLength == text.size() || (iyLength + 1 == text.size() && text.back() == ' '));
                if (!continuingIy && words.back().openRinging && plans->canDeferWords &&
                    (clitic || (plans->trackMarkers && iyLength < ringingContext))) {
                    words.back().waitingForToken = true;
                    if (tokenStart < renderEnd) {
                        plans->holdToken(tokenStart, 0, words, spokenWords, 1);
                        plans->pendingPrefix.assign(sequence.substr(0, renderEnd - tokenStart));
                        text = {};
                        break;
                    }
                }
            } else {
                for (const auto letter : sequence) {
                    words.push_back(makeWord(lowerPolish(static_cast<unsigned char>(letter)) == 'i' ? "i" : "igrek"));
                    words.back().alternatingIy = true;
                }
            }
            if (needsMoreContext(iyLength) && iyLength >= 8 && tokenStart + iyLength >= renderEnd + 5) {
                // Keep the terminal units for stress and the final word boundary.
                // In ringing mode i+y is one SALS unit, even across a cut.
                const bool ringing = options.iyReading == PolishIyReading::ringing;
                const auto trailingI = lowerPolish(static_cast<unsigned char>(sequence.back())) == 'i';
                const auto reserve = ringing ? 4u + trailingI : 1u;
                if (ringing) {
                    words.back().prefixUnits = words.back().units.size() - 2 - trailingI;
                    words.back().initialRingingY = lowerPolish(first) == 'y';
                    if (!continuingIy) plans->ringingStartsWithY = words.back().initialRingingY;
                }
                plans->holdToken(tokenStart, tokenStart + iyLength - reserve - renderEnd,
                    words, spokenWords, ringing ? 0 : 1);
                if (options.absoluteSourceOffsets) source.spokenPrefix = iyLength - reserve;
                plans->continuingIy = true;
                text = {};
                break;
            }
            if (continuingIy) plans->continuingIy = false;
            // Ordinary words at the utterance end already consume the final mark.
            if (iyLength < text.size() && std::string_view(".!?").find(text[iyLength]) != std::string_view::npos &&
                (iyLength + 1 == text.size() || text[iyLength + 1] == '\f')) {
                endSentence(text[iyLength], iyLength + 1);
                ++iyLength;
            }
            text.remove_prefix(iyLength);
            continue;
        }
        if (options.convertEmoticons && !options.symbolsProcessed && (!inReplacement || queuedReplacement) &&
                (first == ':' || first == ';' || first == '[')) {
            const auto used = appendEmoticon(text, words);
            if (used) {
                text.remove_prefix(used);
                continue;
            }
        }
        if (isDigit(first) && !continued && plans && plans->completeTokensAcrossFragments && !inReplacement &&
                text.size() <= 10) {
            std::size_t end = 0;
            while (end < text.size() && isDigit(text[end])) ++end;
            if (end < 10 && tokenStart >= renderEnd && !plans->pendingRepetition && options.continuesUtterance &&
                (end == text.size() || (end + 1 == text.size() && text[end] == ' ')) &&
                plans->undecidedWord == std::string_view::npos) {
                plans->undecidedWord = words.size();
            }
            if (end < 10 && needsMoreContext(end)) {
                // The tenth digit changes the pronunciation in both number modes.
                plans->holdToken(tokenStart, 0, words, spokenWords, 0);
                auto prefix = 1u;
                for (const auto digit : text.substr(0, renderEnd - tokenStart))
                    prefix = prefix * 10 + (digit - '0');
                plans->pendingInteger = prefix;
                text = {};
                break;
            }
        }
        if (literalDigits && isDigit(first)) {
            auto afterInteger = text;
            std::string compact;
            const auto digits = takeInteger(afterInteger, compact, true);
            const auto end = text.size() - afterInteger.size();
            const bool longInteger = continued || (digits.size() > 9 && (end + 1 >= text.size() ||
                (text[end] != '.' && text[end] != ',') || !isDigit(text[end + 1])));
            bool dottedAddress = false;
            if (end < text.size() && text[end] == '.') {
                std::size_t next = end;
                unsigned dots = 0;
                while (next + 1 < text.size() && text[next] == '.' && isDigit(text[next + 1]) && dots < 3) {
                    next += 2;
                    while (next < text.size() && isDigit(text[next])) ++next;
                    ++dots;
                }
                dottedAddress = dots == 3;
            }
            for (const char digit : digits) {
                words.push_back(makeWord(polishIntegerWords(std::string_view(&digit, 1)).front()));
                if (longInteger) words.push_back({{shortPause}});
            }
            if (longInteger && needsMoreContext(end)) {
                plans->holdToken(tokenStart, tokenStart + end - renderEnd - 1, words, spokenWords, 2);
                if (options.absoluteSourceOffsets) source.spokenPrefix = end - 1;
                plans->continuingDigits = true;
                text = {};
                break;
            }
            if (continued) plans->continuingDigits = false;
            text = afterInteger;
            while (text.size() > 1 && (text.front() == '.' || text.front() == ',') && isDigit(text[1])) {
                const auto separator = text.front();
                words.push_back(makeWord(separator == '.' ? "kropka" : "przecinek"));
                if (separator == '.' && !dottedAddress) words.push_back({{parenthesisPause}});
                text.remove_prefix(1);
                while (!text.empty() && isDigit(text.front())) {
                    words.push_back(makeWord(polishIntegerWords(text.substr(0, 1)).front()));
                    if (longInteger) words.push_back({{shortPause}});
                    text.remove_prefix(1);
                }
            }
            words.push_back({{dottedAddress ? commaPause : parenthesisPause}});
            if (startsSentenceEnd(text)) {
                endSentence(text.front(), 1);
                text.remove_prefix(1);
            }
            continue;
        }
        if (startsNumber) {
            if (literalDigits) {
                words.push_back(makeWord("minus"));
                text.remove_prefix(1);
                continue;
            }
            if (isDigit(first) && !continued) {
                const auto calendar = readPolishCalendarToken(text, options.clock, options.convertDates,
                    options.convertTimes, options.systemDate);
                if (!calendar.words.empty()) {
                    for (const auto& word : calendar.words) {
                        words.push_back(makeWord(word, word == "i" || (options.clock.colloquial &&
                            (word == "za" || word == "po" || word == "do"))));
                    }
                    if (calendar.timeSuffix != PolishTimeSuffix::none) {
                        const bool morning = calendar.timeSuffix == PolishTimeSuffix::beforeNoon;
                        words.push_back(makeWord(morning ? "przed" : "po"));
                        words.push_back(makeWord(morning ? "po\xb3udniem" : "po\xb3udniu"));
                        words.back().suppressSourceMarker = true;
                    }
                    words.push_back({{parenthesisPause}});
                    text.remove_prefix(calendar.length);
                    continue;
                }
            }
            auto afterInteger = text;
            std::string compact;
            // A no-break space between groups of three is part of the number,
            // including in the original ConvertNumber=No mode.
            const auto integer = takeInteger(afterInteger, compact, true);
            auto end = text.size() - afterInteger.size();
            const bool followedByLetter = end < text.size() && isPolishLetter(text[end]);
            const auto digits = first == '-' ? integer.size() - 1 : integer.size();
            const auto adjacentDots = text.substr(end).starts_with("..") ? text.find_first_not_of('.', end) : end;
            const bool beforeAdjacentDots = adjacentDots != end;
            // The original number parser consumes the first dot before checking repeated signs.
            const bool beforeRepeatedDots = beforeAdjacentDots && !inReplacement && countRepetitions &&
                !options.symbolsProcessed && std::min(adjacentDots, text.size()) - end >= 5;
            // SynTalk 1.6.0.8, 0x1001bd90. Ten or more digits are expanded
            // individually and leave the following separator on the input tape.
            const bool longInteger = digits >= 10 || continued;
            const bool partialInteger = longInteger && needsMoreContext(end);
            const bool hasDot = !longInteger && end < text.size() && text[end] == '.';
            const char afterDot = hasDot && end + 1 < text.size() ? text[end + 1] : '\0';
            const bool integerPeriod = hasDot &&
                (!afterDot || std::string_view(" \r\n\f").find(afterDot) != std::string_view::npos);
            // A dot after an integer has its own pronunciation rule. A comma fraction leaves it for the text parser.
            const bool attachedIntegerDot = hasDot && !integerPeriod && !isDigit(afterDot) && afterDot != '.' &&
                (!options.symbolsProcessed || isPolishLetter(afterDot) ||
                    std::string_view(",;:)]}").find(afterDot) != std::string_view::npos);
            const bool decimal = !longInteger && end + 1 < text.size() && (text[end] == ',' || text[end] == '.') &&
                isDigit(text[end + 1]);
            const bool bareComma = !longInteger && !options.symbolsProcessed && !decimal &&
                end < text.size() && text[end] == ',';
            auto numberWords = polishIntegerWords(integer);
            if ((options.separateDigits && !longInteger) || (continued && digits < 10)) {
                numberWords.clear();
                if (first == '-') numberWords.emplace_back("minus");
                for (const char digit : integer.substr(first == '-' ? 1 : 0))
                    numberWords.push_back(polishIntegerWords(std::string_view(&digit, 1)).front());
            }
            const auto fractionOffset = tokenStart + end + 1;
            char separator = 0;
            if (decimal) {
                separator = text[end++];
                const auto start = end;
                while (end < text.size() && isDigit(text[end])) ++end;
                std::size_t repetitions = 0;
                const bool dottedRepetition = separator == '.' && !inReplacement && countRepetitions &&
                    repeatedTokenSize(text.substr(start), repetitions) == 1;
                const bool dottedTime = separator == '.' && options.convertTimes && end < text.size() &&
                    text[end] == ':' && !readPolishCalendarToken(text.substr(start), options.clock, false, true,
                        std::nullopt).words.empty();
                const bool longDottedFraction = separator == '.' && end - start >= 10;
                if (options.separateDigits && separator == ',') {
                    numberWords.emplace_back("oraz");
                    for (const char digit : text.substr(start, end - start))
                        numberWords.push_back(polishIntegerWords(std::string_view(&digit, 1)).front());
                } else if (options.separateDigits || longDottedFraction || dottedRepetition || dottedTime ||
                    (separator == '.' && end < text.size() &&
                    (text[end] == '.' || (text[end] == ',' && end + 1 < text.size() && isDigit(text[end + 1]))))) {
                    end = start;
                    numberWords.emplace_back("kropka");
                } else {
                    numberWords = polishDecimalWords(integer, text.substr(start, end - start), separator, options.decimals);
                }
            }
            bool firstNumberWord = !continued;
            bool afterDecimalPoint = false;
            bool separateFraction = false;
            for (const auto& word : numberWords) {
                words.push_back(makeWord(word));
                // In ConvertNumber=No, the connector and each fractional digit
                // have their own source marker at the beginning of the number.
                if (options.separateDigits && word == "oraz") separateFraction = true;
                words.back().suppressSourceMarker = !firstNumberWord && word != "kropka" && !separateFraction;
                if (afterDecimalPoint && !queuedReplacement) words.back().markerOffset = fractionOffset;
                firstNumberWord = word == "minus";
                if (longInteger && word != "minus") words.push_back({{shortPause}});
                if (separator == '.' && word == "kropka") {
                    afterDecimalPoint = true;
                    firstNumberWord = true;
                    words.push_back({{parenthesisPause}});
                }
            }
            const bool followedBySpace = end < text.size() &&
                (text[end] == ' ' || static_cast<unsigned char>(text[end]) == 0xa0);
            // 0x1001b085 emits a separate pause after a number, including
            // before a symbol that is silent without the external dictionary.
            constexpr std::string_view numberSeparators = ":;\\/-)]}>%+*=@&$#!?|^~\r\n\t\f\x7f";
            const bool followedBySeparator = end < text.size() &&
                (isSilentControl(text[end]) || static_cast<unsigned char>(text[end]) >= 0x80 ||
                    numberSeparators.find(text[end]) != numberSeparators.npos ||
                    (!options.symbolsProcessed &&
                    std::string_view("'`_\"<([{").find(text[end]) != std::string_view::npos));
            const bool dotAlreadyPaused = separator == '.' && numberWords.back() == "kropka";
            // The number after a spoken decimal point consumes a trailing comma like an integer.
            const bool dottedTrailingComma = separator == '.' && !dotAlreadyPaused && !options.symbolsProcessed &&
                end < text.size() && text[end] == ',';
            if (!dotAlreadyPaused && (decimal || followedBySpace || followedBySeparator || followedByLetter ||
                    end == text.size() || integerPeriod || attachedIntegerDot || bareComma ||
                    longInteger || beforeAdjacentDots) && !partialInteger) {
                words.push_back({{parenthesisPause}});
                if (afterDecimalPoint && !queuedReplacement) words.back().markerOffset = fractionOffset;
            }
            if (longInteger) {
                if (partialInteger) {
                    // Retain the last digit as prosodic context. Rendering it
                    // here would give it the accent of a phrase-final vowel.
                    plans->holdToken(tokenStart, tokenStart + end - renderEnd - 1, words, spokenWords, 2);
                    if (options.absoluteSourceOffsets) source.spokenPrefix = end - 1;
                    plans->continuingDigits = true;
                    text = {};
                    break;
                }
                if (continued) plans->continuingDigits = false;
                text.remove_prefix(end);
                continue;
            }
            if (beforeRepeatedDots) {
                ++end;
            } else if (beforeAdjacentDots) {
                endSentence('.', std::min(adjacentDots, text.size()));
                const auto punctuationStart = words.size();
                if (options.readPunctuation && !options.symbolsProcessed) appendSpokenPunctuation(words, '.');
                else words.push_back({{sentencePause}, false, PolishWordMode::ordinary, true});
                if (plans) {
                    // The number parser has already consumed the first dot.
                    if (!queuedReplacement) {
                        for (auto& word : std::span(words).subspan(punctuationStart))
                            word.markerOffset = tokenStart + end + 1;
                    }
                    finishAtSeparator(tokenStart + end + 1);
                    abbreviationContext = contextAfterPlanSeparator(text);
                    continue;
                }
                end = std::min(adjacentDots, text.size());
                if (!options.symbolsProcessed) end += periodSuffix(text.substr(end), options.readSeparators);
            }
            if (integerPeriod) endSentence('.', end + 1);
            if (dottedTrailingComma && options.inflection) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, ','});
            }
            if (integerPeriod || attachedIntegerDot || bareComma || dottedTrailingComma) ++end;
            text.remove_prefix(end);
        } else if (isPolishLetter(first)) {
            std::size_t end = 1;
            std::size_t letters = 1;
            while (letters < maxWordLength && end < text.size()) {
                if (text[end] == '\r' && !text.substr(end).starts_with("\r\n")) {
                    // A standalone CR takes a parser step but does not flush the word.
                    ++end;
                    continue;
                }
                if (!isPolishLetter(text[end])) break;
                std::size_t count = 0;
                if (!inReplacement && !ordinaryRepetitions) {
                    const auto size = repeatedTokenSize(text.substr(end), count);
                    if (size && (!options.symbolsProcessed ||
                            std::ranges::all_of(text.substr(end, size), isPolishLetter))) break;
                }
                ++end;
                ++letters;
            }
            if (plans) {
                const auto budget = planIterationLimit - plans->iterations + 1;
                if (!inReplacement && plans->canDeferWords && tokenStart >= renderEnd &&
                    options.continuesUtterance && (end == text.size() ||
                        (end + 1 == text.size() && text[end] == ' ')) && letters < maxWordLength &&
                    plans->undecidedWord == std::string_view::npos) {
                    plans->undecidedWord = words.size();
                }
                if (!inReplacement && plans->canDeferWords && letters < maxWordLength && end < budget &&
                    needsMoreContext(end)) {
                    // A short window can end inside an ordinary word, even
                    // after an undecided repetition has become part of it.
                    deferPrefix();
                    break;
                }
                const bool needsDelimiter = letters < maxWordLength && !(queuedReplacement && end == text.size());
                // At the limit the original discards the partially collected word, including its consumed bytes.
                if (end > budget || (end == budget && needsDelimiter)) {
                    text.remove_prefix(budget);
                    plans->iterations = planIterationLimit;
                    continue;
                }
                plans->iterations += needsDelimiter ? end : end - 1;
            }
            auto token = text.substr(0, end);
            std::string compact;
            if (letters != end) {
                compact.reserve(letters + 1);
                std::ranges::remove_copy(token, std::back_inserter(compact), '\r');
                token = compact;
            }
            std::string_view replacement;
            bool spell = false;
            if (dictionary && options.useExternalDictionary) {
                if (end < text.size() && text[end] == '.') {
                    if (compact.empty()) token = text.substr(0, end + 1);
                    else {
                        compact.push_back('.');
                        token = compact;
                    }
                    replacement = dictionary->lookup(token);
                    spell = options.convertAbbreviations && dictionary->spells(token);
                    if (spell || replacement.empty()) token.remove_suffix(1);
                    if (spell || !replacement.empty()) ++end;
                }
                if (!spell && replacement.empty()) {
                    replacement = dictionary->lookup(token);
                }
            }
            spell = spell || (options.convertAbbreviations && options.useExternalDictionary &&
                dictionary && dictionary->spells(token));
            if (options.convertAbbreviations && options.contextualAbbreviations &&
                    abbreviationContext != PolishAbbreviationContext::uppercaseLead && (token == "W" || token == "Z")) {
                const auto next = nextWord(text.substr(end));
                const bool lowercase = std::ranges::any_of(next, [](unsigned char ch) { return lowerPolish(ch) == ch; });
                // FUN_10017aa0 scans past numbers and even sentence separators.
                // An unfinished uppercase word can still acquire a lowercase suffix.
                if (!spell && !lowercase && plans &&
                    (next.empty() || next.data() + next.size() == text.data() + text.size())) {
                    if (plans->scanningStream) return;
                    if (plans->canDeferWords && !inReplacement && options.continuesUtterance) {
                        plans->iterations -= letters - 1;
                        deferPrefix();
                        break;
                    }
                }
                spell = spell || lowercase;
            }
            if (token.size() == 1 && lowerPolish(first) == 0xf3) replacement = {};
            // FUN_100193f0 returns the main input when a final sign flushes
            // a pending word. Only then can FUN_1001a440 spell the word.
            const bool finalSign = queuedReplacement && end + 1 == text.size() &&
                std::string_view(".!?-").find(text[end]) != std::string_view::npos;
            if (finalSign && options.convertAbbreviations && token.size() == 1 &&
                    (first == 'W' || first == 'Z' || first == 'Y'))
                spell = true;
            bool deferredReplacement = false;
            if (!replacement.empty()) {
                const auto replacementStart = words.size();
                appendReplacement(replacement, end);
                std::size_t repetitions = 0;
                const auto next = text.substr(end);
                const auto tagEnd = phoneticTagEnd(replacement);
                const bool phoneticReplacement = tagEnd != std::string_view::npos &&
                    tagEnd + 2 == replacement.size() && !words.empty() && words.back().mode == PolishWordMode::phonetic;
                const bool plainReplacement = std::ranges::all_of(replacement, [](unsigned char ch) {
                    return isPolishLetter(ch) || ch == ' ';
                });
                if (!inReplacement && countRepetitions && (phoneticReplacement || plainReplacement)) {
                    const auto tokenSize = repeatedTokenSize(next, repetitions);
                    const auto repeatedToken = next.substr(0, tokenSize);
                    const bool hasSentenceSign = repeatedToken.find_first_of(".!?") != std::string_view::npos;
                    const bool alphanumericRun = std::ranges::all_of(repeatedToken, [](unsigned char ch) {
                        return isPolishLetter(ch) || isDigit(ch);
                    });
                    if (tokenSize && !hasSentenceSign && (phoneticReplacement || alphanumericRun) &&
                            !(literalDigits && isDigit(next.front()))) {
                        // The repetition precedes the expansion queued when the preceding token was flushed.
                        const auto afterReplacement = words.size();
                        const auto span = tokenSize * repetitions;
                        appendWords(voice, next.substr(0, span), dictionary, words, false, options);
                        std::rotate(words.begin() + replacementStart, words.begin() + afterReplacement, words.end());
                        end += span;
                        deferredReplacement = true;
                    }
                }
            } else if ((!inReplacement || finalSign) && options.convertAbbreviations &&
                    (spell || (first < 0x80 && needsSpelling(token)))) {
                words.push_back({{commaPause}, false, PolishWordMode::spelled});
                for (const char letter : token) {
                    const auto lower = lowerPolish(static_cast<unsigned char>(letter));
                    const auto name = lower == 0xe6 ? "\xe6" "e" : letterName(lower);
                    if (name.empty()) throw std::invalid_argument("Unsupported letter name in Polish abbreviation");
                    auto word = makeWord(name);
                    word.mode = PolishWordMode::spelled;
                    words.push_back(std::move(word));
                }
                words.push_back({{commaPause}, false, PolishWordMode::spelled});
            } else {
                // The digit branch in FUN_1001a8b0 flushes the entire
                // preceding word with the group-ending flag set.
                const bool directlyBeforeDigit = end < text.size() && isDigit(text[end]);
                const bool directlyBeforeTag = end < text.size() && text[end] == '\\';
                const bool directlyBeforeHardSpace = end < text.size() &&
                    static_cast<unsigned char>(text[end]) == 0xa0;
                const bool directlyBeforePunctuation = !options.symbolsProcessed && end < text.size() &&
                    !isPolishLetter(text[end]) && !isDigit(text[end]) &&
                    std::string_view(" \t\r\n\f\xa0").find(text[end]) == std::string_view::npos;
                // A spoken space closes the group even inside an expansion,
                // where the alphabet itself is unavailable for that space.
                const bool spokenDelimiter = queuedReplacement && options.readSeparators && end < text.size() &&
                    text[end] == ' ';
                words.push_back(makeWord(token,
                    groupClitics && !spokenDelimiter && !directlyBeforeDigit && !directlyBeforeTag && !directlyBeforeHardSpace &&
                        !directlyBeforePunctuation,
                    options.inflection != 0));
            }
            const bool consumedDictionaryPeriod = !replacement.empty() && text[end - 1] == '.';
            if (!inReplacement && letters < maxWordLength && !consumedDictionaryPeriod)
                pendingWordEnd = tokenStart + end;
            text.remove_prefix(end);
            // A final LF that flushes a pending word is consumed at end of input.
            // A subsequent LF, or one after an already emitted token, gets its own pause.
            pendingWordBeforeLine = plans && !inReplacement && letters < maxWordLength &&
                !consumedDictionaryPeriod && !options.continuesUtterance && text.ends_with('\n') &&
                text.find_first_not_of('\r') == text.size() - 1;
            if (pendingWordBeforeLine && renderEnd > tokenStart && renderEnd < sourceLength &&
                    (renderEnd >= tokenStart + end || plans->completeTokensAcrossFragments)) {
                if (renderEnd < tokenStart + end)
                    plans->consumedLookaheadAtCut = tokenStart + end - renderEnd;
                plans->cutInSeparatorSuffix = true;
            }
            if (plans && plans->endsInput && !inReplacement) {
                text = {};
                continue;
            }
            if (plans && !replacement.empty() && !plans->boundaries.empty() &&
                    plans->boundaries.back().replacementStart == tokenStart &&
                    plans->boundaries.back().separatorEnd != std::string_view::npos &&
                    plans->boundaries.back().wordEnd == words.size()) {
                // FUN_100193f0 returns the main input when the expansion is
                // exhausted. The same separator scan then skips its suffix.
                const auto skipped = legacyPlanSeparatorSuffix(text);
                const auto cursor = tokenStart + end + skipped;
                plans->endsInput = skipped == text.size();
                plans->boundaries.back().sourceEnd = cursor - (plans->endsInput && skipped ? 1 : 0);
                if (tokenStart < renderEnd && renderEnd <= cursor) {
                    if (renderEnd < tokenStart + end)
                        plans->consumedLookaheadAtCut = tokenStart + end - renderEnd;
                    plans->cutInSeparatorSuffix = true;
                }
                source.spokenPrefix = end;
                text.remove_prefix(skipped);
                abbreviationContext = contextAfterPlanSeparator(text);
                continue;
            }
            if (finalSign) {
                // At the end of a replacement the next byte belongs to the
                // original input. The final mark only flushes the pending word.
                text.remove_prefix(1);
            } else if (!inReplacement && (!(deferredReplacement || consumedDictionaryPeriod) || options.symbolsProcessed))
                consumeAttachedTerminalMark();
            if (queuedReplacement && plans->trackMarkers && words.size() > source.firstWord && !text.empty()) {
                // FUN_1001a8b0 marks a continuation inside a replacement when
                // the word was flushed by a delimiter other than a sentence end.
                const bool sentenceEnd = std::string_view(".!?\n-").find(text.front()) != text.npos;
                const bool firstSpace = tokenStart == 0 && text.front() == ' ';
                const bool afterOpeningMark = tokenStart == 1 && sourceText.front() == '(' && text.front() != ' ';
                if (!sentenceEnd && !firstSpace && !afterOpeningMark) words.back().suppressSourceMarker = true;
            }
        } else if (first == ' ') {
            const auto end = plans ? 1 : text.find_first_not_of(' ');
            if (plans && (!options.readSeparators || queuedReplacement)) {
                Word space;
                space.queueSpace = true;
                words.push_back(std::move(space));
            }
            if (options.wordPauseMs && !words.empty() && end < text.size() &&
                (isPolishLetter(text[end]) || isDigit(text[end])) &&
                !words.back().sentenceMark && !words.back().extraPauseMs && !words.back().endsPhrase) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, 0, options.wordPauseMs});
            }
            if (options.readSeparators && !queuedReplacement) {
                const auto spaces = end == std::string_view::npos ? text.size() : end;
                for (std::size_t i = 0; i < spaces; ++i) {
                    words.push_back({{commaPause}});
                    words.push_back(makeWord("spacja"));
                    words.push_back({{commaPause}});
                }
                for (auto& word : std::span(words).subspan(source.firstWord)) word.spokenSpace = true;
            }
            text.remove_prefix(end == std::string_view::npos ? text.size() : end);
        } else if (first == 0x85) {
            if (!words.empty()) endSentence('.', 1);
            else if (sentences) source.sentenceEnd = 1;
            if (plans) words.emplace_back();
            text.remove_prefix(1);
        } else if (first == 0x96 || first == 0x97) {
            if (options.inflection && !inReplacement && !readCharacters) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, '-'});
            } else if (plans) {
                words.push_back({});
            }
            text.remove_prefix(1);
        } else if (first == 0xa0) {
            if (plans) {
                Word space;
                space.queueSpace = true;
                space.suppressSourceMarker = queuedReplacement;
                words.push_back(std::move(space));
            }
            text.remove_prefix(1);
        } else if (first == '\r') {
            text.remove_prefix(1);
        } else if (first == '\n') {
            const auto end = text.find_first_not_of("\r\n");
            if (sentences) {
                const auto nextLine = text.find_first_not_of(" \t", 1);
                source.paragraphEnd = nextLine < text.size() && (text[nextLine] == '\r' || text[nextLine] == '\n');
            }
            const bool linePause = plans ? plans->hasLineContent(words) && !(pendingWordBeforeLine && text.size() == 1) :
                (!words.empty() || afterSpokenLinePrefix) && text.find_first_not_of(" \r\n") != std::string_view::npos;
            if (linePause) {
                words.push_back({{commaPause}, false, PolishWordMode::lineBreak});
            }
            if (options.inflection && !inReplacement && !readCharacters && startsDialogueDash(text)) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, '.'});
            }
            if (plans) {
                if (!linePause && !words.empty() && words.back().layoutTab)
                    words.back().endsPhrase = true;
                if (pendingWordBeforeLine && text.size() == 1) {
                    finishPlan(sourceLength, words.size(), true, false, tokenStart);
                    text = {};
                } else {
                    finishAtSeparator(tokenStart);
                }
                abbreviationContext = PolishAbbreviationContext::phraseStart;
                continue;
            }
            text.remove_prefix(end == std::string_view::npos ? text.size() : end);
            const auto lineEnd = sourceLength - text.size();
            if (options.readSeparators && !options.symbolsProcessed) {
                text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
            }
            abbreviationContext = PolishAbbreviationContext::phraseStart;
            if (spokenWords && tokenStart < spokenLength && sourceLength - text.size() >= spokenLength) {
                *spokenWords = words.size();
                if (state) {
                    state->readCharacters = readCharacters;
                    state->abbreviationContext = spokenLength > lineEnd ?
                        PolishAbbreviationContext::beforeLineBreak : PolishAbbreviationContext::afterLineBreak;
                }
                state = nullptr;
                spokenWords = nullptr;
            }
        } else if (first == 0x7f) {
            // DEL leaves a silent word in the queue, with its own source position.
            if (plans) words.emplace_back();
            text.remove_prefix(1);
        } else if (first == '\f') {
            source.paragraphEnd = sentences != nullptr;
            if (options.inflection && !words.empty() && !words.back().sentenceMark) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, '.'});
            }
            if ((!words.empty() || afterSpokenParagraphPrefix) && options.paragraphPauseMs) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, 0, options.paragraphPauseMs});
            }
            afterSpokenParagraphPrefix = false;
            text.remove_prefix(1);
            abbreviationContext = PolishAbbreviationContext::phraseStart;
        } else {
            if (const auto dots = first == '.' ? threeDotSpan(text) : 0) {
                if (!words.empty()) endSentence('.', dots);
                else if (sentences) source.sentenceEnd = dots;
                if (options.readPunctuation && !queuedReplacement) appendSpokenPunctuation(words, '.');
                else words.push_back({{sentencePause}, false, PolishWordMode::ordinary, true});
                if (plans) {
                    finishAtSeparator(tokenStart);
                    abbreviationContext = options.symbolsProcessed ?
                        PolishAbbreviationContext::phraseStart : contextAfterPlanSeparator(text);
                    continue;
                }
                text.remove_prefix(dots);
                if (!options.symbolsProcessed) skipDirectPlanSeparators();
                abbreviationContext = options.symbolsProcessed ?
                    PolishAbbreviationContext::phraseStart : contextAfterPlanSeparator(text);
                if (options.readSeparators) text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
                continue;
            }
            const auto symbol = text.substr(0, 1);
            const bool sentenceEnd = first == '.' || first == '!' || first == '?';
            const bool builtinSentenceEnd = !externalDictionary && !options.symbolsProcessed &&
                (first == '!' || first == '?');
            const auto space = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\xa0' || ch == '\r' || ch == '\n'; };
            const bool spacedDash = first == '-' && (tokenStart == 0 || space(sourceText[tokenStart - 1])) &&
                (text.size() == 1 || space(text[1]));
            const bool clauseEnd = options.inflection && !inReplacement &&
                (spacedDash || std::string_view(",;:").find(static_cast<char>(first)) != std::string_view::npos);
            const bool followedByAddress = !inReplacement && options.convertAddresses && !historicalAddresses &&
                std::string_view("!?;,()").find(first) != std::string_view::npos &&
                text.size() > 1 && isPolishLetter(text[1]);
            if (followedByAddress) {
                const auto adjacent = text.substr(1, text.find_first_of(" \t\r\n\v\f(),;", 1) - 1);
                const auto mailAt = adjacent.find('@');
                if (mailAt != std::string_view::npos && std::ranges::none_of(adjacent.substr(0, mailAt), isDigit)) {
                    std::vector<Word> address;
                    if (appendInternetAddress(adjacent, dictionary, address, options.symbolsProcessed,
                            groupClitics, tokenStart + 1, false)) {
                        if (sentenceEnd && !words.empty()) endSentence(text.front(), 1);
                        if (clauseEnd) words.push_back({{}, false, PolishWordMode::ordinary, false, text.front()});
                        const auto pause = sentenceEnd ? sentencePause :
                            !options.symbolsProcessed && (first == '(' || first == ')') ? parenthesisPause : commaPause;
                        Word boundary{{pause}, false, PolishWordMode::ordinary, sentenceEnd};
                        if (!options.symbolsProcessed && sentenceEnd &&
                            (!groupClitics || std::string_view("aeiouyAEIOUY").find(text[1]) != std::string_view::npos)) {
                            boundary.units.push_back(parenthesisPause);
                            // Match the pronunciation of an internal period in the local part.
                            boundary.endsPhrase = false;
                        }
                        words.push_back(std::move(boundary));
                        // Process the address on its own iteration so its source range starts after the mark.
                        text.remove_prefix(1);
                        continue;
                    }
                }
            }
            const bool writtenTimeSeparator = first == ':' && !options.convertTimes && text.size() > 1 &&
                isDigit(text[1]) && !words.empty() && words.back().units.size() == 1 &&
                words.back().units.front() == parenthesisPause;
            const auto replacement = dictionary && options.useExternalDictionary &&
                (!options.symbolsProcessed || writtenTimeSeparator) ?
                dictionary->lookup(symbol) : std::string_view{};
            const bool lastInExpansion = queuedReplacement && text.size() == 1 && (sentenceEnd || first == '-');
            const bool readBuiltinName = replacement.empty() && (options.readPunctuation ||
                (!externalDictionary && !inReplacement && first == '_')) && (!inReplacement || lastInExpansion);
            const auto builtinName = !options.symbolsProcessed && readBuiltinName ?
                builtinPunctuationName(first) : std::string_view{};
            if (sentenceEnd && !words.empty()) endSentence(text.front(), 1);
            else if (sentenceEnd) {
                if (sentences) source.sentenceEnd = 1;
                if (options.inflection) {
                    // This mark can be supplied by a separate adapter fragment.
                    words.push_back({{}, false, PolishWordMode::ordinary, false, text.front()});
                }
            }
            if (clauseEnd && !spacedDash && !writtenTimeSeparator) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, text.front()});
                if (first == ':') {
                    const auto quote = text.find_first_not_of(" \t", 1);
                    words.back().startsQuotedSpeech = quote < text.size() &&
                        std::string_view("\"\x84\x93\xab\xbb").find(text[quote]) != std::string_view::npos;
                }
            }
            if (options.symbolsProcessed && !inReplacement && !writtenTimeSeparator) {
                if (sentenceEnd) {
                    words.push_back({{sentencePause}, false, PolishWordMode::ordinary, true});
                } else if (std::string_view(",:;-/()[]{}<>\t\x96\x97").find(text.front()) != std::string_view::npos) {
                    words.push_back({{commaPause}});
                }
            } else if (options.readPunctuation && (!inReplacement || lastInExpansion) && (first == '.' || first == ',')) {
                appendSpokenPunctuation(words, text.front());
            } else if (!builtinName.empty()) {
                words.push_back({{commaPause}});
                const auto nameStart = words.size();
                appendWords(voice, builtinName, nullptr, words, true);
                // FUN_1001a440 treats the name as a single expansion, with
                // independent markers for the two pauses around it.
                for (auto& word : std::span(words).subspan(nameStart + 1))
                    word.suppressSourceMarker = true;
                words.push_back({{commaPause}, false, PolishWordMode::ordinary, sentenceEnd});
            } else if (!replacement.empty()) {
                if (sentenceEnd && !words.empty()) {
                    words.push_back({{}, false, PolishWordMode::ordinary, true});
                    words.back().suppressSourceMarker = true;
                }
                if (plans && (first == '?' || first == '!')) {
                    // The phrase break belongs to the preceding plan. The
                    // first actual word of the new plan can exceed 64 KiB.
                    finishPlan(tokenStart + 1, words.size(), false);
                }
                const auto replacementStart = words.size();
                appendReplacement(replacement, 1);
                if (clauseEnd && spacedDash) {
                    for (auto& word : std::span(words).subspan(replacementStart)) word.dashName = true;
                }
            } else if (std::string_view(".,!?;:/-()<>{}|\t").find(static_cast<char>(first)) != std::string_view::npos) {
                auto word = first == '/' || first == '-' || first == '|' ? Word{} : makeWord(symbol);
                word.endsPhrase = sentenceEnd;
                words.push_back(std::move(word));
            } else if (inReplacement && !queuedReplacement) {
                break;
            } else if (externalDictionary && first < 0x80 && first != '\\') {
                words.push_back({{commaPause}});
            } else if (plans) {
                // Unnamed CP1250 bytes keep a source record even when the
                // external dictionary has no pronunciation for the byte.
                words.push_back({});
            }
            if (first == '\t' && words.size() == source.firstWord + 1 && words.back().units.size() == 1 &&
                words.back().units.front() == commaPause)
                words.back().layoutTab = true;
            if (queuedReplacement && plans->trackMarkers && tokenStart != 0 && !sentenceEnd &&
                    first != '\t' && first != '-' && words.size() > source.firstWord)
                words.back().suppressSourceMarker = true;
            if (clauseEnd && spacedDash) {
                words.push_back({{}, false, PolishWordMode::ordinary, false, '-'});
            }
            if (plans && (first == '.' || (sentenceEnd && replacement.empty()))) {
                finishAtSeparator(tokenStart);
            } else {
                text.remove_prefix(1);
                if (builtinSentenceEnd || (!plans && !options.symbolsProcessed && first == '.'))
                    skipDirectPlanSeparators();
            }
            if (builtinSentenceEnd || first == '.') {
                abbreviationContext = options.symbolsProcessed ?
                    PolishAbbreviationContext::phraseStart : contextAfterPlanSeparator(text);
            } else if (sentenceEnd) {
                abbreviationContext = PolishAbbreviationContext::ordinary;
            }
            if (!plans && options.readSeparators && first == '.') {
                if (spokenWords && sourceLength - text.size() == spokenLength && text.starts_with(' '))
                    directSeparatorAtCut = true;
                text.remove_prefix(std::min(text.find_first_not_of(' '), text.size()));
            }
        }
    }
    if (spokenWords && plans && !options.continuesUtterance && spokenLength + 1 == sourceLength &&
        std::string_view(".!?").find(sourceText.back()) != std::string_view::npos && text.empty() &&
        !plans->cutInSeparatorSuffix) {
        // The last token consumed the attached mark without opening a new parser iteration.
        plans->consumedTerminalMark = sourceText.back();
    }
    if (spokenWords && plans && plans->completeTokensAcrossFragments && !plans->cutInSeparatorSuffix &&
            !plans->consumedTerminalMark && !plans->consumedLookaheadAtCut) {
        plans->consumedLookaheadAtCut = sourceLength - spokenLength;
    }
    if (spokenWords && plans && (plans->cutInSeparatorSuffix || plans->consumedTerminalMark || plans->consumedLookaheadAtCut)) {
        *spokenWords = words.size();
        plans->iterationsAtCut = plans->iterations;
        plans->uppercaseLeadAtCut = plans->uppercaseLead;
    }
    if (spokenWords && directSeparatorAtCut) *spokenWords = words.size();
    if (!text.empty() && (!sentences || sentences->active))
        throw std::invalid_argument("Unsupported token in the ordinary Polish phrase");
    if (plans && !queuedReplacement && !plans->endsInput) {
        if (plans->iterations == planIterationLimit) finishPlan(sourceLength, words.size(), false, true);
        if (!plans->iterationsAtCut) plans->contentAtCut = plans->hasLineContent(words);
        plans->boundaries.push_back({sourceLength, words.size(), false, true});
    }
    if (state) {
        state->readCharacters = readCharacters;
        state->abbreviationContext = contextAtCut();
    }
}

void prepareProsodyGroup(const SalsVoice& voice, std::span<Word> words, std::span<std::uint8_t> stress,
    bool& colloquialPronunciation)
{
    std::size_t ending = words.size();
    for (std::size_t index = words.size(); index > 0; --index) {
        const auto& word = words[index - 1];
        const auto vowels = word.spelledAddressVowel ? 1 : countPolishVowels(voice, word.units);
        if (vowels == 0) continue;
        ending = index - 1;
        stress[ending] = true;
        if (vowels == 1 && ending > 0) {
            std::size_t previous = ending;
            while (previous > 0 && words[previous - 1].units.empty()) --previous;
            if (previous > 0 && countPolishVowels(voice, words[previous - 1].units) > 0) {
                stress[previous - 1] = true;
            }
        }
        break;
    }
    if (ending < words.size() && words[ending].mode != PolishWordMode::phonetic) {
        devoicePolishEnding(voice, words[ending].units);
    }
    for (auto& word : words) {
        if (word.control == VoiceControl::pronunciation) colloquialPronunciation = word.controlValue != 0;
        else if (word.control == VoiceControl::reset) colloquialPronunciation = true;
        else if (word.mode != PolishWordMode::phonetic) applyPolishWordContext(voice, word.units, colloquialPronunciation);
    }
    if (ending < words.size() && words[ending].mode != PolishWordMode::phonetic) {
        applyPolishGroupEnding(voice, words[ending].units);
    }
}

void prepareProsody(const SalsVoice& voice, std::span<Word> words, std::span<std::uint8_t> stress,
    const PolishSpeechOptions& options)
{
    std::size_t start = 0;
    bool colloquialPronunciation = options.colloquialPronunciation;
    bool groupClitics = options.fluentSpeech;
    for (std::size_t index = 0; index < words.size(); ++index) {
        const auto& word = words[index];
        if (word.control == VoiceControl::reset) groupClitics = true;
        else if (word.control == VoiceControl::wordRhythm) groupClitics = word.controlValue == 0;
        // Silent source records are still reported, but FUN_10015ea0
        // excludes them when indexing the words in an accent group.
        if (word.sentenceMark || word.extraPauseMs || (word.units.empty() && word.control == VoiceControl::none) ||
            word.isSilentControl()) continue;
        if (groupClitics && word.clitic && countPolishVowels(voice, word.units) == 1) {
            auto next = index + 1;
            // A named sentence mark starts a new plan. Its silent boundary
            // must close the preceding stress group before the name is spoken.
            while (next < words.size() && !words[next].endsPhrase && (words[next].isSilentControl() ||
                (words[next].units.empty() && words[next].control == VoiceControl::none &&
                    !words[next].sentenceMark && !words[next].extraPauseMs))) ++next;
            if (next < words.size() && !words[next].endsPhrase && !words[next].sentenceMark &&
                words[next].control != VoiceControl::pause &&
                words[next].control != VoiceControl::linkedAudio) continue;
        }
        const auto length = index - start + 1;
        prepareProsodyGroup(voice, words.subspan(start, length), stress.subspan(start, length), colloquialPronunciation);
        start = index + 1;
    }
}

} // namespace

std::size_t countablePolishRepetitionEnd(std::string_view text)
{
    const auto first = text.find_first_not_of(" (\"\x17\x84\x93\xab\xbb");
    if (first == std::string_view::npos || first > 16) return 0;
    const auto token = text.substr(first);
    std::size_t count = 0;
    const auto width = repeatedTokenSize(token, count);
    const auto letterOrDigit = [](unsigned char ch) { return isPolishLetter(ch) || isDigit(ch); };
    if (!width || !std::ranges::all_of(token.substr(0, width), letterOrDigit)) return 0;
    return first + width * count;
}

bool scanPolishSentences(const SalsVoice& voice, std::string_view text, const PolishDictionary* dictionary,
    const PolishSpeechOptions& options, const PolishSentenceSink& receive, bool acceptLinkedAudio,
    bool acceptSettingsDialog, PolishSpeechState* state)
{
    std::vector<Word> words;
    auto nextState = state ? *state : PolishSpeechState{.gain = voiceControlGain(options.initialVolume)};
    SentenceSource sentences{receive, nextState};
    appendWords(voice, text, dictionary, words, false, options, true, acceptLinkedAudio, acceptSettingsDialog,
        &sentences, &nextState);
    sentences.finish(sentences.end, false);
    if (sentences.active && state) *state = sentences.state;
    return sentences.active;
}

std::vector<PolishPlanBoundary> scanPolishPlanBoundaries(const SalsVoice& voice, std::string_view text,
    const PolishDictionary* dictionary, const PolishSpeechOptions& options)
{
    std::vector<Word> words;
    std::vector<PolishPlanBoundary> plans;
    LegacyPlanState planState{plans};
    appendWords(voice, text, dictionary, words, false, options, false, true, options.legacyControlTags,
        nullptr, nullptr, std::string_view::npos, nullptr, &planState);
    return plans;
}

namespace {

std::size_t completePlanLength(const SalsVoice& voice, const PolishDictionary* dictionary,
    std::string_view pending, std::size_t available, const PolishSpeechOptions& options,
    const PolishSpeechState& speech, LegacyQueueState& queue, bool linkedAudio, bool settingsDialog)
{
    // A dot inside an unfinished address or number may look like a sentence
    // boundary. Wait for a delimiter and enough input to disambiguate a
    // repeated pair before committing a plan.
    constexpr std::size_t pairContext = 2 * 4 - 1;
    if (pending.size() < queue.nextPlanScan) return 0;
    const auto delimiter = pending.find_last_of(" \t\r\n\f");
    const auto mark = pending.find_first_of(".!?\n");
    const bool mayContainAudio = (linkedAudio || options.legacyControlTags) &&
        pending.find('\\') != std::string::npos;
    if (!mayContainAudio && (delimiter == std::string::npos ||
            (mark == std::string::npos && pending.size() < legacyPlanIterationLimit + pairContext)))
        return 0;
    // A long run without a complete plan must not be parsed again for every
    // byte. The original also ends a plan after 2048 parser iterations.
    queue.nextPlanScan = pending.size() + std::max(pairContext, pending.size() / 4);
    std::vector<Word> words;
    std::vector<PolishPlanBoundary> plans;
    LegacyPlanState planState{plans};
    planState.scanningStream = true;
    planState.uppercaseLead = (queue.parserIterations & legacyQueueUppercaseLead) != 0;
    auto state = speech;
    appendWords(voice, pending, dictionary, words, false, options, false, linkedAudio,
        settingsDialog, nullptr, &state, std::string_view::npos, nullptr, &planState);
    std::size_t length = 0;
    for (const auto& plan : plans) {
        // All the plans in an expansion share the source span of its key.
        // Cutting at an internal separator would also commit the open tail
        // before a later rhythm command could take effect.
        if (plan.replacementStart != std::string_view::npos &&
            !(planState.endedByReplacement && &plan == &plans.back())) continue;
        const auto boundary = plan.iterationLimit ? plan.sourceEnd : plan.separatorEnd;
        // Only a complete Wav command supplies its own delimiter. An unrelated
        // control earlier in the text cannot settle a dot in a later address.
        const bool endsWithRecording = plan.wordEnd && words[plan.wordEnd - 1].control == VoiceControl::linkedAudio;
        const bool delimited = delimiter != std::string::npos && boundary <= delimiter + 1;
        if (boundary != std::string_view::npos && plan.sourceEnd >= boundary &&
            plan.sourceEnd <= available &&
            plan.sourceEnd < pending.size() && (endsWithRecording || delimited) &&
            pending.size() - boundary >= pairContext) {
            length = plan.sourceEnd;
        }
    }
    return length;
}

} // namespace

bool streamPolishPhrase(std::span<const SalsVoice> voices, std::string_view text,
    std::uint16_t pitch, const PolishDictionary* dictionary,
    const std::function<bool(std::span<const std::int16_t>)>& receive, const PolishSpeechOptions& options,
    const std::function<bool(std::uint32_t)>& bookmark, PolishQuestionLead* questionLead,
    const std::function<bool(std::size_t, std::size_t)>& wordBoundary,
    const std::function<bool(std::size_t, std::size_t)>& linkedAudio, const std::function<bool()>& settingsDialog,
    const PolishUnitSink& unitBoundary, PolishSpeechState* state, std::size_t spokenLength, PolishChoiceState* choiceState,
    PolishCadenceContinuation* cadence, const std::function<void(std::span<std::int16_t>)>& changePitch,
    float independentPitchFactor, LegacyQueueState* legacyQueueState, const PolishSourceMarkerSink& sourceMarker,
    const PolishDestinationSink& destinationMarker)
{
    const auto voice = std::ranges::find(voices, sampleRate, &SalsVoice::sampleRate);
    if (voice == voices.end()) throw std::invalid_argument("Missing 22050 Hz SALS word definitions");
    if (legacyQueueState && legacyQueueState->endedByReplacement) {
        if (options.continuesUtterance || spokenLength < text.size()) {
            legacyQueueState->sourceBase += std::min(spokenLength, text.size());
            return true;
        }
        if (legacyQueueState->emittedSpeech && destinationMarker && !destinationMarker(0x5ffff)) return false;
        legacyQueueState->endedByReplacement = false;
        legacyQueueState->emittedSpeech = false;
        legacyQueueState->sourceBase = 0;
        return true;
    }
    std::vector<Word> words;
    const auto initialState = state ? *state : PolishSpeechState{.gain = voiceControlGain(options.initialVolume)};
    // The last rhythm command in a plan affects even its first word. A
    // partial preview can hide that command or the end of a repeated pair.
    // Use the same boundaries as the stream without lookahead, and commit
    // only complete plans whose bytes the caller has actually supplied.
    std::string buffered;
    std::size_t bufferedLength = 0;
    if (legacyQueueState && legacyQueueState->bufferOpenPlans && options.legacyAudioQueue &&
            (options.continuesUtterance || !legacyQueueState->pendingPlan.empty())) {
        auto& pending = legacyQueueState->pendingPlan;
        bufferedLength = pending.size();
        const auto available = bufferedLength + std::min(spokenLength, text.size());
        pending.append(text);
        auto length = available;
        // A complete preview already settles the rest of the plan. The
        // caller can now dispatch its own fragment and source ranges.
        if (options.continuesUtterance) {
            length = completePlanLength(*voice, dictionary, pending, available, options, initialState,
                *legacyQueueState, static_cast<bool>(linkedAudio), static_cast<bool>(settingsDialog));
            if (!length) {
                pending.resize(available);
                return true;
            }
        }
        legacyQueueState->nextPlanScan = 0;
        buffered = std::move(pending);
        pending.assign(buffered, length, available - length);
        text = buffered;
        spokenLength = length;
    }
    auto nextState = initialState;
    auto spokenWords = std::string_view::npos;
    std::vector<PolishPlanBoundary> plans;
    const auto queueCursor = legacyQueueState ? legacyQueueState->parserIterations : 0u;
    constexpr std::string_view terminalMarks = ".!?";
    const auto initialIterations = queueCursor & ~legacyQueueCursorFlags;
    const auto carriedMark = (queueCursor & legacyQueueTerminalMarkMask) >> legacyQueueTerminalMarkShift;
    LegacyPlanState planState{plans, initialIterations};
    // Restore an undecided prefix before parsing. It can turn out to be a
    // number, a repetition, an abbreviation or an ordinary word.
    std::string joined;
    if (legacyQueueState && !legacyQueueState->pendingPrefix.empty()) {
        joined = legacyQueueState->pendingPrefix;
    } else if (legacyQueueState && legacyQueueState->pendingInteger) {
        joined = std::to_string(legacyQueueState->pendingInteger).substr(1);
    } else if (legacyQueueState && legacyQueueState->pendingPair) {
        const auto pair = legacyQueueState->pendingPair;
        const auto length = std::min(pair >> 16, 7u);
        for (unsigned i = 0; i < length; ++i)
            joined.push_back(static_cast<char>(pair >> (8 * (i % 2))));
    }
    const auto prefixLength = joined.size();
    if (prefixLength) {
        spokenLength = std::min(spokenLength, text.size()) + prefixLength;
        joined.append(text);
        text = joined;
    }
    const auto fragmentOffset = prefixLength + bufferedLength;
    const auto localOffset = [fragmentOffset](std::size_t position) {
        return position < fragmentOffset ? 0 : position - fragmentOffset;
    };
    const auto recordingOffset = [&](std::size_t position) {
        return options.absoluteSourceOffsets && legacyQueueState && legacyQueueState->bufferOpenPlans ?
            planState.sourceBase + position : localOffset(position);
    };
    planState.separatorPending = (queueCursor & legacyQueueSeparatorPending) != 0;
    planState.hasContent = (queueCursor & legacyQueueHasContent) != 0;
    planState.uppercaseLead = (queueCursor & legacyQueueUppercaseLead) != 0;
    planState.consumedLookahead = legacyQueueState ? legacyQueueState->consumedLookahead : 0;
    const auto restoreToken = [&] {
        if (!legacyQueueState) return;
        planState.pendingRepetition = legacyQueueState->pendingRepetition;
        planState.repeatingPair = legacyQueueState->repeatingPair;
        planState.continuingDigits = legacyQueueState->continuingDigits;
        planState.pendingInteger = 0;
        planState.pendingPair = 0;
        planState.pendingPrefix.clear();
        planState.incompleteRhythm = false;
        planState.undecidedWord = std::string_view::npos;
        planState.continuingIy = legacyQueueState->continuingIy;
        planState.markedIyNext = legacyQueueState->markedIyNext;
        planState.ringingStartsWithY = legacyQueueState->ringingStartsWithY;
        planState.sourceBase = legacyQueueState->sourceBase - std::min(prefixLength, legacyQueueState->sourceBase);
        planState.pendingTokenStart = legacyQueueState->pendingTokenStart;
        planState.pendingWordMarker = legacyQueueState->pendingWordMarker;
        planState.pendingWordMarkerAtCut = std::string_view::npos;
    };
    restoreToken();
    if (carriedMark) planState.pendingTerminalMark = terminalMarks[carriedMark - 1];
    planState.trackMarkers = sourceMarker || destinationMarker;
    planState.completeTokensAcrossFragments = legacyQueueState != nullptr;
    planState.canDeferWords = legacyQueueState && legacyQueueState->canDeferWords;
    if (planState.canDeferWords) {
        const auto& pending = legacyQueueState->pendingWords;
        const auto last = std::ranges::find_if(pending.rbegin(), pending.rend(),
            [](const auto& word) { return !word.space; });
        planState.pendingClitic = last != pending.rend() && last->clitic;
    }
    const auto planBoundaries = options.legacyAudioQueue || planState.trackMarkers ? &planState : nullptr;
    appendWords(*voice, text, dictionary, words, false, options, static_cast<bool>(wordBoundary),
        static_cast<bool>(linkedAudio), static_cast<bool>(settingsDialog), nullptr, &nextState,
        spokenLength, spokenLength < text.size() ? &spokenWords : nullptr, planBoundaries);
    if (spokenLength < text.size() && spokenWords == std::string_view::npos) {
        words.clear();
        plans.clear();
        planState.iterations = initialIterations;
        restoreToken();
        planState.hasContent = (queueCursor & legacyQueueHasContent) != 0;
        planState.uppercaseLead = (queueCursor & legacyQueueUppercaseLead) != 0;
        planState.contentAtCut = false;
        planState.consumedLookaheadAtCut = 0;
        planState.endsInput = false;
        planState.endedByReplacement = false;
        planState.iterationsAtCut.reset();
        planState.cutInSeparatorSuffix = false;
        planState.consumedTerminalMark = '\0';
        nextState = initialState;
        appendWords(*voice, text.substr(0, spokenLength), dictionary, words, false, options,
            static_cast<bool>(wordBoundary), static_cast<bool>(linkedAudio), static_cast<bool>(settingsDialog),
            nullptr, &nextState, std::string_view::npos, nullptr, planBoundaries);
    }
    spokenWords = std::min(spokenWords, words.size());
    if (legacyQueueState && legacyQueueState->canDeferWords) {
        auto& pending = legacyQueueState->pendingWords;
        const auto unspoken = std::span(words).subspan(spokenWords);
        const auto firstSound = std::ranges::find_if(unspoken, [](const Word& word) {
            return !word.queueSpace && !word.units.empty();
        });
        const auto firstSoundIndex = spokenWords + static_cast<std::size_t>(firstSound - unspoken.begin());
        // A cut inside bytes already consumed by the parser cannot resolve a
        // pending word. Wait until the next token can actually be processed.
        const bool insideToken = !spokenWords && spokenLength && planState.consumedLookahead >= spokenLength;
        const bool incompleteWord = firstSoundIndex == planState.undecidedWord && firstSound != unspoken.end();
        // A consonant before an incomplete word can gain a pause. This
        // also changes whether the intervening space fits in the buffer.
        const bool incompleteGroup = firstSound != unspoken.end() &&
            (firstSound->clitic || !countPolishVowels(*voice, firstSound->units)) &&
            planState.undecidedWord != std::string_view::npos && planState.undecidedWord > firstSoundIndex;
        const bool openClitic = firstSound != unspoken.end() && firstSound->clitic &&
            options.continuesUtterance && std::ranges::none_of(unspoken, [](const Word& word) {
                return !word.units.empty() && !word.clitic;
            });
        const auto silentBoundary = [](const Word& word) {
            return word.units.empty() && !word.endsPhrase && !word.sentenceMark && !word.extraPauseMs &&
                word.control != VoiceControl::linkedAudio && word.control != VoiceControl::pause;
        };
        const bool openBoundary = options.continuesUtterance &&
            std::ranges::all_of(unspoken, [&](const Word& word) {
                return silentBoundary(word) || word.control == VoiceControl::pause;
            });
        const bool beforeUnknownWord = (incompleteWord && firstSound->units.front() < shortPause) ||
            !planState.pendingPrefix.empty() || (openBoundary && std::ranges::all_of(unspoken, silentBoundary));
        // RmW and Rst affect every boundary in the current plan. If the last
        // previewed word only has trailing layout, keep its predecessor
        // until the parser sees what follows the space.
        const auto changesRhythm = [](const Word& word) {
            return word.control == VoiceControl::wordRhythm || word.control == VoiceControl::reset;
        };
        // A second rhythm command can follow immediately after the first.
        // Keep the entire spoken space until the control sequence is complete.
        const bool trailingRhythm = openBoundary && std::ranges::any_of(std::span(words).first(spokenWords),
            changesRhythm);
        const bool pendingRhythm = options.continuesUtterance &&
            (trailingRhythm || planState.incompleteRhythm || std::ranges::any_of(unspoken, changesRhythm) ||
            (firstSound != unspoken.end() && words.back().queueSpace &&
                std::ranges::all_of(unspoken.subspan(firstSoundIndex - spokenWords + 1), &Word::queueSpace)));
        // A consonant followed by punctuation can leave the preceding
        // vowel as the last one in the preview. The next onset can add
        // a pause to the punctuation, changing the phrase-final accent.
        const bool unresolvedStress = firstSound != unspoken.end() && options.continuesUtterance &&
            std::ranges::all_of(unspoken, [&](const Word& word) {
                return silentBoundary(word) || word.control == VoiceControl::pause ||
                    (!word.units.empty() && word.units.front() != sentencePause &&
                    !word.endsPhrase && !countPolishVowels(*voice, word.units));
            });
        const bool unknownOnset = beforeUnknownWord || unresolvedStress;
        const bool waitingForToken = insideToken || planState.pendingRepetition ||
            planState.pendingPair || planState.pendingInteger || !planState.pendingPrefix.empty() ||
            incompleteWord || incompleteGroup || openClitic || openBoundary || pendingRhythm || unresolvedStress ||
            (firstSound != unspoken.end() && firstSound->waitingForToken);
        const bool closesPlan = std::ranges::any_of(plans, [spokenWords](const auto& plan) {
            return !plan.endOfInput && plan.wordEnd == spokenWords;
        });
        // A complete count can be followed by a different, undecided word
        // in the same window. Flush the pending prefix before that count.
        const auto groupMember = [](const Word& word) {
            return word.queueSpace || word.isSilentControl() || word.clitic;
        };
        const auto beforeSound = std::span(words).first(firstSoundIndex);
        const bool waitingForGroup = ((!pending.empty() && pending.front().clitic) ||
            (!words.empty() && words.front().clitic)) && options.continuesUtterance &&
            ((incompleteWord && std::ranges::any_of(beforeSound, &Word::isSilentControl) &&
                std::ranges::all_of(beforeSound, groupMember)) || std::ranges::all_of(words, groupMember));
        if (!pending.empty() && !waitingForGroup && (!waitingForToken || std::ranges::any_of(std::span(words).first(spokenWords),
                [&](const Word& word) {
                    return !word.queueSpace && !(openBoundary && (word.isSilentControl() ||
                        word.control == VoiceControl::pause));
                }))) {
            std::vector<Word> restored;
            for (auto& saved : pending) {
                Word word{std::move(saved.units), saved.clitic};
                word.queueSpace = saved.space;
                word.markerOffset = 0;
                word.deferredOffset = saved.offset;
                word.sourceStart = saved.sourceStart;
                word.sourceLength = saved.sourceLength;
                word.suppressSourceMarker = saved.suppressSourceMarker;
                word.mode = saved.mode;
                word.control = static_cast<VoiceControl>(saved.control);
                word.controlValue = saved.controlValue;
                restored.push_back(std::move(word));
            }
            const auto count = restored.size();
            words.insert(words.begin(), std::make_move_iterator(restored.begin()),
                std::make_move_iterator(restored.end()));
            for (auto& plan : plans) plan.wordEnd += count;
            spokenWords += count;
            pending.clear();
        }
        if ((waitingForToken || waitingForGroup) && spokenWords && !closesPlan) {
            auto first = spokenWords;
            while (first && (words[first - 1].queueSpace || (pendingRhythm && words[first - 1].spokenSpace) ||
                (unknownOnset && silentBoundary(words[first - 1])) ||
                ((openBoundary || waitingForGroup || unresolvedStress) &&
                    (silentBoundary(words[first - 1]) || words[first - 1].control == VoiceControl::pause)))) {
                --first;
            }
            const auto closedPlan = std::ranges::any_of(plans, [first](const auto& plan) {
                return !plan.endOfInput && plan.wordEnd == first;
            });
            // A partial dictionary key can change the next onset and add
            // a second pause to an existing one.
            const bool deferPause = (unknownOnset || pendingRhythm || (first && words[first - 1].spokenSpace)) &&
                first && words[first - 1].units.size() == 1 &&
                (words[first - 1].units.front() == parenthesisPause || words[first - 1].units.front() == commaPause);
            if (first && !closedPlan && !words[first - 1].units.empty() &&
                (!isWordPause(words[first - 1].units.front()) && words[first - 1].units.front() != explicitPause ||
                    deferPause) &&
                !words[first - 1].alternatingIy &&
                (openBoundary || waitingForGroup || unresolvedStress || pendingRhythm ||
                    words[first - 1].deferredOffset == std::string_view::npos) &&
                !words[first - 1].endsPhrase &&
                !words[first - 1].sentenceMark &&
                (words[first - 1].mode == PolishWordMode::ordinary || deferPause ||
                    (openBoundary && words[first - 1].mode == PolishWordMode::phonetic))) {
                --first;
                // A pause can acquire a second unit and cease to end the
                // stress group. Keep the last vowel even when consonants,
                // silent symbols, controls or a vowel-less unit intervene.
                if (deferPause || !countPolishVowels(*voice, words[first].units)) {
                    while (first) {
                        const auto& previous = words[first - 1];
                        if (previous.endsPhrase || previous.sentenceMark || previous.extraPauseMs ||
                            previous.control == VoiceControl::linkedAudio || previous.mode == PolishWordMode::lineBreak ||
                            (!previous.units.empty() && previous.units.front() == sentencePause)) break;
                        --first;
                        if (countPolishVowels(*voice, previous.units)) break;
                    }
                }
                // Retain an adjacent consonant for assimilation.
                auto previous = first;
                while (previous && words[previous - 1].queueSpace) --previous;
                if (!deferPause && previous && !words[previous - 1].units.empty() && !words[previous - 1].endsPhrase &&
                    words[previous - 1].mode == PolishWordMode::ordinary &&
                    !countPolishVowels(*voice, words[previous - 1].units) &&
                    words[previous - 1].units.front() < shortPause) first = previous - 1;
            }
            if (!closedPlan) {
                for (auto index = first; index < spokenWords; ++index) {
                    auto& word = words[index];
                    // The preceding word still needs this onset for its
                    // boundary pause and consonant assimilation.
                    const auto marker = word.markerOffset == std::string_view::npos ? word.sourceStart : word.markerOffset;
                    const auto offset = word.deferredOffset != std::string_view::npos ? word.deferredOffset :
                        word.continuedMarker ? legacyQueueState->pendingTokenStart : planState.sourceBase + marker;
                    pending.push_back({word.units, offset, word.queueSpace, word.clitic,
                        word.deferredOffset != std::string_view::npos ? word.sourceStart : planState.sourceBase + word.sourceStart,
                        word.sourceLength, word.suppressSourceMarker, word.mode,
                        static_cast<int>(word.control), word.controlValue});
                }
                spokenWords = first;
            }
        }
    }

    std::vector<std::uint8_t> stress(words.size());
    auto prosody = options;
    if (nextState.fluent != PolishSpeechOverride::profile) {
        prosody.fluentSpeech = nextState.fluent == PolishSpeechOverride::enabled;
    }
    if (nextState.colloquial != PolishSpeechOverride::profile) {
        prosody.colloquialPronunciation = nextState.colloquial == PolishSpeechOverride::enabled;
    }
    prepareProsody(*voice, words, stress, prosody);
    std::vector<Units> unitWords;
    unitWords.reserve(words.size());
    for (auto& word : words) unitWords.push_back(std::move(word.units));
    for (const auto& plan : plans) {
        if (plan.iterationLimit && plan.wordEnd) words[plan.wordEnd - 1].endsPhrase = true;
    }
    std::vector<PolishWordMode> modes;
    modes.reserve(words.size());
    for (const auto& word : words) modes.push_back(word.mode);
    std::size_t phraseStart = 0;
    bool fluentSpeech = prosody.fluentSpeech;
    const bool usesLegacyRhythm = nextState.fluent != PolishSpeechOverride::profile || std::ranges::any_of(words,
        [](const Word& word) { return word.control == VoiceControl::wordRhythm; });
    for (std::size_t index = 0; index < words.size(); ++index) {
        const auto& word = words[index];
        if (word.control == VoiceControl::wordRhythm) fluentSpeech = word.controlValue == 0;
        else if (word.control == VoiceControl::reset) fluentSpeech = true;
        if (word.endsPhrase || ((usesLegacyRhythm || planBoundaries) && word.mode == PolishWordMode::lineBreak)) {
            const auto length = index - phraseStart + 1;
            applyPolishWordBoundaries(*voice, std::span(unitWords).subspan(phraseStart, length),
                std::span(modes).subspan(phraseStart, length), fluentSpeech);
            phraseStart = index + 1;
        }
    }
    applyPolishWordBoundaries(*voice, std::span(unitWords).subspan(phraseStart),
        std::span(modes).subspan(phraseStart), fluentSpeech);
    for (std::size_t index = 0; index + 2 < words.size(); ++index) {
        auto& boundary = unitWords[index];
        // A spelled address component has its own continuation flag, even
        // when the first letter also acts as a clitic.
        if (words[index].endsSymbolRepetition && words[index + 1].clitic &&
            !words[index + 1].suppressSourceMarker && boundary.size() == 2 &&
            boundary.back() == parenthesisPause) {
            boundary.pop_back();
        }
    }
    std::vector<std::pair<std::size_t, std::size_t>> stressedUnits;
    if (unitBoundary || options.inflection) stressedUnits.resize(unitWords.size());
    const auto isCadenceBreak = [planBoundaries](const Word& word) {
        // A line feed closes the legacy plan. Its words may have been discarded
        // by Pau=0 and must not contribute to the next plan's pitch or question.
        return (word.control == VoiceControl::pause && word.controlValue != 0) ||
            (planBoundaries && word.mode == PolishWordMode::lineBreak);
    };
    bool finalStress = true;
    for (std::size_t index = unitWords.size(); index > 0; --index) {
        auto& word = unitWords[index - 1];
        const auto& metadata = words[index - 1];
        if (metadata.initialRingingY) {
            // In a complete yi sequence the initial y is the penultimate
            // vowel. A partial word must not lengthen it as a final accent.
            word.front() = 22;
            finalStress = false;
        } else if (metadata.openRinging || (metadata.ringingContinuation && planState.ringingStartsWithY)) {
            // A partial ringing word must not make the preceding word
            // phrase-final. A leading y already received its own accent.
            finalStress = false;
        } else if (metadata.endsPhrase || (options.inflection && isCadenceBreak(metadata)) ||
            (word.size() == 1 && (word.front() == commaPause || word.front() == sentencePause))) {
            finalStress = true;
        } else if (stress[index - 1]) {
            if (metadata.mode != PolishWordMode::phonetic) {
                const auto accent = applyPolishWordStress(*voice, word, finalStress);
                if (!stressedUnits.empty()) stressedUnits[index - 1] = accent;
            }
            finalStress = false;
        }
    }

    std::vector<std::int16_t> samples;
    std::vector<std::int16_t> voicedSamples;
    struct VoicedUnit { std::uint16_t id; std::size_t count; bool stressed; };
    std::vector<VoicedUnit> voicedUnits;
    std::vector<SalsTimedUnit> timedUnits;
    std::vector<SalsPitchContour> contours;
    auto activeQuestionLead = questionLead ? *questionLead : PolishQuestionLead::unknown;
    auto activeChoice = choiceState ? *choiceState : PolishChoiceState::initial;
    PolishCadenceContinuation nextCadence;
    if (options.inflection) {
        contours.resize(words.size());
        std::vector<std::uint64_t> timing(words.size() + 1);
        struct EndingVowels {
            std::uint64_t stressedStart = 0;
            std::uint64_t stressed = 0;
            std::uint64_t penultimate = 0;
            std::uint64_t finalStart = 0;
            std::uint64_t final = 0;
            std::uint64_t finalEnd = 0;
        };
        std::vector<EndingVowels> endingVowels(words.size());
        for (std::size_t index = 0; index < words.size(); ++index) {
            timing[index + 1] = timing[index];
            std::uint16_t previousVowel = 0;
            const auto [stressFirst, stressAfter] = stressedUnits[index];
            for (std::size_t offset = 0; offset < unitWords[index].size(); ++offset) {
                const auto id = unitWords[index][offset];
                if (isWordPause(id) || id == explicitPause) {
                    previousVowel = 0;
                    continue;
                }
                const auto unit = std::ranges::find(voice->units, id, &SalsUnit::id);
                if (unit == voice->units.end()) continue;
                if (unit->flags & vowelFlag) {
                    auto& vowels = endingVowels[index];
                    // Lengthened vowels may occupy two consecutive variants of the same unit.
                    const auto vowel = static_cast<std::uint16_t>(1 + (id - 1) % 16);
                    if (vowel != previousVowel) {
                        vowels.penultimate = vowels.final;
                        vowels.finalStart = timing[index + 1];
                    }
                    vowels.finalEnd = timing[index + 1] + unit->duration;
                    vowels.final = vowels.finalStart + (vowels.finalEnd - vowels.finalStart) / 2;
                    if (offset == stressFirst && offset < stressAfter) vowels.stressedStart = timing[index + 1];
                    if (offset + 1 == stressAfter) {
                        vowels.stressed = vowels.stressedStart +
                            (timing[index + 1] + unit->duration - vowels.stressedStart) / 2;
                    }
                    previousVowel = vowel;
                } else {
                    previousVowel = 0;
                }
                timing[index + 1] += unit->duration;
            }
        }
        std::size_t start = 0;
        using Lead = PolishQuestionLead;
        using Preface = QuestionPrefaceWord;
        using Choice = PolishChoiceState;
        const auto terminalMark = [](char mark) { return mark == '.' || mark == '!' || mark == '?'; };
        const auto cadenceMark = [&](const Word& word) { return isCadenceBreak(word) ? '.' : word.sentenceMark; };
        std::vector<std::uint8_t> asideMarks(words.size());
        std::size_t lastDash = words.size();
        bool hasSpeech = false;
        bool hasPriorContext = activeQuestionLead != Lead::unknown || activeChoice != Choice::initial;
        for (std::size_t index = 0; index < words.size(); ++index) {
            const auto mark = cadenceMark(words[index]);
            if (mark == '-') {
                if (lastDash != words.size() && timing[lastDash] < timing[index]) {
                    asideMarks[lastDash] = asideMarks[index] = true;
                    lastDash = words.size();
                } else if (hasPriorContext || hasSpeech) {
                    // A dialogue dash at the start of a line cannot open an aside in the same sentence.
                    lastDash = index;
                }
            } else if (terminalMark(mark) || words[index].startsQuotedSpeech ||
                words[index].control == VoiceControl::linkedAudio) {
                lastDash = words.size();
                hasSpeech = false;
                hasPriorContext = false;
            } else if (!words[index].dashName && timing[index + 1] > timing[index]) {
                hasSpeech = true;
            }
        }
        enum class ChoiceCadence { none, continueFirstOption, endChoice };
        std::vector<ChoiceCadence> choiceCadences(words.size());
        std::vector<std::size_t> choiceSeparators;
        auto scanningChoice = activeChoice;
        for (std::size_t index = 0; index < words.size(); ++index) {
            if (index == spokenWords) activeChoice = scanningChoice;
            const auto& word = words[index];
            const auto mark = asideMarks[index] ? 0 : word.sentenceMark;
            if (mark == '?' || mark == '!' || mark == '.' || word.startsQuotedSpeech ||
                isCadenceBreak(word) || word.control == VoiceControl::linkedAudio) {
                if (mark == '?' && scanningChoice == Choice::alternative) {
                    choiceCadences[index] = ChoiceCadence::endChoice;
                    for (auto separator : choiceSeparators) choiceCadences[separator] = ChoiceCadence::continueFirstOption;
                }
                scanningChoice = Choice::initial;
                choiceSeparators.clear();
            } else if (mark == ':' || mark == ';' || mark == '-') {
                // A new clause can start with a question or contain its own alternatives.
                scanningChoice = Choice::initial;
                choiceSeparators.clear();
            } else if (mark == ',') {
                if (scanningChoice == Choice::introductoryClause || scanningChoice == Choice::ambiguousClause ||
                    scanningChoice == Choice::perceptualPrompt) {
                    scanningChoice = Choice::initial;
                }
            } else if (word.choiceWord == ChoiceWord::conjunction) {
                if (scanningChoice == Choice::firstOption || scanningChoice == Choice::alternative) {
                    scanningChoice = Choice::awaitingOption;
                    choiceSeparators.push_back(index);
                } else if (scanningChoice == Choice::perceptualPrompt) {
                    scanningChoice = Choice::dependent;
                }
            } else if (!word.dashName && word.choiceWord != ChoiceWord::filler && !unitWords[index].empty() &&
                !isWordPause(unitWords[index].front()) && unitWords[index].front() != explicitPause) {
                switch (scanningChoice) {
                case Choice::initial:
                    if (word.prefaceWord == Preface::in) {
                        scanningChoice = Choice::prefaceIn;
                    } else if (word.questionLead == Lead::introductoryClause || word.prefaceWord == Preface::standalone ||
                        word.prefaceWord == Preface::vocative || word.prefaceWord == Preface::title) {
                        scanningChoice = Choice::introductoryClause;
                    } else if (word.questionLead == Lead::ambiguousLead) {
                        scanningChoice = Choice::ambiguousLead;
                    } else if (word.choiceWord == ChoiceWord::perceptualPrompt) {
                        scanningChoice = Choice::perceptualPrompt;
                    } else {
                        scanningChoice = word.choiceWord == ChoiceWord::complementHead ? Choice::dependent : Choice::firstOption;
                    }
                    break;
                case Choice::prefaceIn:
                    if (word.prefaceWord == Preface::such) scanningChoice = Choice::prefaceInSuch;
                    else if (word.prefaceWord == Preface::any) scanningChoice = Choice::prefaceInAny;
                    else scanningChoice = Choice::firstOption;
                    break;
                case Choice::prefaceInSuch:
                case Choice::prefaceInAny:
                    scanningChoice = word.prefaceWord == Preface::caseNoun ||
                        (scanningChoice == Choice::prefaceInSuch && word.prefaceWord == Preface::situation) ?
                        Choice::introductoryClause : Choice::firstOption;
                    break;
                case Choice::ambiguousLead:
                    scanningChoice = word.modifiesQuestionLead ? Choice::firstOption : Choice::ambiguousClause;
                    break;
                case Choice::firstOption:
                    if (word.choiceWord == ChoiceWord::complementHead) scanningChoice = Choice::dependent;
                    break;
                case Choice::perceptualPrompt:
                    // A spoken object can be the first choice. A bare prompt and its modifiers cannot.
                    if (word.choiceWord != ChoiceWord::promptModifier) {
                        scanningChoice = word.choiceWord == ChoiceWord::complementHead ? Choice::dependent : Choice::firstOption;
                    }
                    break;
                case Choice::awaitingOption:
                    scanningChoice = Choice::alternative;
                    break;
                default:
                    break;
                }
            }
        }
        if (spokenWords == words.size()) activeChoice = scanningChoice;
        const auto isOpenQuestion = [](Lead lead) {
            return lead == Lead::interrogative || lead == Lead::ambiguousLead || lead == Lead::ambiguousClause ||
                lead == Lead::afterAmbiguousClause || lead == Lead::afterOpenColon;
        };
        const auto updateQuestionLead = [&](std::size_t end) {
            for (const auto& word : std::span(words).subspan(start, end - start)) {
                if (word.dashName || word.questionLead == Lead::unknown) continue;
                const bool startsOpenQuestion =
                    word.questionLead == Lead::interrogative || word.questionLead == Lead::ambiguousLead;
                switch (activeQuestionLead) {
                case Lead::unknown:
                    activeQuestionLead = word.questionLead;
                    switch (word.prefaceWord) {
                    case Preface::in: activeQuestionLead = Lead::prefaceIn; break;
                    case Preface::title: activeQuestionLead = Lead::prefaceAddressTitle; break;
                    case Preface::standalone:
                    case Preface::vocative: activeQuestionLead = Lead::conversationalPreface; break;
                    default: break;
                    }
                    break;
                case Lead::preposition:
                    activeQuestionLead = startsOpenQuestion ? Lead::interrogative : Lead::adverbialPreface;
                    break;
                case Lead::adverbialPreface:
                    if (word.choiceWord == ChoiceWord::complementHead) activeQuestionLead = Lead::other;
                    break;
                case Lead::prefaceIn:
                    if (word.prefaceWord == Preface::such) activeQuestionLead = Lead::prefaceInSuch;
                    else if (word.prefaceWord == Preface::any) activeQuestionLead = Lead::prefaceInAny;
                    else activeQuestionLead = startsOpenQuestion ? Lead::interrogative : Lead::adverbialPreface;
                    break;
                case Lead::prefaceInSuch:
                case Lead::prefaceInAny:
                    activeQuestionLead = word.prefaceWord == Preface::caseNoun ||
                        (activeQuestionLead == Lead::prefaceInSuch && word.prefaceWord == Preface::situation) ?
                        Lead::conversationalPreface : Lead::other;
                    break;
                case Lead::prefaceAddressTitle:
                    activeQuestionLead = word.prefaceWord == Preface::vocative ?
                        Lead::conversationalPreface : Lead::other;
                    break;
                case Lead::conversationalPreface:
                    if (word.prefaceWord == Preface::in) activeQuestionLead = Lead::prefaceIn;
                    else activeQuestionLead = startsOpenQuestion || word.questionLead == Lead::preposition ?
                        word.questionLead : Lead::other;
                    break;
                case Lead::ambiguousLead:
                    activeQuestionLead = word.modifiesQuestionLead ? Lead::interrogative : Lead::ambiguousClause;
                    break;
                case Lead::afterAmbiguousClause:
                    // A subordinating conjunction can introduce a trailing condition of the open question.
                    activeQuestionLead = word.questionLead == Lead::introductoryClause ? Lead::interrogative : word.questionLead;
                    break;
                case Lead::afterOpenColon:
                    // A list can finish the open question, whereas an initial "czy" starts a yes-no question.
                    activeQuestionLead = word.choiceWord == ChoiceWord::conjunction ? Lead::other : Lead::interrogative;
                    break;
                default:
                    return;
                }
            }
        };
        const auto writeContour = [&](std::size_t end, PolishCadenceContinuation plan) {
            const auto cut = static_cast<std::int64_t>(timing[spokenWords]);
            const auto length = static_cast<double>(plan.length);
            for (std::size_t index = start; index < std::min(end, spokenWords); ++index) {
                if (static_cast<std::int64_t>(timing[index + 1]) <= plan.onset) continue;
                contours[index] = {
                    (static_cast<std::int64_t>(timing[index]) - plan.onset) / length,
                    (static_cast<std::int64_t>(timing[index + 1]) - plan.onset) / length,
                    plan.cents / 100.0,
                    plan.accent / length,
                    plan.accentCents / 100.0,
                };
            }
            if (cadence && timing[spokenWords] < plan.remaining) {
                plan.onset -= cut;
                plan.remaining -= timing[spokenWords];
                nextCadence = plan;
            }
        };
        const auto applyContour = [&](std::size_t end, char mark, bool terminal, bool alternative = false) {
            if (cadence && cadence->length && start == 0 && cadence->mark == static_cast<unsigned>(mark) &&
                cadence->remaining == timing[end]) {
                writeContour(end, *cadence);
                return;
            }
            const auto cadenceLength = sampleRate * (terminal ? 700 : 330) / 1000;
            const auto vowels = std::span(endingVowels).subspan(start, end - start) | std::views::reverse;
            const auto anchor = std::ranges::find_if(vowels, [](const auto& points) { return points.final != 0; });
            if (anchor == vowels.end()) return;
            const auto accented = std::ranges::find_if(vowels, [](const auto& points) { return points.stressed != 0; });
            const auto accent = accented != vowels.end() ? accented->stressed : 0;
            const bool sharedVowel = terminal && accent && accent >= anchor->finalStart && accent < anchor->finalEnd;
            const auto target = sharedVowel ? anchor->finalEnd : anchor->final;
            auto first = timing[start];
            if (sharedVowel) {
                // A short final stressed vowel carries the ending while the preceding voiced beat leads into it.
                auto previous = anchor->penultimate;
                if (!previous) {
                    const auto earlier = std::ranges::find_if(anchor + 1, vowels.end(),
                        [](const auto& points) { return points.final != 0; });
                    if (earlier != vowels.end()) previous = earlier->final;
                }
                constexpr auto leadWindow = sampleRate * 360 / 1000;
                first = !previous ? anchor->finalStart : (previous > leadWindow ? previous - leadWindow : 0);
                first = std::max(first, timing[start]);
            }
            const auto length = std::min<std::uint64_t>(target - first, cadenceLength);
            if (!length) return;
            const auto onset = static_cast<std::int64_t>(target - length);
            const bool yesNoQuestion = mark == '?' && !isOpenQuestion(activeQuestionLead) && !alternative;
            const auto strength = static_cast<int>(options.inflection);
            PolishCadenceContinuation plan{
                onset, timing[end], static_cast<std::uint32_t>(length), 0,
                strength * (terminal ? (yesNoQuestion ? 215 : alternative ? -150 : mark == '?' ? -115 :
                    mark == '!' ? -235 : -165) : mark == ':' ? 100 : mark == ';' ? 45 : 85),
                0, static_cast<std::uint32_t>(mark),
            };
            if (terminal && !sharedVowel && accent > static_cast<std::uint64_t>(onset) && accent < target) {
                // Begin a polar question's rise within the stressed syllable so that it reaches the next vowel gradually.
                auto turningPoint = accent;
                if (yesNoQuestion) {
                    const auto stressedStart = std::max(accented->stressedStart, static_cast<std::uint64_t>(onset));
                    turningPoint -= (accent - stressedStart) / 3;
                }
                plan.accent = static_cast<std::uint32_t>(turningPoint - onset);
                plan.accentCents = strength * (yesNoQuestion ? -60 : mark == '!' ? 100 : 55);
            } else if (sharedVowel && anchor->finalStart > static_cast<std::uint64_t>(onset)) {
                plan.accent = static_cast<std::uint32_t>(anchor->finalStart - onset);
                plan.accentCents = strength * (yesNoQuestion ? -45 : mark == '!' ? 60 : 35);
            }
            writeContour(end, plan);
        };
        for (std::size_t index = 0; index < spokenWords; ++index) {
            const auto& word = words[index];
            if (choiceCadences[index] == ChoiceCadence::continueFirstOption) {
                updateQuestionLead(index);
                applyContour(index, ',', false);
                start = index;
            }
            const auto mark = asideMarks[index] ? '\0' : cadenceMark(word);
            const bool endsContext = word.startsQuotedSpeech || word.control == VoiceControl::linkedAudio;
            if (!mark && !endsContext) continue;
            const bool terminal = terminalMark(mark);
            if (mark) {
                updateQuestionLead(index);
                applyContour(index, mark, terminal, choiceCadences[index] == ChoiceCadence::endChoice);
            }
            if (terminal || mark == ';' || endsContext) {
                activeQuestionLead = Lead::unknown;
            } else if (mark == ':' || mark == '-') {
                activeQuestionLead = isOpenQuestion(activeQuestionLead) ? Lead::afterOpenColon : Lead::unknown;
            } else if (mark == ',') {
                if (activeQuestionLead == Lead::introductoryClause || activeQuestionLead == Lead::conversationalPreface)
                    activeQuestionLead = Lead::unknown;
                else if (activeQuestionLead == Lead::preposition || activeQuestionLead == Lead::adverbialPreface)
                    activeQuestionLead = Lead::conversationalPreface;
                else if (activeQuestionLead == Lead::ambiguousClause) activeQuestionLead = Lead::afterAmbiguousClause;
                else if (activeQuestionLead == Lead::ambiguousLead) activeQuestionLead = Lead::interrogative;
            }
            start = index + 1;
        }
        updateQuestionLead(spokenWords);
        // Use the nearest available boundary, including the unspoken words that carry its tone.
        bool usedBoundary = false;
        for (auto index = spokenWords; index < words.size(); ++index) {
            const auto& word = words[index];
            const auto mark = asideMarks[index] ? '\0' : cadenceMark(word);
            const bool firstOption = choiceCadences[index] == ChoiceCadence::continueFirstOption;
            if (mark || firstOption) {
                const auto leadAtCut = activeQuestionLead;
                const auto segmentStart = start;
                start = spokenWords;
                updateQuestionLead(index);
                start = segmentStart;
                applyContour(index, firstOption ? ',' : mark, terminalMark(mark),
                    choiceCadences[index] == ChoiceCadence::endChoice);
                activeQuestionLead = leadAtCut;
                usedBoundary = true;
                break;
            }
            if (!cadence || word.startsQuotedSpeech || word.control == VoiceControl::linkedAudio) break;
        }
        if (!usedBoundary) {
            if (!options.continuesUtterance) {
                const auto end = cadence ? words.size() : spokenWords;
                applyContour(end, '.', true);
                if (end == spokenWords) {
                    activeQuestionLead = PolishQuestionLead::unknown;
                    activeChoice = Choice::initial;
                }
            } else if (cadence && cadence->length && start == 0 && timing[spokenWords] <= cadence->remaining) {
                writeContour(spokenWords, *cadence);
            }
        }
    }
    const auto prepareWord = [&](std::size_t index, const PolishSpeechState& speechState) {
        const auto& metadata = words[index];
        auto word = std::span<const std::uint16_t>(unitWords[index]);
        if (metadata.prefixUnits) word = word.first(metadata.prefixUnits);
        const auto activePitch = speechState.pitch ? static_cast<std::uint16_t>(speechState.pitch) : pitch;
        const auto wordPitch = metadata.uppercaseCharacter ?
            static_cast<std::uint16_t>(std::min(activePitch * 9 / 8, 400)) : activePitch;
        timedUnits.clear();
        for (std::size_t offset = 0; offset < word.size(); ++offset) {
            const auto id = word[offset];
            if (id == explicitPause) {
                // The original uses the 22 kHz slot's format even when the utterance selects the other bank.
                const auto count = explicitPauseSamples(metadata.controlValue, voice->sourceSampleRate);
                if (count) timedUnits.push_back({std::nullopt, count});
                continue;
            }
            if (isWordPause(id)) {
                timedUnits.push_back({std::nullopt, wordPauseSamples(id, wordPitch, selectVoiceBank(voices, wordPitch))});
            } else {
                const bool stressed = unitBoundary && offset >= stressedUnits[index].first &&
                    offset < stressedUnits[index].second;
                timedUnits.push_back({id, 0, stressed});
            }
        }
        if (metadata.extraPauseMs) {
            timedUnits.push_back({std::nullopt, metadata.extraPauseMs * sampleRate / 1000u});
        }
        return wordPitch;
    };
    constexpr int unityGain = 65536;
    auto planSpeed = legacyQueueState ? legacyQueueState->planSpeed : 0;
    const bool reportUnits = unitBoundary || destinationMarker;
    const bool historicalUnits = reportUnits && planBoundaries && !options.inflection;
    const auto notifyUnit = [&](std::uint16_t id, std::size_t count, bool stressed) {
        return (!destinationMarker || !id || destinationMarker(0x40000u + id)) &&
            (!unitBoundary || unitBoundary(id, count, stressed));
    };
    std::size_t samplesInBuffer = 0;
    auto ringingPhase = legacyQueueState ? legacyQueueState->ringingPhase : 0u;
    const auto renderWord = [&](std::size_t index) {
        const auto& metadata = words[index];
        if (planState.trackMarkers && metadata.markerOffset != std::string_view::npos && !metadata.suppressSourceMarker &&
            !metadata.isSilentControl() && metadata.control != VoiceControl::linkedAudio) {
            const auto position = metadata.deferredOffset != std::string_view::npos ? metadata.deferredOffset :
                metadata.continuedMarker ? legacyQueueState->pendingTokenStart :
                planState.sourceBase + metadata.markerOffset;
            if (destinationMarker && !destinationMarker(0x50000u + static_cast<std::uint32_t>(position)))
                return false;
            if (sourceMarker && !sourceMarker(options.absoluteSourceOffsets ? position :
                    localOffset(metadata.markerOffset))) return false;
        }
        if (metadata.control != VoiceControl::linkedAudio && wordBoundary && metadata.sourceLength) {
            const bool deferred = metadata.deferredOffset != std::string_view::npos;
            const auto base = deferred ? 0 : planState.sourceBase;
            auto start = base + metadata.sourceStart;
            auto end = start + metadata.sourceLength;
            if (options.absoluteSourceOffsets) {
                if (metadata.continuedMarker && legacyQueueState->pendingRepetition)
                    start = legacyQueueState->pendingTokenStart;
            } else {
                const auto fragmentStart = planState.sourceBase + fragmentOffset;
                start = start > fragmentStart ? start - fragmentStart : 0;
                end = end > fragmentStart ? end - fragmentStart : 0;
            }
            if (start < end && !wordBoundary(start, end - start)) return false;
        }
        if (destinationMarker) {
            // FUN_10016910 sends the parameter before clamping the audible setting.
            const auto value = static_cast<std::uint32_t>(metadata.controlValue);
            if (metadata.control == VoiceControl::pitch && !destinationMarker(0x30000u + value)) return false;
            if (metadata.control == VoiceControl::volume && !destinationMarker(0x10000u + value)) return false;
            if (metadata.control == VoiceControl::speed && !destinationMarker(0x20000u + value)) return false;
            if (metadata.control == VoiceControl::planSpeed &&
                !destinationMarker(0x20000u + static_cast<std::uint32_t>(planSpeed) + value)) return false;
        }
        if (applySpeechState(metadata, nextState, planSpeed, pitch)) return true;
        switch (metadata.control) {
        case VoiceControl::bookmark: {
            // FUN_10012c70 sign-extends the short marker or adds the extended marker base.
            const auto value = static_cast<std::uint32_t>(metadata.controlValue);
            constexpr std::uint32_t extendedBase = 0x100000;
            const auto id = value > extendedBase ? value + extendedBase :
                static_cast<std::uint32_t>(static_cast<std::int16_t>(value));
            return (!destinationMarker || destinationMarker(id)) && (!bookmark || bookmark(id));
        }
        case VoiceControl::linkedAudio:
            return !linkedAudio || (options.legacyLinkedAudioOrder && !plans.empty()) ||
                linkedAudio(recordingOffset(metadata.sourceStart), metadata.sourceLength);
        case VoiceControl::settingsDialog:
            return !settingsDialog || settingsDialog();
        case VoiceControl::pause:
        case VoiceControl::none:
            break;
        default:
            throw std::invalid_argument("Unsupported voice control");
        }
        const auto wordPitch = prepareWord(index, nextState);
        const auto gain = static_cast<int>(nextState.gain);
        const auto contour = contours.empty() ? SalsPitchContour{} : contours[index];
        std::size_t unitIndex = 0;
        const auto flushVoiced = [&] {
            if (voicedSamples.empty()) return true;
            changePitch(voicedSamples);
            if (reportUnits) {
                std::size_t offset = 0;
                for (const auto& unit : voicedUnits) {
                    if (!notifyUnit(unit.id, unit.count, unit.stressed) ||
                        !receive(std::span(voicedSamples).subspan(offset, unit.count))) return false;
                    offset += unit.count;
                }
            } else if (!receive(voicedSamples)) {
                return false;
            }
            voicedSamples.clear();
            voicedUnits.clear();
            return true;
        };
        return visitSalsWord(voices, timedUnits, wordPitch, [&](const SalsRenderStep& step) {
            const auto stressed = timedUnits[unitIndex].stressed;
            const auto& units = unitWords[index];
            const auto id = historicalUnits && unitIndex < units.size() ? units[unitIndex] :
                step.unitId.value_or(0);
            ++unitIndex;
            // FUN_100201c0 sends markers strictly inside the destination buffer.
            const bool reportUnit = reportUnits && (!historicalUnits || samplesInBuffer != 0);
            if (historicalUnits) samplesInBuffer -= step.sampleCount;
            // A long explicit pause need not allocate its full duration in the renderer.
            constexpr std::size_t silenceBlock = 524288;
            if (!step.unitId && step.sampleCount > silenceBlock) {
                if (!flushVoiced()) return false;
                if (reportUnit && !notifyUnit(id, step.sampleCount, false)) return false;
                samples.resize(silenceBlock);
                std::ranges::fill(samples, std::int16_t{0});
                auto remaining = step.sampleCount;
                while (remaining > 0) {
                    const auto count = std::min(remaining, samples.size());
                    if (!receive(std::span(samples).first(count))) return false;
                    remaining -= count;
                }
                return true;
            }
            const bool pitched = changePitch && step.voiced && step.sampleCount > 0;
            auto output = std::span<std::int16_t>{};
            if (pitched) {
                const auto offset = voicedSamples.size();
                voicedSamples.resize(offset + step.sampleCount);
                output = std::span(voicedSamples).subspan(offset);
                if (reportUnit) voicedUnits.push_back({id, step.sampleCount, stressed});
            } else {
                if (!flushVoiced()) return false;
                if (reportUnit && !notifyUnit(id, step.sampleCount, stressed)) return false;
                samples.resize(step.sampleCount);
                output = samples;
            }
            renderSalsStep(voices, step, output);
            shiftUnvoicedPitch(voices, step, wordPitch, independentPitchFactor, output);
            if (gain != unityGain) {
                for (auto& sample : output) sample = static_cast<std::int16_t>((gain * sample) >> 16);
            }
            return pitched || output.empty() || receive(output);
        }, contour, metadata.prefixUnits || metadata.ringingContinuation ? &ringingPhase : nullptr) && flushVoiced();
    };
    if (plans.empty()) {
        for (std::size_t index = 0; index < spokenWords; ++index) {
            if (!renderWord(index)) return false;
        }
    } else {
        bool discard = legacyQueueState && legacyQueueState->bufferedBytes < 0;
        auto carriedBytes = legacyQueueState && legacyQueueState->bufferedBytes > 0 ?
            static_cast<std::size_t>(legacyQueueState->bufferedBytes) : 0u;
        auto scannedState = nextState;
        const auto inspectWord = [&](std::size_t index) {
            const auto& metadata = words[index];
            const bool parserControl = metadata.control == VoiceControl::wordRhythm ||
                metadata.control == VoiceControl::pronunciation;
            if ((metadata.isSilentControl() && !parserControl) || metadata.control == VoiceControl::linkedAudio) {
                return LegacyAudioWord{0, LegacyAudioWordKind::control};
            }
            const auto& units = unitWords[index];
            const bool pause = units.size() == 1 && (isWordPause(units.front()) || units.front() == explicitPause);
            const auto wordPitch = prepareWord(index, scannedState);
            std::size_t count = 0;
            auto phase = metadata.ringingContinuation ? ringingPhase : 0u;
            (void)visitSalsWord(voices, timedUnits, wordPitch, [&](const SalsRenderStep& step) {
                count += step.sampleCount;
                return true;
            }, {}, metadata.ringingContinuation ? &phase : nullptr);
            return LegacyAudioWord{count * sizeof(std::int16_t),
                pause ? LegacyAudioWordKind::pause : LegacyAudioWordKind::speech};
        };
        bool continuingPlan = false;
        bool emittedSpeech = legacyQueueState && legacyQueueState->emittedSpeech;
        std::size_t start = 0;
        for (const auto& plan : plans) {
            if (!planSpeed) planSpeed = (nextState.pitch ? nextState.pitch : pitch) / 2;
            const auto end = std::min(plan.wordEnd, spokenWords);
            // FUN_1001b150 loads the clip while building a plan. The queued 0x89
            // control then sends the clip before the plan's first speech buffer.
            if (linkedAudio && options.legacyLinkedAudioOrder && end > start &&
                    words[end - 1].control == VoiceControl::linkedAudio) {
                const auto& recording = words[end - 1];
                if (!linkedAudio(recordingOffset(recording.sourceStart), recording.sourceLength)) return false;
            }
            const auto boundary = planState.consumedTerminalMark && plan.endOfInput ? spokenLength :
                std::min(plan.sourceEnd, plan.separatorEnd);
            // A separator closes the plan even if its suffix runs into the next
            // fragment. Only an implicit end of input can leave the plan open.
            const bool insideReplacement = plan.replacementStart < spokenLength && planState.completeTokensAcrossFragments;
            // A control starting before the cut can use the last parser step
            // and finish in the preview. Its plan is already closed, even if
            // the caller still has to supply the remaining bytes of the tag.
            const bool closedAtLimit = plan.iterationLimit && boundary > spokenLength &&
                boundary - spokenLength <= planState.consumedLookaheadAtCut;
            const bool incomplete = plan.wordEnd > spokenWords ||
                (!insideReplacement && !closedAtLimit && boundary > spokenLength) ||
                (plan.endOfInput && options.continuesUtterance && !planState.endsInput);
            while (!discard && start < end) {
                const auto initialBytes = std::exchange(carriedBytes, 0u);
                scannedState = nextState;
                const auto buffer = nextLegacyAudioBuffer(start, end, inspectWord, [&](std::size_t index) {
                    applySpeechState(words[index], scannedState, planSpeed, pitch);
                }, initialBytes);
                if (!buffer.bytes) {
                    // FUN_10016910 permits an oversized word only at the
                    // first record, even when preceding controls had no PCM.
                    bool blockedInPreview = false;
                    if (incomplete && !buffer.blockedByLimit && !buffer.endedWithPause && end < plan.wordEnd) {
                        // Silent separators and controls can still belong to a buffer
                        // with sound in the next fragment.
                        const auto stateAtEnd = scannedState;
                        const auto remaining = nextLegacyAudioBuffer(end, plan.wordEnd, inspectWord,
                            [&](std::size_t index) { applySpeechState(words[index], scannedState, planSpeed, pitch); },
                            0, true);
                        if (remaining.bytes) {
                            samplesInBuffer = remaining.bytes / sizeof(std::int16_t);
                            for (; start < end; ++start) {
                                if (!renderWord(start)) return false;
                            }
                            break;
                        }
                        blockedInPreview = remaining.blockedByLimit;
                        scannedState = stateAtEnd;
                    }
                    // A leading control can span a window with no speech in
                    // either half. Preserve it until the buffer has audio.
                    // A pitch or speed control in the preview still has to
                    // take effect before the oversized word is discarded.
                    if (incomplete && !buffer.blockedByLimit && !buffer.endedWithPause && legacyQueueState &&
                        legacyQueueState->canDeferWords && (blockedInPreview || (planState.trackMarkers &&
                            std::ranges::any_of(std::span(words).subspan(start, end - start), &Word::isSilentControl)))) {
                        for (auto index = start; index < end; ++index) {
                            const auto& word = words[index];
                            const auto position = word.deferredOffset != std::string_view::npos ?
                                word.deferredOffset : planState.sourceBase + word.markerOffset;
                            legacyQueueState->pendingWords.push_back({{}, position, word.queueSpace, false,
                                0, 0, word.suppressSourceMarker, word.mode, static_cast<int>(word.control), word.controlValue});
                        }
                        break;
                    }
                    // FUN_10016910 runs leading controls before checking for an empty buffer.
                    // A standalone dialog therefore opens even when it produces no PCM.
                    if (settingsDialog) {
                        for (auto index = start; index < end; ++index) {
                            if (inspectWord(index).kind == LegacyAudioWordKind::pause) break;
                            if (words[index].control == VoiceControl::settingsDialog && !settingsDialog()) return false;
                        }
                    }
                    nextState = scannedState;
                    // A fragment can end with only zero-byte layout left in an open plan.
                    // Wait for the next fragment unless an actual zero-length pause closed the buffer.
                    discard = !incomplete || buffer.endedWithPause || buffer.blockedByLimit || blockedInPreview;
                    break;
                }
                emittedSpeech |= buffer.bytes > initialBytes;
                samplesInBuffer = (buffer.bytes - initialBytes) / sizeof(std::int16_t);
                if (planState.trackMarkers || historicalUnits) {
                    // The destination only sends positions strictly inside the current PCM buffer.
                    auto tail = buffer.nextWord;
                    while (tail > start && !inspectWord(tail - 1).bytes) --tail;
                    if (tail > start && words[tail - 1].ringingContinuation && tail < buffer.nextWord) {
                        // The last part of the word belongs to a buffer that
                        // began earlier. Keep the following layout in the next
                        // buffer when the complete word already fills it.
                        while (tail < buffer.nextWord && words[tail].queueSpace) ++tail;
                    }
                    if (tail < buffer.nextWord && buffer.nextWord == end && incomplete &&
                        !buffer.endedWithPause && buffer.bytes <= legacyAudioBufferBytes && end < plan.wordEnd) {
                        // A silent word at the end of a fragment can still precede sound in
                        // the same buffer. Inspect the lookahead without consuming it.
                        const auto remaining = nextLegacyAudioBuffer(end, plan.wordEnd, inspectWord,
                            [](std::size_t) {}, buffer.bytes);
                        if (remaining.bytes > buffer.bytes) {
                            tail = buffer.nextWord;
                            samplesInBuffer = (remaining.bytes - initialBytes) / sizeof(std::int16_t);
                        }
                    }
                    for (; tail < buffer.nextWord; ++tail) words[tail].suppressSourceMarker = true;
                }
                for (; start < buffer.nextWord; ++start) {
                    if (!renderWord(start)) return false;
                }
                if (start == end && incomplete && buffer.bytes <= legacyAudioBufferBytes &&
                    !words[start - 1].ringingContinuation && !words[start - 1].prefixUnits &&
                    inspectWord(start - 1).kind != LegacyAudioWordKind::pause) {
                    carriedBytes = buffer.bytes;
                }
            }
            // RmW and Pro change the parser's settings even when a plan
            // contains no audio, for example just before a named exclamation.
            for (; start < end; ++start) {
                if (words[start].control == VoiceControl::reset) {
                    nextState.fluent = nextState.colloquial = PolishSpeechOverride::enabled;
                } else if (words[start].control == VoiceControl::wordRhythm ||
                    words[start].control == VoiceControl::pronunciation) {
                    applySpeechState(words[start], nextState, planSpeed, pitch);
                }
            }
            if (incomplete) {
                continuingPlan = true;
                break;
            }
            discard = false;
            carriedBytes = 0;
            planSpeed = 0;
            if (start == spokenWords) break;
        }
        const bool final = !options.continuesUtterance && spokenLength >= text.size();
        if (final && emittedSpeech && destinationMarker && !destinationMarker(0x5ffff)) return false;
        if (legacyQueueState) {
            legacyQueueState->emittedSpeech = !final && emittedSpeech;
            legacyQueueState->sourceBase = final ? 0 : planState.sourceBase + std::min(spokenLength, text.size());
            legacyQueueState->planSpeed = continuingPlan ? static_cast<std::uint16_t>(planSpeed) : 0;
            legacyQueueState->bufferedBytes = discard ? -1 : static_cast<std::int32_t>(carriedBytes);
            legacyQueueState->parserIterations = continuingPlan ?
                static_cast<std::uint32_t>(planState.iterationsAtCut.value_or(planState.iterations)) : 0;
            if (continuingPlan && planState.contentAtCut) legacyQueueState->parserIterations |= legacyQueueHasContent;
            if ((spokenLength < text.size() || options.continuesUtterance) &&
                (planState.iterationsAtCut ? planState.uppercaseLeadAtCut : planState.uppercaseLead))
                legacyQueueState->parserIterations |= legacyQueueUppercaseLead;
            legacyQueueState->consumedLookahead = planState.consumedLookaheadAtCut;
            legacyQueueState->pendingRepetition = final ? 0 : planState.pendingRepetition;
            legacyQueueState->repeatingPair = legacyQueueState->pendingRepetition && planState.repeatingPair;
            legacyQueueState->continuingDigits = !final && planState.continuingDigits;
            legacyQueueState->pendingInteger = final ? 0 : planState.pendingInteger;
            legacyQueueState->pendingPair = final ? 0 : planState.pendingPair;
            legacyQueueState->pendingPrefix = std::move(planState.pendingPrefix);
            // A separator scan can consume the marker before the first
            // letter. Carry its meaning across the cut, including on the
            // final call when the entire remaining word fits in lookahead.
            const auto cut = std::min(spokenLength, text.size()) - legacyQueueState->pendingPrefix.size();
            legacyQueueState->markedIyNext = !final && options.markedIyOnly &&
                (cut ? text[cut - 1] == standaloneIyMarker : planState.markedIyNext);
            legacyQueueState->continuingIy = !final && planState.continuingIy;
            legacyQueueState->ringingStartsWithY = legacyQueueState->continuingIy && planState.ringingStartsWithY;
            legacyQueueState->ringingPhase = legacyQueueState->continuingIy ? ringingPhase : 0;
            legacyQueueState->pendingTokenStart = final ? 0 : planState.pendingTokenStart;
            legacyQueueState->pendingWordMarker = planState.pendingWordMarkerAtCut;
            if (planState.cutInSeparatorSuffix && (spokenLength < text.size() || options.continuesUtterance))
                legacyQueueState->parserIterations |= legacyQueueSeparatorPending;
            if (planState.consumedTerminalMark) {
                const auto mark = terminalMarks.find(planState.consumedTerminalMark) + 1;
                legacyQueueState->parserIterations |= static_cast<std::uint32_t>(mark) << legacyQueueTerminalMarkShift;
            }
            if (planState.endedByReplacement && plans.back().replacementStart < spokenLength &&
                    plans.back().wordEnd <= spokenWords) {
                // Discard the remainder already supplied with this fragment.
                // Later fragments only advance the input position until EOF.
                const auto sourceBase = legacyQueueState->sourceBase + legacyQueueState->pendingPlan.size();
                *legacyQueueState = {.emittedSpeech = !final && emittedSpeech, .endedByReplacement = !final,
                    .sourceBase = final ? 0 : sourceBase, .canDeferWords = legacyQueueState->canDeferWords,
                    .bufferOpenPlans = legacyQueueState->bufferOpenPlans};
            }
        }
    }
    if (questionLead) *questionLead = activeQuestionLead;
    if (choiceState) *choiceState = activeChoice;
    if (cadence) *cadence = nextCadence;
    if (state) *state = nextState;
    return true;
}

std::vector<std::int16_t> synthesizePolishPhrase(std::span<const SalsVoice> voices,
    std::string_view text, std::uint16_t pitch, const PolishDictionary* dictionary, const PolishSpeechOptions& options)
{
    std::vector<std::int16_t> pcm;
    (void)streamPolishPhrase(voices, text, pitch, dictionary, [&](std::span<const std::int16_t> samples) {
        pcm.insert(pcm.end(), samples.begin(), samples.end());
        return true;
    }, options);
    return pcm;
}

PolishSpeechStream::PolishSpeechStream(std::span<const SalsVoice> voices, const PolishDictionary* dictionary,
    std::uint16_t pitch, const PolishSpeechOptions& options)
    : voices(voices), dictionary(dictionary), pitch(pitch), options(options)
{
    this->options.legacyAudioQueue = true;
    this->options.absoluteSourceOffsets = true;
    speech.gain = voiceControlGain(options.initialVolume);
}

bool PolishSpeechStream::feed(std::string_view fragment, bool final,
    const std::function<bool(std::span<const std::int16_t>)>& receive,
    const std::function<bool(std::uint32_t)>& bookmark, const PolishSourceMarkerSink& sourceMarker,
    const PolishUnitSink& unitBoundary, const std::function<bool(std::size_t, std::size_t)>& linkedAudio,
    const PolishDestinationSink& destinationMarker, const std::function<bool()>& settingsDialog)
{
    if (finished) return false;
    options.continuesUtterance = !final;
    const bool completed = streamPolishPhrase(voices, fragment, pitch, dictionary, receive, options, bookmark,
        nullptr, {}, linkedAudio, settingsDialog, unitBoundary, &speech, fragment.size(), nullptr, nullptr, {},
        1.0f, &queue, sourceMarker, destinationMarker);
    finished = final || !completed;
    return completed;
}

} // namespace syntalk
