#include "installer.hpp"
#include <winrt/base.h>
#include <windows.h>
#include <shlobj.h>
#include <iostream>
#include <charconv>

using namespace jbr;

// Prompt for a single line and abort before installation on closed input.
static std::string ask(const char* prompt) {
    std::cout << prompt;
    std::string answer;
    if (!std::getline(std::cin, answer)) {
        throw std::runtime_error("Input closed");
    }
    return answer;
}

// Convert a decimal page or menu selection to a positive integer.
static unsigned number(const std::string& input) {
    unsigned value = 0;
    const auto end = input.data() + input.size();
    const auto result = std::from_chars(input.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || value == 0) {
        throw std::runtime_error("Expected a positive integer");
    }
    return value;
}

// Collect machine options without changing any values.
static Settings options() {
    Settings settings;
    settings.setHome = ask("Create or overwrite system JAVA_HOME? [y/N] ") == "y";
    settings.addPath = ask("Prepend %JAVA_HOME%\\bin to system Path (uses system JAVA_HOME)? [y/N] ") == "y";
    const auto keys = ask("64-bit JavaSoft JDK/JRE keys (all vendors, backed up): [keep/replace/clear] ");
    if (keys == "replace") {
        settings.javaKeys = JavaKeys::replace;
    } else if (keys == "clear") {
        settings.javaKeys = JavaKeys::clear;
    } else if (!keys.empty() && keys != "keep") {
        throw std::runtime_error("Unknown JavaSoft option");
    }
    const bool changes = settings.setHome || settings.addPath || settings.javaKeys != JavaKeys::keep;
    if (changes && !IsUserAnAdmin()) {
        throw std::runtime_error("Run as administrator to change machine settings");
    }
    return settings;
}

// Handle command-line switches and return success on listing, cancellation or installation.
static int run(int count, wchar_t** arguments) {
    unsigned page = 1;
    std::string branch;
    bool listOnly = false;
    const auto systemRoot = defaultRoot();
    auto root = systemRoot;
    for (int index = 1; index < count; ++index) {
        const std::wstring option = arguments[index];
        if (option == L"--list") {
            listOnly = true;
        } else if (option == L"--branch" && index + 1 < count) {
            ++index;
            branch = branchName(winrt::to_string(arguments[index]));
        } else if (option == L"--page" && index + 1 < count) {
            ++index;
            page = number(winrt::to_string(arguments[index]));
        } else if (option == L"--dir" && index + 1 < count) {
            ++index;
            root = std::filesystem::absolute(arguments[index]);
        } else {
            std::cout << "JBRInstaller [--list] [--branch NAME] [--page N] [--dir PARENT]\n";
            return option == L"--help" ? 0 : 1;
        }
    }
    const auto platform = target();
    while (true) {
        std::cout << platform << " | GitHub releases | page " << page << '\n';
        if (!branch.empty()) {
            std::cout << "Branch: " << branch << '\n';
        }
        const auto notes = releases(page, branch);
        if (notes.empty()) {
            std::cout << "End of releases.\n";
            return 0;
        }
        const auto packages = catalog(notes, platform, branch);
        unsigned index = 1;
        for (const auto& package : packages) {
            std::cout << index << ") " << package.file << '\n';
            ++index;
        }
        if (packages.empty()) {
            std::cout << "No compatible SDK on this page.\n";
        }
        if (listOnly) {
            return 0;
        }
        const auto choice = ask("SDK number, n for older releases, q to quit: ");
        if (choice == "n") {
            ++page;
            continue;
        }
        if (choice == "q") {
            return 0;
        }
        const auto& package = packages.at(number(choice) - 1);
        if (root == systemRoot && !IsUserAnAdmin()) {
            throw std::runtime_error("Run as administrator for Program Files or select --dir PARENT");
        }
        std::cout << package.file << " -> " << winrt::to_string(root.native()) << '\n';
        const auto settings = options();
        if (ask("Install and apply selected settings? [y/N] ") != "y") {
            return 0;
        }
        const auto home = install(package, root);
        std::cout << "Installed " << winrt::to_string(home.native()) << '\n';
        configure(settings, home, package.major);
        return 0;
    }
}

// Initialize Windows Runtime and translate failures into a nonzero exit code.
int wmain(int count, wchar_t** arguments) {
    SetConsoleOutputCP(CP_UTF8);
    try {
        winrt::init_apartment();
        return run(count, arguments);
    } catch (const winrt::hresult_error& error) {
        std::cerr << winrt::to_string(error.message()) << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
