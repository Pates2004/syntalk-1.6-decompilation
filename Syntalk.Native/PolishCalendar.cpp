#include "PolishCalendar.h"
#include "PolishNumbers.h"
#include "PolishText.h"

#include <array>
#include <charconv>
#include <span>
#include <utility>

namespace syntalk {
namespace {

using Words = std::vector<std::string>;

constexpr std::array<std::string_view, 19> dayOrdinals{
    "pierwszy", "drugi", "trzeci", "czwarty", "pi\xb9ty", "sz\xf3sty", "si\xf3" "dmy",
    "\xf3smy", "dziewi\xb9ty", "dziesi\xb9ty", "jedenasty", "dwunasty", "trzynasty",
    "czternasty", "pietnasty", "szesnasty", "siedemnasty", "osiemnasty", "dziewietnasty",
};
constexpr std::array<std::string_view, 19> yearOrdinals{
    "pierwszego", "drugiego", "trzeciego", "czwartego", "pi\xb9tego", "sz\xf3stego",
    "si\xf3" "dmego", "\xf3smego", "dziewi\xb9tego", "dziesi\xb9tego", "jedenastego",
    "dwunastego", "trzynastego", "czternastego", "pietnastego", "szesnastego", "siedemnastego",
    "osiemnastego", "dziewietnastego",
};
constexpr std::array<std::string_view, 19> hourOrdinals{
    "pierwsza", "druga", "trzecia", "czwarta", "pi\xb9ta", "sz\xf3sta", "si\xf3" "dma",
    "\xf3sma", "dziewi\xb9ta", "dziesi\xb9ta", "jedenasta", "dwunasta", "trzynasta",
    "czternasta", "pietnasta", "szesnasta", "siedemnasta", "osiemnasta", "dziewietnasta",
};
constexpr std::array<std::string_view, 19> hourObliqueOrdinals{
    "pierwszej", "drugiej", "trzeciej", "czwartej", "pi\xb9tej", "sz\xf3stej",
    "si\xf3" "dmej", "\xf3smej", "dziewi\xb9tej", "dziesi\xb9tej", "jedenastej",
    "dwunastej", "trzynastej", "czternastej", "pietnastej", "szesnastej",
    "siedemnastej", "osiemnastej", "dziewietnastej",
};
constexpr std::array<std::string_view, 12> months{
    "stycznia", "lutego", "marca", "kwietnia", "maja", "czerwca", "lipca", "sierpnia",
    "wrze\x9c" "nia", "pa\x9f" "dziernika", "listopada", "grudnia",
};
constexpr std::array<std::string_view, 12> monthAbbreviations{
    "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
};
constexpr std::array<unsigned, 12> daysInMonth{31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
constexpr std::array<std::string_view, 8> yearTens{
    "dwudziestego", "trzydziestego", "czterdziestego", "pie\xf1" "dziesi\xb9tego",
    "sze\x9c" "dziesi\xb9tego", "siedemdziesi\xb9tego", "osiemdziesi\xb9tego", "dziewie\xf1" "dziesi\xb9tego",
};
constexpr std::array<std::string_view, 9> yearHundreds{
    "setnego", "dwusetnego", "trzysetnego", "czterechsetnego", "pi\xea\xe6setnego", "sze\x9c\xe6setnego",
    "siedemsetnego", "osiemsetnego", "dziewi\xea\xe6setnego",
};

struct Field {
    unsigned value = 0;
    std::size_t digits = 0;
};

void skipSpaces(std::string_view& text)
{
    const auto offset = text.find_first_not_of(" \t\r\n");
    text.remove_prefix(offset == std::string_view::npos ? text.size() : offset);
}

Field takeField(std::string_view& text)
{
    if (text.empty()) return {};
    unsigned value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{}) return {};
    const auto length = static_cast<std::size_t>(parsed.ptr - text.data());
    text.remove_prefix(length);
    return {value, length};
}

void appendInteger(Words& words, unsigned value)
{
    for (auto& word : polishIntegerWords(std::to_string(value))) words.push_back(std::move(word));
}

void appendOrdinal(Words& words, unsigned value, const std::array<std::string_view, 19>& units,
    std::span<const std::string_view> tens)
{
    if (value >= 20) {
        words.emplace_back(tens[value / 10 - 2]);
        value %= 10;
    }
    if (value != 0) words.emplace_back(units[value - 1]);
}

Words dateWords(unsigned day, unsigned month, unsigned year)
{
    if (month == 0 || month > months.size() || day == 0 || day > daysInMonth[month - 1] || year > 2999) return {};
    if (year < 100) year += year < 50 ? 2000 : 1900;

    Words words;
    constexpr std::array<std::string_view, 2> dayTens{"dwudziesty", "trzydziesty"};
    appendOrdinal(words, day, dayOrdinals, dayTens);
    words.emplace_back(months[month - 1]);
    if (year == 2000) {
        words.emplace_back("dwutysi\xea" "cznego");
    } else if (year % 100 == 0) {
        const auto thousands = year - year % 1000;
        if (year == 1000) {
            words.emplace_back("tysi\xea" "cznego");
        } else {
            if (thousands != 0) appendInteger(words, thousands);
            words.emplace_back(yearHundreds[(year % 1000) / 100 - 1]);
        }
    } else {
        if (year >= 100) appendInteger(words, year - year % 100);
        appendOrdinal(words, year % 100, yearOrdinals, yearTens);
    }
    words.emplace_back("roku");
    return words;
}

PolishCalendarToken readNamedDate(std::string_view text, unsigned day)
{
    for (std::size_t month = 0; month < monthAbbreviations.size(); ++month) {
        if (!text.starts_with(monthAbbreviations[month])) continue;
        text.remove_prefix(monthAbbreviations[month].size());
        const auto yearText = text;
        skipSpaces(text);
        const auto year = takeField(text);
        if (year.digits == 0) return {};
        // The original counts the month, one following separator and adjacent digits.
        auto adjacent = yearText;
        if (!adjacent.empty() && adjacent.front() == ' ') adjacent.remove_prefix(1);
        takeField(adjacent);
        return {monthAbbreviations[month].size() + (yearText.size() - adjacent.size()),
            dateWords(day, static_cast<unsigned>(month + 1), year.value)};
    }
    return {};
}

PolishCalendarToken readDateInSystemFormat(std::string_view text, const PolishDateFormat& format)
{
    const auto fullLength = text.size();
    if (fullLength < 6) return {};
    std::array<unsigned, 3> fields{};
    for (std::size_t index = 0; index < format.order.size(); ++index) {
        const auto field = takeField(text);
        const auto type = format.order[index];
        const auto width = type == PolishDateField::year ? 4u : 2u;
        if (field.digits == 0 || field.digits > width) return {};
        fields[static_cast<std::size_t>(type)] = field.value;
        if (index + 1 == format.order.size()) break;
        if (text.empty() || text.front() != format.separator) return {};
        text.remove_prefix(1);
    }
    using enum PolishDateField;
    return {fullLength - text.size(), dateWords(fields[static_cast<std::size_t>(day)],
        fields[static_cast<std::size_t>(month)], fields[static_cast<std::size_t>(year)])};
}

void appendHour(Words& words, unsigned hour, bool oblique, PolishClockFormat format)
{
    if (format.twelveHour) hour %= 12;
    if (hour == 0) hour = format.twelveHour ? 12 : 24;
    constexpr std::array<std::string_view, 1> hourTens{"dwudziesta"};
    constexpr std::array<std::string_view, 1> obliqueTens{"dwudziestej"};
    appendOrdinal(words, hour, oblique ? hourObliqueOrdinals : hourOrdinals,
        oblique ? obliqueTens : hourTens);
}

void appendTimeQuantity(Words& words, unsigned count, bool seconds, bool remaining)
{
    if (count == 1) {
        if (seconds) words.emplace_back(remaining ? "jedn\xb9" : "jedna");
        words.emplace_back(seconds ? (remaining ? "sekund\xea" : "sekunda") :
            (remaining ? "minut\xea" : "minuta"));
        return;
    }
    if (count == 2) words.emplace_back("dwie");
    else appendInteger(words, count);
    const auto digit = count % 10;
    const bool few = count / 10 != 1 && digit >= 2 && digit <= 4;
    words.emplace_back(seconds ? (few ? "sekundy" : "sekund") : (few ? "minuty" : "minut"));
}

Words colloquialTimeWords(unsigned hour, unsigned minute, unsigned second, PolishClockFormat format)
{
    Words words;
    if (minute == 0) {
        appendHour(words, hour, false, format);
        if (second) {
            words.emplace_back("i");
            appendTimeQuantity(words, second, true, false);
        }
    } else if (minute < 30) {
        appendTimeQuantity(words, minute, false, false);
        if (second) {
            words.emplace_back("i");
            appendTimeQuantity(words, second, true, false);
        }
        words.emplace_back("po");
        appendHour(words, hour, true, format);
    } else if (minute == 30) {
        if (second) {
            appendTimeQuantity(words, second, true, false);
            words.emplace_back("po");
        }
        words.emplace_back("wp\xf3\xb3");
        words.emplace_back("do");
        appendHour(words, (hour + 1) % 24, true, format);
    } else {
        const auto minutesLeft = 60 - minute - (second != 0 ? 1 : 0);
        words.emplace_back("za");
        if (minutesLeft) appendTimeQuantity(words, minutesLeft, false, true);
        if (second) {
            if (minutesLeft) words.emplace_back("i");
            appendTimeQuantity(words, 60 - second, true, true);
        }
        appendHour(words, (hour + 1) % 24, false, format);
    }
    return words;
}

Words timeWords(unsigned hour, unsigned minute, unsigned second, PolishClockFormat format)
{
    if (hour > 23 || minute > 59 || second > 59) return {};
    if (format.colloquial) return colloquialTimeWords(hour, minute, second, format);
    Words words;
    appendHour(words, hour, false, format);
    if (minute < 10) words.emplace_back("zero");
    appendInteger(words, minute);
    if (second > 0) {
        words.emplace_back("i");
        appendTimeQuantity(words, second, true, false);
    }
    return words;
}

PolishCalendarToken finishTime(std::size_t length, std::string_view suffix, Words words)
{
    if (words.empty()) return {};
    const auto start = suffix.find_first_not_of(" \t");
    if (start == std::string_view::npos || suffix.size() - start < 2) return {length, std::move(words)};
    const auto period = lowerPolish(static_cast<unsigned char>(suffix[start]));
    const unsigned char next = start + 2 < suffix.size() ? static_cast<unsigned char>(suffix[start + 2]) : 0;
    if ((period == 'a' || period == 'p') && lowerPolish(static_cast<unsigned char>(suffix[start + 1])) == 'm' &&
        !isPolishLetter(next) && !(next >= '0' && next <= '9') && next != '_') {
        return {length + start + 2, std::move(words),
            period == 'a' ? PolishTimeSuffix::beforeNoon : PolishTimeSuffix::afterNoon};
    }
    return {length, std::move(words)};
}

} // namespace

std::optional<PolishDateFormat> parsePolishDateFormat(std::wstring_view picture)
{
    PolishDateFormat format{};
    constexpr std::wstring_view fields = L"dMy";
    unsigned seen = 0;
    wchar_t separator = 0;
    for (std::size_t position = 0; position < format.order.size(); ++position) {
        if (picture.empty()) return std::nullopt;
        const auto symbol = picture.front();
        const auto index = fields.find(symbol);
        if (index == std::wstring_view::npos || (seen & (1u << index))) return std::nullopt;
        seen |= 1u << index;
        const auto field = static_cast<PolishDateField>(index);
        format.order[position] = field;
        const auto end = picture.find_first_not_of(symbol);
        const auto width = end == std::wstring_view::npos ? picture.size() : end;
        if (width > (field == PolishDateField::year ? 4u : 2u)) return std::nullopt;
        picture.remove_prefix(width);
        if (position + 1 == format.order.size()) break;
        if (picture.empty() || std::wstring_view(L"./-").find(picture.front()) == std::wstring_view::npos ||
            (separator && picture.front() != separator)) return std::nullopt;
        separator = picture.front();
        picture.remove_prefix(1);
    }
    if (!picture.empty()) return std::nullopt;
    format.separator = static_cast<char>(separator);
    return format;
}

bool unfinishedCalendarSuffix(std::string_view text, bool convertDates, bool convertTimes)
{
    const auto first = takeField(text);
    if (!first.digits) return false;
    if (convertTimes && text.starts_with(':')) {
        const auto suffix = text.find_first_not_of("0123456789:");
        if (suffix == text.npos) return true;
        text.remove_prefix(suffix);
        skipSpaces(text);
        if (text.empty()) return true;
        const auto period = lowerPolish(text.front());
        return (period == 'a' || period == 'p') &&
            (text.size() == 1 || (text.size() == 2 && lowerPolish(text[1]) == 'm'));
    }
    if (!convertDates || first.digits > 2) return false;
    skipSpaces(text);
    for (const auto month : monthAbbreviations) {
        if (month.starts_with(text)) return true;
        if (!text.starts_with(month)) continue;
        text.remove_prefix(month.size());
        skipSpaces(text);
        return text.find_first_not_of("0123456789") == text.npos;
    }
    return false;
}

PolishCalendarToken readPolishCalendarToken(std::string_view text, PolishClockFormat clock,
    bool convertDates, bool convertTimes, const std::optional<PolishDateFormat>& systemDate)
{
    const auto fullLength = text.size();
    const auto fullText = text;
    const auto first = takeField(text);
    if (first.digits == 0 || text.empty()) return {};
    const char separator = text.front();
    if (convertDates && systemDate && separator != ':') {
        return readDateInSystemFormat(fullText, *systemDate);
    }
    if (convertDates && fullLength >= 6) {
        auto namedText = text;
        skipSpaces(namedText);
        auto named = readNamedDate(namedText, first.value);
        if (!named.words.empty()) {
            named.length += fullLength - namedText.size();
            return named;
        }
    }
    if (std::string_view(":-./").find(separator) == std::string_view::npos) return {};
    const bool time = separator == ':';
    if (time ? !convertTimes : !convertDates) return {};
    text.remove_prefix(1);
    const auto middle = takeField(text);
    if (!time && middle.digits == 0) return {};
    if (time && middle.digits == 0 && !text.empty() && text.front() == separator) {
        if (first.digits > 2 || fullLength < 4) return {};
        std::size_t extra = 1;
        while (extra < text.size() && text[extra] >= '0' && text[extra] <= '9') ++extra;
        return finishTime(fullLength - text.size() + extra, text.substr(extra), timeWords(first.value, 0, 0, clock));
    }
    const bool thirdPresent = !text.empty() && text.front() == separator;
    Field third;
    if (thirdPresent) {
        // FUN_1001cac0 checks the field width when it sees a colon.
        // A final field is limited by its value, so 1:005 is valid.
        if (time && middle.digits > 2) return {};
        text.remove_prefix(1);
        third = takeField(text);
        if (time && !text.empty() && text.front() == separator) return {};
    }

    const auto length = fullLength - text.size();
    if (time) {
        if (fullLength < 4 || first.digits > 2) return {};
        return finishTime(length, text, timeWords(first.value, middle.value, third.value, clock));
    }
    if (fullLength < 6 || !thirdPresent || middle.digits > 2 || first.digits > 4 || third.digits > 4 ||
        first.digits == 3 || third.digits == 3 ||
        (!text.empty() && std::string_view(".-/").find(text.front()) != std::string_view::npos)) return {};
    // The historical scanner permits an empty year for day/month, interpreted as year 00.
    if (third.digits == 0 && (first.digits > 2 || first.value == 0 || first.value > 31)) return {};

    const bool yearFirst = first.digits == 4 || (third.digits < 3 && (first.value == 0 || first.value > 31));
    if (yearFirst && third.digits > 2) return {};
    const auto year = yearFirst ? first.value : third.value;
    unsigned day = yearFirst ? third.value : first.value;
    unsigned month = middle.value;
    if (month > 12 && day > 0 && day <= 12) std::swap(day, month);
    const auto yearDigits = yearFirst ? first.digits : third.digits;
    if (yearDigits == 4 && (year < 1900 || year > 2999)) return {};
    return {length, dateWords(day, month, year)};
}

} // namespace syntalk
