#include "settings.hpp"
#include <iostream>
#include <sstream>
#include <system_error>

namespace jbr {
constexpr auto environment = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment";

// Turn registry return codes into explicit errors.
static void check(LSTATUS status) {
    if (status != ERROR_SUCCESS) {
        throw std::system_error(status, std::system_category(), "Registry operation");
    }
}

struct Key {
    HKEY handle = nullptr;
    // Open or create a writable key under the requested parent.
    Key(HKEY parent, const wchar_t* name) {
        constexpr REGSAM access = KEY_READ | KEY_WRITE | KEY_WOW64_64KEY;
        check(RegCreateKeyExW(parent, name, 0, nullptr, 0, access, nullptr, &handle, nullptr));
    }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    // Release the owned registry handle.
    ~Key() {
        RegCloseKey(handle);
    }

    // Read an optional string without expanding existing environment references.
    std::wstring read(const wchar_t* name) const {
        constexpr DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND;
        DWORD bytes = 0;
        auto status = RegGetValueW(handle, nullptr, name, flags, nullptr, nullptr, &bytes);
        if (status == ERROR_FILE_NOT_FOUND) {
            return {};
        }
        check(status);
        std::vector<wchar_t> value(bytes / sizeof(wchar_t) + 1);
        check(RegGetValueW(handle, nullptr, name, flags, nullptr, value.data(), &bytes));
        return value.data();
    }

    // Store a null-terminated registry string of the requested type.
    void write(const wchar_t* name, const std::wstring& value, DWORD type = REG_SZ) const {
        const auto characters = value.size() + 1;
        const auto bytes = static_cast<DWORD>(characters * sizeof(wchar_t));
        const auto data = reinterpret_cast<const BYTE*>(value.c_str());
        check(RegSetValueExW(handle, name, 0, type, data, bytes));
    }
};

// Put the Java entry first while preserving other entries and their order.
static std::wstring prepend(const std::wstring& current) {
    constexpr auto bin = L"%JAVA_HOME%\\bin";
    std::wstring result = bin;
    std::wistringstream stream(current);
    std::wstring part;
    while (std::getline(stream, part, L';')) {
        if (_wcsicmp(part.c_str(), bin) != 0 && !part.empty()) {
            result += L";" + part;
        }
    }
    return result;
}

// Rename existing Java discovery trees in place before optionally registering the SDK.
static void javaSettings(HKEY hive, JavaKeys mode, const std::wstring& home,
                         const std::wstring& major) {
    Key parent(hive, L"SOFTWARE\\JavaSoft");
    const auto suffix = L".JBRInstaller-" + std::to_wstring(GetTickCount64());
    for (const auto name : {L"JDK", L"JRE", L"Java Development Kit", L"Java Runtime Environment"}) {
        const auto backup = name + suffix;
        const auto status = RegRenameKey(parent.handle, name, backup.c_str());
        if (status != ERROR_FILE_NOT_FOUND) {
            check(status);
            std::wcout << L"Backup: JavaSoft\\" << backup << L'\n';
        }
        if (mode == JavaKeys::replace) {
            Key product(parent.handle, name);
            Key version(product.handle, major.c_str());
            version.write(L"JavaHome", home);
            version.write(L"RuntimeLib", home + L"\\bin\\server\\jvm.dll");
            product.write(L"CurrentVersion", major);
        }
    }
}

// Apply only explicitly selected settings within the supplied registry hive.
void apply(HKEY hive, const Settings& settings, const std::filesystem::path& home,
           const std::wstring& major) {
    if (settings.setHome || settings.addPath) {
        Key variables(hive, environment);
        if (settings.addPath && !settings.setHome && variables.read(L"JAVA_HOME").empty()) {
            throw std::runtime_error("Set system JAVA_HOME before adding Path");
        }
        std::wstring path;
        if (settings.addPath) {
            path = prepend(variables.read(L"Path"));
            if (path.size() >= 32767) {
                throw std::runtime_error("System Path too long");
            }
        }
        if (settings.setHome) {
            variables.write(L"JAVA_HOME", home.native());
        }
        if (settings.addPath) {
            variables.write(L"Path", path, REG_EXPAND_SZ);
        }
    }
    if (settings.javaKeys != JavaKeys::keep) {
        javaSettings(hive, settings.javaKeys, home.native(), major);
    }
}

// Update the machine hive and notify Explorer of environment changes.
void configure(const Settings& settings, const std::filesystem::path& home, const std::string& major) {
    const std::wstring version(major.begin(), major.end());
    apply(HKEY_LOCAL_MACHINE, settings, home, version);
    if (settings.setHome || settings.addPath) {
        const auto message = reinterpret_cast<LPARAM>(L"Environment");
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, message, SMTO_ABORTIFHUNG, 3000, nullptr);
        std::cout << "Open a new terminal to use the updated environment.\n";
    }
}
}
