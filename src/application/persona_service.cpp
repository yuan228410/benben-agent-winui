#include "application/persona_service.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>

#include "core/strings.hpp"
#include "core/utf8.hpp"

namespace application {
namespace {

std::string makeId(const char* prefix) {
    const int64_t stamp =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    static int counter = 0;
    return std::string(prefix) + std::to_string(stamp) + "_" +
           std::to_string(++counter);
}

std::string normalizePath(const std::string& path) {
    if (path.empty()) return {};
    std::error_code ec;
    const std::filesystem::path input(core::toWide(path));
    std::filesystem::path normalized = std::filesystem::weakly_canonical(input, ec);
    if (ec) {
        normalized = std::filesystem::absolute(input, ec);
    }
    if (ec) return path;
    return core::toUtf8(normalized.wstring());
}

std::string pathName(const std::string& path) {
    const std::wstring full = core::toWide(path);
    const size_t slash = full.find_last_of(L"\\/");
    return core::toUtf8(slash == std::wstring::npos ? full : full.substr(slash + 1));
}

std::string normalizeRemoteRoot(std::string root) {
    root = core::trimAscii(root);
    if (root.empty()) return {};
    if (root.front() != '/') root.insert(root.begin(), '/');
    while (root.size() > 1 && root.back() == '/') root.pop_back();
    return root;
}

}  // namespace

PersonaService::PersonaService(PersonaRepository& repository) : repository_(repository) {}

bool PersonaService::loadOrCreate(const std::string& defaultWorkspacePath,
                                  std::string& error) {
    error.clear();
    domain::PersonaCatalog loaded;
    if (repository_.load(loaded, error)) {
        catalog_ = std::move(loaded);
        auto active = std::find_if(
            catalog_.personas.begin(), catalog_.personas.end(),
            [&](const domain::Persona& persona) {
                return persona.id == catalog_.activePersonaId;
            });
        if (active == catalog_.personas.end()) {
            const auto defaultPersona = std::find_if(
                catalog_.personas.begin(), catalog_.personas.end(),
                [](const domain::Persona& persona) {
                    return persona.kind == domain::PersonaKind::Default;
                });
            catalog_.activePersonaId =
                defaultPersona != catalog_.personas.end()
                    ? defaultPersona->id
                    : catalog_.personas.front().id;
        }
    } else {
        catalog_ = {};
        error.clear();
    }
    if (catalog_.personas.empty()) {
        catalog_.personas.push_back(makeDefaultPersona(defaultWorkspacePath));
        catalog_.activePersonaId = "default";
    }
    for (auto& persona : catalog_.personas) {
        if (persona.kind == domain::PersonaKind::Default &&
            persona.toolPolicy.blockedTools.empty()) {
            persona.toolPolicy.blockedTools = defaultPersonaBlockedTools();
        }
        normalize(persona);
    }
    return save(error);
}

bool PersonaService::save(std::string& error) const {
    return repository_.save(catalog_, error);
}

const domain::Persona* PersonaService::activePersona() const {
    return findPersona(catalog_.activePersonaId);
}

domain::Persona* PersonaService::activePersona() {
    for (auto& persona : catalog_.personas) {
        if (persona.id == catalog_.activePersonaId) return &persona;
    }
    return nullptr;
}

const domain::Persona* PersonaService::findPersona(const std::string& id) const {
    for (const auto& persona : catalog_.personas) {
        if (persona.id == id) return &persona;
    }
    return nullptr;
}

const domain::Workspace* PersonaService::activeWorkspace() const {
    const domain::Persona* persona = activePersona();
    if (persona == nullptr) return nullptr;
    for (const auto& workspace : persona->workspaces) {
        if (workspace.id == persona->lastWorkspaceId) return &workspace;
    }
    return persona->workspaces.empty() ? nullptr : &persona->workspaces.front();
}

domain::Workspace* PersonaService::activeWorkspace() {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) return nullptr;
    for (auto& workspace : persona->workspaces) {
        if (workspace.id == persona->lastWorkspaceId) return &workspace;
    }
    return persona->workspaces.empty() ? nullptr : &persona->workspaces.front();
}

std::string PersonaService::activeWorkspacePath() const {
    const domain::Workspace* workspace = activeWorkspace();
    return workspace == nullptr ? std::string() : workspace->path;
}

