#include "installer.hpp"
#include "gui.h"
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <winrt/base.h>
#include <future>
#include <chrono>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {
constexpr UINT progressMessage = WM_APP + 1;
constexpr auto allBranches = L"全部发布";

struct Result {
    std::vector<jbr::Package> packages;
    std::filesystem::path installed;
    bool hasNotes = false;
    std::wstring error;
};

// Convert backend exceptions into a displayable message inside the catching thread.
std::wstring failure() {
    try {
        throw;
    } catch (const winrt::hresult_error& error) {
        return error.message().c_str();
    } catch (const std::exception& error) {
        return winrt::to_hstring(error.what()).c_str();
    } catch (...) {
        return L"未知错误";
    }
}

struct Dialog {
    HWND window = nullptr;
    unsigned page = 1;
    bool hasNext = false;
    std::vector<jbr::Package> packages;
    std::future<Result> job;

    // Return the complete text of a dialog control.
    std::wstring read(int id) const {
        const auto control = GetDlgItem(window, id);
        const int capacity = GetWindowTextLengthW(control) + 1;
        std::wstring value(capacity, L'\0');
        const auto length = GetWindowTextW(control, value.data(), capacity);
        value.resize(length);
        return value;
    }

    // Update one label or edit control.
    void write(int id, const std::wstring& value) const {
        SetDlgItemTextW(window, id, value.c_str());
    }

