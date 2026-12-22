#pragma once
#include <filesystem>
#include <functional>
#include <cstdint>
#include <string>
#include <vector>

namespace jbr {
struct Package {
    std::string file;
    std::string major;
    std::string checksum;
};

enum class JavaKeys { keep, replace, clear };
struct Settings {
    bool setHome = false;
    bool addPath = false;
    JavaKeys javaKeys = JavaKeys::keep;
};

// Parse published SDK links for the given OS and CPU into unique packages.
std::vector<Package> catalog(const std::string& body, const std::string& target,
                             const std::string& branch = {});

// Validate a branch argument and strip the optional GitHub tree prefix.
std::string branchName(std::string input);
// Extract ordered, distinct release tags from the branch README.
std::vector<std::string> releaseTags(const std::string& markdown);
// Return a lowercase SHA-256 or SHA-512 digest or reject malformed metadata.
std::string digest(const std::string& metadata);

// The platform backend supplies the native package target and installation root.
std::string target();
// Return the default parent directory for machine installations.
std::filesystem::path defaultRoot();
// Fetch one page of GitHub release notes as text.
std::string releases(unsigned page, const std::string& branch);
// Report bytes received and whether extraction has started.
using Progress = std::function<void(std::uint64_t, bool)>;
// Download and verify a package, returning its newly installed directory.
std::filesystem::path install(const Package& package, const std::filesystem::path& root,
                              const Progress& progress = {});
// Apply selected machine settings to the installed SDK, throwing on error.
void configure(const Settings& settings, const std::filesystem::path& home, const std::string& major);
}