bool PersonaService::setActivePersona(const std::string& id) {
    if (findPersona(id) == nullptr || id == catalog_.activePersonaId) return false;
    catalog_.activePersonaId = id;
    return true;
}

bool PersonaService::setActiveWorkspace(const std::string& id) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) return false;
    for (const auto& workspace : persona->workspaces) {
        if (workspace.id == id) {
            if (persona->lastWorkspaceId == id) return false;
            persona->lastWorkspaceId = id;
            return true;
        }
    }
    return false;
}

bool PersonaService::addWorkspace(const std::string& name, const std::string& path,
                                  std::string& error) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) {
        error = "no active persona";
        return false;
    }
    const std::string normalized = normalizePath(path);
    if (normalized.empty()) {
        error = "workspace path is empty";
        return false;
    }
    for (auto& workspace : persona->workspaces) {
        if (core::lowerAscii(workspace.path) == core::lowerAscii(normalized)) {
            persona->lastWorkspaceId = workspace.id;
            return save(error);
        }
    }
    domain::Workspace workspace;
    workspace.id = makeId("w");
    workspace.name = core::trimAscii(name).empty() ? pathName(normalized) : name;
    workspace.path = normalized;
    persona->workspaces.push_back(workspace);
    persona->lastWorkspaceId = workspace.id;
    return save(error);
}

bool PersonaService::addRemoteWorkspace(const std::string& name,
                                        const std::string& hostId,
                                        const std::string& remoteRoot,
                                        std::string& error) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) {
        error = "no active persona";
        return false;
    }
    if (hostId.empty()) {
        error = "SSH 主机为空";
        return false;
    }
    const std::string root = normalizeRemoteRoot(remoteRoot);
    if (root.empty()) {
        error = "远程路径为空";
        return false;
    }
    const std::string key = domain::remoteWorkspaceKey(hostId, root);
    for (auto& workspace : persona->workspaces) {
        if (workspace.isRemote() && workspace.path == key) {
            persona->lastWorkspaceId = workspace.id;
            return save(error);
        }
    }
    domain::Workspace workspace;
    workspace.id = makeId("w");
    workspace.name = core::trimAscii(name).empty() ? root : name;
    workspace.kind = domain::WorkspaceKind::Remote;
    workspace.hostId = hostId;
    workspace.remoteRoot = root;
    workspace.path = key;
    persona->workspaces.push_back(std::move(workspace));
    persona->lastWorkspaceId = persona->workspaces.back().id;
    return save(error);
}

bool PersonaService::removeWorkspace(const std::string& id, std::string& error) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) {
        error = "no active persona";
        return false;
    }
    auto found = std::find_if(persona->workspaces.begin(), persona->workspaces.end(),
                              [&](const domain::Workspace& workspace) {
                                  return workspace.id == id;
                              });
    if (found == persona->workspaces.end()) {
        error = "workspace not found";
        return false;
    }
    const bool active = persona->lastWorkspaceId == id;
    persona->workspaces.erase(found);
    if (active) {
        persona->lastWorkspaceId =
            persona->workspaces.empty() ? std::string() : persona->workspaces.front().id;
    }
    return save(error);
}

bool PersonaService::renameWorkspace(const std::string& id, const std::string& name,
                                     std::string& error) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) {
        error = "no active persona";
        return false;
    }
    for (auto& workspace : persona->workspaces) {
        if (workspace.id == id) {
            workspace.name = core::trimAscii(name);
            return save(error);
        }
    }
    error = "workspace not found";
    return false;
}

bool PersonaService::createCustom(const std::string& name,
                                  const std::string& workspacePath,
                                  std::string& id, std::string& error) {
    domain::Persona persona;
    persona.id = makeId("p");
    persona.kind = domain::PersonaKind::Custom;
    persona.name = core::trimAscii(name);
    if (persona.name.empty()) persona.name = "新人设";
    persona.tagline = "自定义人设";
    persona.avatar = core::toUtf8(core::toWide(persona.name).substr(0, 1));
    persona.color = "#4C8DFF";
    persona.greeting = "你好，我是" + persona.name + "。";
    persona.systemPrompt = "你是" + persona.name + "，请根据用户的目标提供帮助。";
    persona.behaviorRules =
        "1. 先理解目标再行动。\n"
        "2. 使用工具验证结果。\n"
        "3. 不编造执行结果。\n"
        "4. 默认使用中文。";
    persona.toolPolicy.enabledToolPacks = {"core"};
    if (!workspacePath.empty()) {
        domain::Workspace workspace;
        workspace.id = "default";
        workspace.name = "我的空间";
        workspace.path = normalizePath(workspacePath);
        persona.workspaces.push_back(std::move(workspace));
        persona.lastWorkspaceId = "default";
    }
    id = persona.id;
    catalog_.personas.push_back(std::move(persona));
    catalog_.activePersonaId = id;
    normalize(catalog_.personas.back());
    return save(error);
}