    // Add a literal choice to the requested combo box.
    void choice(int id, const wchar_t* label) const {
        SendDlgItemMessageW(window, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    }

    // Lock editable controls during work and prevent stale package selections.
    void controls() const {
        const bool ready = !job.valid();
        for (int id = ID_BRANCH; id <= ID_INSTALL; ++id) {
            EnableWindow(GetDlgItem(window, id), ready);
        }
        EnableWindow(GetDlgItem(window, ID_PREV), ready && page > 1);
        EnableWindow(GetDlgItem(window, ID_NEXT), ready && hasNext);
        EnableWindow(GetDlgItem(window, ID_INSTALL), ready && !packages.empty());
        SendDlgItemMessageW(window, ID_PROGRESS, PBM_SETMARQUEE, !ready, 30);
        ShowWindow(GetDlgItem(window, ID_PROGRESS), ready ? SW_HIDE : SW_SHOW);
    }

    // Launch a background operation and collect any WinRT error on its own thread.
    void start(const wchar_t* status, std::function<void(Result&)> action) {
        write(ID_STATUS, status);
        // The worker owns its result until the UI consumes the future.
        job = std::async(std::launch::async, [action] {
            Result result;
            try {
                winrt::init_apartment();
                action(result);
            } catch (...) {
                result.error = failure();
            }
            return result;
        });
        controls();
    }

    // Forget the current selection when changing sources or pages.
    void reset(unsigned requested) {
        page = requested;
        hasNext = false;
        packages.clear();
        SendDlgItemMessageW(window, ID_LIST, LB_RESETCONTENT, 0, 0);
        write(ID_PAGE, L"第 " + std::to_wstring(page) + L" 页");
        write(ID_STATUS, L"请刷新列表以载入此分支。");
        controls();
    }

    // Load one upstream page using a snapshot of the branch text.
    void refresh(unsigned requested) {
        reset(requested);
        const auto name = read(ID_BRANCH);
        // Resolve branch syntax and parse matching SDKs away from the UI thread.
        start(L"正在从 GitHub 获取版本…", [name, requested](Result& result) {
            std::string branch;
            if (!name.empty() && name != allBranches) {
                branch = jbr::branchName(winrt::to_string(name));
            }
            const auto notes = jbr::releases(requested, branch);
            result.hasNotes = !notes.empty();
            result.packages = jbr::catalog(notes, jbr::target(), branch);
        });
    }

    // Consume a completed operation without blocking the dialog message loop.
    void poll() {
        if (!job.valid()) {
            return;
        }
        if (job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        auto result = job.get();
        if (!result.error.empty()) {
            auto message = result.error;
            if (!result.installed.empty()) {
                message = L"SDK 已安装到 " + result.installed.native() + L"\n系统设置失败\n" + message;
            }
            write(ID_STATUS, L"操作失败，请检查设置后重试。");
            controls();
            MessageBoxW(window, message.c_str(), L"操作失败", MB_ICONERROR);
            return;
        }
        if (!result.installed.empty()) {
            write(ID_STATUS, L"安装完成。请打开新终端使用。");
            controls();
            MessageBoxW(window, result.installed.c_str(), L"安装完成", MB_ICONINFORMATION);
            return;
        }
        packages = std::move(result.packages);
        hasNext = result.hasNotes;
        for (const auto& package : packages) {
            const auto file = winrt::to_hstring(package.file);
            const auto parameter = reinterpret_cast<LPARAM>(file.c_str());
            SendDlgItemMessageW(window, ID_LIST, LB_ADDSTRING, 0, parameter);
        }
        if (packages.empty()) {
            write(ID_STATUS, hasNext ? L"本页没有兼容的 SDK。" : L"已到最后一页。");
        } else {
            SendDlgItemMessageW(window, ID_LIST, LB_SETCURSEL, 0, 0);
            const auto platform = winrt::to_hstring(jbr::target());
            const std::wstring label = platform.c_str();
            write(ID_STATUS, label + L"  ·  本页 " + std::to_wstring(packages.size()) + L" 个构建");
        }
        controls();
    }

    // Open the native directory picker and copy its selection to the path field.
    void browse() {
        auto picker = winrt::create_instance<IFileOpenDialog>(CLSID_FileOpenDialog);
        winrt::check_hresult(picker->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM));
        const auto status = picker->Show(window);
        if (status == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
            return;
        }
        winrt::check_hresult(status);
        winrt::com_ptr<IShellItem> selection;
        winrt::check_hresult(picker->GetResult(selection.put()));
        PWSTR path = nullptr;
        winrt::check_hresult(selection->GetDisplayName(SIGDN_FILESYSPATH, &path));
        SetDlgItemTextW(window, ID_ROOT, path);
        CoTaskMemFree(path);
    }

    // Confirm the chosen package and system changes before starting the download.
    void installSelected() {
        const auto selected = SendDlgItemMessageW(window, ID_LIST, LB_GETCURSEL, 0, 0);
        if (selected == LB_ERR) {
            return;
        }
        const auto package = packages.at(selected);
        const std::filesystem::path root = read(ID_ROOT);
        if (!root.is_absolute()) {
            write(ID_STATUS, L"请选择完整的安装目录。");
            return;
        }
        jbr::Settings settings;
        settings.setHome = IsDlgButtonChecked(window, ID_HOME) == BST_CHECKED;
        settings.addPath = IsDlgButtonChecked(window, ID_PATH) == BST_CHECKED;
        const auto mode = SendDlgItemMessageW(window, ID_KEYS, CB_GETCURSEL, 0, 0);
        if (mode == 1) {
            settings.javaKeys = jbr::JavaKeys::replace;
        } else if (mode == 2) {
            settings.javaKeys = jbr::JavaKeys::clear;
        }
        const bool system = settings.setHome || settings.addPath || mode > 0;
        if (!IsUserAnAdmin() && (system || root == jbr::defaultRoot())) {
            MessageBoxW(window, L"请以管理员身份重新运行，或选择可写目录并保留系统设置。",
                        L"需要管理员权限", MB_ICONWARNING);
            return;
        }
        std::wstring summary = winrt::to_hstring(package.file).c_str();
        summary += L"\n\n安装目录  " + root.native();
        summary += settings.setHome ? L"\nJAVA_HOME  指向新 SDK" : L"\nJAVA_HOME  保持原值";
        summary += settings.addPath ? L"\nPath  置顶 %JAVA_HOME%\\bin" : L"\nPath  保持原值";
        summary += L"\nJavaSoft  " + read(ID_KEYS);
        const auto flags = MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2;
        if (MessageBoxW(window, summary.c_str(), L"确认安装？", flags) != IDYES) {
            return;
        }
        const HWND owner = window;
        // Keep the published SDK path available if later system configuration fails.
        start(L"正在获取校验值并下载…", [owner, package, root, settings](Result& result) {
            // Send only numeric progress across the thread boundary.
            const auto report = [owner](std::uint64_t bytes, bool extracting) {
                const auto mib = bytes / (1024 * 1024);
                PostMessageW(owner, progressMessage, mib, extracting);
            };
            result.installed = jbr::install(package, root, report);
            jbr::configure(settings, result.installed, package.major);
        });
    }

    // Initialize default selections and load the first release page.
    void initialize(HWND handle) {
        window = handle;
        choice(ID_BRANCH, allBranches);
        choice(ID_BRANCH, L"jbr11");
        choice(ID_BRANCH, L"jbr17");
        choice(ID_BRANCH, L"jbr21");
        choice(ID_KEYS, L"保留现有注册项");
        choice(ID_KEYS, L"覆盖为新 SDK");
        choice(ID_KEYS, L"清除现有注册项");
        for (const auto id : {ID_BRANCH, ID_KEYS}) {
            SendDlgItemMessageW(window, id, CB_SETCURSEL, 0, 0);
        }
        write(ID_ROOT, jbr::defaultRoot().native());
        SendDlgItemMessageW(window, ID_LIST, LB_SETHORIZONTALEXTENT, 0, 0);
        winrt::check_bool(SetTimer(window, 1, 150, nullptr) != 0);
        refresh(1);
    }

    // Dispatch user actions only while the worker is idle.
    void command(int id, int event) {
        if (job.valid()) {
            if (id == IDCANCEL) {
                write(ID_STATUS, L"请等待当前操作完成后关闭。");
            }
            return;
        }
        if (id == IDCANCEL) {
            EndDialog(window, 0);
        } else if (id == ID_BRANCH && (event == CBN_EDITCHANGE || event == CBN_SELCHANGE)) {
            reset(1);
        } else if (id == ID_FETCH) {
            refresh(1);
        } else if (id == ID_PREV && page > 1) {
            refresh(page - 1);
        } else if (id == ID_NEXT && hasNext) {
            refresh(page + 1);
        } else if (id == ID_BROWSE) {
            browse();
        } else if (id == ID_INSTALL) {
            installSelected();
        }
    }
};

// Route Win32 notifications to the single modal installer and contain all exceptions.
INT_PTR CALLBACK dispatch(HWND window, UINT message, WPARAM parameter, LPARAM detail) {
    static Dialog dialog;
    try {
        switch (message) {
        case WM_INITDIALOG:
            dialog.initialize(window);
            return TRUE;
        case WM_TIMER:
            dialog.poll();
            return TRUE;
        case WM_CLOSE:
            dialog.command(IDCANCEL, 0);
            return TRUE;
        case WM_COMMAND:
            // WM_COMMAND packs the control identifier and notification in separate words.
            dialog.command(LOWORD(parameter), HIWORD(parameter));
            return TRUE;
        case progressMessage:
            if (detail != 0) {
                dialog.write(ID_STATUS, L"校验通过，正在解压并应用设置…");
            } else {
                dialog.write(ID_STATUS, L"已下载 " + std::to_wstring(parameter) + L" MiB");
            }
            return TRUE;
        }
    } catch (...) {
        const auto error = failure();
        MessageBoxW(window, error.c_str(), L"JBRInstaller", MB_ICONERROR);
        if (message == WM_INITDIALOG) {
            EndDialog(window, 1);
        }
        return TRUE;
    }
    return FALSE;
}
}

// Initialize the UI apartment and return the modal dialog exit status.
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment(winrt::apartment_type::single_threaded);
        INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS};
        winrt::check_bool(InitCommonControlsEx(&controls));
        const auto resource = MAKEINTRESOURCEW(ID_WINDOW);
        const auto status = DialogBoxW(instance, resource, nullptr, dispatch);
        winrt::check_bool(status != -1);
        return static_cast<int>(status);
    } catch (...) {
        const auto error = failure();
        MessageBoxW(nullptr, error.c_str(), L"JBRInstaller", MB_ICONERROR);
        return 1;
    }
}
