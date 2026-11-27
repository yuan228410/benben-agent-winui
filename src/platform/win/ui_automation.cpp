#include "platform/win/desktop_control.hpp"

#include <windows.h>
#include <oleauto.h>
#include <uiautomation.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

#include "core/com_ptr.hpp"
#include "core/utf8.hpp"

namespace platform {
namespace {

struct ComApartment {
    HRESULT result = E_FAIL;
    bool uninit = false;

    ComApartment() {
        result = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        uninit = SUCCEEDED(result);
    }

    ~ComApartment() {
        if (uninit) ::CoUninitialize();
    }

    bool usable() const {
        return SUCCEEDED(result) || result == RPC_E_CHANGED_MODE;
    }
};

std::string bstrText(BSTR value) {
    if (value == nullptr) return {};
    const std::string text = core::toUtf8(std::wstring(value, ::SysStringLen(value)));
    ::SysFreeString(value);
    return text;
}

std::string controlTypeName(CONTROLTYPEID id) {
    switch (id) {
        case UIA_ButtonControlTypeId: return "Button";
        case UIA_CalendarControlTypeId: return "Calendar";
        case UIA_CheckBoxControlTypeId: return "CheckBox";
        case UIA_ComboBoxControlTypeId: return "ComboBox";
        case UIA_EditControlTypeId: return "Edit";
        case UIA_HyperlinkControlTypeId: return "Hyperlink";
        case UIA_ImageControlTypeId: return "Image";
        case UIA_ListItemControlTypeId: return "ListItem";
        case UIA_ListControlTypeId: return "List";
        case UIA_MenuControlTypeId: return "Menu";
        case UIA_MenuBarControlTypeId: return "MenuBar";
        case UIA_MenuItemControlTypeId: return "MenuItem";
        case UIA_PaneControlTypeId: return "Pane";
        case UIA_ProgressBarControlTypeId: return "ProgressBar";
        case UIA_RadioButtonControlTypeId: return "RadioButton";
        case UIA_ScrollBarControlTypeId: return "ScrollBar";
        case UIA_SliderControlTypeId: return "Slider";
        case UIA_SpinnerControlTypeId: return "Spinner";
        case UIA_StatusBarControlTypeId: return "StatusBar";
        case UIA_TabControlTypeId: return "Tab";
        case UIA_TabItemControlTypeId: return "TabItem";
        case UIA_TextControlTypeId: return "Text";
        case UIA_ToolBarControlTypeId: return "ToolBar";
        case UIA_ToolTipControlTypeId: return "ToolTip";
        case UIA_TreeControlTypeId: return "Tree";
        case UIA_TreeItemControlTypeId: return "TreeItem";
        case UIA_WindowControlTypeId: return "Window";
        case UIA_DocumentControlTypeId: return "Document";
        default: return "ControlType(" + std::to_string(id) + ")";
    }
}

bool controlTypeId(const std::string& value, CONTROLTYPEID& id) {
    if (value.empty()) return false;
    std::string lower;
    lower.reserve(value.size());
    for (const unsigned char c : value) {
        lower.push_back(static_cast<char>(std::tolower(c)));
    }
    struct Entry {
        const char* name;
        CONTROLTYPEID id;
    };
    static const Entry entries[] = {
        {"button", UIA_ButtonControlTypeId},
        {"calendar", UIA_CalendarControlTypeId},
        {"checkbox", UIA_CheckBoxControlTypeId},
        {"combobox", UIA_ComboBoxControlTypeId},
        {"edit", UIA_EditControlTypeId},
        {"hyperlink", UIA_HyperlinkControlTypeId},
        {"image", UIA_ImageControlTypeId},
        {"listitem", UIA_ListItemControlTypeId},
        {"list", UIA_ListControlTypeId},
        {"menu", UIA_MenuControlTypeId},
        {"menubar", UIA_MenuBarControlTypeId},
        {"menuitem", UIA_MenuItemControlTypeId},
        {"pane", UIA_PaneControlTypeId},
        {"progressbar", UIA_ProgressBarControlTypeId},
        {"radiobutton", UIA_RadioButtonControlTypeId},
        {"scrollbar", UIA_ScrollBarControlTypeId},
        {"slider", UIA_SliderControlTypeId},
        {"spinner", UIA_SpinnerControlTypeId},
        {"statusbar", UIA_StatusBarControlTypeId},
        {"tab", UIA_TabControlTypeId},
        {"tabitem", UIA_TabItemControlTypeId},
        {"text", UIA_TextControlTypeId},
        {"toolbar", UIA_ToolBarControlTypeId},
        {"tooltip", UIA_ToolTipControlTypeId},
        {"tree", UIA_TreeControlTypeId},
        {"treeitem", UIA_TreeItemControlTypeId},
        {"window", UIA_WindowControlTypeId},
        {"document", UIA_DocumentControlTypeId},
    };
    for (const auto& entry : entries) {
        if (lower == entry.name) {
            id = entry.id;
            return true;
        }
    }
    if (lower.rfind("controltype(", 0) == 0 && lower.back() == ')') {
        const int number = std::atoi(lower.c_str() + 12);
        if (number > 0) {
            id = static_cast<CONTROLTYPEID>(number);
            return true;
        }
    }
    return false;
}

bool createAutomation(core::ComPtr<IUIAutomation>& automation, std::string& error) {
    const HRESULT result = ::CoCreateInstance(
        CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
        __uuidof(IUIAutomation), reinterpret_cast<void**>(automation.put()));
    if (FAILED(result) || !automation) {
        error = "cannot create UI Automation";
        return false;
    }
    return true;
}

bool elementFromWindow(IUIAutomation* automation, uint64_t windowId,
                       core::ComPtr<IUIAutomationElement>& element,
                       std::string& error) {
    if (automation == nullptr) {
        error = "UI Automation is unavailable";
        return false;
    }
    HWND hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(windowId));
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        error = "window not found";
        return false;
    }
    if (FAILED(automation->ElementFromHandle(hwnd, element.put())) || !element) {
        error = "cannot read UI Automation element";
        return false;
    }
    return true;
}

