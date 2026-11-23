#include "platform/win/text_prompt.hpp"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace platform {
namespace {

constexpr int kLabelId = 100;
constexpr int kEditId = 101;
constexpr int kOkId = IDOK;
constexpr int kCancelId = IDCANCEL;

struct PromptContext {
    std::wstring title;
    std::wstring label;
    std::wstring initial;
    std::wstring value;
    bool secret = false;
    bool accepted = false;
};

void setFont(HWND control) {
    ::SendMessageW(control, WM_SETFONT,
                   reinterpret_cast<WPARAM>(::GetStockObject(DEFAULT_GUI_FONT)), TRUE);
}

std::wstring editText(HWND edit) {
    const int length = ::GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edit, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    return text;
}

INT_PTR CALLBACK promptProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* context = reinterpret_cast<PromptContext*>(
        ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
        case WM_INITDIALOG: {
            context = reinterpret_cast<PromptContext*>(lParam);
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                                reinterpret_cast<LONG_PTR>(context));
            if (context == nullptr) return FALSE;
            ::SetWindowTextW(hwnd, context->title.c_str());
            RECT client{};
            ::GetClientRect(hwnd, &client);
            const int width = client.right;
            const int height = client.bottom;
            HWND label = ::CreateWindowExW(
                0, L"STATIC", context->label.c_str(),
                WS_CHILD | WS_VISIBLE | SS_LEFT, 12, 10, width - 24, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kLabelId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND edit = ::CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", context->initial.c_str(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
                    (context->secret ? ES_PASSWORD : 0),
                12, 38, width - 24, 26, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND ok = ::CreateWindowExW(
                0, L"BUTTON", L"确定",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, width - 176,
                height - 42, 76, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kOkId)),
                ::GetModuleHandleW(nullptr), nullptr);
            HWND cancel = ::CreateWindowExW(
                0, L"BUTTON", L"取消",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, width - 92,
                height - 42, 76, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCancelId)),
                ::GetModuleHandleW(nullptr), nullptr);
            setFont(label);
            setFont(edit);
            setFont(ok);
            setFont(cancel);
            ::SendMessageW(edit, EM_SETSEL, 0, -1);
            ::SetFocus(edit);
            return FALSE;
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == kOkId) {
                HWND edit = ::GetDlgItem(hwnd, kEditId);
                const std::wstring value = edit != nullptr ? editText(edit) : L"";
                if (value.empty()) {
                    ::MessageBoxW(hwnd, L"名称不能为空。", L"提示",
                                  MB_OK | MB_ICONINFORMATION);
                    if (edit != nullptr) ::SetFocus(edit);
                    return TRUE;
                }
                if (context != nullptr) {
                    context->value = value;
                    context->accepted = true;
                }
                ::EndDialog(hwnd, IDOK);
                return TRUE;
            }
            if (LOWORD(wParam) == kCancelId) {
                ::EndDialog(hwnd, IDCANCEL);
                return TRUE;
            }
            break;
        case WM_CLOSE:
            ::EndDialog(hwnd, IDCANCEL);
            return TRUE;
        default:
            break;
    }
    return FALSE;
}

}  // namespace

bool promptText(HWND owner, const std::wstring& title, const std::wstring& label,
                const std::wstring& initial, std::wstring& out, bool secret) {
    const size_t size = sizeof(DLGTEMPLATE) + 3 * sizeof(WORD);
    std::vector<BYTE> buffer(size, 0);
    auto* dialog = reinterpret_cast<DLGTEMPLATE*>(buffer.data());
    dialog->style = DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU;
    dialog->dwExtendedStyle = 0;
    dialog->cdit = 0;
    dialog->x = 0;
    dialog->y = 0;
    dialog->cx = 260;
    dialog->cy = 100;

    PromptContext context;
    context.title = title;
    context.label = label;
    context.initial = initial;
    context.secret = secret;
    const INT_PTR result = ::DialogBoxIndirectParamW(
        ::GetModuleHandleW(nullptr), dialog, owner, promptProc,
        reinterpret_cast<LPARAM>(&context));
    if (result != IDOK || !context.accepted) return false;
    out = context.value;
    return true;
}

}  // namespace platform
