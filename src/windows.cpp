#include "installer.hpp"
#include <windows.h>
#include <shlobj.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Security.Cryptography.Core.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Web.Http.Headers.h>
#include <fstream>
#include <iostream>
#include <chrono>

namespace jbr {
namespace fs = std::filesystem;
using namespace winrt::Windows;
using namespace Security::Cryptography;

// Return the native Windows architecture, including on emulated processes.
std::string target() {
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    switch (info.wProcessorArchitecture) {
    case PROCESSOR_ARCHITECTURE_AMD64:
        return "windows-x64";
    case PROCESSOR_ARCHITECTURE_ARM64:
        return "windows-aarch64";
    default:
        throw std::runtime_error("Unsupported Windows architecture");
    }
}

// Resolve the system Program Files directory independently of shell variables.
fs::path defaultRoot() {
    PWSTR folder = nullptr;
    winrt::check_hresult(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &folder));
    fs::path root(folder);
    CoTaskMemFree(folder);
    return root / L"JetBrains" / L"JBRSDK";
}

// Bound each network wait and propagate the original WinRT error on failure.
static auto receive(const auto& operation) {
    const auto status = operation.wait_for(std::chrono::minutes(3));
    if (status == Foundation::AsyncStatus::Started) {
        operation.Cancel();
        throw std::runtime_error("Network timeout");
    }
    return operation.GetResults();
}

// Retrieve HTTPS response headers and reject failed HTTP status codes.
static Web::Http::HttpResponseMessage fetch(const std::string& url) {
    static Web::Http::HttpClient client;
    const auto headers = client.DefaultRequestHeaders();
    if (!headers.HasKey(L"User-Agent")) {
        headers.Append(L"User-Agent", L"JBRInstaller/1.0");
    }
    const Foundation::Uri uri(winrt::to_hstring(url));
    const auto mode = Web::Http::HttpCompletionOption::ResponseHeadersRead;
    auto response = receive(client.GetAsync(uri, mode));
    response.EnsureSuccessStatusCode();
    const auto finalUri = response.RequestMessage().RequestUri();
    if (finalUri.SchemeName() != L"https") {
        throw std::runtime_error("Insecure redirect");
    }
    return response;
}

// Read a UTF-8 response as text for GitHub metadata parsing.
static winrt::hstring readText(const std::string& url) {
    auto response = fetch(url);
    auto content = response.Content();
    return receive(content.ReadAsStringAsync());
}

// Resolve the branch's release index since older tags can target master.
static std::string branchReleases(unsigned page, const std::string& branch) {
    const std::string raw = "https://raw.githubusercontent.com/JetBrains/JetBrainsRuntime/";
    const auto markdown = readText(raw + branch + "/README.md");
    const auto tags = releaseTags(winrt::to_string(markdown));
    if (tags.empty()) {
        throw std::runtime_error("No release links in this branch README");
    }
    constexpr size_t pageSize = 10;
    const size_t start = (page - 1) * pageSize;
    const std::string endpoint = "https://api.github.com/repos/JetBrains/JetBrainsRuntime/releases/tags/";
    std::string body;
    for (size_t index = start; index < tags.size() && index < start + pageSize; ++index) {
        const auto json = readText(endpoint + tags[index]);
        const auto release = Data::Json::JsonObject::Parse(json);
        const auto notes = release.GetNamedString(L"body", L"");
        body += winrt::to_string(notes);
        body += '\n';
    }
    return body;
}

// Decode GitHub JSON before scanning Markdown so escaped characters remain intact.
std::string releases(unsigned page, const std::string& branch) {
    // The jbr21 README indexes older Java lines, so use the paged release feed.
    if (!branch.empty() && branch != "jbr21") {
        return branchReleases(page, branch);
    }
    const std::string endpoint = "https://api.github.com/repos/JetBrains/JetBrainsRuntime/releases?per_page=10&page=";
    auto response = fetch(endpoint + std::to_string(page));
    auto content = response.Content();
    const auto json = receive(content.ReadAsStringAsync());
    const auto entries = Data::Json::JsonArray::Parse(json);
    std::string body;
    for (const auto& entry : entries) {
        const auto release = entry.GetObject();
        const auto notes = release.GetNamedString(L"body", L"");
        body += winrt::to_string(notes);
        body += '\n';
    }
    return body;
}

