#include "platform/win/file_dialog.hpp"

#include <shlobj.h>
#include <shobjidl.h>

#include "core/com_ptr.hpp"

namespace platform {

bool pickFolder(HWND owner, const std::wstring& initial, std::wstring& out) {
    core::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IFileOpenDialog),
                                  reinterpret_cast<void**>(dialog.put())))) {
        return false;
    }
    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options))) return false;
    if (FAILED(dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
                                  FOS_PATHMUSTEXIST))) {
        return false;
    }
    if (!initial.empty()) {
        core::ComPtr<IShellItem> folder;
        if (SUCCEEDED(::SHCreateItemFromParsingName(initial.c_str(), nullptr,
                                                    __uuidof(IShellItem),
                                                    reinterpret_cast<void**>(folder.put())))) {
            dialog->SetFolder(folder.get());
        }
    }
    if (FAILED(dialog->Show(owner))) return false;
    core::ComPtr<IShellItem> result;
    if (FAILED(dialog->GetResult(result.put()))) return false;
    PWSTR path = nullptr;
    if (FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)) || path == nullptr) {
        return false;
    }
    out.assign(path);
    ::CoTaskMemFree(path);
    return true;
}

bool pickFile(HWND owner, std::wstring& out, const wchar_t* filter) {
    core::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IFileOpenDialog),
                                  reinterpret_cast<void**>(dialog.put())))) {
        return false;
    }
    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options))) return false;
    dialog->SetOptions(options | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM);
    if (filter != nullptr) {
        COMDLG_FILTERSPEC types[] = {{L"Files", filter}};
        dialog->SetFileTypes(1, types);
    }
    if (FAILED(dialog->Show(owner))) return false;
    core::ComPtr<IShellItem> result;
    if (FAILED(dialog->GetResult(result.put()))) return false;
    PWSTR path = nullptr;
    if (FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)) || path == nullptr) {
        return false;
    }
    out.assign(path);
    ::CoTaskMemFree(path);
    return true;
}

bool pickFiles(HWND owner, std::vector<std::wstring>& out, const wchar_t* filter) {
    out.clear();
    core::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IFileOpenDialog),
                                  reinterpret_cast<void**>(dialog.put())))) {
        return false;
    }
    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options))) return false;
    dialog->SetOptions(options | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST |
                       FOS_FORCEFILESYSTEM);
    if (filter != nullptr) {
        COMDLG_FILTERSPEC types[] = {{L"Files", filter}};
        dialog->SetFileTypes(1, types);
    }
    if (FAILED(dialog->Show(owner))) return false;
    core::ComPtr<IShellItemArray> results;
    if (FAILED(dialog->GetResults(results.put()))) return false;
    DWORD count = 0;
    results->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        core::ComPtr<IShellItem> item;
        if (FAILED(results->GetItemAt(i, item.put()))) continue;
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) &&
            path != nullptr) {
            out.emplace_back(path);
            ::CoTaskMemFree(path);
        }
    }
    return !out.empty();
}

bool pickSaveFile(HWND owner, const std::wstring& suggestedName, std::wstring& out) {
    core::ComPtr<IFileSaveDialog> dialog;
    if (FAILED(::CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IFileSaveDialog),
                                  reinterpret_cast<void**>(dialog.put())))) {
        return false;
    }
    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options))) return false;
    dialog->SetOptions(options | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM);
    if (!suggestedName.empty()) dialog->SetFileName(suggestedName.c_str());
    if (FAILED(dialog->Show(owner))) return false;
    core::ComPtr<IShellItem> result;
    if (FAILED(dialog->GetResult(result.put()))) return false;
    PWSTR path = nullptr;
    if (FAILED(result->GetDisplayName(SIGDN_FILESYSPATH, &path)) || path == nullptr) {
        return false;
    }
    out.assign(path);
    ::CoTaskMemFree(path);
    return true;
}

bool pickImages(HWND owner, std::vector<std::wstring>& out) {
    out.clear();
    core::ComPtr<IFileOpenDialog> dialog;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                  __uuidof(IFileOpenDialog),
                                  reinterpret_cast<void**>(dialog.put())))) {
        return false;
    }
    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options))) return false;
    dialog->SetOptions(options | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST |
                       FOS_FORCEFILESYSTEM);
    COMDLG_FILTERSPEC filter[] = {
        {L"Images", L"*.png;*.jpg;*.jpeg;*.gif;*.webp;*.bmp"}};
    dialog->SetFileTypes(1, filter);
    if (FAILED(dialog->Show(owner))) return false;
    core::ComPtr<IShellItemArray> results;
    if (FAILED(dialog->GetResults(results.put()))) return false;
    DWORD count = 0;
    results->GetCount(&count);
    for (DWORD i = 0; i < count; ++i) {
        core::ComPtr<IShellItem> item;
        if (FAILED(results->GetItemAt(i, item.put()))) continue;
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path != nullptr) {
            out.emplace_back(path);
            ::CoTaskMemFree(path);
        }
    }
    return !out.empty();
}

}  // namespace platform