bool readElement(IUIAutomationElement* element, UiNode& node, std::string& error) {
    if (element == nullptr) {
        error = "UI element is null";
        return false;
    }
    BSTR name = nullptr;
    BSTR automationId = nullptr;
    CONTROLTYPEID type = 0;
    RECT bounds{};
    BOOL enabled = FALSE;
    BOOL offscreen = FALSE;
    element->get_CurrentName(&name);
    element->get_CurrentAutomationId(&automationId);
    element->get_CurrentControlType(&type);
    element->get_CurrentBoundingRectangle(&bounds);
    element->get_CurrentIsEnabled(&enabled);
    element->get_CurrentIsOffscreen(&offscreen);
    node.name = bstrText(name);
    node.automationId = bstrText(automationId);
    node.controlType = controlTypeName(type);
    node.bounds.x = bounds.left;
    node.bounds.y = bounds.top;
    node.bounds.width = std::max(0, static_cast<int>(bounds.right - bounds.left));
    node.bounds.height = std::max(0, static_cast<int>(bounds.bottom - bounds.top));
    node.enabled = enabled == TRUE;
    node.offscreen = offscreen == TRUE;
    return true;
}

bool readChildren(IUIAutomation* automation, IUIAutomationElement* element,
                  int depth, int maxDepth, int maxNodes, int& count,
                  std::vector<UiNode>& children, std::string& error) {
    if (automation == nullptr || element == nullptr) return true;
    core::ComPtr<IUIAutomationCondition> condition;
    if (FAILED(automation->CreateTrueCondition(condition.put())) || !condition) {
        error = "cannot create UI Automation condition";
        return false;
    }
    core::ComPtr<IUIAutomationElementArray> array;
    if (FAILED(element->FindAll(TreeScope_Children, condition.get(), array.put())) ||
        !array) {
        return true;
    }
    int length = 0;
    array->get_Length(&length);
    for (int i = 0; i < length && count < maxNodes; ++i) {
        core::ComPtr<IUIAutomationElement> child;
        if (FAILED(array->GetElement(i, child.put())) || !child) continue;
        UiNode node;
        if (!readElement(child.get(), node, error)) continue;
        ++count;
        if (depth < maxDepth) {
            readChildren(automation, child.get(), depth + 1, maxDepth, maxNodes,
                         count, node.children, error);
        }
        children.push_back(std::move(node));
    }
    return true;
}