bool PersonaService::createFromPreset(const PersonaPreset& preset,
                                      const std::string& workspacePath,
                                      std::string& id, std::string& error) {
    domain::Persona persona =
        makePersonaFromPreset(preset, makeId("p"), normalizePath(workspacePath));
    id = persona.id;
    catalog_.personas.push_back(std::move(persona));
    catalog_.activePersonaId = id;
    return save(error);
}

bool PersonaService::movePersona(const std::string& id, int delta,
                                 std::string& error) {
    auto found = std::find_if(catalog_.personas.begin(), catalog_.personas.end(),
                              [&](const domain::Persona& persona) {
                                  return persona.id == id;
                              });
    if (found == catalog_.personas.end() || delta == 0) {
        error = "persona not found";
        return false;
    }
    const ptrdiff_t index = found - catalog_.personas.begin();
    const ptrdiff_t target =
        std::clamp<ptrdiff_t>(index + delta, 0,
                              static_cast<ptrdiff_t>(catalog_.personas.size()) - 1);
    if (target == index) return true;
    std::iter_swap(catalog_.personas.begin() + index,
                   catalog_.personas.begin() + target);
    return save(error);
}

bool PersonaService::moveWorkspace(const std::string& id, int delta,
                                   std::string& error) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr || delta == 0) {
        error = "no active persona";
        return false;
    }
    auto found = std::find_if(persona->workspaces.begin(), persona->workspaces.end(),
                              [&](const domain::Workspace& workspace) {
                                  return workspace.id == id;
                              });
    if (found == persona->workspaces.end()) {
        error = "workspace not found";
        return false;
    }
    const ptrdiff_t index = found - persona->workspaces.begin();
    const ptrdiff_t target = std::clamp<ptrdiff_t>(
        index + delta, 0, static_cast<ptrdiff_t>(persona->workspaces.size()) - 1);
    if (target == index) return true;
    std::iter_swap(persona->workspaces.begin() + index,
                   persona->workspaces.begin() + target);
    return save(error);
}

bool PersonaService::deletePersona(const std::string& id, std::string& error) {
    const domain::PersonaCatalog before = catalog_;
    auto found = std::find_if(catalog_.personas.begin(), catalog_.personas.end(),
                              [&](const domain::Persona& persona) {
                                  return persona.id == id;
                              });
    if (found == catalog_.personas.end()) {
        error = "persona not found";
        return false;
    }
    if (found->kind == domain::PersonaKind::Default) {
        error = "default persona cannot be deleted";
        return false;
    }
    catalog_.personas.erase(found);
    if (catalog_.activePersonaId == id) {
        const auto defaultPersona = std::find_if(
            catalog_.personas.begin(), catalog_.personas.end(),
            [](const domain::Persona& persona) {
                return persona.kind == domain::PersonaKind::Default;
            });
        catalog_.activePersonaId =
            defaultPersona != catalog_.personas.end()
                ? defaultPersona->id
                : catalog_.personas.front().id;
    }
    if (!save(error)) {
        catalog_ = before;
        return false;
    }
    return true;
}

bool PersonaService::duplicatePersona(const std::string& id, std::string& newId,
                                      std::string& error) {
    const domain::PersonaCatalog before = catalog_;
    const domain::Persona* source = findPersona(id);
    if (source == nullptr) {
        error = "persona not found";
        return false;
    }
    domain::Persona copy = *source;
    copy.id = makeId("p");
    copy.kind = domain::PersonaKind::Custom;
    copy.name = source->name + " 副本";
    copy.pinnedSessionIds.clear();
    copy.lastSessionId.clear();
    for (auto& workspace : copy.workspaces) workspace.lastSessionId.clear();
    normalize(copy);
    newId = copy.id;
    catalog_.personas.push_back(std::move(copy));
    catalog_.activePersonaId = newId;
    if (!save(error)) {
        catalog_ = before;
        return false;
    }
    return true;
}

