#include "installer.hpp"
#include <iostream>
#include <stdexcept>
#ifdef TEST_WINDOWS
#include "settings.hpp"
#endif

// Fail in both debug and release builds when an invariant is violated.
static void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

// Build a pair of Markdown links for one synthetic release file.
static std::string links(const std::string& file) {
    const auto url = "https://cache-redirector.jetbrains.com/intellij-jbr/" + file;
    return "[sdk](" + url + ") [checksum](" + url + ".checksum)\n";
}

// Verify architecture, feature, format and checksum selection offline.
static void catalogChecks() {
    require(jbr::branchName("tree/jbr11") == "jbr11", "Branch prefix");
    require(jbr::branchName("jbr11") == "jbr11", "Plain branch");
    const std::string link = "[11](https://github.com/JetBrains/JetBrainsRuntime/releases/tag/jbr11_0_15b2043.56)";
    const auto tags = jbr::releaseTags(link + link);
    require(tags.size() == 1 && tags.front() == "jbr11_0_15b2043.56", "Branch tags");
    const auto legacy = links("jbrsdk-11_0_15-windows-x64-fastdebug-b2043.56.tar.gz");
    const auto builds = jbr::catalog(legacy, "windows-x64");
    require(builds.size() == 1 && builds.front().major == "11", "JBR 11 parsing");
    const std::string sha256(64, 'b');
    require(jbr::digest(sha256 + "  sdk.tar.gz") == sha256, "SHA-256 parsing");
    const std::string stem = "jbrsdk_jcef-21.0.2-windows-x64-b123.4";
    const auto mixed = links(stem + ".zip") + links("jbrsdk-17.0.9-windows-x64-b1087.7.zip");
    const auto java17 = jbr::catalog(mixed, "windows-x64", "jbr17");
    const auto java21 = jbr::catalog(mixed, "windows-x64", "jbr21");
    require(java17.size() == 1 && java17.front().major == "17", "JBR 17 filter");
    require(java21.size() == 1 && java21.front().major == "21", "JBR 21 filter");
    auto notes = links(stem + ".tar.gz") + links(stem + ".zip");
    notes += links(stem + "_pdb.zip");
    notes += links("jbrsdk-25-windows-x64-fastdebug-b456.7.tar.gz");
    notes += links("jbrsdk-25-windows-aarch64-b456.7.zip");
    notes += links("jbr-25-windows-x64-b456.7.zip");
    const auto packages = jbr::catalog(notes + notes, "windows-x64");
    require(packages.size() == 2, "Unexpected package count");
    require(packages.front().major == "21", "Invalid major");
    require(packages.front().file == stem + ".zip", "Expected JCEF ZIP");
    const std::string upper(128, 'A');
    const std::string lower(128, 'a');
    require(jbr::digest(upper + "  sdk.zip") == lower, "Checksum parsing");
    bool rejected = false;
    try {
        jbr::digest("invalid");
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    require(rejected, "Short digest accepted");
}

#ifdef TEST_WINDOWS
struct Sandbox {
    HKEY hive = nullptr;
    std::wstring name = L"Software\\JBRInstallerTest-" + std::to_wstring(GetCurrentProcessId());
    // Own a new HKCU key, refusing to reuse existing data.
    Sandbox() {
        DWORD disposition = 0;
        const auto status = RegCreateKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, nullptr,
            0, KEY_ALL_ACCESS, nullptr, &hive, &disposition);
        require(status == ERROR_SUCCESS && disposition == REG_CREATED_NEW_KEY, "Sandbox creation");
    }
    // Delete the complete test tree on success or exception.
    ~Sandbox() {
        RegCloseKey(hive);
        RegDeleteTreeW(HKEY_CURRENT_USER, name.c_str());
    }
    // Return an unexpanded registry value or an empty string for a missing key.
    std::wstring read(const wchar_t* key, const wchar_t* field) const {
        wchar_t value[512]{};
        DWORD size = sizeof(value);
        const auto status = RegGetValueW(hive, key, field, RRF_RT_ANY | RRF_NOEXPAND,
            nullptr, value, &size);
        if (status == ERROR_FILE_NOT_FOUND) {
            return {};
        }
        require(status == ERROR_SUCCESS, "Registry read");
        return value;
    }
};

// Exercise every settings mode without accessing machine registry keys.
static void registryChecks() {
    Sandbox test;
    constexpr auto variables = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";
    constexpr auto product = L"SOFTWARE\\JavaSoft\\JDK";
    constexpr auto home = L"C:\\SDK";
    jbr::Settings settings{true, true, jbr::JavaKeys::replace};
    jbr::apply(test.hive, settings, home, L"21");
    require(test.read(product, L"CurrentVersion") == L"21", "JDK version");
    require(test.read(variables, L"JAVA_HOME") == home, "JAVA_HOME");
    settings.javaKeys = jbr::JavaKeys::keep;
    jbr::apply(test.hive, settings, L"C:\\SDK2", L"25");
    require(test.read(variables, L"JAVA_HOME") == L"C:\\SDK2", "JAVA_HOME overwrite");
    require(test.read(variables, L"Path") == L"%JAVA_HOME%\\bin", "Path duplication");
    require(test.read(product, L"CurrentVersion") == L"21", "Keep failed");
    settings = {false, false, jbr::JavaKeys::clear};
    jbr::apply(test.hive, settings, home, L"21");
    require(test.read(product, L"CurrentVersion").empty(), "Clear failed");
    HKEY javaSoft = nullptr;
    const auto status = RegOpenKeyExW(test.hive, L"SOFTWARE\\JavaSoft", 0, KEY_READ, &javaSoft);
    require(status == ERROR_SUCCESS, "Open JavaSoft");
    std::wstring backup;
    for (DWORD index = 0; index < 4; ++index) {
        wchar_t name[256]{};
        DWORD length = 256;
        const auto result = RegEnumKeyExW(javaSoft, index, name, &length,
            nullptr, nullptr, nullptr, nullptr);
        if (result == ERROR_SUCCESS && std::wstring_view(name).starts_with(L"JDK.JBRInstaller-")) {
            backup = std::wstring(L"SOFTWARE\\JavaSoft\\") + name;
        }
    }
    RegCloseKey(javaSoft);
    require(!backup.empty(), "Missing backup");
    require(test.read(backup.c_str(), L"CurrentVersion") == L"21", "Backup lost data");
}
#endif

// Run available platform tests and report a process exit status to CTest.
int main() {
    try {
        catalogChecks();
#ifdef TEST_WINDOWS
        registryChecks();
#endif
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