bool propertyCondition(IUIAutomation* automation, PROPERTYID property,
                       const VARIANT& value,
                       core::ComPtr<IUIAutomationCondition>& condition,
                       std::string& error) {
    if (FAILED(automation->CreatePropertyCondition(property, value,
                                                   condition.put())) ||
        !condition) {
        error = "cannot create UI Automation property condition";
        return false;
    }
    return true;
}

bool findElement(IUIAutomation* automation, IUIAutomationElement* root,
                 const std::string& name, const std::string& automationId,
                 const std::string& controlType,
                 core::ComPtr<IUIAutomationElement>& found, std::string& error) {
    if (root == nullptr) {
        error = "UI Automation root is null";
        return false;
    }
    std::vector<core::ComPtr<IUIAutomationCondition>> conditions;
    if (!name.empty()) {
        VARIANT value;
        ::VariantInit(&value);
        value.vt = VT_BSTR;
        value.bstrVal = ::SysAllocString(core::toWide(name).c_str());
        core::ComPtr<IUIAutomationCondition> condition;
        const bool ok = propertyCondition(automation, UIA_NamePropertyId, value,
                                          condition, error);
        ::VariantClear(&value);
        if (!ok) return false;
        conditions.push_back(std::move(condition));
    }
    if (!automationId.empty()) {
        VARIANT value;
        ::VariantInit(&value);
        value.vt = VT_BSTR;
        value.bstrVal = ::SysAllocString(core::toWide(automationId).c_str());
        core::ComPtr<IUIAutomationCondition> condition;
        const bool ok = propertyCondition(automation, UIA_AutomationIdPropertyId,
                                          value, condition, error);
        ::VariantClear(&value);
        if (!ok) return false;
        conditions.push_back(std::move(condition));
    }
    CONTROLTYPEID type = 0;
    if (!controlType.empty()) {
        if (!controlTypeId(controlType, type)) {
            error = "unknown control_type: " + controlType;
            return false;
        }
        VARIANT value;
        ::VariantInit(&value);
        value.vt = VT_I4;
        value.lVal = static_cast<LONG>(type);
        core::ComPtr<IUIAutomationCondition> condition;
        const bool ok = propertyCondition(automation, UIA_ControlTypePropertyId,
                                          value, condition, error);
        ::VariantClear(&value);
        if (!ok) return false;
        conditions.push_back(std::move(condition));
    }
    if (conditions.empty()) {
        error = "name, automation_id or control_type is required";
        return false;
    }
    core::ComPtr<IUIAutomationCondition> condition = std::move(conditions.front());
    for (size_t i = 1; i < conditions.size(); ++i) {
        core::ComPtr<IUIAutomationCondition> combined;
        if (FAILED(automation->CreateAndCondition(condition.get(),
                                                  conditions[i].get(),
                                                  combined.put())) ||
            !combined) {
            error = "cannot combine UI Automation conditions";
            return false;
        }
        condition = std::move(combined);
    }
    if (FAILED(root->FindFirst(TreeScope_Descendants, condition.get(),
                               found.put())) ||
        !found) {
        error = "UI element not found";
        return false;
    }
    return true;
}

template <typename T>
bool getPattern(IUIAutomationElement* element, PATTERNID id,
                core::ComPtr<T>& pattern, std::string& error) {
    core::ComPtr<IUnknown> unknown;
    if (element == nullptr ||
        FAILED(element->GetCurrentPattern(id, unknown.put())) || !unknown) {
        error = "UI element does not support this action";
        return false;
    }
    if (FAILED(unknown->QueryInterface(__uuidof(T),
                                       reinterpret_cast<void**>(pattern.put()))) ||
        !pattern) {
        error = "UI element pattern is unavailable";
        return false;
    }
    return true;
}

}  // namespace

