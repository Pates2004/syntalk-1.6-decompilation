#include "PolishDictionary.h"
#include "PolishText.h"

namespace syntalk {

PolishDictionary::PolishDictionary(std::string_view contents)
{
    constexpr std::string_view columns = " \t";
    while (!contents.empty()) {
        const auto end = contents.find_first_of("\r\n");
        auto line = contents.substr(0, end);
        contents.remove_prefix(end == std::string_view::npos ? contents.size() : end + 1);
        const auto separator = line.find_first_of(columns);
        if (separator == 0 || separator == std::string_view::npos || line.find('\0') != std::string_view::npos) {
            continue;
        }
        const auto start = line.find_first_not_of(columns, separator);
        if (start == std::string_view::npos) continue;
        const auto last = line.find_last_not_of(columns);
        const auto token = line.substr(0, separator);
        const auto reading = line.substr(start, last - start + 1);
        if (reading == "@literuj") spelled_.emplace(token);
        else entries_.insert_or_assign(std::string(token), std::string(reading));
    }
}

std::string_view PolishDictionary::lookup(std::string_view token) const
{
    if (token.empty()) return {};
    auto entry = entries_.find(token);
    const auto first = static_cast<unsigned char>(token.front());
    const auto lower = lowerPolish(first);
    if (entry == entries_.end() && first != lower) {
        std::string uncapitalized(token);
        uncapitalized.front() = static_cast<char>(lower);
        entry = entries_.find(uncapitalized);
    }
    return entry == entries_.end() ? std::string_view{} : std::string_view(entry->second);
}

bool PolishDictionary::spells(std::string_view token) const
{
    if (spelled_.empty()) return false;
    std::string lower(token);
    for (auto& c : lower) c = static_cast<char>(lowerPolish(c));
    return spelled_.contains(lower);
}

} // namespace syntalk
