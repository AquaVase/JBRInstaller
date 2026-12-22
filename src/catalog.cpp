#include "installer.hpp"
#include <algorithm>
#include <cctype>
#include <regex>
#include <set>
#include <stdexcept>

namespace jbr {
// Restrict the branch to a single safe path segment on the upstream repository.
std::string branchName(std::string input) {
    if (input.starts_with("tree/")) {
        input.erase(0, 5);
    }
    static const std::regex allowed("[A-Za-z0-9][A-Za-z0-9_.-]*");
    if (!std::regex_match(input, allowed)) {
        throw std::runtime_error("Expected a branch name such as jbr11 or tree/jbr11");
    }
    return input;
}

// Follow only explicit upstream release links, retaining their README order.
std::vector<std::string> releaseTags(const std::string& markdown) {
    static const std::regex link(
        R"(https://github\.com/JetBrains/JetBrainsRuntime/releases/tag/([A-Za-z0-9_.-]+)\))");
    std::vector<std::string> tags;
    std::set<std::string> seen;
    const std::sregex_iterator end;
    for (std::sregex_iterator match(markdown.begin(), markdown.end(), link); match != end; ++match) {
        const auto tag = (*match)[1].str();
        if (seen.insert(tag).second) {
            tags.push_back(tag);
        }
    }
    return tags;
}

// Keep only complete SDK archive links with matching checksum links.
std::vector<Package> catalog(const std::string& body, const std::string& target,
                             const std::string& branch) {
    const bool preset = branch == "jbr11" || branch == "jbr17" || branch == "jbr21";
    // Bound the filename alphabet and exclude symbol archives by requiring a numeric build.
    static const std::regex link(
        R"(\(https://cache-redirector\.jetbrains\.com/intellij-jbr/(jbrsdk(?:_[a-zA-Z0-9_]+)?-([0-9]+)[0-9._]*-([a-z0-9]+-[a-z0-9]+)(?:-[a-zA-Z0-9_]+)*-b[0-9.]+\.(zip|tar\.gz))\))");
    std::set<std::string> seen;
    std::vector<Package> packages;
    const std::sregex_iterator end;
    for (std::sregex_iterator match(body.begin(), body.end(), link); match != end; ++match) {
        const auto& groups = *match;
        if (preset && "jbr" + groups[2].str() != branch) {
            continue;
        }
        if (groups[3].str() != target) {
            continue;
        }
        const auto file = groups[1].str();
        const auto checksum = file + ".checksum";
        if (body.find("/" + checksum + ")") == std::string::npos) {
            continue;
        }
        if (seen.insert(file).second) {
            packages.push_back({file, groups[2].str(), checksum});
        }
    }
    // Prefer ZIP when both encodings of the same build exist.
    std::erase_if(packages, [&seen](const Package& package) {
        const auto& file = package.file;
        if (!file.ends_with(".tar.gz")) {
            return false;
        }
        const auto stem = file.substr(0, file.size() - 7);
        return seen.contains(stem + ".zip");
    });
    return packages;
}

// Read the first whitespace-delimited checksum field and validate its length and alphabet.
std::string digest(const std::string& metadata) {
    const auto separator = metadata.find_first_of(" \t\r\n");
    auto result = metadata.substr(0, separator);
    if (result.size() != 128 && result.size() != 64) {
        throw std::runtime_error("Expected a SHA-256 or SHA-512 checksum");
    }
    for (char& digit : result) {
        const auto value = static_cast<unsigned char>(digit);
        if (std::isxdigit(value) == 0) {
            throw std::runtime_error("Invalid checksum");
        }
        digit = static_cast<char>(std::tolower(value));
    }
    return result;
}
}
