#include "ui/app_window.hpp"
#include "ui/app_window_internal.hpp"

namespace ui {

void AppWindow::followTerminalDirectory() {
    if (!sshShellActive_ || terminal_ == nullptr || sshPanelHostId_.empty()) {
        showToast(L"\u8BF7\u5148\u5728\u7EC8\u7AEF\u8FDE\u63A5\u4E3B\u673A");
        return;
    }
    if (sftpBusy_) {
        showToast(L"\u6587\u4EF6\u64CD\u4F5C\u8FDB\u884C\u4E2D");
        return;
    }
    const auto applyPath = [&](std::string path) {
        while (path.size() > 1 && path.back() == '/') path.pop_back();
        if (path.empty() || path.front() != '/') {
            showToast(L"\u65E0\u6CD5\u83B7\u53D6\u7EC8\u7AEF\u5F53\u524D\u76EE\u5F55");
            return;
        }
        if (edSftpPath_ != nullptr) {
            ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
        }
        loadSftpList();
    };
    const std::string cwd = terminal_->currentDirectory();
    if (!cwd.empty()) {
        applyPath(cwd);
        return;
    }
    if (cwdProbeRunning_.load()) return;
    if (cwdWorker_.joinable()) cwdWorker_.join();
    const std::string hostId = sshPanelHostId_;
    const HWND target = hwnd_;
    cwdProbeCancel_.store(false);
    cwdProbeRunning_.store(true);
    ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
    cwdWorker_ = std::thread([this, target, hostId]() {
        std::string path;
        std::string error;
        const bool ok = ssh_.shellWorkingDirectory(hostId, path, error,
                                                   &cwdProbeCancel_);
        cwdProbeRunning_.store(false);
        if (!ok) path.clear();
        auto* payload =
            new SshCwdPayload{hostId, std::move(path), std::move(error)};
        if (!::PostMessageW(target, kSshCwdMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::onSshCwd(LPARAM lParam) {
    std::unique_ptr<SshCwdPayload> payload(
        reinterpret_cast<SshCwdPayload*>(lParam));
    cwdProbeRunning_.store(false);
    if (!payload) return;
    if (payload->hostId != sshPanelHostId_ || !remoteWorkspaceOpen_ ||
        remoteTab_ != RemoteTab::Files) {
        ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
        return;
    }
    std::string path = payload->path;
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    if (path.empty() || path.front() != '/') {
        if (payload->error != "cancelled") {
            showToast(L"\u65E0\u6CD5\u83B7\u53D6\u7EC8\u7AEF\u5F53\u524D\u76EE\u5F55");
        }
        ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
        return;
    }
    if (edSftpPath_ != nullptr) {
        ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
    }
    loadSftpList();
}

void AppWindow::loadSftpList(bool notify) {
    if (sftpBusy_) return;
    sftpHoverRow_ = -1;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        sftpEntries_.clear();
        sftpPath_.clear();
        sftpSelection_.clear();
        sftpAnchorRow_ = -1;
        sftpScrollY_ = 0;
        if (listSftp_ != nullptr) ::SendMessageW(listSftp_, LB_RESETCONTENT, 0, 0);
        if (notify) {
            showToast(settings_.sshHosts.empty() ? L"\u8BF7\u5148\u5728\u8BBE\u7F6E\u4E2D\u914D\u7F6E SSH \u4E3B\u673A"
                                                 : L"\u8BF7\u9009\u62E9 SFTP \u4E3B\u673A");
        }
        ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
        return;
    }
    const std::string path = sftpCurrentPath();
    sftpPath_ = path;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    if (!sshPanelHostId_.empty() && sshPanelHostId_ != hostId) {
        ssh_.stopShell();
        sshShellActive_ = false;
        terminalOpen_ = false;
        terminal_ = nullptr;
    }
    sshPanelHostId_ = hostId;
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpScrollY_ = 0;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
    const HWND target = hwnd_;
    sftpWorker_ = std::thread([this, target, hostId, path] {
        std::vector<agent::SftpEntry> entries;
        std::string error;
        ssh_.sftpListEntries(hostId, path, entries, error);
        auto* payload = new SftpListPayload{std::move(entries), path, std::move(error)};
        if (!::PostMessageW(target, kSftpListMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::toggleSftpHidden() {
    settings_.sftpShowHidden = !settings_.sftpShowHidden;
    if (controller_ != nullptr) controller_->saveSettings(settings_);
    loadSftpList();
    showToast(settings_.sftpShowHidden ? L"已显示隐藏文件" : L"已隐藏隐藏文件");
}

void AppWindow::onSftpList(LPARAM lParam) {
    std::unique_ptr<SftpListPayload> payload(
        reinterpret_cast<SftpListPayload*>(lParam));
    sftpBusy_ = false;
    if (!payload) return;
    if (!payload->error.empty()) {
        core::logWarn("SFTP list failed: " + payload->error);
        showToast(L"SFTP \u8BFB\u53D6\u5931\u8D25\uFF1A" + core::toWide(payload->error));
        ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
        return;
    }
    sftpEntries_.clear();
    sftpEntries_.reserve(payload->entries.size());
    for (auto& entry : payload->entries) {
        const bool hidden = !entry.name.empty() && entry.name.front() == '.';
        if (hidden && !settings_.sftpShowHidden) continue;
        sftpEntries_.push_back(std::move(entry));
    }
    sftpPath_ = payload->path;
    core::logInfo("SFTP list ok: " + std::to_string(sftpEntries_.size()) + " entries at " + sftpPath_);
    if (edSftpPath_ != nullptr) {
        ::SetWindowTextW(edSftpPath_, core::toWide(sftpPath_).c_str());
    }
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpHoverRow_ = -1;
    sftpScrollY_ = 0;
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
}

void AppWindow::onSftpAction(LPARAM lParam) {
    std::unique_ptr<SftpActionPayload> payload(
        reinterpret_cast<SftpActionPayload*>(lParam));
    sftpBusy_ = false;
    sftpProgress_ = -1;
    sftpAction_.clear();
    if (!payload) return;
    if (!payload->ok) {
        showToast(core::toWide(payload->action) + L"\u5931\u8D25\uFF1A" +
                  core::toWide(payload->error));
    } else {
        showToast(core::toWide(payload->action) + L"\u5B8C\u6210");
        loadSftpList();
    }
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_, FALSE);
}

void AppWindow::openSftpEntry(int index) {
    if (index < 0 || index >= static_cast<int>(sftpEntries_.size())) return;
    const auto& entry = sftpEntries_[static_cast<size_t>(index)];
    if (!entry.directory) return;
    std::string path = sftpCurrentPath();
    if (path.empty() || path == ".") path = entry.name;
    else if (path.back() == '/') path += entry.name;
    else path += "/" + entry.name;
    if (edSftpPath_ != nullptr) {
        ::SetWindowTextW(edSftpPath_, core::toWide(path).c_str());
    }
    loadSftpList();
}

void AppWindow::uploadSftpFile() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    std::vector<std::wstring> locals;
    if (!platform::pickFiles(hwnd_, locals, nullptr)) return;
    const std::string base = sftpCurrentPath();
    std::vector<std::pair<std::string, std::string>> items;
    items.reserve(locals.size());
    for (const auto& local : locals) {
        const std::wstring name = std::filesystem::path(local).filename().wstring();
        items.emplace_back(core::toUtf8(local),
                           sftpJoinRemote(base, core::toUtf8(name)));
    }
    if (items.empty()) return;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = items.size() > 1 ? "上传文件" : "上传";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, items] {
        std::string error;
        bool ok = true;
        for (const auto& item : items) {
            const auto progress = [target](uint64_t done, uint64_t total) {
                const int percent =
                    total > 0 ? static_cast<int>(done * 100 / total) : 0;
                ::PostMessageW(target, kSftpProgressMessage,
                               static_cast<WPARAM>(percent), 0);
            };
            bool itemOk =
                ssh_.sftpUpload(hostId, item.first, item.second, error, progress);
            if (!itemOk) {
                error.clear();
                itemOk =
                    ssh_.sftpUpload(hostId, item.first, item.second, error, progress);
            }
            if (!itemOk) {
                ok = false;
                break;
            }
        }
        auto* payload = new SftpActionPayload{ok, "上传", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::downloadSftpFile() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const std::vector<std::string> names = sftpSelectedNames();
    if (names.empty()) {
        showToast(L"请选择远程文件");
        return;
    }
    std::vector<agent::SftpEntry> selected;
    for (const auto& name : names) {
        for (const auto& entry : sftpEntries_) {
            if (entry.name == name) {
                selected.push_back(entry);
                break;
            }
        }
    }
    selected.erase(std::remove_if(selected.begin(), selected.end(),
                                  [](const agent::SftpEntry& entry) {
                                      return entry.directory;
                                  }),
                   selected.end());
    if (selected.empty()) {
        showToast(L"暂不支持直接下载目录");
        return;
    }
    const std::string base = sftpCurrentPath();
    std::vector<std::pair<std::string, std::string>> items;
    if (selected.size() == 1) {
        std::wstring local;
        if (!platform::pickSaveFile(hwnd_, core::toWide(selected.front().name), local)) {
            return;
        }
        items.emplace_back(sftpJoinRemote(base, selected.front().name),
                           core::toUtf8(local));
    } else {
        std::wstring folder;
        if (!platform::pickFolder(hwnd_, L"", folder)) return;
        for (const auto& entry : selected) {
            const std::filesystem::path local =
                std::filesystem::path(folder) / core::toWide(entry.name);
            items.emplace_back(sftpJoinRemote(base, entry.name),
                               core::toUtf8(local.wstring()));
        }
    }
    if (items.empty()) return;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = items.size() > 1 ? "下载文件" : "下载";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, items] {
        std::string error;
        bool ok = true;
        for (const auto& item : items) {
            const auto progress = [target](uint64_t done, uint64_t total) {
                const int percent =
                    total > 0 ? static_cast<int>(done * 100 / total) : 0;
                ::PostMessageW(target, kSftpProgressMessage,
                               static_cast<WPARAM>(percent), 0);
            };
            bool itemOk =
                ssh_.sftpDownload(hostId, item.first, item.second, error, progress);
            if (!itemOk) {
                error.clear();
                itemOk =
                    ssh_.sftpDownload(hostId, item.first, item.second, error, progress);
            }
            if (!itemOk) {
                ok = false;
                break;
            }
        }
        auto* payload = new SftpActionPayload{ok, "下载", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::startSftpRecursive(bool upload, bool skipUnchanged,
                                   const std::string& localFolder,
                                   const std::string& remoteFolder,
                                   const std::string& action) {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    if (localFolder.empty() || remoteFolder.empty()) return;
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = action;
    ::InvalidateRect(hwnd_, remoteWorkspaceOpen_ ? &remoteWorkspace_ : &inspector_,
                     FALSE);
    sftpWorker_ = std::thread([this, target, hostId, upload, skipUnchanged,
                               localFolder, remoteFolder, action] {
        std::string error;
        const auto progress = [target](uint64_t done, uint64_t total) {
            const int percent =
                total > 0 ? static_cast<int>(done * 100 / total) : 0;
            ::PostMessageW(target, kSftpProgressMessage,
                           static_cast<WPARAM>(percent), 0);
        };
        const bool ok =
            upload ? ssh_.sftpUploadRecursive(hostId, localFolder, remoteFolder,
                                              error, progress,
                                              agent::SshAccessOrigin::Manual,
                                              nullptr, skipUnchanged)
                   : ssh_.sftpDownloadRecursive(hostId, remoteFolder, localFolder,
                                                error, progress,
                                                agent::SshAccessOrigin::Manual,
                                                nullptr, skipUnchanged);
        auto* payload = new SftpActionPayload{ok, action, std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::uploadSftpDirectory() {
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择要上传的本地目录", folder)) return;
    startSftpRecursive(true, false, core::toUtf8(folder), sftpCurrentPath(),
                       "上传目录");
}

void AppWindow::downloadSftpDirectory() {
    const auto entries = sftpSelectedEntries();
    if (entries.size() != 1 || !entries.front().directory) {
        showToast(L"请选择一个远程目录");
        return;
    }
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择下载到的本地目录", folder)) return;
    const std::string remote =
        sftpJoinRemote(sftpCurrentPath(), entries.front().name);
    startSftpRecursive(false, false, core::toUtf8(folder), remote, "下载目录");
}

void AppWindow::syncSftpUpload() {
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择要同步到远程的本地目录", folder)) return;
    startSftpRecursive(true, true, core::toUtf8(folder), sftpCurrentPath(),
                       "同步到远程");
}

void AppWindow::syncSftpDownload() {
    std::wstring folder;
    if (!platform::pickFolder(hwnd_, L"选择保存远程同步内容的本地目录", folder)) return;
    startSftpRecursive(false, true, core::toUtf8(folder), sftpCurrentPath(),
                       "从远程同步");
}

void AppWindow::deleteSftpEntry() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const std::vector<std::string> names = sftpSelectedNames();
    if (names.empty()) {
        showToast(L"请选择远程文件或目");
        return;
    }
    const std::wstring message =
        names.size() > 1
            ? L"确定删除选中的 " + std::to_wstring(names.size()) + L" 个远程路径？"
            : L"确定删除选中的远程路径？";
    if (::MessageBoxW(hwnd_, message.c_str(), L"删除远程文件",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    const std::string base = sftpCurrentPath();
    std::vector<std::string> remotes;
    remotes.reserve(names.size());
    for (const auto& name : names) remotes.push_back(sftpJoinRemote(base, name));
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = "删除";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, remotes] {
        std::string error;
        bool ok = true;
        for (const auto& remote : remotes) {
            if (!ssh_.sftpRemove(hostId, remote, error)) {
                ok = false;
                break;
            }
        }
        auto* payload = new SftpActionPayload{ok, "删除", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::newSftpFolder() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    std::wstring name;
    if (!platform::promptText(hwnd_, L"新建文件", L"远程目录名称", L"", name)) return;
    const std::string remote = sftpJoinRemote(sftpCurrentPath(), core::toUtf8(name));
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = "新建文件";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, remote] {
        std::string error;
        const bool ok = ssh_.sftpMkdir(hostId, remote, error);
        auto* payload = new SftpActionPayload{ok, "新建文件", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::renameSftpEntry() {
    if (sftpBusy_) return;
    const int hostIndex = static_cast<int>(
        comboSftpHost_ != nullptr ? ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0)
                                  : -1);
    if (hostIndex < 0 || hostIndex >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const std::vector<std::string> names = sftpSelectedNames();
    if (names.size() != 1) {
        showToast(L"重命名需要选择一个远程路");
        return;
    }
    const std::string fromName = names.front();
    std::wstring newName;
    if (!platform::promptText(hwnd_, L"重命", L"新的名称", core::toWide(fromName),
                              newName)) {
        return;
    }
    if (newName == core::toWide(fromName)) return;
    const std::string base = sftpCurrentPath();
    const std::string from = sftpJoinRemote(base, fromName);
    const std::string to = sftpJoinRemote(base, core::toUtf8(newName));
    const std::string hostId = settings_.sshHosts[static_cast<size_t>(hostIndex)].id;
    const HWND target = hwnd_;
    if (sftpWorker_.joinable()) sftpWorker_.join();
    sftpBusy_ = true;
    sftpProgress_ = -1;
    sftpAction_ = "重命";
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    sftpWorker_ = std::thread([this, target, hostId, from, to] {
        std::string error;
        const bool ok = ssh_.sftpRename(hostId, from, to, error);
        auto* payload = new SftpActionPayload{ok, "重命", std::move(error)};
        if (!::PostMessageW(target, kSftpActionMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::loadSshManager() {
    std::vector<agent::SshHostConfig> configs;
    configs.reserve(settings_.sshHosts.size());
    for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
        configs.push_back(sshConfigAt(static_cast<int>(i)));
    }
    ssh_.configure(std::move(configs));
    sshShellActive_ = false;
}

void AppWindow::syncSshKeyboardCaches() {
    bool changed = false;
    for (auto& host : settings_.sshHosts) {
        auto cache = ssh_.keyboardCache(host.id);
        if (cache != host.keyboardCache) {
            host.keyboardCache = std::move(cache);
            changed = true;
        }
    }
    if (changed) controller_->saveSettings(settings_);
}

void AppWindow::refreshSshHostCombo() {
    if (comboSshHost_ == nullptr) return;
    const int previousEdit = static_cast<int>(
        ::SendMessageW(comboSshHost_, CB_GETCURSEL, 0, 0));
    std::string previousPanel = sshPanelHostId_;
    if (previousPanel.empty() && comboSshPanelHost_ != nullptr) {
        const int selected = static_cast<int>(
            ::SendMessageW(comboSshPanelHost_, CB_GETCURSEL, 0, 0));
        if (selected >= 0 && selected < static_cast<int>(settings_.sshHosts.size())) {
            previousPanel = settings_.sshHosts[static_cast<size_t>(selected)].id;
        }
    }

    sshComboUpdating_ = true;
    ::SendMessageW(comboSshHost_, CB_RESETCONTENT, 0, 0);
    int editSelection = 0;
    for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
        const auto& host = settings_.sshHosts[i];
        const std::wstring label =
            core::toWide(host.name.empty() ? host.host : host.name) + L"  " +
            core::toWide(host.user + "@" + host.host + ":" +
                         std::to_string(host.port));
        ::SendMessageW(comboSshHost_, CB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
        if (static_cast<int>(i) == previousEdit) editSelection = previousEdit;
    }
    if (!settings_.sshHosts.empty()) {
        editSelection = std::min(editSelection,
                                 static_cast<int>(settings_.sshHosts.size()) - 1);
        ::SendMessageW(comboSshHost_, CB_SETCURSEL, editSelection, 0);
    }

    if (comboSshPanelHost_ != nullptr) {
        ::SendMessageW(comboSshPanelHost_, CB_RESETCONTENT, 0, 0);
        int panelSelection = 0;
        for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
            const auto& host = settings_.sshHosts[i];
            const std::wstring label =
                core::toWide(host.name.empty() ? host.host : host.name);
            ::SendMessageW(comboSshPanelHost_, CB_ADDSTRING, 0,
                           reinterpret_cast<LPARAM>(label.c_str()));
            if (host.id == previousPanel) panelSelection = static_cast<int>(i);
        }
        if (!settings_.sshHosts.empty()) {
            ::SendMessageW(comboSshPanelHost_, CB_SETCURSEL, panelSelection, 0);
        }
        const bool selectedHostExists =
            std::any_of(settings_.sshHosts.begin(), settings_.sshHosts.end(),
                        [&](const domain::SshHost& host) {
                            return host.id == sshPanelHostId_;
                        });
        if (!selectedHostExists) sshPanelHostId_.clear();
    }
    if (comboSftpHost_ != nullptr) {
        const int previousSftp = static_cast<int>(
            ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0));
        ::SendMessageW(comboSftpHost_, CB_RESETCONTENT, 0, 0);
        for (const auto& host : settings_.sshHosts) {
            const std::wstring label =
                core::toWide(host.name.empty() ? host.host : host.name);
            ::SendMessageW(comboSftpHost_, CB_ADDSTRING, 0,
                           reinterpret_cast<LPARAM>(label.c_str()));
        }
        if (previousSftp >= 0 &&
            previousSftp < static_cast<int>(settings_.sshHosts.size())) {
            ::SendMessageW(comboSftpHost_, CB_SETCURSEL,
                           static_cast<WPARAM>(previousSftp), 0);
        } else {
            ::SendMessageW(comboSftpHost_, CB_SETCURSEL,
                           static_cast<WPARAM>(-1), 0);
        }
    }
    sshComboUpdating_ = false;
}

void AppWindow::loadSshHost() {
    sshTestFingerprint_.clear();
    sshTestHostId_.clear();
    const int index = activeSshHostIndex();
    const auto readEdit = [](HWND edit) {
        if (edit == nullptr) return std::wstring();
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    (void)readEdit;
    if (index < 0) {
        const HWND fields[] = {edSshName_, edSshHost_, edSshPort_, edSshUser_,
                               edSshPassword_, edSshKeyPath_, edSshPassphrase_,
                               edSshJump_};
        for (HWND field : fields) {
            if (field != nullptr) ::SetWindowTextW(field, L"");
        }
        if (chkSshAgent_ != nullptr) {
            ::SendMessageW(chkSshAgent_, BM_SETCHECK, BST_UNCHECKED, 0);
        }
        if (chkSshRemember_ != nullptr) {
            ::SendMessageW(chkSshRemember_, BM_SETCHECK, BST_UNCHECKED, 0);
        }
        return;
    }
    const auto& host = settings_.sshHosts[static_cast<size_t>(index)];
    if (edSshName_ != nullptr) ::SetWindowTextW(edSshName_, core::toWide(host.name).c_str());
    if (edSshHost_ != nullptr) ::SetWindowTextW(edSshHost_, core::toWide(host.host).c_str());
    if (edSshPort_ != nullptr) {
        ::SetWindowTextW(edSshPort_, std::to_wstring(host.port > 0 ? host.port : 22).c_str());
    }
    if (edSshUser_ != nullptr) ::SetWindowTextW(edSshUser_, core::toWide(host.user).c_str());
    if (edSshKeyPath_ != nullptr) {
        ::SetWindowTextW(edSshKeyPath_, core::toWide(host.privateKeyPath).c_str());
    }
    if (edSshPassword_ != nullptr) {
        ::SetWindowTextW(edSshPassword_,
                         core::toWide(secrets_.load(sshSecretName(host.id, "password")))
                             .c_str());
    }
    if (edSshPassphrase_ != nullptr) {
        ::SetWindowTextW(
            edSshPassphrase_,
            core::toWide(secrets_.load(sshSecretName(host.id, "passphrase"))).c_str());
    }
    if (comboSSHAuth_ != nullptr) {
        const int index = host.auth == "privatekey"
                              ? 2
                              : host.auth == "keyboard-interactive"
                                    ? 3
                                    : host.auth == "auto" ? 0 : 1;
        ::SendMessageW(comboSSHAuth_, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
    }
    if (edSshJump_ != nullptr) {
        std::wstring jumps;
        for (const auto& jumpId : host.jumpHostIds) {
            const auto found = std::find_if(
                settings_.sshHosts.begin(), settings_.sshHosts.end(),
                [&](const domain::SshHost& item) { return item.id == jumpId; });
            const std::wstring name =
                found == settings_.sshHosts.end()
                    ? core::toWide(jumpId)
                    : core::toWide(found->name.empty() ? found->host : found->name);
            if (!jumps.empty()) jumps += L", ";
            jumps += name;
        }
        ::SetWindowTextW(edSshJump_, jumps.c_str());
    }
    if (chkSshAgent_ != nullptr) {
        ::SendMessageW(chkSshAgent_, BM_SETCHECK,
                       std::find(host.authOrder.begin(), host.authOrder.end(),
                                 "agent") != host.authOrder.end()
                           ? BST_CHECKED
                           : BST_UNCHECKED,
                       0);
    }
    if (chkSshRemember_ != nullptr) {
        ::SendMessageW(chkSshRemember_, BM_SETCHECK,
                       host.keyboardCache.empty() ? BST_UNCHECKED : BST_CHECKED, 0);
    }
    if (comboSshStrict_ != nullptr) {
        ::SendMessageW(comboSshStrict_, CB_SETCURSEL, host.strictHostKey ? 0 : 1, 0);
    }
    updateChildVisibility();
}

std::vector<std::string> AppWindow::sshJumpHostIdsFromText(
    const std::string& text) const {
    std::vector<std::string> result;
    size_t start = 0;
    while (start <= text.size()) {
        const size_t comma = text.find(',', start);
        const std::string token = core::trimAscii(
            text.substr(start, comma == std::string::npos ? std::string::npos
                                                          : comma - start));
        if (!token.empty()) {
            const std::string lower = core::lowerAscii(token);
            for (const auto& host : settings_.sshHosts) {
                if (host.id == token || core::lowerAscii(host.id) == lower ||
                    core::lowerAscii(host.name) == lower ||
                    core::lowerAscii(host.host) == lower) {
                    if (std::find(result.begin(), result.end(), host.id) ==
                        result.end()) {
                        result.push_back(host.id);
                    }
                    break;
                }
            }
        }
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return result;
}

void AppWindow::applySshAuthSelection(domain::SshHost& host) const {
    const int index = comboSSHAuth_ == nullptr
                          ? 0
                          : static_cast<int>(
                                ::SendMessageW(comboSSHAuth_, CB_GETCURSEL, 0, 0));
    if (index == 2) {
        host.auth = "privatekey";
        host.authOrder = {"publickey"};
    } else if (index == 1) {
        host.auth = "password";
        host.authOrder = {"password"};
    } else if (index == 3) {
        host.auth = "keyboard-interactive";
        host.authOrder = {"keyboard-interactive"};
    } else {
        host.auth = "auto";
        host.authOrder = {"password", "publickey", "agent", "keyboard-interactive"};
    }
    if (chkSshAgent_ != nullptr &&
        ::SendMessageW(chkSshAgent_, BM_GETCHECK, 0, 0) == BST_CHECKED &&
        std::find(host.authOrder.begin(), host.authOrder.end(), "agent") ==
            host.authOrder.end()) {
        host.authOrder.push_back("agent");
    }
}

void AppWindow::storeSshHostDraft() {
    const int index = activeSshHostIndex();
    if (index < 0) return;
    const auto readEdit = [](HWND edit) {
        if (edit == nullptr) return std::wstring();
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return trimWhitespace(text);
    };
    auto& host = settings_.sshHosts[static_cast<size_t>(index)];
    host.name = core::toUtf8(readEdit(edSshName_));
    host.host = core::toUtf8(readEdit(edSshHost_));
    host.user = core::toUtf8(readEdit(edSshUser_));
    const std::wstring portText = readEdit(edSshPort_);
    if (!portText.empty()) {
        wchar_t* end = nullptr;
        const long value = std::wcstol(portText.c_str(), &end, 10);
        if (end != portText.c_str() && *end == L'\0' && value > 0 && value <= 65535) {
            host.port = static_cast<int>(value);
        }
    }
    if (host.port <= 0 || host.port > 65535) host.port = 22;
    if (host.name.empty()) host.name = host.host;
    host.privateKeyPath = core::toUtf8(readEdit(edSshKeyPath_));
    applySshAuthSelection(host);
    host.jumpHostIds = sshJumpHostIdsFromText(core::toUtf8(readEdit(edSshJump_)));
    if (chkSshRemember_ == nullptr ||
        ::SendMessageW(chkSshRemember_, BM_GETCHECK, 0, 0) != BST_CHECKED) {
        host.keyboardCache.clear();
    }
    if (comboSshStrict_ != nullptr) {
        host.strictHostKey =
            static_cast<int>(::SendMessageW(comboSshStrict_, CB_GETCURSEL, 0, 0)) != 1;
    }
    std::string error;
    secrets_.save(sshSecretName(host.id, "password"),
                  core::toUtf8(readEdit(edSshPassword_)), error);
    secrets_.save(sshSecretName(host.id, "passphrase"),
                  core::toUtf8(readEdit(edSshPassphrase_)), error);
}

void AppWindow::createSshHost() {
    storeSshHostDraft();
    const int64_t stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch())
                              .count();
    domain::SshHost host;
    host.id = "ssh" + std::to_string(stamp);
    host.name = "SSH 主机 " + std::to_string(settings_.sshHosts.size() + 1);
    host.port = 22;
    host.auth = "auto";
    host.authOrder = {"password", "publickey", "agent", "keyboard-interactive"};
    host.strictHostKey = true;
    settings_.sshHosts.push_back(std::move(host));
    controller_->saveSettings(settings_);
    loadSshManager();
    refreshSshHostCombo();
    ::SendMessageW(comboSshHost_, CB_SETCURSEL,
                   static_cast<WPARAM>(settings_.sshHosts.size() - 1), 0);
    loadSshHost();
    if (edSshHost_ != nullptr) ::SetFocus(edSshHost_);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::deleteSshHost() {
    const int index = activeSshHostIndex();
    if (index < 0) return;
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    secrets_.remove(sshSecretName(host.id, "password"));
    secrets_.remove(sshSecretName(host.id, "passphrase"));
    settings_.sshHosts.erase(settings_.sshHosts.begin() + index);
    controller_->saveSettings(settings_);
    loadSshManager();
    refreshSshHostCombo();
    if (!settings_.sshHosts.empty()) {
        ::SendMessageW(comboSshHost_, CB_SETCURSEL,
                       static_cast<WPARAM>(std::min(index,
                                                    static_cast<int>(settings_.sshHosts.size()) -
                                                        1)),
                       0);
    }
    loadSshHost();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::saveSshSettingsFromDialog() {
    const agent::SshHostConfig form = sshConfigFromForm();
    if (form.host.host.empty() || form.host.user.empty()) {
        showToast(L"请填写主机和用户");
        return;
    }
    if (form.host.auth == "privatekey" && form.host.privateKeyPath.empty()) {
        showToast(L"请选择私钥文件");
        return;
    }
    if (form.host.auth == "password" && form.password.empty()) {
        showToast(L"请填写 SSH 密码");
        return;
    }
    ensureSshHostFromForm();
    storeSshHostDraft();
    if (!controller_->saveSettings(settings_)) {
        showToast(L"保存 SSH 配置失败");
        return;
    }
    loadSshManager();
    refreshSshHostCombo();
    showToast(L"SSH 配置已保");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::testSshHost() {
    const agent::SshHostConfig config = sshConfigFromForm();
    if (config.host.host.empty() || config.host.user.empty()) {
        showToast(L"请填写主机和用户");
        return;
    }
    if (config.host.auth == "privatekey" && config.host.privateKeyPath.empty()) {
        showToast(L"请选择私钥文件");
        return;
    }
    if (config.host.auth == "password" && config.password.empty()) {
        showToast(L"请填写 SSH 密码");
        return;
    }
        const HWND target = hwnd_;
        std::vector<agent::SshHostConfig> testConfigs;
        for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
            testConfigs.push_back(sshConfigAt(static_cast<int>(i)));
        }
        bool replaced = false;
        for (auto& item : testConfigs) {
            if (item.host.id == config.host.id) {
                item = config;
                replaced = true;
                break;
            }
        }
        if (!replaced) testConfigs.push_back(config);
        const std::string testHostId = config.host.id;
        sshTestPending_ = true;
        std::thread([testConfigs = std::move(testConfigs), target, testHostId]() {
            agent::SshManager manager;
            manager.configure(testConfigs);
            manager.setPromptHandler(
                [target](const agent::SshPrompt& prompt,
                         std::vector<std::string>& responses) {
                    const std::wstring title =
                        L"SSH 认证" +
                        (prompt.hostName.empty()
                             ? std::wstring()
                             : L" - " + core::toWide(prompt.hostName));
                    std::vector<std::string> values;
                    for (size_t i = 0; i < prompt.prompts.size(); ++i) {
                        std::wstring label = core::toWide(prompt.prompts[i]);
                        if (!prompt.instruction.empty()) {
                            label = core::toWide(prompt.instruction) + L"\n" + label;
                        }
                        const bool secret =
                            i < prompt.echo.size() ? !prompt.echo[i] : true;
                        std::wstring value;
                        if (!platform::promptText(target, title, label, L"", value,
                                                  secret)) {
                            return false;
                        }
                        values.push_back(core::toUtf8(value));
                    }
                    responses = std::move(values);
                    return true;
                });
            agent::SshTestResult result = manager.test(testHostId);
            auto keyboardCache = manager.keyboardCache(testHostId);
        auto* payload = new SshTestPayload{result, testHostId, false,
                                           std::move(keyboardCache)};
        if (!::PostMessageW(target, kSshTestMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
    showToast(L"正在测试 SSH 连接");
}

void AppWindow::trustSshHost() {
    if (sshTestFingerprint_.empty()) {
        showToast(L"请先测试连接，获取主机指");
        return;
    }
    const agent::SshHostConfig config = sshConfigFromForm();
    if (config.host.host.empty()) {
        showToast(L"请填写主");
        return;
    }
        const std::string expected = sshTestFingerprint_;
        const HWND target = hwnd_;
        std::vector<agent::SshHostConfig> testConfigs;
        for (size_t i = 0; i < settings_.sshHosts.size(); ++i) {
            testConfigs.push_back(sshConfigAt(static_cast<int>(i)));
        }
        bool replaced = false;
        for (auto& item : testConfigs) {
            if (item.host.id == config.host.id) {
                item = config;
                replaced = true;
                break;
            }
        }
        if (!replaced) testConfigs.push_back(config);
        const std::string testHostId = config.host.id;
        sshTestPending_ = true;
        std::thread([testConfigs = std::move(testConfigs), expected, target,
                     testHostId]() {
            agent::SshManager manager;
            manager.configure(testConfigs);
            manager.setPromptHandler(
                [target](const agent::SshPrompt& prompt,
                         std::vector<std::string>& responses) {
                    const std::wstring title =
                        L"SSH 认证" +
                        (prompt.hostName.empty()
                             ? std::wstring()
                             : L" - " + core::toWide(prompt.hostName));
                    std::vector<std::string> values;
                    for (size_t i = 0; i < prompt.prompts.size(); ++i) {
                        std::wstring label = core::toWide(prompt.prompts[i]);
                        if (!prompt.instruction.empty()) {
                            label = core::toWide(prompt.instruction) + L"\n" + label;
                        }
                        const bool secret =
                            i < prompt.echo.size() ? !prompt.echo[i] : true;
                        std::wstring value;
                        if (!platform::promptText(target, title, label, L"", value,
                                                  secret)) {
                            return false;
                        }
                        values.push_back(core::toUtf8(value));
                    }
                    responses = std::move(values);
                    return true;
                });
            agent::SshTestResult result;
        std::string error;
            const bool trusted = manager.trust(testHostId, expected, error);
            result.connected = trusted;
            result.error = trusted ? std::string() : error;
            auto* payload = new SshTestPayload{result, testHostId, true};
        if (!::PostMessageW(target, kSshTestMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
    showToast(L"正在保存主机指纹");
}

void AppWindow::forgetSshHost() {
    const int index = activeSshHostIndex();
    if (index < 0 || index >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    const std::wstring message =
        L"确定删除主机 " + core::toWide(host.name.empty() ? host.host : host.name) +
        L" 并清除 known_hosts 指纹？";
    if (::MessageBoxW(hwnd_, message.c_str(), L"清除主机指纹",
                      MB_YESNO | MB_ICONWARNING) != IDYES) {
        return;
    }
    std::string error;
    if (!ssh_.forgetHost(host.id, error)) {
        showToast(L"清除指纹失败" + core::toWide(error));
        return;
    }
    sshTestFingerprint_.clear();
    showToast(L"已清除主机指");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

D2D1_SIZE_F AppWindow::terminalCellSize() {
    if (terminalCellValid_ && terminalCellDpi_ == dpi_) {
        return terminalCellCache_;
    }
    const float fontSize = static_cast<float>(S(12));
    const D2D1_SIZE_F measured =
        renderer_.measure(L"MMMMMMMMMM", 1000000.0f, fontSize, true);
    float width = measured.width > 0.0f ? measured.width / 10.0f
                                        : static_cast<float>(S(8));
    float height = measured.height > 0.0f ? measured.height
                                          : static_cast<float>(S(18));
    width = std::max(1.0f, width);
    height = std::max(1.0f, height);
    terminalCellCache_ = D2D1::SizeF(width, height);
    terminalCellDpi_ = dpi_;
    terminalCellValid_ = true;
    return terminalCellCache_;
}

bool AppWindow::terminalVisible() const {
    return terminalOpen_ && remoteWorkspaceOpen_ &&
           remoteTab_ == RemoteTab::Terminal && !settingsOpen_ && !closePrompt_ &&
           !approvalOpen_ && !imageViewerOpen_;
}

bool AppWindow::terminalInputActive() const {
    return terminalVisible() && terminal_ != nullptr &&
           (terminalFullscreen_ || remoteFullscreen_ || terminalFocused_) && ::GetFocus() == hwnd_;
}

void AppWindow::focusTerminal() {
    if (!terminalOpen_ || terminal_ == nullptr) return;
    terminalFocused_ = true;
    ::SetFocus(hwnd_);
    const D2D1_SIZE_F cell = terminalCellSize();
    ::DestroyCaret();
    ::CreateCaret(hwnd_, nullptr, 1, std::max(1, static_cast<int>(cell.height)));
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::blurTerminal() {
    closeTerminalHostMenu();
    if (!terminalFocused_) return;
    terminalFocused_ = false;
    ::DestroyCaret();
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::activateSshTab() {
    openRemoteWorkspace(remoteTab_);
}

void AppWindow::openRemoteWorkspace(RemoteTab tab) {
    if (!remoteWorkspaceOpen_) {
        remotePreviousTab_ = activeTab_ == Hit::Tab6 ? Hit::Tab0 : activeTab_;
    }
    activeTab_ = Hit::Tab6;
    remoteWorkspaceOpen_ = true;
    remoteTab_ = tab;
    hot_ = Hit::None;
    focusHit_ = Hit::None;
    focusSession_ = -1;
    if (inspectorCollapsed_) {
        inspectorCollapsed_ = false;
        savePanelState();
    }
    if (tab == RemoteTab::Terminal) {
        if (!terminalOpen_ && !sshPanelHostId_.empty()) {
            openTerminal(sshPanelHostId_);
        } else if (!terminalOpen_) {
            openTerminal();
        }
        focusTerminal();
    } else if (tab == RemoteTab::Files) {
        blurTerminal();
        if (!sshPanelHostId_.empty() && sftpEntries_.empty() && !sftpBusy_) {
            loadSftpList(false);
        }
    } else {
        blurTerminal();
    }
    layout();
    layoutControls();
    updateChildVisibility();
    ensureRemoteConsole();
    if (remoteTab_ == RemoteTab::Terminal && terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::collapseRemoteWorkspace() {
    if (!remoteWorkspaceOpen_) return;
    closeTerminalHostMenu();
    if (terminalFocused_) {
        terminalFocused_ = false;
        ::DestroyCaret();
    }
    remoteWorkspaceOpen_ = false;
    remoteFullscreen_ = false;
    hot_ = Hit::None;
    down_ = Hit::None;
    activeTab_ = remotePreviousTab_ == Hit::Tab6 ? Hit::Tab0 : remotePreviousTab_;
    layout();
    layoutControls();
    updateChildVisibility();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::closeRemoteWorkspace() {
    closeTerminalHostMenu();
    cwdProbeCancel_.store(true);
    if (cwdWorker_.joinable()) cwdWorker_.join();
    cwdProbeRunning_.store(false);
    cwdProbeCancel_.store(false);
    ssh_.stopShell();
    sshShellActive_ = false;
    if (terminalWorker_.joinable()) terminalWorker_.join();
    terminalOpen_ = false;
    terminalFullscreen_ = false;
    terminal_ = nullptr;
    remoteWorkspaceOpen_ = false;
    remoteFullscreen_ = false;
    remoteTab_ = RemoteTab::Terminal;
    sshPanelHostId_.clear();
    sftpEntries_.clear();
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpHoverRow_ = -1;
    sftpScrollY_ = 0;
    if (comboSftpHost_ != nullptr) {
        sshComboUpdating_ = true;
        ::SendMessageW(comboSftpHost_, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
        sshComboUpdating_ = false;
    }
    activeTab_ = remotePreviousTab_ == Hit::Tab6 ? Hit::Tab0 : remotePreviousTab_;
    layout();
    layoutControls();
    updateChildVisibility();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::setRemoteTab(RemoteTab tab) {
    if (!remoteWorkspaceOpen_) {
        openRemoteWorkspace(tab);
        return;
    }
    if (remoteTab_ == tab) return;
    remoteTab_ = tab;
    sftpSelection_.clear();
    sftpAnchorRow_ = -1;
    sftpHoverRow_ = -1;
    if (tab == RemoteTab::Terminal) {
        if (!terminalOpen_) {
            if (!sshPanelHostId_.empty()) {
                openTerminal(sshPanelHostId_);
            } else {
                openTerminal();
            }
        }
        focusTerminal();
    } else if (tab == RemoteTab::Files) {
        blurTerminal();
        if (!sshPanelHostId_.empty() && sftpEntries_.empty() && !sftpBusy_) {
            loadSftpList(false);
        }
    } else {
        blurTerminal();
    }
    layout();
    layoutControls();
    updateChildVisibility();
    ensureRemoteConsole();
    if (remoteTab_ == RemoteTab::Terminal && terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::syncRemoteWorkspaceToSession() {
    SessionRuntime* runtime = activeRuntime();
    const bool hasConsole = runtime != nullptr && runtime->remoteConsoleHasOutput &&
                            runtime->remoteConsole != nullptr;
    if (hasConsole) {
        if (!remoteWorkspaceOpen_ || remoteTab_ != RemoteTab::Execution) {
            openRemoteWorkspace(RemoteTab::Execution);
        } else {
            ensureRemoteConsole();
            if (runtime->remoteConsoleFollow) runtime->remoteConsole->scrollToBottom();
            ::InvalidateRect(hwnd_, &remoteConsole_, FALSE);
        }
        return;
    }
    if (remoteWorkspaceOpen_ && remoteTab_ == RemoteTab::Execution) {
        collapseRemoteWorkspace();
    }
}

void AppWindow::toggleRemoteFullscreen() {
    if (!remoteWorkspaceOpen_) return;
    remoteFullscreen_ = !remoteFullscreen_;
    terminalFullscreen_ = false;
    hot_ = Hit::None;
    layout();
    layoutControls();
    updateChildVisibility();
    if (remoteTab_ == RemoteTab::Terminal && terminalOpen_) {
        resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                       terminalScreen_.bottom - terminalScreen_.top);
    } else if (remoteTab_ == RemoteTab::Execution) {
        ensureRemoteConsole();
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}
void AppWindow::openPortForward(int localPort) {
    if (localPort <= 0) return;
    const std::wstring url =
        L"http://127.0.0.1:" + std::to_wstring(localPort);
    ::ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void AppWindow::createPortForward() {
    std::string hostId = sshPanelHostId_;
    if (hostId.empty() && comboSftpHost_ != nullptr) {
        const int index = static_cast<int>(
            ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0));
        if (index >= 0 && index < static_cast<int>(settings_.sshHosts.size())) {
            hostId = settings_.sshHosts[static_cast<size_t>(index)].id;
        }
    }
    if (hostId.empty()) {
        showToast(L"请先选择 SSH 主机");
        return;
    }
    std::wstring remotePortText = L"3000";
    if (!platform::promptText(hwnd_, L"新建端口转发", L"远程端口",
                              remotePortText, remotePortText)) {
        return;
    }
    wchar_t* end = nullptr;
    const long remotePort = std::wcstol(remotePortText.c_str(), &end, 10);
    if (end == remotePortText.c_str() || *end != L'\0' || remotePort <= 0 ||
        remotePort > 65535) {
        showToast(L"远程端口无效");
        return;
    }
    std::wstring localPortText = L"0";
    if (!platform::promptText(hwnd_, L"新建端口转发",
                              L"本地端口（0 为自动分配）", localPortText,
                              localPortText)) {
        return;
    }
    end = nullptr;
    const long localPort = std::wcstol(localPortText.c_str(), &end, 10);
    if (end == localPortText.c_str() || *end != L'\0' || localPort < 0 ||
        localPort > 65535) {
        showToast(L"本地端口无效");
        return;
    }
    const HWND target = hwnd_;
    showToast(L"正在建立端口转发");
    std::thread([this, target, hostId, remotePort, localPort]() {
        std::string error;
        const std::string id = ssh_.startPortForward(
            hostId, "127.0.0.1", static_cast<int>(remotePort),
            static_cast<int>(localPort), error);
        auto* payload = new PortForwardPayload();
        if (id.empty()) {
            payload->ok = false;
            payload->error = std::move(error);
        } else {
            payload->ok = true;
            payload->localPort = static_cast<int>(localPort);
            for (const auto& item : ssh_.portForwards()) {
                if (item.id == id) {
                    payload->localPort = item.localPort;
                    break;
                }
            }
        }
        if (!::PostMessageW(target, kPortForwardMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void AppWindow::showPortForwardMenu() {
    std::string hostId = sshPanelHostId_;
    if (hostId.empty() && comboSftpHost_ != nullptr) {
        const int index = static_cast<int>(
            ::SendMessageW(comboSftpHost_, CB_GETCURSEL, 0, 0));
        if (index >= 0 && index < static_cast<int>(settings_.sshHosts.size())) {
            hostId = settings_.sshHosts[static_cast<size_t>(index)].id;
        }
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    std::vector<agent::SshPortForwardInfo> forwards;
    for (const auto& item : ssh_.portForwards()) {
        if (hostId.empty() || item.hostId == hostId) forwards.push_back(item);
    }
    for (size_t i = 0; i < forwards.size(); ++i) {
        const auto& item = forwards[i];
        if (!item.active) continue;
        const std::wstring label =
            L"打开 127.0.0.1:" + std::to_wstring(item.localPort) + L"  ←  " +
            core::toWide(item.remoteHost) + L":" +
            std::to_wstring(item.remotePort);
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i + 1),
                      label.c_str());
    }
    if (!forwards.empty()) ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 100, L"停止全部转发");
    ::AppendMenuW(menu, MF_STRING, 200, L"新建端口转发...");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 200) {
        createPortForward();
    } else if (command == 100) {
        for (const auto& item : forwards) {
            std::string error;
            ssh_.stopPortForward(item.id, error);
        }
        showToast(L"已停止端口转发");
        ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
    } else if (command > 0 && command <= forwards.size()) {
        openPortForward(forwards[command - 1].localPort);
    }
}

void AppWindow::openTerminal(const std::string& hostId) {
    std::string target = hostId.empty() ? sshPanelHostId_ : hostId;
    const auto hostIt = std::find_if(
        settings_.sshHosts.begin(), settings_.sshHosts.end(),
        [&](const domain::SshHost& host) { return host.id == target; });
    if (hostIt == settings_.sshHosts.end()) target.clear();
    if (target != sshPanelHostId_) {
        cwdProbeCancel_.store(true);
        if (cwdWorker_.joinable()) cwdWorker_.join();
        cwdProbeRunning_.store(false);
        cwdProbeCancel_.store(false);
        sftpEntries_.clear();
        sftpSelection_.clear();
        sftpAnchorRow_ = -1;
        sftpHoverRow_ = -1;
        sftpScrollY_ = 0;
        sftpPath_.clear();
        if (edSftpPath_ != nullptr) {
            ::SetWindowTextW(edSftpPath_, L".");
        }
    }
    if (target.empty()) {
        if (terminalOpen_ && terminal_ != nullptr && sshPanelHostId_.empty()) {
            focusTerminal();
            return;
        }
        if (sshShellActive_) {
            ssh_.stopShell();
            sshShellActive_ = false;
        }
        if (terminalWorker_.joinable()) terminalWorker_.join();
        sshPanelHostId_.clear();
        terminalOpen_ = true;
        terminalFocused_ = true;
        terminalHasSelection_ = false;
        terminalSelecting_ = false;
        sshShellUtf8_.clear();
        layout();
        const D2D1_SIZE_F cell = terminalCellSize();
        const int columns = std::max(
            20, static_cast<int>((terminalScreen_.right - terminalScreen_.left) /
                                 cell.width));
        const int rows = std::max(
            5, static_cast<int>((terminalScreen_.bottom - terminalScreen_.top) /
                                cell.height));
        terminal_ = std::make_unique<TerminalBuffer>(columns, rows);
        terminal_->setPalette(theme_.terminal);
        terminal_->feed("未连接，请选择 SSH 主机。\r\n");
        updateChildVisibility();
        layoutControls();
        focusTerminal();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    const domain::SshHost host = *hostIt;
    if (terminalOpen_ && target == sshPanelHostId_ && sshShellActive_) {
        focusTerminal();
        return;
    }
    if (sshShellActive_) {
        ssh_.stopShell();
        sshShellActive_ = false;
    }
    if (terminalWorker_.joinable()) terminalWorker_.join();
    sshPanelHostId_ = target;
    terminalOpen_ = true;
    terminalFocused_ = true;
    terminalHasSelection_ = false;
    terminalSelecting_ = false;
    sshShellUtf8_.clear();
    layout();
    const D2D1_SIZE_F cell = terminalCellSize();
    const int columns = std::max(
        20, static_cast<int>((terminalScreen_.right - terminalScreen_.left) / cell.width));
    const int rows = std::max(
        5, static_cast<int>((terminalScreen_.bottom - terminalScreen_.top) / cell.height));
    terminal_ = std::make_unique<TerminalBuffer>(columns, rows);
    terminal_->setPalette(theme_.terminal);
    terminal_->feed("正在连接 SSH...\r\n");
    updateChildVisibility();
    layoutControls();
    resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                   terminalScreen_.bottom - terminalScreen_.top);
    focusTerminal();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    const HWND targetWindow = hwnd_;
    terminalWorker_ = std::thread([this, targetWindow, host, columns, rows]() {
        const auto onData = [targetWindow](const std::string& chunk, bool stderrStream) {
            auto* payload = new SshOutputPayload{chunk, stderrStream};
            if (!::PostMessageW(targetWindow, kSshOutputMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        };
        std::string error;
        const bool ok = ssh_.startShell(host.id, columns, rows, onData, error);
        auto* payload = new SshShellStartedPayload{ok, std::move(error)};
        if (!::PostMessageW(targetWindow, kSshShellStartedMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::closeTerminal() {
    if (!terminalOpen_) return;
    closeTerminalHostMenu();
    cwdProbeCancel_.store(true);
    if (cwdWorker_.joinable()) cwdWorker_.join();
    cwdProbeRunning_.store(false);
    cwdProbeCancel_.store(false);
    if (sshShellActive_) {
        ssh_.stopShell();
        sshShellActive_ = false;
    }
    if (terminalWorker_.joinable()) terminalWorker_.join();
    sshPanelHostId_.clear();
    terminalFullscreen_ = false;
    terminalOpen_ = true;
    terminalFocused_ = true;
    terminalSelecting_ = false;
    terminalHasSelection_ = false;
    activeTab_ = Hit::Tab6;
    layout();
    const D2D1_SIZE_F cell = terminalCellSize();
    const int columns = std::max(
        20, static_cast<int>((terminalScreen_.right - terminalScreen_.left) / cell.width));
    const int rows = std::max(
        5, static_cast<int>((terminalScreen_.bottom - terminalScreen_.top) / cell.height));
    terminal_ = std::make_unique<TerminalBuffer>(columns, rows);
    terminal_->setPalette(theme_.terminal);
    terminal_->feed("未连接，请选择 SSH 主机。\r\n");
    updateChildVisibility();
    layoutControls();
    focusTerminal();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::toggleTerminalFullscreen() {
    if (!terminalOpen_) return;
    closeTerminalHostMenu();
    terminalFullscreen_ = !terminalFullscreen_;
    terminalFocused_ = true;
    layout();
    updateChildVisibility();
    layoutControls();
    resizeTerminal(terminalScreen_.right - terminalScreen_.left,
                   terminalScreen_.bottom - terminalScreen_.top);
    focusTerminal();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showTerminalHostMenu() {
    if (settings_.sshHosts.empty()) return;
    terminalHostMenuOpen_ = !terminalHostMenuOpen_;
    terminalHostMenuHot_ = -1;
    updateTerminalHostMenuLayout();
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::updateTerminalHostMenuLayout() {
    terminalHostMenuItems_.clear();
    if (!terminalHostMenuOpen_ || settings_.sshHosts.empty() ||
        empty(terminalHost_)) {
        terminalHostMenu_ = RECT{};
        return;
    }
    const int pad = S(4);
    const int rowHeight = S(30);
    const int width =
        std::max(S(180), static_cast<int>(terminalHost_.right - terminalHost_.left));
    int left = terminalHost_.left;
    if (left + width > terminalPanel_.right - S(6)) {
        left = std::max(static_cast<int>(terminalPanel_.left) + S(6),
                        static_cast<int>(terminalPanel_.right) - S(6) - width);
    }
    const int height =
        std::min(static_cast<int>(terminalPanel_.bottom) - S(6) -
                     static_cast<int>(terminalHeader_.bottom),
                 static_cast<int>(settings_.sshHosts.size()) * rowHeight + pad * 2);
    int top = static_cast<int>(terminalHeader_.bottom) + S(4);
    if (top + height > static_cast<int>(terminalPanel_.bottom) - S(6)) {
        top = std::max(static_cast<int>(terminalPanel_.top) + S(6),
                       static_cast<int>(terminalPanel_.bottom) - S(6) - height);
    }
    terminalHostMenu_ = R(left, top, left + width, top + height);
    int y = top + pad;
    for (const auto& host : settings_.sshHosts) {
        if (y + rowHeight > terminalHostMenu_.bottom - pad) break;
        terminalHostMenuItems_.push_back(
            {R(left + pad, y, left + width - pad, y + rowHeight), host.id});
        y += rowHeight;
    }
}

int AppWindow::terminalHostMenuIndexAt(POINT point) const {
    if (!terminalHostMenuOpen_) return -1;
    for (size_t i = 0; i < terminalHostMenuItems_.size(); ++i) {
        if (inRect(terminalHostMenuItems_[i].first, point)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void AppWindow::closeTerminalHostMenu() {
    if (!terminalHostMenuOpen_) return;
    terminalHostMenuOpen_ = false;
    terminalHostMenuHot_ = -1;
    terminalHostMenuItems_.clear();
    terminalHostMenu_ = RECT{};
    ::InvalidateRect(hwnd_, &terminalPanel_, FALSE);
}

void AppWindow::switchTerminalHost(const std::string& hostId) {
    if (hostId.empty()) return;
    closeTerminalHostMenu();
    if (hostId == sshPanelHostId_ && sshShellActive_) {
        focusTerminal();
        return;
    }
    openTerminal(hostId);
}

void AppWindow::resizeTerminal(int width, int height) {
    if (!terminal_) return;
    const D2D1_SIZE_F cell = terminalCellSize();
    const int columns = std::max(20, static_cast<int>(width / cell.width));
    const int rows = std::max(5, static_cast<int>(height / cell.height));
    terminal_->setSize(columns, rows);
    if (sshShellActive_) {
        std::string error;
        ssh_.resizeShell(columns, rows, error);
    }
}

void AppWindow::sendTerminalInput(const std::string& bytes) {
    if (!sshShellActive_ || bytes.empty()) return;
    std::string error;
    if (!ssh_.writeShell(bytes, error)) {
        showToast(L"终端输入失败" + core::toWide(error));
    }
}

void AppWindow::paintTerminal(bool chrome) {
    const RECT surface = terminalFullscreen_ ? client_ : terminalPanel_;
    const TerminalPalette& palette = terminal_ != nullptr ? terminal_->palette()
                                                           : theme_.terminal;
    const auto color = [](uint32_t value) {
        return rgb((value >> 16) & 0xFF, (value >> 8) & 0xFF, value & 0xFF);
    };
    renderer_.fill(rectF(surface), color(palette.bg));
    if (!terminal_) return;
    if (chrome && !empty(terminalHeader_)) {
        renderer_.fill(rectF(terminalHeader_), theme_.surfaceAlt);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(terminalHeader_.left),
                          static_cast<float>(terminalHeader_.bottom)),
            D2D1::Point2F(static_cast<float>(terminalHeader_.right),
                          static_cast<float>(terminalHeader_.bottom)),
            theme_.border, 1.0f);
    }
    const int columns = terminal_->columns();
    const int rows = terminal_->rows();
    const int width = terminalScreen_.right - terminalScreen_.left;
    const int height = terminalScreen_.bottom - terminalScreen_.top;
    if (columns <= 0 || rows <= 0 || width <= 0 || height <= 0) return;
    const D2D1_SIZE_F cell = terminalCellSize();
    const float cellWidth = cell.width;
    const float cellHeight = cell.height;
    renderer_.fill(rectF(terminalScreen_), color(palette.bg));
    int selStartCol = terminalSelStartCol_;
    int selStartRow = terminalSelStartRow_;
    int selEndCol = terminalSelEndCol_;
    int selEndRow = terminalSelEndRow_;
    if (selStartRow > selEndRow ||
        (selStartRow == selEndRow && selStartCol > selEndCol)) {
        std::swap(selStartCol, selEndCol);
        std::swap(selStartRow, selEndRow);
    }
    const auto isSelected = [&](int x, int y) {
        if (!terminalHasSelection_) return false;
        if (y < selStartRow || y > selEndRow) return false;
        if (y == selStartRow && x < selStartCol) return false;
        if (y == selEndRow && x > selEndCol) return false;
        return true;
    };
    for (int y = 0; y < rows; ++y) {
        std::wstring run;
        float runLeft = 0.0f;
        int runCells = 0;
        uint32_t runFg = 0;
        bool runBold = false;
        bool runUnderline = false;
        const auto flush = [&] {
            if (run.empty()) return;
            renderer_.text(run, static_cast<float>(S(12)), true,
                           rectF(runLeft, terminalScreen_.top + y * cellHeight,
                                 runLeft + runCells * cellWidth,
                                 terminalScreen_.top + (y + 1) * cellHeight),
                           color(runFg), HAlign::Left, VAlign::Middle, false,
                           runBold ? 700 : 400);
            run.clear();
            runCells = 0;
        };
        for (int x = 0; x < columns; ++x) {
            const TerminalCell& cell = terminal_->viewCell(x, y);
            const float left = terminalScreen_.left + x * cellWidth;
            const float top = terminalScreen_.top + y * cellHeight;
            uint32_t fg = cell.fg;
            uint32_t bg = cell.bg;
            if (cell.reverse) std::swap(fg, bg);
            if (bg != palette.bg) {
                renderer_.fill(rectF(left, top, left + cellWidth, top + cellHeight),
                               color(bg));
            }
            if (isSelected(x, y)) {
                D2D1_COLOR_F highlight = theme_.accent;
                highlight.a = 0.32f;
                renderer_.fill(rectF(left, top, left + cellWidth, top + cellHeight),
                               highlight);
            }
            if (cell.text.empty()) {
                flush();
                continue;
            }
            if (run.empty() || runFg != fg || runBold != cell.bold ||
                runUnderline != cell.underline) {
                flush();
                runLeft = left;
                runFg = fg;
                runBold = cell.bold;
                runUnderline = cell.underline;
            }
            run += cell.text;
            runCells += cell.wide ? 2 : 1;
        }
        flush();
    }
    if (terminal_->historySize() > 0) {
        const int history = terminal_->historySize();
        const int total = history + rows;
        const float trackTop = terminalScreen_.top + S(2);
        const float trackBottom = terminalScreen_.bottom - S(2);
        const float trackHeight = std::max(1.0f, trackBottom - trackTop);
        const float thumbHeight =
            std::max(static_cast<float>(S(18)), trackHeight * rows / total);
        const float maxThumb = std::max(0.0f, trackHeight - thumbHeight);
        const float ratio =
            history > 0 ? static_cast<float>(terminal_->scrollOffset()) / history : 0.0f;
        const float thumbTop = trackBottom - thumbHeight - maxThumb * ratio;
        renderer_.fillRound(
            rectF(terminalScreen_.right - S(7), trackTop, terminalScreen_.right - S(2),
                  trackBottom),
            static_cast<float>(S(2)), theme_.border);
        renderer_.fillRound(
            rectF(terminalScreen_.right - S(7), thumbTop, terminalScreen_.right - S(2),
                  thumbTop + thumbHeight),
            static_cast<float>(S(2)), theme_.subtext);
    }
    if (terminal_->cursorVisible() && terminal_->scrollOffset() == 0 &&
        (terminalFullscreen_ || remoteFullscreen_ || terminalFocused_)) {
        const float left = terminalScreen_.left + terminal_->cursorX() * cellWidth;
        const float top = terminalScreen_.top + terminal_->cursorY() * cellHeight;
        ::SetCaretPos(static_cast<int>(left), static_cast<int>(top));
        D2D1_COLOR_F cursor = color(palette.cursor);
        cursor.a = 0.55f;
        renderer_.fill(rectF(left, top, left + cellWidth, top + cellHeight), cursor);
    }
    if (chrome) {
    std::wstring hostLabel = L"SSH · 未选择主机";
    for (const auto& host : settings_.sshHosts) {
        if (host.id == sshPanelHostId_) {
            hostLabel = L"SSH · " +
                        core::toWide(host.name.empty() ? host.host : host.name);
            break;
        }
    }
    if (terminal_->scrollOffset() > 0) {
        hostLabel += L" · 回滚 " +
                     std::to_wstring(terminal_->scrollOffset()) + L" ";
    }
    drawTextIn(hostLabel, 11, false, terminalHost_, theme_.subtext,
               HAlign::Left, VAlign::Middle, false, 600);
    RECT hostArrow = terminalHost_;
    hostArrow.left = hostArrow.right - S(14);
    drawTextIn(L"\u25BE", 8, false, hostArrow, theme_.faint,
               HAlign::Center, VAlign::Middle);
    const auto drawTerminalButton = [&](const RECT& box, const wchar_t* label,
                                        bool danger) {
        const bool hot = hot_ == (danger ? Hit::TerminalClose
                                         : Hit::TerminalFullscreen);
        renderer_.fillRound(rectF(box), static_cast<float>(S(6)),
                            hot ? (danger ? theme_.dangerSoft : theme_.hover)
                                : theme_.surfaceAlt);
        drawTextIn(label, 10, false, box,
                   danger && hot ? theme_.danger : theme_.text, HAlign::Center,
                   VAlign::Middle, false, 500);
    };
    drawTerminalButton(terminalFullscreenButton_,
                       terminalFullscreen_ ? L"退出全" : L"全屏", false);
    drawTerminalButton(terminalClose_, L"×", true);
    if (terminalHostMenuOpen_ && !empty(terminalHostMenu_)) {
        RECT shadow = terminalHostMenu_;
        ::OffsetRect(&shadow, S(2), S(3));
        renderer_.fillRound(rectF(shadow), static_cast<float>(S(6)),
                            theme_.overlay);
        renderer_.fillRound(rectF(terminalHostMenu_), static_cast<float>(S(6)),
                            theme_.surface);
        renderer_.strokeRound(rectF(terminalHostMenu_), static_cast<float>(S(6)),
                              theme_.border, 1.0f);
        for (size_t i = 0; i < terminalHostMenuItems_.size(); ++i) {
            const auto& [row, hostId] = terminalHostMenuItems_[i];
            if (static_cast<int>(i) == terminalHostMenuHot_) {
                renderer_.fillRound(rectF(row), static_cast<float>(S(5)),
                                    theme_.hover);
            }
            std::wstring label;
            for (const auto& host : settings_.sshHosts) {
                if (host.id == hostId) {
                    label = core::toWide(host.name.empty() ? host.host : host.name);
                    break;
                }
            }
            RECT text = row;
            text.left += S(26);
            text.right -= S(10);
            drawTextIn(label, 10, false, text, theme_.text, HAlign::Left,
                       VAlign::Middle, false, 500);
            if (hostId == sshPanelHostId_) {
                RECT check = row;
                check.left += S(8);
                check.right = check.left + S(14);
                drawTextIn(L"\u2713", 10, false, check, theme_.accent,
                           HAlign::Center, VAlign::Middle, false, 700);
            }
        }
    }
    }
}

void AppWindow::terminalCellAt(POINT point, int& column, int& row) const {
    const D2D1_SIZE_F cell = const_cast<AppWindow*>(this)->terminalCellSize();
    const float x = static_cast<float>(point.x - terminalScreen_.left) / cell.width;
    const float y = static_cast<float>(point.y - terminalScreen_.top) / cell.height;
    column = std::clamp(static_cast<int>(x), 0, std::max(0, terminal_->columns() - 1));
    row = std::clamp(static_cast<int>(y), 0, std::max(0, terminal_->rows() - 1));
}

void AppWindow::updateTerminalSelection(POINT point, bool start) {
    if (!terminal_) return;
    int column = 0;
    int row = 0;
    terminalCellAt(point, column, row);
    if (start) {
        terminalSelStartCol_ = column;
        terminalSelStartRow_ = row;
        terminalSelEndCol_ = column;
        terminalSelEndRow_ = row;
        terminalHasSelection_ = false;
        terminalSelecting_ = true;
    } else {
        terminalSelEndCol_ = column;
        terminalSelEndRow_ = row;
        terminalHasSelection_ =
            row != terminalSelStartRow_ || column != terminalSelStartCol_;
    }
    ::InvalidateRect(hwnd_, &terminalScreen_, FALSE);
}

std::wstring AppWindow::terminalSelectedText() const {
    if (!terminal_ || !terminalHasSelection_) return {};
    int startCol = terminalSelStartCol_;
    int startRow = terminalSelStartRow_;
    int endCol = terminalSelEndCol_;
    int endRow = terminalSelEndRow_;
    if (startRow > endRow || (startRow == endRow && startCol > endCol)) {
        std::swap(startCol, endCol);
        std::swap(startRow, endRow);
    }
    std::wstring result;
    for (int y = startRow; y <= endRow; ++y) {
        std::wstring line;
        const int first = y == startRow ? startCol : 0;
        const int last = y == endRow ? endCol : terminal_->columns() - 1;
        for (int x = first; x <= last; ++x) {
            const auto& cell = terminal_->viewCell(x, y);
            if (!cell.text.empty()) line += cell.text;
        }
        while (!line.empty() && line.back() == L' ') line.pop_back();
        if (y > startRow) result += L"\r\n";
        result += line;
    }
    return result;
}

void AppWindow::copyTerminalSelection() {
    if (!terminal_) return;
    std::wstring text = terminalSelectedText();
    if (text.empty()) {
        for (int y = 0; y < terminal_->rows(); ++y) {
            std::wstring line;
            for (int x = 0; x < terminal_->columns(); ++x) {
                const auto& cell = terminal_->viewCell(x, y);
                if (!cell.text.empty()) line += cell.text;
            }
            while (!line.empty() && line.back() == L' ') line.pop_back();
            if (y > 0) text += L"\r\n";
            text += line;
        }
    }
    copyTextToClipboard(text);
    showToast(L"已复制终端内");
}

void AppWindow::scrollTerminal(int lines) {
    if (!terminal_) return;
    terminal_->scrollView(lines);
    terminalHasSelection_ = false;
    ::InvalidateRect(hwnd_, &terminalScreen_, FALSE);
}

void AppWindow::toggleSshMode() {
    if (sshRunning_.load()) {
        showToast(L"请先停止当前命令");
        return;
    }
    if (sshShellActive_) {
        ssh_.stopShell();
        sshShellActive_ = false;
    }
    sshShellMode_ = !sshShellMode_;
    showToast(sshShellMode_ ? L"已切换到持久 Shell" : L"已切换到命令模式");
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::sendSshShellInput() {
    if (edSshCommand_ == nullptr) return;
    const int index = static_cast<int>(
        comboSshPanelHost_ != nullptr ? ::SendMessageW(comboSshPanelHost_, CB_GETCURSEL, 0, 0)
                                      : -1);
    if (index < 0 || index >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先在设置中配置 SSH 主机");
        return;
    }
    const std::wstring command = trimWhitespace([this] {
        const int length = ::GetWindowTextLengthW(edSshCommand_);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edSshCommand_, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    }());
    if (command.empty()) return;
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    if (!sshShellActive_) {
        std::string startError;
        const HWND target = hwnd_;
        const auto onData = [target](const std::string& chunk, bool stderrStream) {
            auto* payload = new SshOutputPayload{chunk, stderrStream};
            if (!::PostMessageW(target, kSshOutputMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        };
        if (!ssh_.startShell(host.id, 100, 30, onData, startError)) {
            showToast(L"无法启动 SSH Shell" + core::toWide(startError));
            return;
        }
        sshShellActive_ = true;
        sshShellUtf8_.clear();
        sshShellAnsiState_ = 0;
        appendSshOutput(L"[Shell 已连接，cd / 环境变量会持续保留]\r\n");
    }
    std::string writeError;
    if (!ssh_.writeShell(core::toUtf8(command) + "\r", writeError)) {
        sshShellActive_ = false;
        showToast(L"Shell 写入失败" + core::toWide(writeError));
        return;
    }
    ::SetWindowTextW(edSshCommand_, L"");
    auto& history = sshHistory_[host.id];
    history.push_back(command);
    if (history.size() > 100) history.erase(history.begin());
    sshHistoryPos_ = history.size();
}

void AppWindow::runSshCommand() {
    if (sshShellMode_) {
        sendSshShellInput();
        return;
    }
    if (sshRunning_.load()) {
        showToast(L"SSH 命令正在运行");
        return;
    }
    if (edSshCommand_ == nullptr) return;
    const int index = static_cast<int>(
        comboSshPanelHost_ != nullptr ? ::SendMessageW(comboSshPanelHost_, CB_GETCURSEL, 0, 0)
                                      : -1);
    if (index < 0 || index >= static_cast<int>(settings_.sshHosts.size())) {
        showToast(L"请先在设置中配置 SSH 主机");
        return;
    }
    const std::wstring command = trimWhitespace([this] {
        const int length = ::GetWindowTextLengthW(edSshCommand_);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edSshCommand_, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    }());
    if (command.empty()) return;
    const domain::SshHost host = settings_.sshHosts[static_cast<size_t>(index)];
    if (sshWorker_.joinable()) sshWorker_.join();
    sshCancel_.store(false);
    sshRunning_.store(true);
    if (edSshCommand_ != nullptr) ::SetWindowTextW(edSshCommand_, L"");
    appendSshOutput(L"\r\n$ " + command + L"\r\n");
    auto& history = sshHistory_[host.id];
    history.push_back(command);
    if (history.size() > 100) history.erase(history.begin());
    sshHistoryPos_ = history.size();
    const HWND target = hwnd_;
    const std::string hostId = host.id;
    sshWorker_ = std::thread([this, target, hostId, command] {
        const auto onData = [target](const std::string& chunk, bool stderrStream) {
            auto* payload = new SshOutputPayload{chunk, stderrStream};
            if (!::PostMessageW(target, kSshOutputMessage, 0,
                                reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        };
        std::string output;
        std::string error;
        int exitCode = -1;
        const bool ok = ssh_.exec(hostId, core::toUtf8(command), 600, sshCancel_, onData,
                                  output, exitCode, error);
        auto* payload = new SshDonePayload{ok, exitCode, error};
        if (!::PostMessageW(target, kSshDoneMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    });
}

void AppWindow::stopSshCommand() {
    if (sshShellMode_) {
        ssh_.stopShell();
        sshShellActive_ = false;
        appendSshOutput(L"[Shell 已断开]\r\n");
        showToast(L"SSH Shell 已断开");
        ::InvalidateRect(hwnd_, &inspector_, FALSE);
        return;
    }
    if (!sshRunning_.load()) return;
    sshCancel_.store(true);
    showToast(L"正在停止 SSH 命令");
}

void AppWindow::clearSshOutput() {
    sshOutputText_.clear();
    if (edSshOutput_ != nullptr) ::SetWindowTextW(edSshOutput_, L"");
}

void AppWindow::appendSshOutput(const std::wstring& text) {
    if (text.empty()) return;
    sshOutputText_ += text;
    constexpr size_t kLimit = 2u * 1024u * 1024u;
    if (sshOutputText_.size() > kLimit) {
        sshOutputText_.erase(0, sshOutputText_.size() - kLimit);
    }
    if (edSshOutput_ == nullptr) return;
    sshComboUpdating_ = true;
    ::SetWindowTextW(edSshOutput_, sshOutputText_.c_str());
    sshComboUpdating_ = false;
    const int length = ::GetWindowTextLengthW(edSshOutput_);
    ::SendMessageW(edSshOutput_, EM_SETSEL, static_cast<WPARAM>(length),
                   static_cast<LPARAM>(length));
    ::SendMessageW(edSshOutput_, EM_SCROLLCARET, 0, 0);
}

void AppWindow::appendShellChunk(const std::string& chunk) {
    std::string clean;
    clean.reserve(chunk.size());
    for (const char byte : chunk) {
        const unsigned char c = static_cast<unsigned char>(byte);
        switch (sshShellAnsiState_) {
            case 1:
                if (c == '[') {
                    sshShellAnsiState_ = 2;
                } else if (c == ']') {
                    sshShellAnsiState_ = 3;
                } else if (c == '(' || c == ')' || c == '*' || c == '+') {
                    sshShellAnsiState_ = 4;
                } else if (c == 'P' || c == '^' || c == '_') {
                    sshShellAnsiState_ = 3;
                } else {
                    sshShellAnsiState_ = 0;
                }
                continue;
            case 2:
                if (c >= 0x40 && c <= 0x7e) sshShellAnsiState_ = 0;
                continue;
            case 3:
                if (c == 0x07) sshShellAnsiState_ = 0;
                else if (c == 0x1b) sshShellAnsiState_ = 5;
                continue;
            case 4:
                sshShellAnsiState_ = 0;
                continue;
            case 5:
                sshShellAnsiState_ = c == '\\' || c == 0x07 ? 0 : 3;
                continue;
            default:
                break;
        }
        if (c == 0x1b) {
            sshShellAnsiState_ = 1;
        } else if (c == '\r') {
            continue;
        } else if (c == '\n' || c == '\t' || (c >= 0x20 && c != 0x7f)) {
            clean.push_back(byte);
        }
    }
    if (!clean.empty()) appendShellText(clean);
}

void AppWindow::appendShellText(const std::string& bytes) {
    sshShellUtf8_ += bytes;
    std::wstring text;
    size_t index = 0;
    while (index < sshShellUtf8_.size()) {
        const unsigned char lead =
            static_cast<unsigned char>(sshShellUtf8_[index]);
        if (lead < 0x80) {
            text.push_back(static_cast<wchar_t>(lead));
            ++index;
            continue;
        }
        int need = 0;
        if ((lead & 0xE0) == 0xC0) need = 2;
        else if ((lead & 0xF0) == 0xE0) need = 3;
        else if ((lead & 0xF8) == 0xF0) need = 4;
        if (need == 0) {
            text.push_back(0xFFFD);
            ++index;
            continue;
        }
        if (index + static_cast<size_t>(need) > sshShellUtf8_.size()) break;
        uint32_t code = lead & (need == 2 ? 0x1F : need == 3 ? 0x0F : 0x07);
        bool valid = true;
        for (int i = 1; i < need; ++i) {
            const unsigned char c =
                static_cast<unsigned char>(sshShellUtf8_[index + static_cast<size_t>(i)]);
            if ((c & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            code = (code << 6) | (c & 0x3F);
        }
        if (!valid || (need == 2 && code < 0x80) ||
            (need == 3 && code < 0x800) ||
            (need == 4 && code < 0x10000) || code > 0x10FFFF ||
            (code >= 0xD800 && code <= 0xDFFF)) {
            text.push_back(0xFFFD);
            ++index;
            continue;
        }
        if (code <= 0xFFFF) {
            text.push_back(static_cast<wchar_t>(code));
        } else {
            code -= 0x10000;
            text.push_back(static_cast<wchar_t>(0xD800 + (code >> 10)));
            text.push_back(static_cast<wchar_t>(0xDC00 + (code & 0x3FF)));
        }
        index += static_cast<size_t>(need);
    }
    sshShellUtf8_.erase(0, index);
    if (!text.empty()) appendSshOutput(text);
}

void AppWindow::onSshOutput(LPARAM lParam) {
    std::unique_ptr<SshOutputPayload> payload(
        reinterpret_cast<SshOutputPayload*>(lParam));
    if (!payload) return;
    if (terminalOpen_ && terminal_) {
        terminal_->feed(payload->text);
        ::InvalidateRect(hwnd_, &terminalScreen_, FALSE);
        return;
    }
    appendShellChunk(payload->text);
}

void AppWindow::onSshDone(LPARAM lParam) {
    std::unique_ptr<SshDonePayload> payload(reinterpret_cast<SshDonePayload*>(lParam));
    sshRunning_.store(false);
    if (sshWorker_.joinable()) sshWorker_.join();
    if (!payload) return;
    if (!payload->error.empty()) {
        appendSshOutput(L"\r\n[" + core::toWide(payload->error) + L"]\r\n");
        showToast(L"SSH 命令失败" + core::toWide(payload->error));
    } else {
        appendSshOutput(L"\r\n[exit " + std::to_wstring(payload->exitCode) + L"]\r\n");
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::onSshTest(LPARAM lParam) {
    std::unique_ptr<SshTestPayload> payload(reinterpret_cast<SshTestPayload*>(lParam));
    sshTestPending_ = false;
    if (!payload) return;
    if (payload->trust) {
        if (payload->result.connected) {
            sshTestFingerprint_.clear();
            sshTestHostId_.clear();
            showToast(L"主机指纹已保");
        } else {
            showToast(L"保存指纹失败" + core::toWide(payload->result.error));
        }
        return;
    }
        sshTestFingerprint_ = payload->result.fingerprint;
        sshTestHostId_ = payload->hostId;
        if (!payload->trust) {
            for (auto& host : settings_.sshHosts) {
                if (host.id != payload->hostId) continue;
                if (host.keyboardCache != payload->keyboardCache) {
                    host.keyboardCache = payload->keyboardCache;
                    ssh_.setKeyboardCache(host.id, host.keyboardCache);
                    controller_->saveSettings(settings_);
                }
                break;
            }
        }
    if (payload->result.connected && payload->result.authenticated &&
        payload->result.hostKnown) {
        showToast(L"SSH 连接成功，主机指纹已校验");
    } else if (payload->result.connected && payload->result.authenticated) {
        showToast(L"认证成功，但主机指纹未保存：" +
                  core::toWide(payload->result.fingerprint));
    } else if (payload->result.hostMismatch) {
        showToast(L"主机指纹不匹配，已拒绝连");
    } else {
        showToast(L"SSH 测试失败" + core::toWide(payload->result.error));
    }
}

void AppWindow::onPortForwardStarted(LPARAM lParam) {
    std::unique_ptr<PortForwardPayload> payload(
        reinterpret_cast<PortForwardPayload*>(lParam));
    if (!payload) return;
    if (!payload->ok) {
        showToast(L"端口转发失败：" + core::toWide(payload->error));
        return;
    }
    showToast(L"端口转发已启动：127.0.0.1:" +
              std::to_wstring(payload->localPort));
    openPortForward(payload->localPort);
    ::InvalidateRect(hwnd_, &remoteWorkspace_, FALSE);
}

void AppWindow::sshHistory(bool backward) {
    auto it = sshHistory_.find(sshPanelHostId_);
    if (it == sshHistory_.end() || it->second.empty() || edSshCommand_ == nullptr) return;
    auto& history = it->second;
    if (backward) {
        if (sshHistoryPos_ > 0) --sshHistoryPos_;
    } else if (sshHistoryPos_ < history.size()) {
        ++sshHistoryPos_;
    }
    const std::wstring text =
        sshHistoryPos_ < history.size() ? history[sshHistoryPos_] : std::wstring();
    ::SetWindowTextW(edSshCommand_, text.c_str());
    const int length = static_cast<int>(text.size());
    ::SendMessageW(edSshCommand_, EM_SETSEL, static_cast<WPARAM>(length),
                   static_cast<LPARAM>(length));
}

}  // namespace ui
