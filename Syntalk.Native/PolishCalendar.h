#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace syntalk {

enum class PolishTimeSuffix : unsigned char { none, beforeNoon, afterNoon };

struct PolishCalendarToken {
    std::size_t length = 0;
    std::vector<std::string> words;
    PolishTimeSuffix timeSuffix = PolishTimeSuffix::none;
};

struct PolishClockFormat {
    bool colloquial = false;
    bool twelveHour = false;
};

enum class PolishDateField : unsigned char { day, month, year };

struct PolishDateFormat {
    std::array<PolishDateField, 3> order;
    char separator;
};

// Reads numeric Windows short-date pictures such as d.MM.yyyy and yyyy-MM-dd.
[[nodiscard]] std::optional<PolishDateFormat> parsePolishDateFormat(std::wstring_view picture);

// Recognizes an ordinary date or time at the beginning of CP1250 text.
[[nodiscard]] PolishCalendarToken readPolishCalendarToken(std::string_view text, PolishClockFormat clock,
    bool convertDates, bool convertTimes, const std::optional<PolishDateFormat>& systemDate);

// A numeric field can be followed by a month and year or a time suffix.
[[nodiscard]] bool unfinishedCalendarSuffix(std::string_view text, bool convertDates, bool convertTimes);

} // namespace syntalk
