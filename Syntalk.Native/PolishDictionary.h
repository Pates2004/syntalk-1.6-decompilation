#pragma once

#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace syntalk {

class PolishDictionary {
public:
    // SynTalk 1.6 external pronunciation dictionary in Windows-1250.
    explicit PolishDictionary(std::string_view contents);
    [[nodiscard]] std::string_view lookup(std::string_view token) const;
    [[nodiscard]] bool spells(std::string_view token) const;

private:
    std::map<std::string, std::string, std::less<>> entries_;
    std::set<std::string, std::less<>> spelled_;
};

} // namespace syntalk
