#include "platform/win/check_list.hpp"

#include <algorithm>
#include <vector>

namespace platform {
namespace {

constexpr wchar_t kClassName[] = L"BenbenAgent.CheckList";
constexpr int kListId = 200;
constexpr int kOkId = IDOK;
constexpr int kCancelId = IDCANCEL;
constexpr int kRowHeight = 28;

struct CheckListState {
    std::wstring title;
    std::vector<std::wstring> items;
    std::vector<bool> checked;
    std::vector<int> parent;
    HWND window = nullptr;
    HWND list = nullptr;
    bool accepted = false;
};

CheckListState* stateOf(HWND hwnd) {
    return reinterpret_cast<CheckListState*>(
        ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

int groupState(const CheckListState& state, int index) {
    int total = 0;
    int selected = 0;
    for (size_t i = 0; i < state.parent.size(); ++i) {
        if (state.parent[i] != index) continue;
        ++total;
        if (state.checked[i]) ++selected;
    }
    if (total == 0 || selected == 0) return 0;
    return selected == total ? 1 : 2;
}

bool isGroup(const CheckListState& state, int index) {
    if (index < 0 || index >= static_cast<int>(state.parent.size())) return false;
    if (state.parent[static_cast<size_t>(index)] >= 0) return false;
    return std::any_of(state.parent.begin(), state.parent.end(),
                       [index](int parent) { return parent == index; });
}

void layout(CheckListState& state) {
    RECT client{};
    ::GetClientRect(state.window, &client);
    const int pad = 16;
    const int buttonHeight = 34;
    const int buttonWidth = 88;
    const int buttonTop = client.bottom - pad - buttonHeight;
    ::SetWindowPos(state.list, nullptr, pad, pad, client.right - pad * 2,
                   std::max(40, buttonTop - pad * 2),
                   SWP_NOZORDER | SWP_NOACTIVATE);
    ::SetWindowPos(::GetDlgItem(state.window, kCancelId), nullptr,
                   client.right - pad - buttonWidth, buttonTop, buttonWidth,
                   buttonHeight, SWP_NOZORDER | SWP_NOACTIVATE);
    ::SetWindowPos(::GetDlgItem(state.window, kOkId), nullptr,
                   client.right - pad - buttonWidth * 2 - 8, buttonTop, buttonWidth,
                   buttonHeight, SWP_NOZORDER | SWP_NOACTIVATE);
}

void drawItem(CheckListState& state, DRAWITEMSTRUCT& item) {
    if (item.itemID == static_cast<UINT>(-1)) return;
    const size_t index = item.itemID;
    if (index >= state.items.size()) return;
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    const COLORREF background =
        selected ? ::GetSysColor(COLOR_HIGHLIGHT) : ::GetSysColor(COLOR_WINDOW);
    const COLORREF foreground =
        selected ? ::GetSysColor(COLOR_HIGHLIGHTTEXT) : ::GetSysColor(COLOR_WINDOWTEXT);
    HBRUSH brush = ::CreateSolidBrush(background);
    ::FillRect(item.hDC, &item.rcItem, brush);
    ::DeleteObject(brush);
    ::SetBkMode(item.hDC, TRANSPARENT);
    ::SetTextColor(item.hDC, foreground);
    HFONT font = reinterpret_cast<HFONT>(::GetStockObject(DEFAULT_GUI_FONT));
    HGDIOBJ previous = ::SelectObject(item.hDC, font);
    const bool group = isGroup(state, static_cast<int>(index));
    const int indent =
        index < state.parent.size() && state.parent[index] >= 0 ? 24 : 0;
    const int box = 14;
    const int left = item.rcItem.left + 10 + indent;
    const int top = (item.rcItem.top + item.rcItem.bottom) / 2 - box / 2;
    RECT boxRect{left, top, left + box, top + box};
    ::Rectangle(item.hDC, boxRect.left, boxRect.top, boxRect.right, boxRect.bottom);
    const int stateValue =
        group ? groupState(state, static_cast<int>(index))
              : (state.checked[index] ? 1 : 0);
    if (stateValue == 1) {
        ::MoveToEx(item.hDC, boxRect.left + 3, boxRect.top + 7, nullptr);
        ::LineTo(item.hDC, boxRect.left + 6, boxRect.top + 10);
        ::LineTo(item.hDC, boxRect.left + 12, boxRect.top + 3);
    } else if (stateValue == 2) {
        ::MoveToEx(item.hDC, boxRect.left + 3, boxRect.top + 7, nullptr);
        ::LineTo(item.hDC, boxRect.right - 3, boxRect.top + 7);
    }
    RECT textRect = item.rcItem;
    textRect.left = boxRect.right + 10;
    textRect.right -= 8;
    ::DrawTextW(item.hDC, state.items[index].c_str(), -1, &textRect,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                    DT_END_ELLIPSIS);
    if (previous != nullptr) ::SelectObject(item.hDC, previous);
}

void toggle(CheckListState& state, int index) {
    if (index < 0 || index >= static_cast<int>(state.checked.size())) return;
    if (isGroup(state, index)) {
        const bool checkAll = groupState(state, index) != 1;
        for (size_t i = 0; i < state.parent.size(); ++i) {
            if (state.parent[i] == index) state.checked[i] = checkAll;
        }
    } else {
        state.checked[static_cast<size_t>(index)] =
            !state.checked[static_cast<size_t>(index)];
    }
    ::InvalidateRect(state.list, nullptr, FALSE);
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    CheckListState* state = stateOf(hwnd);
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = static_cast<CheckListState*>(create->lpCreateParams);
        state->window = hwnd;
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                            reinterpret_cast<LONG_PTR>(state));
    }
    switch (message) {
        case WM_CREATE: {
            if (state == nullptr) return -1;
            state->list = ::CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_NOTIFY |
                    LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT | WS_VSCROLL,
                0, 0, 100, 100, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kListId)),
                ::GetModuleHandleW(nullptr), nullptr);
            if (state->list == nullptr) return -1;
            ::SendMessageW(state->list, LB_SETITEMHEIGHT, 0, kRowHeight);
            for (const auto& item : state->items) {
                ::SendMessageW(state->list, LB_ADDSTRING, 0,
                               reinterpret_cast<LPARAM>(item.c_str()));
            }
            ::CreateWindowExW(0, L"BUTTON", L"确定",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                              0, 0, 80, 30, hwnd,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(kOkId)),
                              ::GetModuleHandleW(nullptr), nullptr);
            ::CreateWindowExW(0, L"BUTTON", L"取消",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 80, 30, hwnd,
                              reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCancelId)),
                              ::GetModuleHandleW(nullptr), nullptr);
            layout(*state);
            return 0;
        }
        case WM_SIZE:
            if (state != nullptr) layout(*state);
            return 0;
        case WM_DRAWITEM: {
            if (state == nullptr) break;
            auto* item = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (item->CtlID == kListId) {
                drawItem(*state, *item);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND:
            if (state == nullptr) break;
            if (LOWORD(wParam) == kOkId) {
                state->accepted = true;
                ::DestroyWindow(hwnd);
                return 0;
            }
            if (LOWORD(wParam) == kCancelId) {
                ::DestroyWindow(hwnd);
                return 0;
            }
            if (LOWORD(wParam) == kListId && HIWORD(wParam) == LBN_SELCHANGE) {
                const int index = static_cast<int>(
                    ::SendMessageW(state->list, LB_GETCURSEL, 0, 0));
                toggle(*state, index);
                return 0;
            }
            break;
        case WM_CLOSE:
            ::DestroyWindow(hwnd);
            return 0;
        default:
            break;
    }
    return ::DefWindowProcW(hwnd, message, wParam, lParam);
}