bool PersonaService::importPersona(const domain::Persona& persona,
                                   std::string& newId, std::string& error) {
    const domain::PersonaCatalog before = catalog_;
    domain::Persona imported = persona;
    imported.id = makeId("p");
    imported.kind = domain::PersonaKind::Custom;
    imported.pinnedSessionIds.clear();
    imported.lastSessionId.clear();
    for (auto& workspace : imported.workspaces) workspace.lastSessionId.clear();
    normalize(imported);
    newId = imported.id;
    catalog_.personas.push_back(std::move(imported));
    catalog_.activePersonaId = newId;
    if (!save(error)) {
        catalog_ = before;
        return false;
    }
    return true;
}

bool PersonaService::resetDefaultPersona(const std::string& workspacePath,
                                         std::string& error) {
    domain::Persona* persona = nullptr;
    for (auto& entry : catalog_.personas) {
        if (entry.kind == domain::PersonaKind::Default) {
            persona = &entry;
            break;
        }
    }
    if (persona == nullptr) {
        persona = &ensureDefault(workspacePath);
    }
    const std::vector<domain::Workspace> workspaces = persona->workspaces;
    const std::string lastWorkspaceId = persona->lastWorkspaceId;
    const std::string lastSessionId = persona->lastSessionId;
    domain::Persona reset = makeDefaultPersona(workspacePath);
    reset.workspaces = workspaces;
    reset.lastWorkspaceId = lastWorkspaceId;
    reset.lastSessionId = lastSessionId;
    *persona = std::move(reset);
    return save(error);
}

bool PersonaService::updateActivePersona(const domain::Persona& persona,
                                         std::string& error) {
    const domain::PersonaCatalog before = catalog_;
    domain::Persona* current = activePersona();
    if (current == nullptr) {
        error = "no active persona";
        return false;
    }
    const std::vector<domain::Workspace> workspaces = current->workspaces;
    const std::string lastWorkspaceId = current->lastWorkspaceId;
    const std::string lastSessionId = current->lastSessionId;
    *current = persona;
    current->id = catalog_.activePersonaId;
    current->workspaces = workspaces;
    current->lastWorkspaceId = lastWorkspaceId;
    current->lastSessionId = lastSessionId;
    normalize(*current);
    if (!save(error)) {
        catalog_ = before;
        return false;
    }
    return true;
}

void PersonaService::touchSession(const std::string& workspaceId,
                                  const std::string& sessionId) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) return;
    persona->lastSessionId = sessionId;
    for (auto& workspace : persona->workspaces) {
        if (workspace.id == workspaceId) {
            workspace.lastSessionId = sessionId;
            break;
        }
    }
}

bool PersonaService::isSessionPinned(const std::string& sessionId) const {
    const domain::Persona* persona = activePersona();
    if (persona == nullptr || sessionId.empty()) return false;
    return std::find(persona->pinnedSessionIds.begin(),
                     persona->pinnedSessionIds.end(),
                     sessionId) != persona->pinnedSessionIds.end();
}

bool PersonaService::toggleSessionPin(const std::string& sessionId, bool& pinned,
                                      std::string& error) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr || sessionId.empty()) {
        error = "no active persona";
        return false;
    }
    auto found = std::find(persona->pinnedSessionIds.begin(),
                           persona->pinnedSessionIds.end(), sessionId);
    if (found == persona->pinnedSessionIds.end()) {
        persona->pinnedSessionIds.push_back(sessionId);
        pinned = true;
    } else {
        persona->pinnedSessionIds.erase(found);
        pinned = false;
    }
    return save(error);
}

bool PersonaService::pinSession(const std::string& personaId,
                                const std::string& sessionId, std::string& error) {
    domain::Persona* persona = nullptr;
    for (auto& entry : catalog_.personas) {
        if (entry.id == personaId) {
            persona = &entry;
            break;
        }
    }
    if (persona == nullptr || sessionId.empty()) {
        error = "persona not found";
        return false;
    }
    if (std::find(persona->pinnedSessionIds.begin(),
                  persona->pinnedSessionIds.end(),
                  sessionId) == persona->pinnedSessionIds.end()) {
        persona->pinnedSessionIds.push_back(sessionId);
    }
    return save(error);
}

