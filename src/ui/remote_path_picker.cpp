#include "ui/remote_path_picker.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

#include "agent/ssh.hpp"
#include "core/strings.hpp"
#include "core/utf8.hpp"

namespace ui {
namespace {

constexpr int kPathId = 200;
constexpr int kListId = 201;
constexpr int kGoId = 202;
constexpr int kUpId = 203;
constexpr int kRefreshId = 204;
constexpr int kSelectId = 205;
constexpr int kHiddenId = 206;

struct PickerContext {
    agent::SshManager* ssh = nullptr;
    std::string hostId;
    std::wstring hostLabel;
    std::wstring path;
    std::wstring selected;
    bool showHidden = false;
    bool accepted = false;
    HWND dialog = nullptr;
    HWND pathEdit = nullptr;
    HWND list = nullptr;
    HWND status = nullptr;
    HWND hiddenCheck = nullptr;
    std::vector<agent::SftpEntry> entries;
};

void setFont(HWND control) {
    ::SendMessageW(control, WM_SETFONT,
                   reinterpret_cast<WPARAM>(::GetStockObject(DEFAULT_GUI_FONT)), TRUE);
}

std::wstring windowText(HWND control) {
    if (control == nullptr) return {};
    const int length = ::GetWindowTextLengthW(control);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(control, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    return text;
}

void setStatus(PickerContext& context, const std::wstring& text, bool error) {
    if (context.status != nullptr) {
        ::SetWindowTextW(context.status, text.c_str());
        ::InvalidateRect(context.status, nullptr, TRUE);
    }
    (void)error;
}

std::wstring normalizedPath(std::wstring path) {
    const size_t first = path.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return L"/";
    const size_t last = path.find_last_not_of(L" \t\r\n");
    path = path.substr(first, last - first + 1);
    while (path.size() > 1 && path.back() == L'/') path.pop_back();
    return path.empty() ? L"/" : path;
}

std::wstring parentPath(const std::wstring& path) {
    std::wstring current = normalizedPath(path);
    if (current == L"/") return current;
    const size_t slash = current.find_last_of(L'/');
    if (slash == std::wstring::npos || slash == 0) return L"/";
    return current.substr(0, slash);
}

std::wstring joinPath(const std::wstring& base, const std::wstring& name) {
    if (base.empty() || base == L"/") return L"/" + name;
    return base + L"/" + name;
}

void populateList(PickerContext& context) {
    if (context.list == nullptr) return;
    ::SendMessageW(context.list, LB_RESETCONTENT, 0, 0);
    int shown = 0;
    for (const auto& entry : context.entries) {
        const bool hidden = !entry.name.empty() && entry.name.front() == '.';
        if (hidden && !context.showHidden) continue;
        ::SendMessageW(context.list, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(core::toWide(entry.name).c_str()));
        ++shown;
    }
    setStatus(context,
              shown == 0 ? L"当前目录没有可显示的子目录"
                         : L"共 " + std::to_wstring(shown) + L" 个子目录",
              false);
}

bool loadDirectory(PickerContext& context, const std::wstring& requested) {
    if (context.ssh == nullptr || context.dialog == nullptr) return false;
    std::wstring path = normalizedPath(requested);
    if (path.empty() || path.front() != L'/') {
        setStatus(context, L"请输入绝对路径", true);
        return false;
    }
    HCURSOR previous = ::SetCursor(::LoadCursorW(nullptr, IDC_WAIT));
    std::vector<agent::SftpEntry> entries;
    std::string error;
    const bool ok = context.ssh->sftpListEntries(
        context.hostId, core::toUtf8(path), entries, error,
        agent::SshAccessOrigin::Manual);
    ::SetCursor(previous);
    if (!ok) {
        setStatus(context, L"读取失败：" + core::toWide(error), true);
        return false;
    }
    std::vector<agent::SftpEntry> directories;
    for (auto& entry : entries) {
        if (entry.directory) directories.push_back(std::move(entry));
    }
    std::sort(directories.begin(), directories.end(),
              [](const agent::SftpEntry& left, const agent::SftpEntry& right) {
                  return core::lowerAscii(left.name) < core::lowerAscii(right.name);
              });
    context.path = path;
    context.entries = std::move(directories);
    if (context.pathEdit != nullptr) {
        ::SetWindowTextW(context.pathEdit, path.c_str());
    }
    populateList(context);
    return true;
}

void chooseCurrent(PickerContext& context) {
    std::wstring path = normalizedPath(windowText(context.pathEdit));
    if (path.empty() || path.front() != L'/') {
        setStatus(context, L"请输入绝对路径", true);
        return;
    }
    HCURSOR previous = ::SetCursor(::LoadCursorW(nullptr, IDC_WAIT));
    std::string resolved;
    std::string error;
    const bool realpath = context.ssh->sftpRealpath(
        context.hostId, core::toUtf8(path), resolved, error,
        agent::SshAccessOrigin::Manual);
    if (!realpath) {
        ::SetCursor(previous);
        setStatus(context, L"无法解析路径：" + core::toWide(error), true);
        return;
    }
    std::string stat;
    std::string statError;
    const bool statOk = context.ssh->sftpStat(
        context.hostId, resolved, stat, statError, agent::SshAccessOrigin::Manual);
    ::SetCursor(previous);
    if (!statOk || stat.find("type: directory") == std::string::npos) {
        setStatus(context, L"目标不是目录", true);
        return;
    }
    context.selected = core::toWide(resolved);
    context.accepted = true;
    ::EndDialog(context.dialog, IDOK);
}

INT_PTR CALLBACK pickerProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* context = reinterpret_cast<PickerContext*>(
        ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
        case WM_INITDIALOG: {
            context = reinterpret_cast<PickerContext*>(lParam);
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                                reinterpret_cast<LONG_PTR>(context));
            if (context == nullptr) return FALSE;
            context->dialog = hwnd;
            ::SetWindowTextW(hwnd, L"选择远程目录");
            RECT client{};
            ::GetClientRect(hwnd, &client);
            const int width = client.right;
            const int height = client.bottom;
            const int pad = 12;
            const int row = 26;
            HWND host = ::CreateWindowExW(
                0, L"STATIC", context->hostLabel.c_str(),
                WS_CHILD | WS_VISIBLE | SS_LEFT, pad, 10, width - pad * 2, 20,
                hwnd, nullptr, ::GetModuleHandleW(nullptr), nullptr);
            context->pathEdit = ::CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", context->path.c_str(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, pad, 34,
                width - pad * 2 - 64, row, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kPathId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND go = ::CreateWindowExW(
                0, L"BUTTON", L"转到", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                width - pad - 56, 34, 56, row, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kGoId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND up = ::CreateWindowExW(
                0, L"BUTTON", L"上一级", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                pad, 66, 64, row, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kUpId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND refresh = ::CreateWindowExW(
                0, L"BUTTON", L"刷新", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                pad + 72, 66, 56, row, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kRefreshId)),
                ::GetModuleHandleW(nullptr), nullptr);
            context->status = ::CreateWindowExW(
                0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT,
                pad + 136, 71, width - pad * 2 - 136, 20, hwnd, nullptr,
                ::GetModuleHandleW(nullptr), nullptr);
            context->hiddenCheck = ::CreateWindowExW(
                0, L"BUTTON", L"显示隐藏文件",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX, pad, 96,
                160, 20, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kHiddenId)),
                ::GetModuleHandleW(nullptr), nullptr);
            if (context->showHidden) {
                ::SendMessageW(context->hiddenCheck, BM_SETCHECK, BST_CHECKED, 0);
            }
            const int listTop = 122;
            const int listHeight = std::max(80, height - listTop - 54);
            context->list = ::CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
                    LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                pad, listTop, width - pad * 2, listHeight, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kListId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND select = ::CreateWindowExW(
                0, L"BUTTON", L"选择此目录",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                width - pad - 220, height - 40, 100, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSelectId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND cancel = ::CreateWindowExW(
                0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                width - pad - 108, height - 40, 96, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)),
                ::GetModuleHandleW(nullptr), nullptr);
            setFont(host);
            setFont(context->pathEdit);
            setFont(go);
            setFont(up);
            setFont(refresh);
            setFont(context->status);
            setFont(context->hiddenCheck);
            setFont(context->list);
            setFont(select);
            setFont(cancel);
            loadDirectory(*context, context->path);
            ::SendMessageW(context->pathEdit, EM_SETSEL, 0, -1);
            ::SetFocus(context->pathEdit);
            return TRUE;
        }
        case WM_COMMAND: {
            if (context == nullptr) break;
            const int id = LOWORD(wParam);
            const int notify = HIWORD(wParam);
            if (id == kGoId) {
                loadDirectory(*context, windowText(context->pathEdit));
                return TRUE;
            }
            if (id == kUpId) {
                loadDirectory(*context, parentPath(windowText(context->pathEdit)));
                return TRUE;
            }
            if (id == kRefreshId) {
                loadDirectory(*context, windowText(context->pathEdit));
                return TRUE;
            }
            if (id == kHiddenId && notify == BN_CLICKED) {
                context->showHidden =
                    ::SendMessageW(context->hiddenCheck, BM_GETCHECK, 0, 0) ==
                    BST_CHECKED;
                populateList(*context);
                return TRUE;
            }
            if (id == kSelectId) {
                chooseCurrent(*context);
                return TRUE;
            }
            if (id == IDCANCEL) {
                ::EndDialog(hwnd, IDCANCEL);
                return TRUE;
            }
            if (id == kListId && notify == LBN_DBLCLK) {
                const int index = static_cast<int>(
                    ::SendMessageW(context->list, LB_GETCURSEL, 0, 0));
                if (index >= 0) {
                    const int length = static_cast<int>(
                        ::SendMessageW(context->list, LB_GETTEXTLEN,
                                       static_cast<WPARAM>(index), 0));
                    std::wstring name(static_cast<size_t>(length) + 1, L'\0');
                    ::SendMessageW(context->list, LB_GETTEXT,
                                   static_cast<WPARAM>(index),
                                   reinterpret_cast<LPARAM>(name.data()));
                    name.resize(static_cast<size_t>(length));
                    loadDirectory(*context,
                                  joinPath(windowText(context->pathEdit), name));
                }
                return TRUE;
            }
            break;
        }
        case WM_CLOSE:
            ::EndDialog(hwnd, IDCANCEL);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

}