// Stream the selected SDK to disk, failing before extraction on checksum mismatch.
static void download(const Package& package, const fs::path& archive, const Progress& progress) {
    const std::string base = "https://cache-redirector.jetbrains.com/intellij-jbr/";
    auto metadata = fetch(base + package.checksum);
    auto content = metadata.Content();
    const auto checksum = receive(content.ReadAsStringAsync());
    const auto expected = digest(winrt::to_string(checksum));

    auto response = fetch(base + package.file);
    auto payload = response.Content();
    auto stream = receive(payload.ReadAsInputStreamAsync());
    const auto algorithm = expected.size() == 64 ? L"SHA256" : L"SHA512";
    auto provider = Core::HashAlgorithmProvider::OpenAlgorithm(algorithm);
    auto hash = provider.CreateHash();
    std::ofstream output;
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.open(archive, std::ios::binary);
    constexpr unsigned chunkSize = 1024 * 1024;
    Storage::Streams::Buffer buffer(chunkSize);
    uint64_t total = 0;
    while (true) {
        const auto mode = Storage::Streams::InputStreamOptions::None;
        auto chunk = receive(stream.ReadAsync(buffer, chunkSize, mode));
        const auto length = chunk.Length();
        if (length == 0) {
            break;
        }
        hash.Append(chunk);
        const auto bytes = reinterpret_cast<const char*>(chunk.data());
        output.write(bytes, length);
        total += length;
        if (progress) {
            progress(total, false);
        } else {
            std::cout << "\rDownloaded " << total / chunkSize << " MiB" << std::flush;
        }
    }
    output.close();
    const auto value = hash.GetValueAndReset();
    const auto actual = CryptographicBuffer::EncodeToHexString(value);
    if (digest(winrt::to_string(actual)) != expected) {
        throw std::runtime_error("Checksum mismatch");
    }
    if (progress) {
        progress(total, true);
    } else {
        std::cout << "\nChecksum verified. Extracting...\n";
    }
}

// Launch system tar directly with fixed arguments inside the private staging directory.
static void extract(const fs::path& stage) {
    wchar_t directory[MAX_PATH]{};
    const auto size = GetSystemDirectoryW(directory, MAX_PATH);
    if (size == 0 || size >= MAX_PATH) {
        throw std::runtime_error("Cannot locate System32");
    }
    const auto tar = fs::path(directory) / L"tar.exe";
    wchar_t command[] = L"tar.exe -xf sdk.archive -C unpack";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL launched = CreateProcessW(tar.c_str(), command, nullptr, nullptr, FALSE,
        CREATE_NO_WINDOW, nullptr, stage.c_str(), &startup, &process);
    winrt::check_bool(launched);
    CloseHandle(process.hThread);
    const auto wait = WaitForSingleObject(process.hProcess, INFINITE);
    DWORD status = 1;
    const BOOL queried = GetExitCodeProcess(process.hProcess, &status);
    CloseHandle(process.hProcess);
    if (wait != WAIT_OBJECT_0 || !queried || status != 0) {
        throw std::runtime_error("System tar extraction failed");
    }
}

struct Stage {
    fs::path path;
    // Remove only the temporary tree owned by this installation.
    ~Stage() {
        std::error_code error;
        fs::remove_all(path, error);
        if (error) {
            std::cerr << "Could not remove staging directory " << path << '\n';
        }
    }
};

// Publish a complete SDK by renaming within the destination volume.
fs::path install(const Package& package, const fs::path& root, const Progress& progress) {
    const auto extension = package.file.ends_with(".zip") ? 4u : 7u;
    const auto destination = root / package.file.substr(0, package.file.size() - extension);
    if (fs::exists(destination)) {
        throw std::runtime_error("SDK directory already exists");
    }
    GUID identifier{};
    winrt::check_hresult(CoCreateGuid(&identifier));
    const auto unique = winrt::to_hstring(winrt::guid(identifier));
    const auto path = root / unique.c_str();
    fs::create_directories(root);
    if (!fs::create_directory(path)) {
        throw std::runtime_error("Cannot create staging directory");
    }
    Stage stage{path};
    const auto unpack = path / "unpack";
    fs::create_directory(unpack);
    download(package, path / "sdk.archive", progress);
    extract(path);
    for (const auto& entry : fs::directory_iterator(unpack)) {
        const auto source = entry.path();
        const auto bin = source / "bin";
        if (fs::is_regular_file(bin / "java.exe") && fs::is_regular_file(bin / "javac.exe")) {
            winrt::check_bool(MoveFileW(source.c_str(), destination.c_str()));
            return destination;
        }
    }
    throw std::runtime_error("No SDK found in archive");
}
}