bool runCheckList(HWND owner, const std::wstring& title,
                  const std::vector<std::wstring>& items,
                  const std::vector<int>& parent, std::vector<bool>& checked) {
    CheckListState state;
    state.title = title;
    state.items = items;
    state.parent = parent;
    state.checked = checked;
    state.checked.resize(items.size(), false);
    state.parent.resize(items.size(), -1);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &wndProc;
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kClassName;
    if (::RegisterClassExW(&wc) == 0 &&
        ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    RECT ownerRect{};
    ::GetWindowRect(owner, &ownerRect);
    const int width = 520;
    const int height = std::min(
        640, std::max(260, static_cast<int>(items.size()) * kRowHeight + 110));
    const int x = ownerRect.left + ((ownerRect.right - ownerRect.left) - width) / 2;
    const int y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - height) / 2;
    HWND window = ::CreateWindowExW(
        WS_EX_DLGMODALFRAME, kClassName, title.c_str(),
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN, x, y, width, height,
        owner, nullptr, ::GetModuleHandleW(nullptr), &state);
    if (window == nullptr) return false;

    ::EnableWindow(owner, FALSE);
    ::ShowWindow(window, SW_SHOW);
    ::SetForegroundWindow(window);
    ::BringWindowToTop(window);
    ::UpdateWindow(window);
    MSG message{};
    while (::IsWindow(window) && ::GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (!::IsDialogMessageW(window, &message)) {
            ::TranslateMessage(&message);
            ::DispatchMessageW(&message);
        }
    }
    ::EnableWindow(owner, TRUE);
    ::SetForegroundWindow(owner);
    if (state.accepted) checked = state.checked;
    return state.accepted;
}

}  // namespace

bool pickCheckList(HWND owner, const std::wstring& title,
                   const std::vector<std::wstring>& items,
                   std::vector<bool>& checked) {
    return runCheckList(owner, title, items, {}, checked);
}

bool pickGroupedCheckList(HWND owner, const std::wstring& title,
                          const std::vector<GroupedCheckItem>& items,
                          std::vector<bool>& checked) {
    std::vector<std::wstring> labels;
    std::vector<int> parents;
    labels.reserve(items.size());
    parents.reserve(items.size());
    for (const auto& item : items) {
        labels.push_back(item.label);
        parents.push_back(item.parent);
    }
    return runCheckList(owner, title, labels, parents, checked);
}

}  // namespace platform