bool pickRemoteDirectory(HWND owner, agent::SshManager& ssh,
                         const std::string& hostId,
                         const std::wstring& hostLabel,
                         const std::wstring& initialPath,
                         bool& showHidden, std::wstring& selectedPath) {
    PickerContext context;
    context.ssh = &ssh;
    context.hostId = hostId;
    context.hostLabel = hostLabel;
    context.showHidden = showHidden;
    context.path = normalizedPath(initialPath);
    if (context.path.empty() || context.path.front() != L'/') context.path = L"/";
    const size_t size = sizeof(DLGTEMPLATE) + 3 * sizeof(WORD);
    std::vector<BYTE> buffer(size, 0);
    auto* dialog = reinterpret_cast<DLGTEMPLATE*>(buffer.data());
    dialog->style = DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU;
    dialog->dwExtendedStyle = 0;
    dialog->cdit = 0;
    dialog->x = 0;
    dialog->y = 0;
    dialog->cx = 360;
    dialog->cy = 260;
    const INT_PTR result = ::DialogBoxIndirectParamW(
        ::GetModuleHandleW(nullptr), dialog, owner, pickerProc,
        reinterpret_cast<LPARAM>(&context));
    showHidden = context.showHidden;
    if (result != IDOK || !context.accepted) return false;
    selectedPath = std::move(context.selected);
    return true;
}

}