bool uiElementTree(uint64_t windowId, int maxDepth, int maxNodes,
                   std::vector<UiNode>& roots, std::string& error) {
    roots.clear();
    error.clear();
    ComApartment com;
    if (!com.usable()) {
        error = "COM initialization failed";
        return false;
    }
    core::ComPtr<IUIAutomation> automation;
    if (!createAutomation(automation, error)) return false;
    core::ComPtr<IUIAutomationElement> root;
    if (!elementFromWindow(automation.get(), windowId, root, error)) return false;
    int count = 0;
    maxDepth = std::clamp(maxDepth, 1, 20);
    maxNodes = std::clamp(maxNodes, 1, 2000);
    readChildren(automation.get(), root.get(), 0, maxDepth, maxNodes, count, roots,
                 error);
    return error.empty();
}

bool uiElementAction(uint64_t windowId, const std::string& name,
                     const std::string& automationId,
                     const std::string& controlType, const std::string& action,
                     const std::string& value, std::string& result,
                     std::string& error) {
    result.clear();
    error.clear();
    ComApartment com;
    if (!com.usable()) {
        error = "COM initialization failed";
        return false;
    }
    core::ComPtr<IUIAutomation> automation;
    if (!createAutomation(automation, error)) return false;
    core::ComPtr<IUIAutomationElement> root;
    if (!elementFromWindow(automation.get(), windowId, root, error)) return false;
    core::ComPtr<IUIAutomationElement> element;
    if (!findElement(automation.get(), root.get(), name, automationId, controlType,
                     element, error)) {
        return false;
    }
    if (action == "invoke") {
        core::ComPtr<IUIAutomationInvokePattern> pattern;
        if (!getPattern(element.get(), UIA_InvokePatternId, pattern, error)) {
            return false;
        }
        const HRESULT hr = pattern->Invoke();
        if (FAILED(hr)) {
            error = "UI invoke failed";
            return false;
        }
        result = "invoked";
        return true;
    }
    if (action == "set_value") {
        core::ComPtr<IUIAutomationValuePattern> pattern;
        if (!getPattern(element.get(), UIA_ValuePatternId, pattern, error)) {
            return false;
        }
        const std::wstring wide = core::toWide(value);
        BSTR text = ::SysAllocString(wide.c_str());
        const HRESULT hr = pattern->SetValue(text);
        ::SysFreeString(text);
        if (FAILED(hr)) {
            error = "UI set_value failed";
            return false;
        }
        result = "value updated";
        return true;
    }
    if (action == "get_value") {
        core::ComPtr<IUIAutomationValuePattern> pattern;
        if (!getPattern(element.get(), UIA_ValuePatternId, pattern, error)) {
            return false;
        }
        BSTR text = nullptr;
        if (FAILED(pattern->get_CurrentValue(&text))) {
            error = "UI get_value failed";
            return false;
        }
        result = bstrText(text);
        return true;
    }
    if (action == "toggle") {
        core::ComPtr<IUIAutomationTogglePattern> pattern;
        if (!getPattern(element.get(), UIA_TogglePatternId, pattern, error)) {
            return false;
        }
        const HRESULT hr = pattern->Toggle();
        if (FAILED(hr)) {
            error = "UI toggle failed";
            return false;
        }
        result = "toggled";
        return true;
    }
    if (action == "select") {
        core::ComPtr<IUIAutomationSelectionItemPattern> pattern;
        if (!getPattern(element.get(), UIA_SelectionItemPatternId, pattern, error)) {
            return false;
        }
        const HRESULT hr = pattern->Select();
        if (FAILED(hr)) {
            error = "UI select failed";
            return false;
        }
        result = "selected";
        return true;
    }
    if (action == "expand" || action == "collapse") {
        core::ComPtr<IUIAutomationExpandCollapsePattern> pattern;
        if (!getPattern(element.get(), UIA_ExpandCollapsePatternId, pattern, error)) {
            return false;
        }
        const HRESULT hr = action == "expand" ? pattern->Expand()
                                              : pattern->Collapse();
        if (FAILED(hr)) {
            error = "UI expand/collapse failed";
            return false;
        }
        result = action == "expand" ? "expanded" : "collapsed";
        return true;
    }
    if (action == "focus") {
        if (FAILED(element->SetFocus())) {
            error = "UI focus failed";
            return false;
        }
        result = "focused";
        return true;
    }
    error = "unknown UI action";
    return false;
}

}  // namespace platform