bool PersonaService::unpinSession(const std::string& sessionId,
                                  std::string& error) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) {
        error = "no active persona";
        return false;
    }
    persona->pinnedSessionIds.erase(
        std::remove(persona->pinnedSessionIds.begin(),
                    persona->pinnedSessionIds.end(), sessionId),
        persona->pinnedSessionIds.end());
    return save(error);
}

domain::Persona& PersonaService::ensureDefault(const std::string& workspacePath) {
    auto found = std::find_if(catalog_.personas.begin(), catalog_.personas.end(),
                              [](const domain::Persona& persona) {
                                  return persona.kind == domain::PersonaKind::Default;
                              });
    if (found != catalog_.personas.end()) return *found;
    catalog_.personas.push_back(makeDefaultPersona(workspacePath));
    return catalog_.personas.back();
}

void PersonaService::normalize(domain::Persona& persona) const {
    if (persona.id.empty()) persona.id = makeId("p");
    if (persona.name.empty()) persona.name = "未命名";
    if (persona.color.empty()) persona.color = "#4C8DFF";
    if (persona.avatar.empty()) {
        persona.avatar = core::toUtf8(core::toWide(persona.name).substr(0, 1));
    }
    std::vector<std::string> packs;
    const auto addPack = [&](const std::string& pack) {
        if (pack != "core" && pack != "coding" && pack != "ops" &&
            pack != "remote" && pack != "life") {
            return;
        }
        if (std::find(packs.begin(), packs.end(), pack) == packs.end()) {
            packs.push_back(pack);
        }
    };
    for (const auto& pack : persona.toolPolicy.enabledToolPacks) addPack(pack);
    if (packs.empty()) {
        if (persona.kind == domain::PersonaKind::Default) {
            addPack("core");
        } else {
            const auto all = allToolPacks();
            for (const auto& pack : all) addPack(pack);
        }
    }
    if (std::find(packs.begin(), packs.end(), "core") == packs.end()) {
        packs.insert(packs.begin(), "core");
    }
    persona.toolPolicy.enabledToolPacks = std::move(packs);
    std::vector<domain::Workspace> unique;
    for (auto& workspace : persona.workspaces) {
        if (workspace.isRemote()) {
            workspace.remoteRoot = normalizeRemoteRoot(workspace.remoteRoot);
            if (workspace.hostId.empty() || workspace.remoteRoot.empty()) continue;
            workspace.path =
                domain::remoteWorkspaceKey(workspace.hostId, workspace.remoteRoot);
        } else {
            workspace.path = normalizePath(workspace.path);
            if (workspace.path.empty()) continue;
        }
        if (workspace.id.empty()) workspace.id = makeId("w");
        if (workspace.name.empty()) workspace.name = pathName(workspace.path);
        const bool duplicate =
            std::any_of(unique.begin(), unique.end(),
                        [&](const domain::Workspace& existing) {
                            return core::lowerAscii(existing.path) ==
                                   core::lowerAscii(workspace.path);
                        });
        if (!duplicate) unique.push_back(std::move(workspace));
    }
    persona.workspaces = std::move(unique);
    const auto active = std::find_if(
        persona.workspaces.begin(), persona.workspaces.end(),
        [&](const domain::Workspace& workspace) {
            return workspace.id == persona.lastWorkspaceId;
        });
    if (active == persona.workspaces.end()) {
        persona.lastWorkspaceId =
            persona.workspaces.empty() ? std::string() : persona.workspaces.front().id;
    }
}

domain::PersonaToolPolicy composeTaskToolPolicy(
    const domain::PersonaToolPolicy& base,
    const std::vector<std::string>& taskAllowedTools) {
    domain::PersonaToolPolicy result = base;
    if (taskAllowedTools.empty()) return result;
    if (base.allowedTools.empty()) {
        result.allowedTools = taskAllowedTools;
        return result;
    }
    result.allowedTools.clear();
    for (const auto& name : taskAllowedTools) {
        if (std::find(base.allowedTools.begin(), base.allowedTools.end(), name) !=
            base.allowedTools.end()) {
            result.allowedTools.push_back(name);
        }
    }
    return result;
}

}  // namespace application
