#include "ui/app_window.hpp"
#include "ui/app_window_internal.hpp"

namespace ui {

void AppWindow::paintSettings() {
    squareButtons_ = true;
    renderer_.setSquareMode(true);
    renderer_.fill(rectF(client_), theme_.overlay);
    renderer_.fillRound(rectF(settingsCard_), static_cast<float>(S(14)), theme_.surface);
    renderer_.strokeRound(rectF(settingsCard_), static_cast<float>(S(14)), theme_.border,
                          1.0f);

    const int pad = S(28);
    const int contentAreaLeft = settingsCard_.left + pad + S(176) + S(32);
    const int contentAreaRight = settingsCard_.right - S(24);
    const int fieldLeft = contentAreaLeft;
    const int fieldRight = contentAreaRight;
    const int connectionLeftWidth = (fieldRight - fieldLeft) * 46 / 100;
    const int leftRight = fieldLeft + connectionLeftWidth;
    const int rightLeft = leftRight + S(28);
    const RECT navPanel =
        R(settingsCard_.left + S(12), settingsCard_.top + S(12),
          settingsCard_.left + pad + S(176) + S(20), settingsCard_.bottom - S(12));
    renderer_.fillRound(rectF(navPanel), static_cast<float>(S(12)),
                        theme_.surface);
    renderer_.strokeRound(rectF(navPanel), static_cast<float>(S(12)),
                          theme_.border, 1.0f);
    drawTextIn(L"设置", 18, false,
               R(settingsCard_.left + pad, settingsCard_.top + S(22),
                 navPanel.right - S(16), settingsCard_.top + S(50)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);
    renderer_.fillRound(rectF(settingsClose_), static_cast<float>(S(8)),
                        hot_ == Hit::SettingsClose ? theme_.hover : theme_.surface);
    drawTextIn(L"\u00D7", 18, false, settingsClose_,
               hot_ == Hit::SettingsClose ? theme_.text : theme_.subtext,
               HAlign::Center, VAlign::Middle);

    const auto drawTab = [&](const RECT& tab, const wchar_t* label, bool active,
                             bool hover) {
        if (hover && !active) {
            renderer_.fillRound(rectF(tab), static_cast<float>(S(8)), theme_.hover);
        }
        if (active) {
            renderer_.fillRound(rectF(tab), static_cast<float>(S(8)), theme_.accentSoft);
            renderer_.fill(rectF(R(tab.left, tab.top + S(7), tab.left + S(3),
                                   tab.bottom - S(7))),
                           theme_.accent);
        }
        drawTextIn(label, 13, false,
                   R(tab.left + S(14), tab.top, tab.right - S(14), tab.bottom),
                   active ? theme_.accent : theme_.text, HAlign::Left, VAlign::Middle,
                   false, active ? 600 : 400);
    };
    drawTab(settingsTabPersona_, L"人设", settingsTab_ == 0,
            hot_ == Hit::SettingsTab0);
    drawTab(settingsTabConnection_, L"连接", settingsTab_ == 1,
            hot_ == Hit::SettingsTab1);
    drawTab(settingsTabTools_, L"工具", settingsTab_ == 2,
            hot_ == Hit::SettingsTab2);
    drawTab(settingsTabSkills_, L"技能", settingsTab_ == 3,
            hot_ == Hit::SettingsTab3);
    drawTab(settingsTabMcp_, L"MCP", settingsTab_ == 4,
            hot_ == Hit::SettingsTab4);
    drawTab(settingsTabMemory_, L"记忆", settingsTab_ == 5,
            hot_ == Hit::SettingsTab5);
    drawTab(settingsTabSchedule_, L"定时", settingsTab_ == 6,
            hot_ == Hit::SettingsTab6);
    drawTab(settingsTabSsh_, L"SSH", settingsTab_ == 7,
            hot_ == Hit::SettingsTab7);
    drawTab(settingsTabLog_, L"日志", settingsTab_ == 8,
            hot_ == Hit::SettingsTab8);
    drawTab(settingsTabAppearance_, L"外观", settingsTab_ == 9,
            hot_ == Hit::SettingsTab9);
    drawTab(settingsTabSubagent_, L"子代理", settingsTab_ == 10,
            hot_ == Hit::SettingsTab10);
    drawTab(settingsTabComputer_, L"电脑", settingsTab_ == 11,
            hot_ == Hit::SettingsTab11);

    const wchar_t* tabTitles[] = {L"人设",         L"连接与模型", L"工具与插件",
                                  L"技能",         L"MCP 服务",   L"记忆",
                                  L"定时任务",     L"SSH 主机",   L"运行日志",
                                  L"外观",         L"子代理",     L"电脑控制"};
    const int tabIndex = std::clamp(settingsTab_, 0, 11);
    drawTextIn(tabTitles[tabIndex], 18, false,
               R(fieldLeft, settingsCard_.top + S(20), fieldRight,
                 settingsCard_.top + S(52)),
               theme_.text, HAlign::Left, VAlign::Middle, false, 600);

    const auto fieldLabelText = [&](const RECT& field, const wchar_t* label) {
        drawTextIn(label, 11, false,
                   R(field.left, field.top - S(22), field.right, field.top - S(4)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, false, 600);
    };
    const auto fieldLabel = [&](const RECT& field, const wchar_t* label) {
        fieldLabelText(field, label);
        renderer_.fillRound(rectF(field), static_cast<float>(S(8)), theme_.surface);
        renderer_.strokeRound(rectF(field), static_cast<float>(S(8)), theme_.border, 1.0f);
    };
    const auto fieldBox = [&](const RECT& field) {
        renderer_.fillRound(rectF(field), static_cast<float>(S(8)), theme_.surface);
        renderer_.strokeRound(rectF(field), static_cast<float>(S(8)), theme_.border, 1.0f);
    };

    if (settingsTab_ == 9) {
        drawTextIn(L"点击主题立即预览，保存后写入配置", 11, false,
                   R(fieldLeft, settingsCard_.top + S(60), fieldRight,
                     settingsCard_.top + S(82)),
                   theme_.subtext, HAlign::Left, VAlign::Middle);
        const auto& definitions = themeCatalog();
        const std::string selectedId =
            themeDraftId_.empty() ? settings_.themeId : themeDraftId_;
        for (size_t i = 0; i < definitions.size() &&
                           i < settingsThemeCards_.size();
             ++i) {
            const ThemeDefinition& definition = definitions[i];
            const Theme& colors = definition.colors;
            const RECT card = settingsThemeCards_[i];
            const bool selected = definition.id == selectedId;
            renderer_.fillRound(rectF(card), static_cast<float>(S(10)),
                                colors.surface);
            renderer_.strokeRound(rectF(card), static_cast<float>(S(10)),
                                  selected ? theme_.accent : colors.border,
                                  selected ? 2.0f : 1.0f);
            drawTextIn(definition.name, 14, false,
                       R(card.left + S(14), card.top + S(10), card.right - S(14),
                         card.top + S(34)),
                       colors.text, HAlign::Left, VAlign::Middle, false, 600);
            drawTextIn(definition.dark ? L"深色" : L"浅色", 10, false,
                       R(card.left + S(14), card.top + S(34), card.right - S(14),
                         card.top + S(54)),
                       colors.subtext, HAlign::Left, VAlign::Middle);
            const int swatchTop = card.bottom - S(30);
            const int swatchSize = S(18);
            const int swatchLeft = card.left + S(14);
            renderer_.fillRound(rectF(R(swatchLeft, swatchTop,
                                        swatchLeft + swatchSize,
                                        swatchTop + swatchSize)),
                                static_cast<float>(S(4)), colors.bg);
            renderer_.strokeRound(rectF(R(swatchLeft, swatchTop,
                                          swatchLeft + swatchSize,
                                          swatchTop + swatchSize)),
                                  static_cast<float>(S(4)), colors.border, 1.0f);
            renderer_.fillRound(rectF(R(swatchLeft + S(24), swatchTop,
                                        swatchLeft + S(24) + swatchSize,
                                        swatchTop + swatchSize)),
                                static_cast<float>(S(4)), colors.accent);
            renderer_.fillRound(rectF(R(swatchLeft + S(48), swatchTop,
                                        swatchLeft + S(48) + swatchSize,
                                        swatchTop + swatchSize)),
                                static_cast<float>(S(4)), colors.surfaceAlt);
            if (selected) {
                drawTextIn(L"当前", 10, false,
                           R(card.right - S(58), card.top + S(10),
                             card.right - S(14), card.top + S(30)),
                           theme_.accent, HAlign::Right, VAlign::Middle, false,
                           600);
            }
        }
    } else if (settingsTab_ == 10) {
        drawTextIn(L"这里配置全局 Profile 与运行参数；是否允许子代理在「人设」中勾选。启用推荐只打开 explore/review。",
                   11, false, settingsSubagentHint_, theme_.subtext,
                   HAlign::Left, VAlign::Middle);
        drawButton(settingsSubagentEnable_, L"推荐 Profile", 0, true,
                   hot_ == Hit::SettingsSubagentEnable);
        drawButton(settingsSubagentReload_, L"重新加载", 1, true,
                   hot_ == Hit::SettingsSubagentReload);
        drawButton(settingsSubagentJsonToggle_,
                   subagentJsonView_ ? L"可视化" : L"高级 JSON", 1, true,
                   hot_ == Hit::SettingsSubagentJsonToggle);
        drawButton(settingsSubagentSave_, L"保存", 0, true,
                   hot_ == Hit::SettingsSubagentSave);
        if (subagentJsonView_) {
            renderer_.fillRound(rectF(settingsSubagentEditor_),
                                static_cast<float>(S(8)), theme_.surfaceAlt);
            renderer_.strokeRound(rectF(settingsSubagentEditor_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
        } else {
            fieldLabelText(settingsSubagentMaxConcurrent_, L"并发");
            fieldLabelText(settingsSubagentQueue_, L"队列");
            fieldLabelText(settingsSubagentTimeout_, L"超时秒");
            fieldLabelText(settingsSubagentMaxSteps_, L"最大步数");
            fieldLabelText(settingsSubagentMaxFanout_, L"单轮派发");
            fieldLabelText(settingsSubagentContext_, L"上下文");
            fieldLabelText(settingsSubagentProfiles_, L"Profile 列表");
            fieldLabelText(settingsSubagentProfileName_, L"Profile 名称");
            fieldLabelText(settingsSubagentProfileModel_, L"模型覆盖");
            fieldLabelText(settingsSubagentProfileTimeout_, L"超时秒");
            fieldLabelText(settingsSubagentProfileSteps_, L"最大步数");
            fieldLabelText(settingsSubagentProfilePrompt_, L"Profile 提示词");
            drawButton(settingsSubagentProfileNew_, L"新建", 1, true,
                       hot_ == Hit::SettingsSubagentProfileNew);
            drawButton(settingsSubagentProfileDelete_, L"删除", 2,
                       subagentProfileIndex_ >= 0 &&
                           subagentProfileIndex_ <
                               static_cast<int>(subagentDraft_.profiles.size()),
                       hot_ == Hit::SettingsSubagentProfileDelete);
            drawButton(settingsSubagentProfileTools_, L"只读工具", 1,
                       subagentProfileIndex_ >= 0 &&
                           subagentProfileIndex_ <
                               static_cast<int>(subagentDraft_.profiles.size()),
                       hot_ == Hit::SettingsSubagentProfileTools);
        }
    } else if (settingsTab_ == 0) {
        fieldLabelText(settingsPersonaCombo_, L"人设");
        drawButton(settingsPersonaNew_, L"新建", 1, true,
                   hot_ == Hit::SettingsNewPersona);
        drawButton(settingsPersonaDelete_, L"删除", 2,
                   activePersona() != nullptr &&
                       activePersona()->kind != domain::PersonaKind::Default,
                   hot_ == Hit::SettingsDeletePersona);
        drawButton(settingsPersonaReset_, L"恢复默认", 2,
                   activePersona() != nullptr &&
                       activePersona()->kind == domain::PersonaKind::Default,
                   hot_ == Hit::SettingsResetPersona);
        fieldLabel(settingsPersonaName_, L"名称");
        fieldLabel(settingsPersonaTagline_, L"说明");
        fieldLabel(settingsPersonaAvatar_, L"头像");
        fieldLabel(settingsPersonaColor_, L"颜色");
        drawButton(settingsPersonaColorPick_, L"", 1, true,
                   hot_ == Hit::SettingsPersonaColorPick);
        fieldLabel(settingsPersonaGreeting_, L"开场白");
        fieldLabel(settingsPersonaPlanTools_, L"计划模式工具（空=默认只读）");
        fieldLabel(settingsPersonaTools_, L"工具选择（点击选择）");
        fieldLabel(settingsPersonaSkills_, L"技能白名单（空=全部）");
        fieldLabel(settingsPersonaMcp_, L"MCP 白名单（空=全部）");
        drawButton(settingsPersonaPlanToolsPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaPlanToolsPick);
        drawButton(settingsPersonaToolsPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaToolsPick);
        drawButton(settingsPersonaSkillsPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaSkillsPick);
        drawButton(settingsPersonaMcpPick_, L"选择", 1, true,
                   hot_ == Hit::SettingsPersonaMcpPick);
        fieldLabel(settingsPersonaPrompt_, L"System Prompt");
        fieldLabel(settingsPersonaRules_, L"行为规则");
    } else if (settingsTab_ == 1) {
        fieldLabelText(settingsProvider_, L"供应商");
        fieldLabelText(settingsProviderName_, L"名称");
        fieldBox(settingsProviderName_);
        drawButton(settingsNewProvider_, L"新增", 1, true,
                   hot_ == Hit::SettingsNewProvider);
        drawButton(settingsDeleteProvider_, L"删除", 2,
                   settings_.providers.size() > 1,
                   hot_ == Hit::SettingsDeleteProvider);
        fieldLabel(settingsBase_, L"Base URL");
        fieldLabelText(settingsFormat_, L"协议");
        fieldLabel(settingsKey_, L"API Key");
        fieldLabelText(settingsReasoning_, L"推理");
        fieldLabel(settingsContext_, L"上下文窗口（tokens，留空自动）");
        fieldLabel(settingsModel_, L"当前模型");

        drawButton(settingsUseModel_, L"设为当前", 1, true,
                   hot_ == Hit::SettingsUseModel);
        drawButton(settingsModelFetch_, L"获取模型", 1, true,
                   hot_ == Hit::SettingsFetchModelList);
        renderer_.fillRound(rectF(settingsModelList_), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        renderer_.strokeRound(rectF(settingsModelList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        RECT header{};
        POINT listLeft{0, 0};
        POINT listRight{0, 0};
        RECT listClient{};
        if (listModels_ != nullptr) {
            ::GetClientRect(listModels_, &listClient);
            listRight.x = listClient.right;
            ::ClientToScreen(listModels_, &listLeft);
            ::ClientToScreen(listModels_, &listRight);
            ::ScreenToClient(hwnd_, &listLeft);
            ::ScreenToClient(hwnd_, &listRight);
            header = R(listLeft.x, settingsModelList_.top, listRight.x,
                       settingsModelListBody_.top);
        } else {
            header = R(settingsModelListBody_.left, settingsModelList_.top,
                       settingsModelListBody_.right, settingsModelListBody_.top);
        }
        RECT check{};
        RECT name{};
        RECT context{};
        RECT max{};
        RECT reasoning{};
        RECT vision{};
        modelColumnRects(header, check, name, context, max, reasoning, vision);
        drawTextIn(L"模型", 9, false, name, theme_.faint, HAlign::Left, VAlign::Middle);
        drawTextIn(L"上下文", 9, false, context, theme_.faint, HAlign::Left,
                   VAlign::Middle);
        drawTextIn(L"最大输出", 9, false, max, theme_.faint, HAlign::Left,
                   VAlign::Middle);
        drawTextIn(L"推理", 9, false, reasoning, theme_.faint, HAlign::Left,
                   VAlign::Middle);
        drawTextIn(L"视觉", 9, false, vision, theme_.faint, HAlign::Left,
                   VAlign::Middle);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(settingsModelList_.left + S(2)),
                          static_cast<float>(settingsModelListBody_.top)),
            D2D1::Point2F(static_cast<float>(settingsModelList_.right - S(2)),
                          static_cast<float>(settingsModelListBody_.top)),
            theme_.border, 1.0f);
    } else if (settingsTab_ == 2) {
        const domain::ApprovalMode mode = activeApprovalMode();
        drawTextIn(L"审批等级", 10, false, settingsToolApprovalLabel_, theme_.subtext,
                   HAlign::Left, VAlign::Middle);
        drawButton(settingsToolModeStrict_, L"严格",
                   mode == domain::ApprovalMode::Strict ? 0 : 1, true,
                   hot_ == Hit::SettingsApprovalStrict);
        drawButton(settingsToolModeStandard_, L"标准",
                   mode == domain::ApprovalMode::Standard ? 0 : 1, true,
                   hot_ == Hit::SettingsApprovalStandard);
        drawButton(settingsToolModeFull_, L"全权",
                   mode == domain::ApprovalMode::FullAccess ? 3 : 1, true,
                   hot_ == Hit::SettingsApprovalFull);
        drawButton(settingsToolModeCustom_, L"自定",
                   mode == domain::ApprovalMode::Custom ? 0 : 1, true,
                   hot_ == Hit::SettingsApprovalCustom);
        std::wstring hint;
        D2D1_COLOR_F hintColor = theme_.faint;
        if (mode == domain::ApprovalMode::Strict) {
            hint = L"所有工具调用都需要确认";
        } else if (mode == domain::ApprovalMode::FullAccess) {
            hint = L"跳过所有审批；命令、写入、SSH/SFTP、MCP 仍受工具策略和沙箱限制";
            hintColor = theme_.danger;
        } else if (mode == domain::ApprovalMode::Custom) {
            hint = L"自定义：按下方每个工具的审批开关执行";
        } else {
            hint = L"只读自动；写入、命令、SSH/SFTP、网络和插件需要确认";
        }
        drawTextIn(hint, 10, false,
                   R(settingsToolModeCustom_.right + S(12), settingsToolModeCustom_.top,
                     fieldRight, settingsToolModeCustom_.bottom),
                   hintColor, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)), theme_.border,
                              1.0f);
        drawTextIn(toolsConfigPath(), 10, true,
                   R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                     settingsTools_.right, settingsTools_.bottom + S(22)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        renderer_.fillRound(rectF(settingsToolList_), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        renderer_.strokeRound(rectF(settingsToolList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        if (!toolJsonView_) {
            POINT listLeft{0, 0};
            POINT listRight{0, 0};
            RECT listClient{};
            if (listTools_ != nullptr) {
                ::GetClientRect(listTools_, &listClient);
                listRight.x = listClient.right;
                ::ClientToScreen(listTools_, &listLeft);
                ::ClientToScreen(listTools_, &listRight);
                ::ScreenToClient(hwnd_, &listLeft);
                ::ScreenToClient(hwnd_, &listRight);
            } else {
                listLeft.x = settingsToolListBody_.left;
                listRight.x = settingsToolListBody_.right;
            }
            const int headerTop = settingsToolList_.top;
            const int headerBottom = settingsToolListBody_.top;
            drawTextIn(L"启用", 9, false,
                       R(listLeft.x, headerTop, listLeft.x + S(30), headerBottom),
                       theme_.faint, HAlign::Center, VAlign::Middle);
            drawTextIn(L"工具", 9, false,
                       R(listLeft.x + S(30), headerTop, listRight.x - S(34),
                         headerBottom),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            drawTextIn(L"审批", 9, false,
                       R(listRight.x - S(34), headerTop, listRight.x, headerBottom),
                       theme_.faint, HAlign::Center, VAlign::Middle);
            renderer_.line(
                D2D1::Point2F(static_cast<float>(settingsToolList_.left + S(2)),
                              static_cast<float>(headerBottom)),
                D2D1::Point2F(static_cast<float>(settingsToolList_.right - S(2)),
                              static_cast<float>(headerBottom)),
                theme_.border, 1.0f);
        }
        if (!toolJsonView_) {
            renderer_.fillRound(rectF(settingsToolDetail_), static_cast<float>(S(8)),
                                theme_.surface);
            renderer_.strokeRound(rectF(settingsToolDetail_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
        }

        if (!toolJsonView_ && pluginToolIndex_ >= 0) {
            fieldLabel(settingsPluginName_, L"名称");
            fieldLabel(settingsPluginDescription_, L"说明");
            fieldLabelText(settingsPluginMode_, L"执行方式");
            fieldLabel(settingsPluginTimeout_, L"超时（秒）");
            const bool execMode =
                comboPluginMode_ != nullptr &&
                ::SendMessageW(comboPluginMode_, CB_GETCURSEL, 0, 0) == 0;
            if (execMode) {
                fieldLabel(settingsPluginExec_, L"exec 参数（每行一个）");
            } else {
                fieldLabel(settingsPluginCommand_, L"command");
            }
            fieldLabel(settingsPluginWorkingDir_, L"工作目录");
            fieldLabel(settingsPluginParams_, L"参数 JSON Schema");
        }
        drawButton(settingsToolNew_, L"新建", 1, true,
                   hot_ == Hit::SettingsToolNew);
        drawButton(settingsToolDelete_, L"删除", 2,
                   pluginToolIndex_ >= 0, hot_ == Hit::SettingsToolDelete);
        drawButton(settingsToolSave_, L"保存工具", 0,
                   pluginToolIndex_ >= 0, hot_ == Hit::SettingsToolSave);
        drawButton(settingsToolPreview_,
                   toolJsonView_ ? L"编辑工具" : L"预览 JSON", 1, true,
                   hot_ == Hit::SettingsToolPreview);
    } else if (settingsTab_ == 4) {
        drawTextIn(L"可视化编辑 MCP 服务；保存后自动重载。参数每行一个，环境变量使用 KEY=VALUE",
                   11, false, settingsMcpHint_, theme_.subtext, HAlign::Left,
                   VAlign::Middle, true);
        const bool mcpBusy = mcpLoading_ || mcpTestPending_;
        drawButton(settingsMcpNew_, L"新增", 1, !mcpTestPending_ && !mcpToolsView_,
                   hot_ == Hit::SettingsMcpNew);
        drawButton(settingsMcpDelete_, L"删除", 2,
                   !mcpTestPending_ && !mcpToolsView_ && mcpIndex_ >= 0 &&
                       mcpIndex_ < static_cast<int>(mcpServers_.size()),
                   hot_ == Hit::SettingsMcpDelete);
        drawButton(settingsMcpTest_, mcpTestPending_ ? L"测试中" : L"测试", 1,
                   !mcpBusy && mcpIndex_ >= 0 &&
                       mcpIndex_ < static_cast<int>(mcpServers_.size()),
                   hot_ == Hit::SettingsMcpTest);
        drawButton(settingsMcpReload_, mcpLoading_ ? L"连接中" : L"重载", 1,
                   !mcpBusy, hot_ == Hit::SettingsMcpReload);
        drawButton(settingsMcpViewConfig_, L"配置", mcpToolsView_ ? 1 : 0, true,
                   hot_ == Hit::SettingsMcpViewConfig);
        drawButton(settingsMcpViewTools_, L"工具", mcpToolsView_ ? 0 : 1, true,
                   hot_ == Hit::SettingsMcpViewTools);
        renderer_.fillRound(rectF(settingsMcpList_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsMcpList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        if (mcpToolsView_) {
            const int mcpLeft = settingsMcpToolList_.left;
            drawTextIn(L"工具 · " + std::to_wstring(mcpVisibleTools_.size()), 12,
                       false,
                       R(mcpLeft, settingsCard_.top + S(116), fieldRight - S(120),
                         settingsCard_.top + S(144)),
                       theme_.text, HAlign::Left, VAlign::Middle, false, 600);
            drawTextIn(mcpToolsSourceLabel_, 10, false,
                       R(fieldRight - S(116), settingsCard_.top + S(116), fieldRight,
                         settingsCard_.top + S(144)),
                       theme_.faint, HAlign::Right, VAlign::Middle);
            renderer_.fillRound(rectF(settingsMcpToolList_),
                                static_cast<float>(S(8)), theme_.surfaceAlt);
            renderer_.strokeRound(rectF(settingsMcpToolList_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
            renderer_.fillRound(rectF(settingsMcpToolDetail_),
                                static_cast<float>(S(8)), theme_.surface);
            renderer_.strokeRound(rectF(settingsMcpToolDetail_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
        } else {
            fieldLabel(settingsMcpName_, L"名称");
            fieldLabelText(settingsMcpEnabled_, L"状态");
            fieldLabelText(settingsMcpTransport_, L"传输");
            fieldLabel(settingsMcpUrl_, L"URL（http/sse）");
            fieldLabel(settingsMcpCommand_, L"命令（stdio）");
            fieldLabel(settingsMcpArgs_, L"参数（每行一个）");
            fieldLabel(settingsMcpEnv_, L"环境变量（KEY=VALUE）");
            fieldLabel(settingsMcpHeaders_, L"请求头（Header: value）");
            fieldLabel(settingsMcpCwd_, L"工作目录");
            drawButton(settingsMcpCwdBrowse_, L"浏览", 1, true,
                       hot_ == Hit::SettingsMcpBrowseCwd);
        }
    } else if (settingsTab_ == 5) {
        drawTextIn(L"编辑 MEMORY.md。项目 AGENTS.md / CLAUDE.md 只读，会自动注入每次请求",
                   12, false,
                   R(fieldLeft, settingsCard_.top + S(64),
                     fieldRight, settingsCard_.top + S(106)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)), theme_.border,
                              1.0f);
        drawTextIn(memory_.memoryPath(), 10, true,
                   R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                     settingsTools_.right, settingsTools_.bottom + S(22)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
    } else if (settingsTab_ == 6) {
        if (scheduleJsonView_) {
            drawTextIn(L"JSON 定时任务：type 支持 every / daily / once，保存后立即重载"
                       L"无人值守任务遇到需审批工具会自动拒绝",
                       12, false,
                       R(fieldLeft, settingsCard_.top + S(64), fieldRight,
                         settingsCard_.top + S(106)),
                       theme_.subtext, HAlign::Left, VAlign::Middle, true);
            renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                                theme_.surface);
            renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)),
                                  theme_.border, 1.0f);
            drawTextIn(scheduleService_ != nullptr ? scheduleService_->path() : std::wstring(),
                       10, true,
                       R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                         settingsTools_.right, settingsTools_.bottom + S(22)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            drawButton(settingsScheduleNew_, L"新建", 1, true,
                       hot_ == Hit::SettingsNewSchedule);
            drawButton(settingsScheduleJson_, L"可视", 1, true,
                       hot_ == Hit::SettingsScheduleJson);
        } else {
            const bool hasSelection = !scheduleSelectedId_.empty();
            drawButton(settingsScheduleNew_, L"新建", 1, true,
                       hot_ == Hit::SettingsNewSchedule);
            drawButton(settingsScheduleDelete_, L"删除", 2, hasSelection,
                       hot_ == Hit::SettingsScheduleDelete);
            drawButton(settingsScheduleSave_, L"保存", 0, hasSelection,
                       hot_ == Hit::SettingsScheduleSave);
            drawButton(settingsScheduleRun_, L"立即运行", 1, hasSelection,
                       hot_ == Hit::SettingsScheduleRun);
            drawButton(settingsScheduleJson_, L"JSON", 1, true,
                       hot_ == Hit::SettingsScheduleJson);
            renderer_.fillRound(rectF(settingsScheduleList_), static_cast<float>(S(8)),
                                theme_.surfaceAlt);
            renderer_.strokeRound(rectF(settingsScheduleList_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
            renderer_.fillRound(rectF(settingsScheduleDetail_),
                                static_cast<float>(S(8)), theme_.surface);
            renderer_.strokeRound(rectF(settingsScheduleDetail_),
                                  static_cast<float>(S(8)), theme_.border, 1.0f);
            if (!hasSelection) {
                drawTextIn(L"选择左侧任务，或点击“新建”创建定时任务", 11, false,
                           settingsScheduleDetail_, theme_.faint, HAlign::Center,
                           VAlign::Middle, true);
            } else {
                fieldLabel(settingsScheduleTitle_, L"任务标题");
                fieldLabel(settingsSchedulePrompt_, L"Prompt");
                fieldLabelText(settingsScheduleType_, L"频率");
                fieldLabel(settingsScheduleWhen_, L"时间 / 间隔");
                fieldLabel(settingsScheduleTools_, L"允许工具（空 = 继承人设）");
                fieldLabelText(settingsScheduleApproval_, L"审批等级");
                drawButton(settingsScheduleToolsPick_, L"选择", 1, true,
                           hot_ == Hit::SettingsScheduleTools);
                const storage::ScheduleTask* selected = nullptr;
                for (const auto& task : scheduleTasks_) {
                    if (task.id == scheduleSelectedId_) {
                        selected = &task;
                        break;
                    }
                }
                if (selected != nullptr) {
                    std::wstring info;
                    info += L"上次运行  ";
                    info += selected->lastRun.empty() ? L"尚未运行"
                                                      : core::toWide(selected->lastRun);
                    info += L"\n";
                    info += L"\u5BA1\u6279  ";
                    info += selected->lastResult.empty()
                                ? L""
                                : shortened(core::toWide(selected->lastResult), 400);
                    info += L"\n";
                    info += L"实际使用  ";
                    if (selected->lastUsedTools.empty()) {
                        info += L"";
                    } else {
                        for (size_t i = 0; i < selected->lastUsedTools.size(); ++i) {
                            if (i != 0) info += L"";
                            info += core::toWide(selected->lastUsedTools[i]);
                        }
                    }
                    info += L"\n";
                    info += L"任务路径  ";
                    info += selected->workspace.empty() ? L"继承人设默认工作空间"
                                                        : core::toWide(selected->workspace);
                    if (selected->approvalMode != domain::TaskApprovalMode::FullAccess) {
                        info += L"\n提示  无人值守任务遇到需审批工具时会被自动拒绝";
                    }
                    drawTextIn(info, 10, false, settingsScheduleInfo_, theme_.subtext,
                               HAlign::Left, VAlign::Top, true);
                }
            }
        }
    } else if (settingsTab_ == 7) {
        fieldLabelText(settingsSshHost_, L"主机");
        fieldLabelText(settingsSshName_, L"名称");
        drawButton(settingsSshNew_, L"新增", 1, true,
                   hot_ == Hit::SettingsNewSshHost);
        drawButton(settingsSshDelete_, L"删除", 2, !settings_.sshHosts.empty(),
                   hot_ == Hit::SettingsDeleteSshHost);
        fieldLabelText(settingsSshHostField_, L"主机地址");
        fieldLabelText(settingsSshPort_, L"端口");
        fieldLabelText(settingsSshUser_, L"用户");
        fieldLabelText(settingsSshAuth_, L"认证方式");
        fieldBox(settingsSshName_);
        fieldBox(settingsSshHostField_);
        fieldBox(settingsSshPort_);
        fieldBox(settingsSshUser_);
        const bool sshKeyAuth =
            comboSSHAuth_ != nullptr &&
            static_cast<int>(::SendMessageW(comboSSHAuth_, CB_GETCURSEL, 0, 0)) == 2;
        if (sshKeyAuth) {
            fieldBox(settingsSshKey_);
            fieldBox(settingsSshPassphrase_);
            fieldLabelText(settingsSshKey_, L"私钥路径");
            fieldLabelText(settingsSshPassphrase_, L"私钥口令（可选）");
            drawButton(settingsSshKeyBrowse_, L"浏览", 1, true,
                       hot_ == Hit::SettingsBrowseSshKey);
        } else {
            fieldBox(settingsSshPassword_);
            fieldLabelText(settingsSshPassword_, L"密码");
            drawTextIn(L"密码保存在本机加密凭据中", 11, false,
                       R(rightLeft, settingsCard_.top + S(326), fieldRight,
                         settingsCard_.top + S(364)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
        }
        fieldLabelText(settingsSshJump_, L"跳板机链（名称或 ID，逗号分隔）");
        fieldBox(settingsSshJump_);
        fieldLabelText(settingsSshStrict_, L"主机指纹");
        drawButton(settingsSshTest_, L"测试连接", 1, !sshTestPending_,
                   hot_ == Hit::SettingsTestSshHost);
        drawButton(settingsSshTrust_, L"信任指纹", 1, !sshTestFingerprint_.empty(),
                   hot_ == Hit::SettingsTrustSshHost);
        drawButton(settingsSshForget_, L"清除指纹", 3, !sshTestPending_,
                   hot_ == Hit::SettingsForgetSshHost);
    } else if (settingsTab_ == 3) {
        drawTextIn(L"从工作区与用户目录发现的技能", 12, false,
                   R(fieldLeft, settingsCard_.top + S(64), fieldRight,
                     settingsCard_.top + S(106)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        renderer_.fillRound(rectF(settingsSkillList_), static_cast<float>(S(8)),
                            theme_.surfaceAlt);
        renderer_.strokeRound(rectF(settingsSkillList_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        renderer_.fillRound(rectF(settingsSkillDetail_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsSkillDetail_), static_cast<float>(S(8)),
                              theme_.border, 1.0f);
        const int headerBottom = settingsSkillList_.top + S(24);
        drawTextIn(L"技能", 10, false,
                   R(settingsSkillList_.left + S(12), settingsSkillList_.top,
                     settingsSkillList_.right - S(80), headerBottom),
                   theme_.faint, HAlign::Left, VAlign::Middle);
        drawTextIn(std::to_wstring(skills_.size()) + L" ", 10, false,
                   R(settingsSkillList_.right - S(80), settingsSkillList_.top,
                     settingsSkillList_.right - S(12), headerBottom),
                   theme_.faint, HAlign::Right, VAlign::Middle);
        renderer_.line(
            D2D1::Point2F(static_cast<float>(settingsSkillList_.left + S(2)),
                          static_cast<float>(headerBottom)),
            D2D1::Point2F(static_cast<float>(settingsSkillList_.right - S(2)),
                          static_cast<float>(headerBottom)),
            theme_.border, 1.0f);
        int y = headerBottom + S(6);
        const int rowHeight = S(52);
        const auto& allSkills = skills_.all();
        for (size_t i = 0; i < allSkills.size(); ++i) {
            if (y + rowHeight > settingsSkillList_.bottom - S(6)) break;
            const bool selected = static_cast<int>(i) == settingsSkillIndex_;
            const RECT row = R(settingsSkillList_.left + S(6), y,
                               settingsSkillList_.right - S(6),
                               y + rowHeight - S(4));
            renderer_.fillRound(rectF(row), static_cast<float>(S(6)),
                                selected ? theme_.accentSoft : theme_.surface);
            const auto& skill = allSkills[i];
            drawTextIn(core::toWide(skill.name), 12, false,
                       R(row.left + S(10), row.top + S(3), row.right - S(10),
                         row.top + S(24)),
                       selected ? theme_.accent : theme_.text, HAlign::Left,
                       VAlign::Middle, false, 600);
            const std::wstring detail =
                L"[" + core::toWide(skill.source) + L"] " +
                shortened(core::toWide(skill.description), 40);
            drawTextIn(detail, 10, false,
                       R(row.left + S(10), row.top + S(24), row.right - S(10),
                         row.bottom - S(3)),
                       theme_.faint, HAlign::Left, VAlign::Middle);
            y += rowHeight;
        }
        if (allSkills.empty()) {
            drawTextIn(L"未发现技能", 12, false, settingsSkillList_, theme_.faint,
                       HAlign::Center, VAlign::Middle);
        }
    } else if (settingsTab_ == 11) {
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(10)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(10)),
                              theme_.border, 1.0f);
        drawTextIn(L"直接控制 Windows 桌面。启用后会自动加入 computer 工具包；"
                   L"全自动模式不会逐步弹审批，但始终保留停止按钮和安全桌面限制。",
                   12, false,
                   R(settingsTools_.left + S(18), settingsTools_.top + S(14),
                     settingsTools_.right - S(18), settingsTools_.top + S(54)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, true);
        drawTextIn(L"状态", 11, false,
                   R(settingsComputerEnable_.left - S(78), settingsComputerEnable_.top,
                     settingsComputerEnable_.left - S(8), settingsComputerEnable_.bottom),
                   theme_.subtext, HAlign::Right, VAlign::Middle, false, 600);
        drawButton(settingsComputerEnable_,
                   computerUseDraft_.enabled ? L"已启用" : L"已关闭",
                   computerUseDraft_.enabled ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerEnable);
        drawButton(settingsComputerAuto_,
                   computerUseDraft_.fullAuto ? L"全自动" : L"按审批模式",
                   computerUseDraft_.fullAuto ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerAuto);

        drawTextIn(L"视觉来源", 11, false,
                   R(settingsComputerVisionAuto_.left - S(78),
                     settingsComputerVisionAuto_.top, settingsComputerVisionAuto_.left - S(8),
                     settingsComputerVisionAuto_.bottom),
                   theme_.subtext, HAlign::Right, VAlign::Middle, false, 600);
        drawButton(settingsComputerVisionAuto_, L"自动",
                   computerUseDraft_.visionSource ==
                           domain::ComputerVisionSource::Auto
                       ? 0
                       : 1,
                   true, hot_ == Hit::SettingsComputerVisionAuto);
        drawButton(settingsComputerVisionMain_, L"主模型看图",
                   computerUseDraft_.visionSource ==
                           domain::ComputerVisionSource::Main
                       ? 0
                       : 1,
                   true, hot_ == Hit::SettingsComputerVisionMain);
        drawButton(settingsComputerVisionSubagent_, L"视觉子代理",
                   computerUseDraft_.visionSource ==
                           domain::ComputerVisionSource::Subagent
                       ? 0
                       : 1,
                   true, hot_ == Hit::SettingsComputerVisionSubagent);

        drawTextIn(L"截图宽度", 11, false,
                   R(settingsComputerWidth960_.left - S(78),
                     settingsComputerWidth960_.top, settingsComputerWidth960_.left - S(8),
                     settingsComputerWidth960_.bottom),
                   theme_.subtext, HAlign::Right, VAlign::Middle, false, 600);
        drawButton(settingsComputerWidth960_, L"960",
                   computerUseDraft_.screenshotWidth <= 960 ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerWidth960);
        drawButton(settingsComputerWidth1280_, L"1280",
                   computerUseDraft_.screenshotWidth > 960 &&
                           computerUseDraft_.screenshotWidth <= 1280
                       ? 0
                       : 1,
                   true, hot_ == Hit::SettingsComputerWidth1280);
        drawButton(settingsComputerWidth1600_, L"1600",
                   computerUseDraft_.screenshotWidth > 1280 &&
                           computerUseDraft_.screenshotWidth <= 1600
                       ? 0
                       : 1,
                   true, hot_ == Hit::SettingsComputerWidth1600);
        drawButton(settingsComputerWidth1920_, L"1920",
                   computerUseDraft_.screenshotWidth > 1600 ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerWidth1920);

        drawTextIn(L"最大步数", 11, false,
                   R(settingsComputerSteps25_.left - S(78),
                     settingsComputerSteps25_.top, settingsComputerSteps25_.left - S(8),
                     settingsComputerSteps25_.bottom),
                   theme_.subtext, HAlign::Right, VAlign::Middle, false, 600);
        drawButton(settingsComputerSteps25_, L"25",
                   computerUseDraft_.maxSteps <= 25 ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerSteps25);
        drawButton(settingsComputerSteps50_, L"50",
                   computerUseDraft_.maxSteps > 25 &&
                           computerUseDraft_.maxSteps <= 50
                       ? 0
                       : 1,
                   true, hot_ == Hit::SettingsComputerSteps50);
        drawButton(settingsComputerSteps100_, L"100",
                   computerUseDraft_.maxSteps > 50 ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerSteps100);

        drawButton(settingsComputerUi_,
                   computerUseDraft_.uiAutomation ? L"UI Automation 开"
                                                  : L"UI Automation 关",
                   computerUseDraft_.uiAutomation ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerUi);
        drawButton(settingsComputerSelf_,
                   computerUseDraft_.includeSelf ? L"包含自身窗口"
                                                 : L"排除自身窗口",
                   computerUseDraft_.includeSelf ? 0 : 1, true,
                   hot_ == Hit::SettingsComputerSelf);

        std::wstring hint = L"当前：";
        hint += computerUseDraft_.enabled ? L"已启用" : L"未启用";
        hint += L" · ";
        hint += computerUseDraft_.fullAuto ? L"全自动" : L"按审批模式";
        hint += L" · 视觉 ";
        switch (computerUseDraft_.visionSource) {
            case domain::ComputerVisionSource::Main: hint += L"主模型"; break;
            case domain::ComputerVisionSource::Subagent: hint += L"视觉子代理"; break;
            default: hint += L"自动"; break;
        }
        hint += L"\n停止：聊天输入区的停止按钮，或 Ctrl+Alt+Esc；取消时会释放按键和鼠标。"
                L"\nUAC、锁屏、登录界面和安全桌面始终禁止操作。";
        if (computerUseDraft_.enabled) hint += L"\n警告：全自动会真实点击和输入当前桌面。";
        drawTextIn(hint, 11, false, settingsComputerHint_,
                   computerUseDraft_.enabled ? theme_.danger : theme_.faint,
                   HAlign::Left, VAlign::Top, true);
    } else {
        drawTextIn(L"运行日志（只读）。点击“刷新日志”重新读取", 12, false,
                   R(fieldLeft, settingsCard_.top + S(64), fieldRight,
                     settingsCard_.top + S(106)),
                   theme_.subtext, HAlign::Left, VAlign::Middle, true);
        renderer_.fillRound(rectF(settingsTools_), static_cast<float>(S(8)),
                            theme_.surface);
        renderer_.strokeRound(rectF(settingsTools_), static_cast<float>(S(8)), theme_.border,
                              1.0f);
        drawTextIn(core::joinPath(controller_->settingsDirectory(), L"logs\\app.log"), 10, true,
                   R(settingsTools_.left + S(2), settingsTools_.bottom + S(4),
                     settingsTools_.right, settingsTools_.bottom + S(22)),
                   theme_.faint, HAlign::Left, VAlign::Middle);
    }

    drawButton(settingsCancel_, L"取消", 2, true, hot_ == Hit::SettingsCancel);
    const wchar_t* saveLabel = settingsTab_ == 0 ? L"保存人设"
                              : settingsTab_ == 1 ? L"保存"
                              : settingsTab_ == 2 ? L"保存并重载"
                              : settingsTab_ == 3 ? L"重载技能"
                              : settingsTab_ == 4 ? L"保存 MCP"
                              : settingsTab_ == 5 ? L"保存记忆"
                              : settingsTab_ == 6 ? L"保存定时"
                              : settingsTab_ == 7 ? L"保存 SSH"
                              : settingsTab_ == 8 ? L"刷新日志"
                              : settingsTab_ == 11 ? L"保存电脑控制"
                                                  : L"保存";
    drawButton(settingsSave_, saveLabel, 0, true, hot_ == Hit::SettingsSave);
    renderer_.setSquareMode(false);
    squareButtons_ = false;
}

void AppWindow::openSettings() {
    if (approvalOpen_) return;
    if (settingsOpen_) return;
    settingsOpen_ = true;
    closePrompt_ = false;
    settingsTab_ = 0;
    themeDraftId_ = settings_.themeId;
    approvalModeDraft_ = settings_.approvalMode;
    computerUseDraft_ = settings_.computerUse;
    scheduleJsonView_ = false;
    scheduleSelectedId_.clear();
    toolJsonView_ = false;
    settingsFormatDraft_ = api::normalizeApiFormat(settings_.connection.apiFormat);
    settingsReasoningDraft_ = settings_.connection.reasoningLevel;
    visionDraft_ = settings_.connection.supportsVision;
    const auto selectCombo = [](HWND combo, const char* const* values, int count,
                                const std::string& current) {
        if (combo == nullptr) return;
        int index = 0;
        for (int i = 0; i < count; ++i) {
            if (current == values[i]) {
                index = i;
                break;
            }
        }
        ::SendMessageW(combo, CB_SETCURSEL, index, 0);
    };
    selectCombo(comboFormat_, kFormatValues, 3, settingsFormatDraft_);
    selectCombo(comboReasoning_, kReasoningValues, 5, settingsReasoningDraft_);
    if (edBase_ != nullptr) {
        ::SetWindowTextW(edBase_, core::toWide(settings_.connection.baseUrl).c_str());
    }
    if (edProviderName_ != nullptr) {
        ::SetWindowTextW(edProviderName_,
                        core::toWide(settings_.connection.name).c_str());
    }
    if (edModel_ != nullptr) {
        ::SetWindowTextW(edModel_, core::toWide(settings_.connection.model).c_str());
    }
    if (edContext_ != nullptr) {
        const int64_t effective =
            settings_.connection.contextWindow > 0
                ? settings_.connection.contextWindow
                : defaultModelContext(settings_.connection.model);
        const std::wstring value =
            effective > 0 ? std::to_wstring(effective) : std::wstring();
        ::SetWindowTextW(edContext_, value.c_str());
    }
    if (edKey_ != nullptr) {
        ::SetWindowTextW(edKey_, core::toWide(apiKey_).c_str());
    }
    if (edTools_ != nullptr) {
        std::wstring toolsText;
        std::ifstream input(std::filesystem::path(toolsConfigPath()), std::ios::binary);
        if (input) {
            std::ostringstream buffer;
            buffer << input.rdbuf();
            toolsText = core::toWide(buffer.str());
        }
        if (toolsText.empty()) toolsText = kToolsTemplate;
        ::SetWindowTextW(edTools_, toolsText.c_str());
    }
    reloadMemory();
    if (edMemory_ != nullptr) {
        ::SendMessageW(edMemory_, EM_SETLIMITTEXT, 1024 * 1024, 0);
        ::SetWindowTextW(edMemory_, core::toWide(memory_.memory()).c_str());
    }
    if (edSchedule_ != nullptr) {
        std::wstring scheduleText;
        if (scheduleService_ != nullptr) {
            std::ifstream input(std::filesystem::path(scheduleService_->path()), std::ios::binary);
            if (input) {
                std::ostringstream buffer;
                buffer << input.rdbuf();
                scheduleText = core::toWide(buffer.str());
            }
        }
        if (scheduleText.empty()) scheduleText = kScheduleTemplate;
        ::SetWindowTextW(edSchedule_, scheduleText.c_str());
    }
    refreshLogView();
    refreshPersonaCombo();
    loadPersonaEditor();
    refreshProviderCombo();
    reloadModelCandidates();
    refreshSshHostCombo();
    loadSshHost();
    updateChildVisibility();
    layout();
    layoutControls();
    modelListTopIndex_ = -1;
    modelCellEditRow_ = -1;
    modelListScrollAt_ = 0;
    if (modelListTimer_ == 0) {
        modelListTimer_ =
            ::SetTimer(hwnd_, kModelListTimerId, kModelListTimerMs, nullptr);
    }
    if (edBase_ != nullptr) {
        ::SetFocus(edBase_);
        ::SendMessageW(edBase_, EM_SETSEL, 0, -1);
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::closeSettings() {
    if (!settingsOpen_) return;
    personaDirty_ = false;
    settingsOpen_ = false;
    themeDraftId_ = settings_.themeId;
    approvalModeDraft_ = settings_.approvalMode;
    applyToolSettings();
    applyTheme();
    modelCellEditRow_ = -1;
    modelListScrollAt_ = 0;
    if (modelListTimer_ != 0) {
        ::KillTimer(hwnd_, kModelListTimerId);
        modelListTimer_ = 0;
    }
    updateChildVisibility();
    setFocusItem(FocusItem{Hit::Settings, -1, nullptr});
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::saveSettingsFromDialog() {
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };

    const std::wstring baseUrl = trimWhitespace(readEdit(edBase_));
    const std::wstring providerName = trimWhitespace(readEdit(edProviderName_));
    const std::wstring model = trimWhitespace(readEdit(edModel_));
    const std::wstring key = trimWhitespace(readEdit(edKey_));
    const std::wstring contextText = trimWhitespace(readEdit(edContext_));

    if (baseUrl.rfind(L"http://", 0) != 0 && baseUrl.rfind(L"https://", 0) != 0) {
        showToast(L"Base URL 必须以 http:// 或 https:// 开头");
        return;
    }
    if (model.empty()) {
        showToast(L"模型名称不能为空");
        return;
    }
    int64_t contextWindow = 0;
    if (!contextText.empty()) {
        wchar_t* end = nullptr;
        const long long value = std::wcstoll(contextText.c_str(), &end, 10);
        if (end == contextText.c_str() || *end != L'\0' || value < 1000 ||
            value > 10000000) {
            showToast(L"上下文窗口需在 1000-10000000 之间的整数");
            return;
        }
        contextWindow = static_cast<int64_t>(value);
    }
    const std::string modelId = core::toUtf8(model);
    if (contextWindow > 0 && contextWindow == defaultModelContext(modelId)) {
        contextWindow = 0;
    }

    settings_.connection.baseUrl = core::toUtf8(baseUrl);
    settings_.connection.model = core::toUtf8(model);
    settings_.connection.apiFormat = api::normalizeApiFormat(settingsFormatDraft_);
    settings_.connection.reasoningLevel = settingsReasoningDraft_;
    settings_.connection.contextWindow = contextWindow;
    settings_.connection.supportsVision = visionDraft_;
    const int providerIndex = activeProviderIndex();
    std::string secretName = "default";
    if (providerIndex >= 0) {
        auto& provider = settings_.providers[static_cast<size_t>(providerIndex)];
        provider.baseUrl = settings_.connection.baseUrl;
        provider.model = settings_.connection.model;
        provider.apiFormat = settings_.connection.apiFormat;
        provider.reasoningLevel = settings_.connection.reasoningLevel;
        provider.contextWindow = settings_.connection.contextWindow;
        provider.supportsVision = settings_.connection.supportsVision;
        if (!providerName.empty()) {
            provider.name = core::toUtf8(providerName);
        }
        if (provider.name.empty() || provider.name.rfind("供应?", 0) == 0) {
            provider.name = deriveProviderName(provider.baseUrl);
        }
        settings_.connection.name = provider.name;
        settings_.activeProvider = provider.id;
        secretName = providerSecretName(provider.id);
    }
    const std::string keyUtf8 = core::toUtf8(key);
    std::string error;
    if (!secrets_.save(secretName, keyUtf8, error)) {
        showToast(L"保存密钥失败" + core::toWide(error));
        return;
    }
    apiKey_ = keyUtf8;
    syncWorkspaceList();
    storeModelCandidatesToActiveProvider();
    if (!controller_->saveSettings(settings_)) {
        showToast(L"保存配置失败");
        return;
    }
    loadToolPlugins();
    reloadSkills();
    reloadMemory();
    applyProviderModelOverrides();
    updateContextUsage();
    showToast(L"连接已保");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

std::wstring AppWindow::toolsConfigPath() const {
    return core::joinPath(core::appDataDir(), L"tools.json");
}

void AppWindow::saveCurrentSettingsTab() {
    if (!themeDraftId_.empty() && themeDraftId_ != settings_.themeId) {
        settings_.themeId = themeDraftId_;
    }
    switch (settingsTab_) {
        case 0:
            savePersonaFromDialog();
            break;
        case 1:
            saveSettingsFromDialog();
            break;
        case 2: {
            const bool approvalModeChanged =
                settings_.approvalMode != approvalModeDraft_;
            settings_.approvalMode = approvalModeDraft_;
            if (approvalModeChanged) {
                for (auto& [id, runtime] : sessionRegistry_.all()) {
                    (void)id;
                    if (runtime->service) runtime->service->clearSessionApprovals();
                }
            }
            if (controller_ != nullptr) controller_->saveSettings(settings_);
            applyToolSettings();
            const bool hasPlugin = pluginToolIndex_ >= 0;
            savePluginTool();
            if (!hasPlugin) {
                refreshToolList();
                showToast(L"审批等级已保存");
            }
            break;
        }
        case 3:
            reloadSkills();
            refreshSkillDetail();
            showToast(L"技能已重新扫描");
            break;
        case 4:
            saveMcpSettingsFromDialog();
            break;
        case 5:
            saveMemorySettingsFromDialog();
            break;
        case 6:
            if (scheduleJsonView_) saveScheduleSettingsFromDialog();
            else saveScheduleEditor();
            break;
        case 7:
            saveSshSettingsFromDialog();
            break;
        case 8:
            refreshLogView();
            break;
        case 9:
            settings_.themeId = themeDraftId_.empty() ? settings_.themeId
                                                      : themeDraftId_;
            applyTheme();
            if (controller_ != nullptr) controller_->saveSettings(settings_);
            showToast(L"主题已应用");
            break;
        case 10:
            if (subagentJsonView_) {
                saveSubagentSettingsEditor();
            } else {
                saveSubagentVisualSettings();
            }
            break;
        case 11:
            if (computerUseDraft_.enabled &&
                settings_.approvalMode == domain::ApprovalMode::Strict &&
                computerUseDraft_.fullAuto) {
                showToast(L"全自动电脑控制会忽略严格审批，仅保留停止热键");
            }
            settings_.computerUse = computerUseDraft_;
            if (controller_ != nullptr) controller_->saveSettings(settings_);
            applyToolSettings();
            refreshToolList();
            showToast(computerUseDraft_.enabled ? L"电脑控制已启用"
                                                : L"电脑控制已关闭");
            break;
        default:
            break;
    }
    personaDirty_ = false;
}

void AppWindow::loadSubagentSettingsEditor() {
    if (edSubagentJson_ == nullptr || !subagents_) return;
    ::SetWindowTextW(edSubagentJson_, core::toWide(subagents_->configJson()).c_str());
    ::SendMessageW(edSubagentJson_, EM_SETSEL, 0, 0);
}

bool AppWindow::saveSubagentSettingsEditor() {
    if (edSubagentJson_ == nullptr || !subagents_) return false;
    const int length = ::GetWindowTextLengthW(edSubagentJson_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edSubagentJson_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    std::string error;
    if (!subagents_->applyConfigJson(core::toUtf8(text), error)) {
        showToast(L"保存子代理配置失败：" + core::toWide(error));
        return false;
    }
    loadSubagentSettingsEditor();
    showToast(subagents_->available() ? L"子代理配置已保存并启用"
                                      : L"子代理配置已保存，当前未启用");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void AppWindow::refreshSubagentProfileList() {
    if (listSubagentProfiles_ == nullptr) return;
    ::SendMessageW(listSubagentProfiles_, LB_RESETCONTENT, 0, 0);
    for (const auto& profile : subagentDraft_.profiles) {
        const std::wstring label =
            (profile.enabled ? L"[x] " : L"[ ] ") + core::toWide(profile.name) +
            L"  (" + core::toWide(profile.id) + L")";
        ::SendMessageW(listSubagentProfiles_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
    }
    if (subagentProfileIndex_ >= 0 &&
        subagentProfileIndex_ < static_cast<int>(subagentDraft_.profiles.size())) {
        ::SendMessageW(listSubagentProfiles_, LB_SETCURSEL,
                       static_cast<WPARAM>(subagentProfileIndex_), 0);
    }
}

void AppWindow::selectSubagentProfile(int index) {
    if (index < 0 || index >= static_cast<int>(subagentDraft_.profiles.size())) return;
    if (index == subagentProfileIndex_) return;
    saveSubagentProfileDraft();
    subagentProfileIndex_ = index;
    loadSubagentProfileEditor();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::loadSubagentVisualSettings() {
    if (!subagents_) return;
    subagentDraft_ = subagents_->config();
    if (subagentDraft_.profiles.empty()) {
        subagentDraft_ = domain::defaultSubagentConfig();
    }
    subagentProfileIndex_ = std::clamp(
        subagentProfileIndex_, 0,
        std::max(0, static_cast<int>(subagentDraft_.profiles.size()) - 1));
    const auto setCheck = [](HWND control, bool value) {
        if (control != nullptr) {
            ::SendMessageW(control, BM_SETCHECK,
                           value ? BST_CHECKED : BST_UNCHECKED, 0);
        }
    };
    const auto setEdit = [](HWND control, const std::wstring& value) {
        if (control != nullptr) ::SetWindowTextW(control, value.c_str());
    };
    const auto& s = subagentDraft_.settings;
    setCheck(chkSubagentAuto_, s.autoDelegate);
    setCheck(chkSubagentHttp_, s.allowHttp);
    setCheck(chkSubagentSsh_, s.allowSshRead);
    setCheck(chkSubagentApprove_, s.autoApproveReadonly);
    setCheck(chkSubagentWait_, s.requireWaitBeforeFinal);
    setCheck(chkSubagentPersist_, s.persistReports);
    setEdit(edSubagentMaxConcurrent_, std::to_wstring(s.maxConcurrent));
    setEdit(edSubagentQueue_, std::to_wstring(s.queueLimit));
    setEdit(edSubagentTimeout_, std::to_wstring(s.timeoutSeconds));
    setEdit(edSubagentMaxSteps_, std::to_wstring(s.maxSteps));
    setEdit(edSubagentMaxFanout_, std::to_wstring(s.maxFanoutPerTurn));
    int contextIndex = 0;
    if (s.contextMode == "task_plus_summary") contextIndex = 1;
    else if (s.contextMode == "task_plus_selected") contextIndex = 2;
    if (comboSubagentContext_ != nullptr) {
        ::SendMessageW(comboSubagentContext_, CB_SETCURSEL,
                       static_cast<WPARAM>(contextIndex), 0);
    }
    refreshSubagentProfileList();
    loadSubagentProfileEditor();
    if (subagentJsonView_) loadSubagentSettingsEditor();
}

void AppWindow::loadSubagentProfileEditor() {
    if (subagentProfileIndex_ < 0 ||
        subagentProfileIndex_ >= static_cast<int>(subagentDraft_.profiles.size())) {
        return;
    }
    const auto& profile = subagentDraft_.profiles[static_cast<size_t>(subagentProfileIndex_)];
    const auto setCheck = [](HWND control, bool value) {
        if (control != nullptr) {
            ::SendMessageW(control, BM_SETCHECK,
                           value ? BST_CHECKED : BST_UNCHECKED, 0);
        }
    };
    const auto setEdit = [](HWND control, const std::wstring& value) {
        if (control != nullptr) ::SetWindowTextW(control, value.c_str());
    };
    setCheck(chkSubagentProfileEnabled_, profile.enabled);
    setCheck(chkSubagentProfileAuto_, profile.autoDelegate);
    setCheck(chkSubagentProfileMenu_, profile.showInMenu);
    setEdit(edSubagentProfileName_, core::toWide(profile.name));
    setEdit(edSubagentProfileModel_, core::toWide(profile.model));
    setEdit(edSubagentProfileTimeout_, std::to_wstring(profile.timeoutSeconds));
    setEdit(edSubagentProfileSteps_, std::to_wstring(profile.maxSteps));
    setEdit(edSubagentProfilePrompt_, core::toWide(profile.systemPrompt));
}

void AppWindow::saveSubagentProfileDraft() {
    if (subagentProfileIndex_ < 0 ||
        subagentProfileIndex_ >= static_cast<int>(subagentDraft_.profiles.size())) {
        return;
    }
    auto& profile = subagentDraft_.profiles[static_cast<size_t>(subagentProfileIndex_)];
    const auto readEdit = [](HWND control) -> std::wstring {
        if (control == nullptr) return {};
        const int length = ::GetWindowTextLengthW(control);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(control, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    const auto checked = [](HWND control) {
        return control != nullptr &&
               ::SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    };
    profile.enabled = checked(chkSubagentProfileEnabled_);
    profile.autoDelegate = checked(chkSubagentProfileAuto_);
    profile.showInMenu = checked(chkSubagentProfileMenu_);
    const std::string name = core::trimAscii(core::toUtf8(trimWhitespace(
        readEdit(edSubagentProfileName_))));
    if (!name.empty()) profile.name = name;
    profile.model = core::trimAscii(core::toUtf8(trimWhitespace(
        readEdit(edSubagentProfileModel_))));
    profile.timeoutSeconds = std::max(
        30, std::min(std::atoi(core::toUtf8(readEdit(edSubagentProfileTimeout_)).c_str()),
                     3600));
    profile.maxSteps = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentProfileSteps_)).c_str()),
                    50));
    profile.systemPrompt = core::toUtf8(readEdit(edSubagentProfilePrompt_));
}

bool AppWindow::saveSubagentVisualSettings() {
    if (!subagents_) return false;
    saveSubagentProfileDraft();
    const auto checked = [](HWND control) {
        return control != nullptr &&
               ::SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
    };
    const auto readEdit = [](HWND control) -> std::wstring {
        if (control == nullptr) return {};
        const int length = ::GetWindowTextLengthW(control);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(control, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    auto& s = subagentDraft_.settings;
    s.autoDelegate = checked(chkSubagentAuto_);
    s.allowHttp = checked(chkSubagentHttp_);
    s.allowSshRead = checked(chkSubagentSsh_);
    s.autoApproveReadonly = checked(chkSubagentApprove_);
    s.requireWaitBeforeFinal = checked(chkSubagentWait_);
    s.persistReports = checked(chkSubagentPersist_);
    s.maxConcurrent = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentMaxConcurrent_)).c_str()), 8));
    s.queueLimit = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentQueue_)).c_str()), 64));
    s.timeoutSeconds = std::max(
        30, std::min(std::atoi(core::toUtf8(readEdit(edSubagentTimeout_)).c_str()), 3600));
    s.maxSteps = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentMaxSteps_)).c_str()), 50));
    s.maxFanoutPerTurn = std::max(
        1, std::min(std::atoi(core::toUtf8(readEdit(edSubagentMaxFanout_)).c_str()), 8));
    const int contextIndex = comboSubagentContext_ == nullptr
                                 ? 0
                                 : static_cast<int>(::SendMessageW(
                                       comboSubagentContext_, CB_GETCURSEL, 0, 0));
    s.contextMode = contextIndex == 1
                        ? "task_plus_summary"
                        : (contextIndex == 2 ? "task_plus_selected" : "task_only");
    std::string error;
    if (!subagents_->setConfig(subagentDraft_, error)) {
        showToast(L"保存子代理配置失败：" + core::toWide(error));
        return false;
    }
    loadSubagentVisualSettings();
    showToast(subagents_->available() ? L"子代理配置已保存并启用"
                                      : L"子代理配置已保存，当前未启用");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void AppWindow::toggleSubagentJsonView() {
    if (!subagentJsonView_) {
        if (!saveSubagentVisualSettings()) return;
        subagentJsonView_ = true;
        loadSubagentSettingsEditor();
    } else {
        if (!saveSubagentSettingsEditor()) return;
        subagentJsonView_ = false;
        loadSubagentVisualSettings();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::pickSubagentProfileTools() {
    saveSubagentProfileDraft();
    if (subagentProfileIndex_ < 0 ||
        subagentProfileIndex_ >= static_cast<int>(subagentDraft_.profiles.size())) {
        return;
    }
    auto& profile = subagentDraft_.profiles[static_cast<size_t>(subagentProfileIndex_)];
    const auto tools = domain::defaultSubagentTools();
    std::vector<std::wstring> items;
    std::vector<bool> checked;
    for (const auto& tool : tools) {
        items.push_back(core::toWide(tool));
        checked.push_back(std::find(profile.allowedTools.begin(),
                                    profile.allowedTools.end(),
                                    tool) != profile.allowedTools.end());
    }
    if (!platform::pickCheckList(hwnd_, L"选择子代理只读工具", items, checked)) return;
    profile.allowedTools.clear();
    for (size_t i = 0; i < tools.size() && i < checked.size(); ++i) {
        if (checked[i]) profile.allowedTools.push_back(tools[i]);
    }
    loadSubagentProfileEditor();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::enableRecommendedSubagents() {
    if (!subagents_) return;
    std::string error;
    if (!subagents_->enableRecommended(error)) {
        showToast(L"启用子代理失败：" + core::toWide(error));
        return;
    }
    if (subagentJsonView_) loadSubagentSettingsEditor();
    else loadSubagentVisualSettings();
    showToast(L"已启用 explore / review Profile，请在 人设 中允许子代理");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::reloadSubagentSettings() {
    if (!subagents_) return;
    std::string error;
    if (!subagents_->reload(error)) {
        showToast(L"重新加载失败：" + core::toWide(error));
        return;
    }
    if (subagentJsonView_) loadSubagentSettingsEditor();
    else loadSubagentVisualSettings();
    showToast(L"子代理配置已重新加载");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::setSettingsTab(int tab) {
    if (tab < 0 || tab > 11) return;
    settingsTab_ = tab;
    layout();
    updateChildVisibility();
    layoutControls();
    if (tab == 1) {
        modelListTopIndex_ = -1;
        modelCellEditRow_ = -1;
        modelListScrollAt_ = 0;
        if (modelListTimer_ == 0) {
            modelListTimer_ =
                ::SetTimer(hwnd_, kModelListTimerId, kModelListTimerMs, nullptr);
        }
    } else if (modelListTimer_ != 0) {
        ::KillTimer(hwnd_, kModelListTimerId);
        modelListTimer_ = 0;
    }
    if (tab == 2) refreshToolList();
    if (tab == 4 && mcpToolsView_) refreshMcpTools();
    if (tab == 6 && !scheduleJsonView_) refreshScheduleList();
    if (tab == 3) {
        reloadSkills();
        refreshSkillDetail();
    }
    if (tab == 0) {
        refreshPersonaCombo();
        loadPersonaEditor();
    }
    if (tab == 4) {
        loadMcpServers();
        refreshMcpList();
        loadMcpEditor();
    }
    if (tab == 10) {
        if (subagentJsonView_) loadSubagentSettingsEditor();
        else loadSubagentVisualSettings();
    }
    const int focusIndex = static_cast<int>(focusHit_);
    if (focusIndex >= static_cast<int>(Hit::SettingsTab0) &&
        focusIndex <= static_cast<int>(Hit::SettingsTab10)) {
        setFocusItem(FocusItem{static_cast<Hit>(static_cast<int>(Hit::SettingsTab0) + tab),
                               -1, nullptr});
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::refreshPersonaCombo() {
    if (comboPersona_ == nullptr || controller_ == nullptr) return;
    personaComboUpdating_ = true;
    ::SendMessageW(comboPersona_, CB_RESETCONTENT, 0, 0);
    int selection = 0;
    const auto& list = controller_->personas();
    for (size_t i = 0; i < list.size(); ++i) {
        const std::wstring label = core::toWide(
            list[i].name.empty() ? list[i].id : list[i].name);
        ::SendMessageW(comboPersona_, CB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
        if (list[i].id == controller_->activePersonaId()) {
            selection = static_cast<int>(i);
        }
    }
    ::SendMessageW(comboPersona_, CB_SETCURSEL, static_cast<WPARAM>(selection), 0);
    personaComboUpdating_ = false;
}

void AppWindow::loadPersonaEditor() {
    const domain::Persona* persona = activePersona();
    if (persona == nullptr) return;
    const auto setText = [](HWND edit, const std::string& value) {
        if (edit != nullptr) {
            ::SetWindowTextW(edit, multilineForEdit(value).c_str());
        }
    };
    setText(edPersonaName_, persona->name);
    setText(edPersonaTagline_, persona->tagline);
    setText(edPersonaAvatar_, persona->avatar);
    setText(edPersonaColor_, persona->color);
    setText(edPersonaGreeting_, persona->greeting);
    setText(edPersonaPlanTools_,
            core::toUtf8(joinPolicyList(
                persona->toolPolicy.planModeTools.empty()
                    ? domain::defaultPlanModeTools()
                    : persona->toolPolicy.planModeTools)));
    if (chkPersonaStream_ != nullptr) {
        ::SendMessageW(chkPersonaStream_, BM_SETCHECK,
                       persona->streamOutput ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    if (chkPersonaSubagents_ != nullptr) {
        ::SendMessageW(chkPersonaSubagents_, BM_SETCHECK,
                       persona->toolPolicy.subagentsEnabled ? BST_CHECKED : BST_UNCHECKED,
                       0);
    }
    personaToolDraft_ = persona->toolPolicy;
    int selectedCount = 0;
    for (const auto& tool : agent::ToolRegistry::instance().tools()) {
        if (tool.source == "mcp" || tool.source == "subagent") continue;
        if (agent::toolEnabledByPolicy(tool, personaToolDraft_)) ++selectedCount;
    }
    std::wstring toolSummary = L"已选 " + std::to_wstring(selectedCount) + L" 个工具";
    setText(edPersonaTools_, core::toUtf8(toolSummary));
    setText(edPersonaSkills_, core::toUtf8(joinPolicyList(persona->toolPolicy.allowedSkills)));
    setText(edPersonaMcp_,
            core::toUtf8(joinPolicyList(persona->toolPolicy.allowedMcpServers)));
    setText(edPersonaPrompt_, persona->systemPrompt);
    setText(edPersonaRules_, persona->behaviorRules);
    personaDirty_ = false;
}

void AppWindow::selectPersonaFromCombo(int index) {
    if (controller_ == nullptr || personaComboUpdating_) return;
    if (index < 0 || index >= static_cast<int>(controller_->personas().size())) return;
    const std::string id = controller_->personas()[static_cast<size_t>(index)].id;
    if (id != controller_->activePersonaId()) {
        switchPersona(index);
    }
    settings_.activePersonaId = controller_->activePersonaId();
    controller_->saveSettings(settings_);
    refreshPersonaCombo();
    loadPersonaEditor();
}

void AppWindow::savePersonaFromDialog() {
    if (controller_ == nullptr || activePersona() == nullptr) return;
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    domain::Persona updated = *activePersona();
    updated.name = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaName_))));
    if (updated.name.empty()) {
        showToast(L"人设名称不能为空");
        return;
    }
    updated.tagline =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaTagline_))));
    updated.avatar =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaAvatar_))));
    updated.color =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaColor_))));
    if (updated.color.empty() || updated.color.front() != '#' ||
        updated.color.size() != 7) {
        showToast(L"颜色格式应为 #RRGGBB");
        return;
    }
    updated.greeting =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPersonaGreeting_))));
    updated.toolPolicy = personaToolDraft_;
    updated.streamOutput =
        chkPersonaStream_ == nullptr ||
        ::SendMessageW(chkPersonaStream_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    updated.toolPolicy.planModeTools = splitPolicyList(readEdit(edPersonaPlanTools_));
    updated.toolPolicy.subagentsEnabled =
        chkPersonaSubagents_ != nullptr &&
        ::SendMessageW(chkPersonaSubagents_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    updated.toolPolicy.allowedSkills = splitPolicyList(readEdit(edPersonaSkills_));
    updated.toolPolicy.allowedMcpServers = splitPolicyList(readEdit(edPersonaMcp_));
    const auto validate = [&](const std::vector<std::string>& selected,
                              const std::vector<std::string>& available,
                              const wchar_t* label) {
        std::wstring invalid;
        for (const auto& name : selected) {
            if (std::find(available.begin(), available.end(), name) !=
                available.end()) {
                continue;
            }
            if (!invalid.empty()) invalid += L", ";
            invalid += core::toWide(name);
        }
        if (invalid.empty()) return true;
        showToast(std::wstring(label) + L"不存在：" + shortened(invalid, 40));
        return false;
    };
    std::vector<std::string> availableTools;
    for (const auto& tool : agent::ToolRegistry::instance().tools()) {
        if (tool.source != "mcp") availableTools.push_back(tool.name);
    }
    std::vector<std::string> availablePlanTools = availableTools;
    for (const char* name : {"delegate", "subagent_wait", "subagent_status",
                             "subagent_cancel"}) {
        if (std::find(availablePlanTools.begin(), availablePlanTools.end(), name) ==
            availablePlanTools.end()) {
            availablePlanTools.push_back(name);
        }
    }
    std::vector<std::string> availableSkills;
    for (const auto& skill : skills_.all()) availableSkills.push_back(skill.name);
    std::vector<std::string> availableMcp;
    for (const auto& status : agent::McpManager::instance().statuses()) {
        availableMcp.push_back(status.name);
    }
    if (!validate(updated.toolPolicy.planModeTools, availablePlanTools, L"计划模式工具") ||
        !validate(updated.toolPolicy.allowedTools, availableTools, L"工具") ||
        !validate(updated.toolPolicy.allowedSkills, availableSkills, L"技") ||
        !validate(updated.toolPolicy.allowedMcpServers, availableMcp, L"MCP 服务")) {
        return;
    }
    updated.systemPrompt = multilineFromEdit(readEdit(edPersonaPrompt_));
    updated.behaviorRules = multilineFromEdit(readEdit(edPersonaRules_));
    std::string error;
    if (!controller_->updateActivePersona(updated, error)) {
        showToast(L"保存人设失败" + core::toWide(error));
        return;
    }
    settings_.activePersonaId = controller_->activePersonaId();
    controller_->saveSettings(settings_);
    reloadSkills();
    loadToolPlugins();
    refreshPersonaCombo();
    personaDirty_ = false;
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"人设已保");
}

void AppWindow::createPersonaFromMenu() {
    if (controller_ == nullptr) return;
    const auto presets = application::builtinPersonaPresets();
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    ::AppendMenuW(menu, MF_STRING, 1, L"空白人设");
    ::AppendMenuW(menu, MF_STRING, 2, L"从文件导入");
    if (!presets.empty()) ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < presets.size(); ++i) {
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(100 + i),
                      core::toWide(presets[i].name).c_str());
    }
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 0) return;
    if (command == 2) {
        importPersonaFromFile();
        return;
    }
    const std::string workspace =
        activeWorkspacePath().empty() ? defaultWorkspacePath_ : activeWorkspacePath();
    std::string id;
    std::string error;
    bool created = false;
    if (command == 1) {
        created = controller_->createCustom("新人", workspace, id, error);
    } else if (command >= 100 && command < 100 + presets.size()) {
        created = controller_->createFromPreset(presets[command - 100], workspace, id,
                                              error);
    }
    if (!created) {
        showToast(L"创建人设失败" + core::toWide(error));
        return;
    }
    settings_.activePersonaId = id;
    controller_->saveSettings(settings_);
    syncWorkspaceList();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    restoreActivePersonaSession();
    refreshPersonaView();
    loadPersonaEditor();
    showToast(L"人设已创");
}

void AppWindow::deleteActivePersona() {
    domain::Persona* persona = activePersona();
    if (persona == nullptr || controller_ == nullptr) return;
    if (persona->kind == domain::PersonaKind::Default) {
        showToast(L"默认人设不能删除");
        return;
    }
    if (::MessageBoxW(hwnd_, L"删除该人设及其全部工作空间和会话", L"删除人设",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    const std::string id = persona->id;
    std::vector<std::string> scratchIds;
    for (const auto& session : controller_->listAllSessions()) {
        if (session.personaId == id && !session.uuid.empty()) {
            scratchIds.push_back(session.uuid);
        }
    }
    for (auto it = sessionRegistry_.all().begin(); it != sessionRegistry_.all().end();) {
        if (it->second->meta.personaId == id) {
            if (subagents_) subagents_->cancelSession(it->first);
            if (it->second->service) it->second->service->shutdown();
            it = sessionRegistry_.all().erase(it);
        } else {
            ++it;
        }
    }
    std::string error;
    if (!controller_->deletePersona(id, error)) {
        showToast(L"ɾ������ʧ��" + core::toWide(error));
        return;
    }
    app::ScratchStore().removeSessions(scratchIds);
    removeSchedulesForPersona(id);
    sessionRegistry_.clearActive();
    settings_.activePersonaId = controller_->activePersonaId();
    controller_->saveSettings(settings_);
    syncWorkspaceList();
    reloadSkills();
    reloadMemory();
    loadToolPlugins();
    startNewChat();
    restoreActivePersonaSession();
    refreshPersonaView();
    loadPersonaEditor();
    showToast(L"人设已删");
}

void AppWindow::resetDefaultPersona() {
    domain::Persona* persona = activePersona();
    if (persona == nullptr || controller_ == nullptr ||
        persona->kind != domain::PersonaKind::Default) {
        return;
    }
    if (::MessageBoxW(hwnd_, L"恢复内置默认人设的描述、提示词和行为规则？", L"恢复默认",
                      MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    std::string error;
    if (!controller_->resetDefaultPersona(defaultWorkspacePath_, error)) {
        showToast(L"恢复默认失败" + core::toWide(error));
        return;
    }
    refreshPersonaCombo();
    loadPersonaEditor();
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"已恢复默认人");
}

void AppWindow::pickPersonaColor() {
    if (edPersonaColor_ == nullptr) return;
    wchar_t text[32]{};
    ::GetWindowTextW(edPersonaColor_, text, static_cast<int>(std::size(text)));
    const D2D1_COLOR_F current = colorFromHex(core::toUtf8(text), theme_.accent);
    static COLORREF customColors[16]{};
    CHOOSECOLORW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = hwnd_;
    dialog.rgbResult = colorRef(current);
    dialog.lpCustColors = customColors;
    dialog.Flags = CC_FULLOPEN | CC_RGBINIT;
    if (!::ChooseColorW(&dialog)) return;
    char buffer[16]{};
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X",
                  GetRValue(dialog.rgbResult), GetGValue(dialog.rgbResult),
                  GetBValue(dialog.rgbResult));
    ::SetWindowTextW(edPersonaColor_, core::toWide(buffer).c_str());
}

void AppWindow::pickPersonaCapability(int kind) {
    domain::Persona* persona = activePersona();
    if (persona == nullptr) return;
    if (kind == 1) {
        struct Group {
            std::string key;
            std::wstring label;
        };
        const std::vector<Group> groups = {
            {"core", L"核心工具"}, {"coding", L"编程包"}, {"ops", L"运维包"},
            {"life", L"生活办公包"}, {"computer", L"桌面控制包"},
            {"plugin", L"插件"}, {"other", L"其他"}};
        std::vector<platform::GroupedCheckItem> entries;
        std::vector<bool> checked;
        std::vector<int> groupRows;
        const auto allTools = agent::ToolRegistry::instance().tools();
        for (const auto& group : groups) {
            groupRows.push_back(static_cast<int>(entries.size()));
            entries.push_back(platform::GroupedCheckItem{group.label, {}, -1});
            checked.push_back(false);
            std::vector<const agent::Tool*> members;
            for (const auto& tool : allTools) {
                if (tool.source == "mcp" || tool.source == "subagent") continue;
                std::string key = tool.source == "plugin"
                                      ? "plugin"
                                      : agent::toolpacks::normalize(tool.pack);
                if (key != "core" && key != "coding" && key != "ops" &&
                    key != "life" && key != "computer") {
                    key = "other";
                }
                if (key != group.key) continue;
                members.push_back(&tool);
            }
            std::sort(members.begin(), members.end(),
                      [](const agent::Tool* a, const agent::Tool* b) {
                          return a->name < b->name;
                      });
            for (const auto* tool : members) {
                entries.push_back(platform::GroupedCheckItem{
                    core::toWide(tool->name) + L"  [" +
                        core::toWide(tool->category) + L"]",
                    tool->name, groupRows.back()});
                checked.push_back(
                    agent::toolEnabledByPolicy(*tool, personaToolDraft_));
            }
        }
        if (!platform::pickGroupedCheckList(hwnd_, L"选择人设工具", entries,
                                            checked)) {
            return;
        }
        std::vector<std::string> selected;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].parent >= 0 && checked[i]) {
                selected.push_back(entries[i].value);
            }
        }
        personaToolDraft_.enabledToolPacks = {"core", "coding", "ops", "life"};
        personaToolDraft_.allowedTools = selected;
        personaToolDraft_.blockedTools.clear();
        if (selected.empty()) {
            personaToolDraft_.allowedTools.clear();
            for (const auto& tool : agent::ToolRegistry::instance().tools()) {
                if (tool.source != "mcp" && tool.source != "subagent") {
                    personaToolDraft_.blockedTools.push_back(tool.name);
                }
            }
        }
        if (edPersonaTools_ != nullptr) {
            const std::wstring summary =
                L"已选 " + std::to_wstring(selected.size()) + L" 个工具";
            ::SetWindowTextW(edPersonaTools_, summary.c_str());
        }
        ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
        return;
    }
    std::vector<std::wstring> items;
    std::vector<std::string> values;
    std::vector<std::string> current;
    std::vector<std::string> blocked;
    if (kind == 4) {
        for (const auto& tool : agent::ToolRegistry::instance().tools()) {
            if (tool.source == "mcp") continue;
            values.push_back(tool.name);
            items.push_back(core::toWide(tool.name) + L"  [" +
                            core::toWide(tool.category) + L"]");
        }
        current = persona->toolPolicy.planModeTools.empty()
                      ? domain::defaultPlanModeTools()
                      : persona->toolPolicy.planModeTools;
    } else if (kind == 1) {
        for (const auto& pack : agent::toolpacks::professional()) {
            values.push_back("[pack]" + pack);
            items.push_back(L"工具包 · " + core::toWide(agent::toolpacks::label(pack)) +
                            L"（" + core::toWide(pack) + L"）");
        }
        for (const auto& tool : agent::ToolRegistry::instance().tools()) {
            if (tool.source == "mcp") continue;
            values.push_back(tool.name);
            items.push_back(core::toWide(tool.name) + L"  [" +
                            core::toWide(tool.category) + L" · " +
                            core::toWide(agent::toolpacks::label(tool.pack)) + L"]");
        }
        current = persona->toolPolicy.allowedTools;
        blocked = persona->toolPolicy.blockedTools;
    } else if (kind == 2) {
        for (const auto& skill : skills_.all()) {
            values.push_back(skill.name);
            items.push_back(core::toWide(skill.name) + L"  [" +
                            core::toWide(skill.source) + L"]");
        }
        current = persona->toolPolicy.allowedSkills;
    } else {
        for (const auto& status : agent::McpManager::instance().statuses()) {
            values.push_back(status.name);
            items.push_back(core::toWide(status.name) + L"  [" +
                            std::to_wstring(status.toolCount) + L" tools]");
        }
        current = persona->toolPolicy.allowedMcpServers;
    }
    if (items.empty()) {
        showToast(L"没有可选项");
        return;
    }
    std::vector<bool> checked(values.size(), false);
    const std::string packPrefix = "[pack]";
    const auto packEnabled = [&](const std::string& pack) {
        if (pack == agent::toolpacks::kCore) return true;
        return std::find(persona->toolPolicy.enabledToolPacks.begin(),
                         persona->toolPolicy.enabledToolPacks.end(),
                         pack) != persona->toolPolicy.enabledToolPacks.end();
    };
    for (size_t i = 0; i < values.size(); ++i) {
        if (kind == 1 && values[i].rfind(packPrefix, 0) == 0) {
            checked[i] = packEnabled(values[i].substr(packPrefix.size()));
            continue;
        }
        if (kind == 1) {
            const std::string pack = agent::toolpacks::toolPackName(values[i]);
            checked[i] = current.empty() ? packEnabled(pack)
                                         : std::find(current.begin(), current.end(),
                                                     values[i]) != current.end();
            if (std::find(blocked.begin(), blocked.end(), values[i]) !=
                blocked.end()) {
                checked[i] = false;
            }
            continue;
        }
        checked[i] = current.empty() ||
                     std::find(current.begin(), current.end(), values[i]) !=
                         current.end();
    }
    const wchar_t* title = kind == 4 ? L"选择计划模式工具"
                            : kind == 1 ? L"选择工具包与工具"
                            : kind == 2 ? L"选择技能"
                                        : L"选择 MCP 服务";
    if (!platform::pickCheckList(hwnd_, title, items, checked)) return;
    std::vector<std::string> selected;
    for (size_t i = 0; i < values.size(); ++i) {
        if (checked[i]) selected.push_back(values[i]);
    }
    if (kind == 1) {
        const auto hasValue = [&](const std::string& value) {
            return std::find(selected.begin(), selected.end(), value) !=
                   selected.end();
        };
        std::vector<std::string> filtered;
        for (const auto& value : selected) {
            if (value.rfind(packPrefix, 0) == 0) {
                filtered.push_back(value);
                continue;
            }
            const std::string pack = agent::toolpacks::toolPackName(value);
            if (pack == agent::toolpacks::kCore || hasValue(packPrefix + pack)) {
                filtered.push_back(value);
            }
        }
        selected = std::move(filtered);
    }
    const std::wstring text = joinPolicyList(selected);
    HWND target = kind == 4 ? edPersonaPlanTools_
                  : kind == 1 ? edPersonaTools_
                  : kind == 2 ? edPersonaSkills_
                              : edPersonaMcp_;
    if (target != nullptr) ::SetWindowTextW(target, text.c_str());
}

void AppWindow::reloadSkills() {
    const domain::Persona* persona = activePersona();
    skills_.discover(core::toWide(activeWorkspacePath()),
                     persona == nullptr ? std::vector<std::string>{}
                                       : persona->toolPolicy.allowedSkills);
    if (settingsOpen_ && settingsTab_ == 3) refreshSkillDetail();
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        runtime->basePromptTokens = -1;
    }
}

void AppWindow::reloadMemory() {
    memory_.reload(core::toWide(activeWorkspacePath()));
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        runtime->basePromptTokens = -1;
    }
}

void AppWindow::loadMcpServers() {
    storage::McpStore store;
    std::string error;
    if (!store.load(mcpServers_, error)) {
        showToast(L"MCP 配置读取失败" + core::toWide(error));
    }
    mcpIndex_ = mcpServers_.empty() ? -1 : 0;
}

void AppWindow::refreshMcpList() {
    if (listMcp_ == nullptr) return;
    ::SendMessageW(listMcp_, LB_RESETCONTENT, 0, 0);
    for (const auto& server : mcpServers_) {
        ::SendMessageW(listMcp_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(core::toWide(server.name).c_str()));
    }
    if (mcpIndex_ >= 0 && mcpIndex_ < static_cast<int>(mcpServers_.size())) {
        ::SendMessageW(listMcp_, LB_SETCURSEL, static_cast<WPARAM>(mcpIndex_), 0);
    }
    ::InvalidateRect(listMcp_, nullptr, TRUE);
}

void AppWindow::loadMcpEditor() {
    const bool valid =
        mcpIndex_ >= 0 && mcpIndex_ < static_cast<int>(mcpServers_.size());
    const storage::McpServerConfig* server =
        valid ? &mcpServers_[static_cast<size_t>(mcpIndex_)] : nullptr;
    const auto setText = [](HWND edit, const std::string& value, bool multiline) {
        if (edit == nullptr) return;
        const std::wstring text =
            multiline ? multilineForEdit(value) : core::toWide(value);
        ::SetWindowTextW(edit, text.c_str());
    };
    mcpComboUpdating_ = true;
    if (comboMcpEnabled_ != nullptr) {
        ::SendMessageW(comboMcpEnabled_, CB_SETCURSEL,
                       server != nullptr && !server->enabled ? 1 : 0, 0);
    }
    mcpComboUpdating_ = false;
    if (comboMcpTransport_ != nullptr) {
        int transportIndex = 0;
        if (server != nullptr && server->transport == "http") transportIndex = 1;
        if (server != nullptr && server->transport == "sse") transportIndex = 2;
        ::SendMessageW(comboMcpTransport_, CB_SETCURSEL,
                       static_cast<WPARAM>(transportIndex), 0);
    }
    if (server == nullptr) {
        setText(edMcpName_, {}, false);
        setText(edMcpCommand_, {}, false);
        setText(edMcpArgs_, {}, true);
        setText(edMcpEnv_, {}, true);
        setText(edMcpCwd_, {}, false);
        setText(edMcpUrl_, {}, false);
        setText(edMcpHeaders_, {}, true);
        return;
    }
    setText(edMcpName_, server->name, false);
    setText(edMcpCommand_, server->command, false);
    std::string args;
    for (const auto& arg : server->args) {
        if (!args.empty()) args += "\n";
        args += arg;
    }
    setText(edMcpArgs_, args, true);
    std::string env;
    for (const auto& [key, value] : server->env) {
        if (!env.empty()) env += "\n";
        env += key + "=" + value;
    }
    setText(edMcpEnv_, env, true);
    setText(edMcpCwd_, server->cwd, false);
    setText(edMcpUrl_, server->url, false);
    std::string headers;
    for (const auto& [key, value] : server->headers) {
        if (!headers.empty()) headers += "\n";
        headers += key + ": " + value;
    }
    setText(edMcpHeaders_, headers, true);
}

void AppWindow::storeMcpEditor() {
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) return;
    auto& server = mcpServers_[static_cast<size_t>(mcpIndex_)];
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    server.name = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpName_))));
    if (server.name.empty()) server.name = "mcp-server";
    server.command = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpCommand_))));
    server.cwd = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpCwd_))));
    server.url = core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edMcpUrl_))));
    if (comboMcpTransport_ != nullptr) {
        const int transport = static_cast<int>(
            ::SendMessageW(comboMcpTransport_, CB_GETCURSEL, 0, 0));
        server.transport = transport == 1 ? "http" : transport == 2 ? "sse" : "stdio";
    }
    server.enabled = comboMcpEnabled_ == nullptr ||
                     ::SendMessageW(comboMcpEnabled_, CB_GETCURSEL, 0, 0) == 0;
    server.args.clear();
    std::wstring argsText = readEdit(edMcpArgs_);
    std::wstring line;
    for (size_t i = 0; i <= argsText.size(); ++i) {
        if (i < argsText.size() && argsText[i] != L'\n') {
            if (argsText[i] != L'\r') line.push_back(argsText[i]);
            continue;
        }
        const std::string arg = core::trimAscii(core::toUtf8(line));
        if (!arg.empty()) server.args.push_back(arg);
        line.clear();
    }
    server.env.clear();
    std::wstring envText = readEdit(edMcpEnv_);
    line.clear();
    for (size_t i = 0; i <= envText.size(); ++i) {
        if (i < envText.size() && envText[i] != L'\n') {
            if (envText[i] != L'\r') line.push_back(envText[i]);
            continue;
        }
        const std::string entry = core::trimAscii(core::toUtf8(line));
        line.clear();
        const size_t equals = entry.find('=');
        if (equals == std::string::npos) continue;
        const std::string key = core::trimAscii(entry.substr(0, equals));
        const std::string value = core::trimAscii(entry.substr(equals + 1));
        if (!key.empty()) server.env.emplace_back(key, value);
    }
    server.headers.clear();
    std::wstring headersText = readEdit(edMcpHeaders_);
    line.clear();
    for (size_t i = 0; i <= headersText.size(); ++i) {
        if (i < headersText.size() && headersText[i] != L'\n') {
            if (headersText[i] != L'\r') line.push_back(headersText[i]);
            continue;
        }
        const std::string entry = core::trimAscii(core::toUtf8(line));
        line.clear();
        const size_t colon = entry.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = core::trimAscii(entry.substr(0, colon));
        const std::string value = core::trimAscii(entry.substr(colon + 1));
        if (!key.empty()) server.headers.emplace_back(key, value);
    }
}

void AppWindow::refreshMcpTools() {
    if (listMcpTools_ == nullptr || edMcpToolDetail_ == nullptr) return;
    mcpVisibleTools_.clear();
    mcpToolsSourceLabel_.clear();
    ::SendMessageW(listMcpTools_, LB_RESETCONTENT, 0, 0);
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) {
        mcpToolIndex_ = 0;
        ::SetWindowTextW(edMcpToolDetail_, L"请选择左侧 MCP 服务");
        return;
    }
    const auto& config = mcpServers_[static_cast<size_t>(mcpIndex_)];
    for (const auto& status : agent::McpManager::instance().statuses()) {
        if (status.name != config.name || !status.connected) continue;
        if (!status.toolInfos.empty()) {
            mcpVisibleTools_ = status.toolInfos;
        } else {
            for (const auto& name : status.tools) {
                agent::McpToolInfo info;
                info.name = name;
                mcpVisibleTools_.push_back(std::move(info));
            }
        }
        mcpToolsSourceLabel_ = L"已连接";
        break;
    }
    if (mcpVisibleTools_.empty()) {
        const auto tested = mcpTestTools_.find(config.name);
        if (tested != mcpTestTools_.end()) {
            mcpVisibleTools_ = tested->second;
            mcpToolsSourceLabel_ = L"测试结果";
        }
    }
    if (mcpVisibleTools_.empty()) {
        mcpToolIndex_ = 0;
        ::SetWindowTextW(edMcpToolDetail_,
                         L"该服务尚未连接，请先点「测试」或「重载」");
        return;
    }
    for (const auto& tool : mcpVisibleTools_) {
        std::wstring label = core::toWide(tool.name);
        if (!tool.description.empty()) {
            label += L"  —  " + shortened(core::toWide(tool.description), 60);
        }
        ::SendMessageW(listMcpTools_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
    }
    mcpToolIndex_ = std::clamp(mcpToolIndex_, 0,
                               static_cast<int>(mcpVisibleTools_.size()) - 1);
    ::SendMessageW(listMcpTools_, LB_SETCURSEL,
                   static_cast<WPARAM>(mcpToolIndex_), 0);
    refreshMcpToolDetail();
}

void AppWindow::refreshMcpToolDetail() {
    if (edMcpToolDetail_ == nullptr) return;
    if (mcpToolIndex_ < 0 ||
        mcpToolIndex_ >= static_cast<int>(mcpVisibleTools_.size())) {
        ::SetWindowTextW(edMcpToolDetail_, L"选择左侧工具查看详情");
        return;
    }
    const auto& tool = mcpVisibleTools_[static_cast<size_t>(mcpToolIndex_)];
    const std::string server =
        mcpIndex_ >= 0 && mcpIndex_ < static_cast<int>(mcpServers_.size())
            ? mcpServers_[static_cast<size_t>(mcpIndex_)].name
            : std::string();
    std::wstring text;
    text += L"名称  " + core::toWide(tool.name) + L"\r\n";
    text += L"服务  " + core::toWide(server) + L"\r\n";
    text += L"来源  " +
            (mcpToolsSourceLabel_.empty() ? L"未知" : mcpToolsSourceLabel_) +
            L"\r\n";
    text += L"审批  需要确认，可在「设置 - 工具」中调整\r\n\r\n";
    text += L"说明\r\n" +
            (tool.description.empty() ? L"(无说明)"
                                      : core::toWide(tool.description)) +
            L"\r\n\r\n";
    text += L"参数 Schema\r\n";
    if (!tool.inputSchema.isNull()) {
        const std::wstring schema = core::toWide(tool.inputSchema.dump(2));
        std::wstring formatted;
        formatted.reserve(schema.size() + schema.size() / 8);
        for (size_t i = 0; i < schema.size(); ++i) {
            if (schema[i] == L'\n' && (i == 0 || schema[i - 1] != L'\r')) {
                formatted.push_back(L'\r');
            }
            formatted.push_back(schema[i]);
        }
        text += formatted;
    } else {
        text += L"(无)";
    }
    ::SetWindowTextW(edMcpToolDetail_, text.c_str());
    ::SendMessageW(edMcpToolDetail_, EM_SETSEL, 0, 0);
    ::SendMessageW(edMcpToolDetail_, EM_SCROLLCARET, 0, 0);
}

void AppWindow::selectMcpServer(int index) {
    if (index < 0 || index >= static_cast<int>(mcpServers_.size())) return;
    storeMcpEditor();
    mcpIndex_ = index;
    loadMcpEditor();
    if (mcpToolsView_) refreshMcpTools();
}

void AppWindow::createMcpServer() {
    storeMcpEditor();
    storage::McpServerConfig server;
    server.name = "新服务";
    int suffix = 2;
    while (std::any_of(mcpServers_.begin(), mcpServers_.end(),
                       [&](const storage::McpServerConfig& item) {
                           return item.name == server.name;
                       })) {
        server.name = "新服务" + std::to_string(suffix++);
    }
    server.command = "npx";
    server.args = {"-y", "@modelcontextprotocol/server-filesystem", "."};
    mcpServers_.push_back(std::move(server));
    mcpIndex_ = static_cast<int>(mcpServers_.size()) - 1;
    refreshMcpList();
    loadMcpEditor();
}

void AppWindow::deleteMcpServer() {
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) return;
    if (::MessageBoxW(hwnd_, L"删除该 MCP 服务？", L"删除 MCP 服务",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    mcpServers_.erase(mcpServers_.begin() + mcpIndex_);
    if (mcpServers_.empty()) {
        mcpIndex_ = -1;
    } else if (mcpIndex_ >= static_cast<int>(mcpServers_.size())) {
        mcpIndex_ = static_cast<int>(mcpServers_.size()) - 1;
    }
    refreshMcpList();
    loadMcpEditor();
}

void AppWindow::saveMcpSettingsFromDialog() {
    storeMcpEditor();
    storage::McpStore store;
    std::string error;
    if (!store.save(mcpServers_, error)) {
        showToast(L"保存 MCP 配置失败" + core::toWide(error));
        return;
    }
    showToast(L"MCP 配置已保存，正在重载");
    startMcpReload();
}

void AppWindow::loadPluginTools() {
    storage::ToolPluginStore store;
    std::string error;
    if (!store.load(pluginTools_, error)) {
        showToast(L"工具插件读取失败" + core::toWide(error));
    }
}

void AppWindow::refreshPluginEditor() {
    pluginToolIndex_ = -1;
    if (listTools_ == nullptr) return;
    const int selected = toolIndexForListRow(static_cast<int>(
        ::SendMessageW(listTools_, LB_GETCURSEL, 0, 0)));
    if (selected < 0 || selected >= static_cast<int>(toolList_.size())) return;
    const agent::Tool& tool = toolList_[static_cast<size_t>(selected)];
    if (tool.source != "plugin") return;
    for (size_t i = 0; i < pluginTools_.size(); ++i) {
        if (pluginTools_[i].name != tool.name) continue;
        pluginToolIndex_ = static_cast<int>(i);
        const auto& config = pluginTools_[i];
        const auto setText = [](HWND edit, const std::string& value, bool multiline) {
            if (edit == nullptr) return;
            ::SetWindowTextW(edit, multiline ? multilineForEdit(value).c_str()
                                             : core::toWide(value).c_str());
        };
        setText(edPluginName_, config.name, false);
        setText(edPluginDescription_, config.description, false);
        setText(edPluginWorkingDir_, config.workingDirectory, false);
        setText(edPluginTimeout_, std::to_string(config.timeoutSeconds), false);
        if (comboPluginMode_ != nullptr) {
            pluginToolUpdating_ = true;
            ::SendMessageW(comboPluginMode_, CB_SETCURSEL,
                           config.useExec ? 0 : 1, 0);
            pluginToolUpdating_ = false;
        }
        std::string exec;
        for (const auto& arg : config.execArgs) {
            if (!exec.empty()) exec += "\n";
            exec += arg;
        }
        setText(edPluginExec_, exec, true);
        setText(edPluginCommand_, config.command, true);
        setText(edPluginParams_,
                config.parameters.isObject() ? config.parameters.dump(2) : "{}", true);
        return;
    }
}

void AppWindow::savePluginTool() {
    if (pluginToolIndex_ < 0 ||
        pluginToolIndex_ >= static_cast<int>(pluginTools_.size())) {
        showToast(L"请选择一个插件工");
        return;
    }
    const auto readEdit = [](HWND edit) -> std::wstring {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return text;
    };
    auto& config = pluginTools_[static_cast<size_t>(pluginToolIndex_)];
    const std::string name =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPluginName_))));
    if (name.empty() || name.size() > 64 ||
        !std::all_of(name.begin(), name.end(), [](unsigned char c) {
            return std::isalnum(c) || c == '_' || c == '-';
        })) {
        showToast(L"工具名称只能包含字母、数字、_ 和 -");
        return;
    }
    for (size_t i = 0; i < pluginTools_.size(); ++i) {
        if (i != static_cast<size_t>(pluginToolIndex_) &&
            pluginTools_[i].name == name) {
            showToast(L"工具名称已存");
            return;
        }
    }
    const std::string paramsText =
        core::toUtf8(readEdit(edPluginParams_));
    std::string parseError;
    const core::Json params = core::Json::parse(paramsText, &parseError);
    if (!parseError.empty() || !params.isObject()) {
        showToast(L"参数 JSON 无效" + core::toWide(parseError));
        return;
    }
    config.name = name;
    config.description =
        core::trimAscii(core::toUtf8(trimWhitespace(readEdit(edPluginDescription_))));
    config.workingDirectory = core::trimAscii(
        core::toUtf8(trimWhitespace(readEdit(edPluginWorkingDir_))));
    if (config.workingDirectory.empty()) config.workingDirectory = ".";
    const std::string timeoutText = core::toUtf8(
        trimWhitespace(readEdit(edPluginTimeout_)));
    config.timeoutSeconds =
        std::max(1, std::min(std::atoi(timeoutText.c_str()), 600));
    config.parameters = params;
    config.useExec = comboPluginMode_ == nullptr ||
                     ::SendMessageW(comboPluginMode_, CB_GETCURSEL, 0, 0) == 0;
    config.execArgs.clear();
    if (config.useExec) {
        std::wstring text = readEdit(edPluginExec_);
        std::wstring line;
        for (size_t i = 0; i <= text.size(); ++i) {
            if (i < text.size() && text[i] != L'\n') {
                if (text[i] != L'\r') line.push_back(text[i]);
                continue;
            }
            const std::string arg = core::trimAscii(core::toUtf8(line));
            line.clear();
            if (!arg.empty()) config.execArgs.push_back(arg);
        }
        if (config.execArgs.empty()) {
            showToast(L"exec 至少需要一个参");
            return;
        }
        config.command.clear();
    } else {
        config.command = core::toUtf8(readEdit(edPluginCommand_));
        if (core::trimAscii(config.command).empty()) {
            showToast(L"command 不能为空");
            return;
        }
        config.execArgs.clear();
    }
    storage::ToolPluginStore store;
    std::string error;
    if (!store.save(pluginTools_, error)) {
        showToast(L"保存工具插件失败" + core::toWide(error));
        return;
    }
    loadToolPlugins();
    refreshToolList();
    showToast(L"工具已保");
}

void AppWindow::createPluginTool() {
    loadPluginTools();
    storage::PluginToolConfig config;
    std::string name = "my_tool";
    int suffix = 2;
    while (std::any_of(pluginTools_.begin(), pluginTools_.end(),
                       [&](const storage::PluginToolConfig& item) {
                           return item.name == name;
                       })) {
        name = "my_tool_" + std::to_string(suffix++);
    }
    config.name = name;
    config.description = "自定义工";
    config.useExec = true;
    config.execArgs = {"cmd", "/c", "echo", "{text}"};
    config.parameters = core::Json::makeObject();
    config.parameters.set("type", core::Json("object"));
    core::Json properties = core::Json::makeObject();
    core::Json text = core::Json::makeObject();
    text.set("type", core::Json("string"));
    properties.set("text", std::move(text));
    config.parameters.set("properties", std::move(properties));
    pluginTools_.push_back(std::move(config));
    storage::ToolPluginStore store;
    std::string error;
    if (!store.save(pluginTools_, error)) {
        showToast(L"创建工具失败" + core::toWide(error));
        return;
    }
    loadToolPlugins();
    refreshToolList();
    if (listTools_ != nullptr) {
        for (size_t i = 0; i < toolList_.size(); ++i) {
            if (toolList_[i].name == name) {
                const int row = listRowForToolIndex(static_cast<int>(i));
                if (row >= 0) {
                    ::SendMessageW(listTools_, LB_SETCURSEL,
                                   static_cast<WPARAM>(row), 0);
                }
                break;
            }
        }
    }
    refreshToolDetail();
}

void AppWindow::deletePluginTool() {
    if (pluginToolIndex_ < 0 ||
        pluginToolIndex_ >= static_cast<int>(pluginTools_.size())) {
        showToast(L"请选择一个插件工");
        return;
    }
    if (::MessageBoxW(hwnd_, L"删除该自定义工具", L"删除工具",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    pluginTools_.erase(pluginTools_.begin() + pluginToolIndex_);
    pluginToolIndex_ = -1;
    storage::ToolPluginStore store;
    std::string error;
    if (!store.save(pluginTools_, error)) {
        showToast(L"删除工具失败" + core::toWide(error));
        return;
    }
    loadToolPlugins();
    refreshToolList();
    showToast(L"工具已删");
}

void AppWindow::previewPluginJson() {
    storage::ToolPluginStore store;
    if (edToolPreview_ != nullptr) {
        ::SetWindowTextW(
            edToolPreview_,
            core::toWide(store.toJson(pluginTools_).dump(2)).c_str());
    }
}

agent::PluginLoadReport AppWindow::loadToolPlugins() {
    std::vector<std::wstring> paths;
    paths.push_back(toolsConfigPath());
    if (!activeWorkspacePath().empty()) {
        paths.push_back(core::joinPath(core::toWide(activeWorkspacePath()),
                                    L".benben\\tools.json"));
    }
    agent::PluginLoadReport report = agent::ToolRegistry::instance().loadPlugins(paths);
    for (const auto& error : report.errors) {
        core::logWarn("tool plugin: " + error);
    }
    core::logInfo("tool plugins loaded: " + std::to_string(report.loaded));
    applyToolSettings();
    return report;
}

void AppWindow::saveToolSettingsFromDialog() {
    if (edTools_ == nullptr) return;
    const int length = ::GetWindowTextLengthW(edTools_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edTools_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));

    const std::string utf8 = core::toUtf8(text);
    std::string parseError;
    const core::Json root = core::Json::parse(utf8, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        showToast(L"JSON 无效" + core::toWide(parseError));
        return;
    }
    const core::Json* tools = root.find("tools");
    if (tools == nullptr || !tools->isArray()) {
        showToast(L"JSON 必须包含 tools 数组");
        return;
    }

    core::ensureDir(core::appDataDir());
    const std::wstring path = toolsConfigPath();
    const std::wstring temp = path + L".tmp";
    {
        std::ofstream output(std::filesystem::path(temp),
                             std::ios::binary | std::ios::trunc);
        if (!output) {
            showToast(L"无法写入工具配置");
            return;
        }
        output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        output.flush();
        if (!output) {
            showToast(L"无法写入工具配置");
            return;
        }
    }
    if (!::MoveFileExW(temp.c_str(), path.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(temp.c_str());
        showToast(L"无法保存工具配置");
        return;
    }

    const agent::PluginLoadReport report = loadToolPlugins();
    if (!report.errors.empty()) {
        core::logWarn("tool config: " + report.errors.front());
        showToast(L"已保存；" + std::to_wstring(report.errors.size()) +
                  L" 个工具配置有误，详情见日");
        return;
    }
    showToast(L"工具已保存并重载" + std::to_wstring(report.loaded));
}

void AppWindow::saveMemorySettingsFromDialog() {
    if (edMemory_ == nullptr) return;
    const int length = ::GetWindowTextLengthW(edMemory_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edMemory_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    std::string error;
    if (!memory_.saveAll(core::toUtf8(text), error)) {
        showToast(L"保存记忆失败" + core::toWide(error));
        return;
    }
    reloadMemory();
    showToast(L"记忆已保");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::fetchModels(bool forModelList) {
    if (settingsOpen_) storeActiveProviderDraft();
    auto connection = currentConnection();
    if (connection.baseUrl.empty()) {
        showToast(L"请先填写 Base URL");
        return;
    }
    const std::string providerId = settings_.activeProvider;
    HWND target = hwnd_;
    std::thread([connection = std::move(connection), target, forModelList,
                 providerId]() mutable {
        platform::WinHttpTransport transport;
        auto client = api::makeChatClient(transport, std::move(connection));
        client->setMaxRetries(1);
        client->setTimeoutSeconds(30);
        std::vector<std::string> models;
        std::string error;
        client->listModels(models, error);
        auto* payload = new ModelsPayload{std::move(models), std::move(error),
                                          forModelList, providerId};
        if (!::PostMessageW(target, kModelsFetchedMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
    showToast(L"正在拉取模型");
}

void AppWindow::onModelsFetched(LPARAM lParam) {
    std::unique_ptr<ModelsPayload> payload(reinterpret_cast<ModelsPayload*>(lParam));
    if (!payload) return;
    if (!payload->error.empty()) {
        showToast(L"拉取模型失败" + core::toWide(payload->error));
        return;
    }
    if (payload->models.empty()) {
        showToast(L"模型列表为空");
        return;
    }
    const auto modelLess = [](const std::string& a, const std::string& b) {
        const size_t count = std::min(a.size(), b.size());
        for (size_t i = 0; i < count; ++i) {
            const unsigned char ca = static_cast<unsigned char>(a[i]);
            const unsigned char cb = static_cast<unsigned char>(b[i]);
            const unsigned char la = ca >= 'A' && ca <= 'Z' ? ca + 32 : ca;
            const unsigned char lb = cb >= 'A' && cb <= 'Z' ? cb + 32 : cb;
            if (la != lb) return la < lb;
        }
        return a.size() < b.size();
    };
    std::sort(payload->models.begin(), payload->models.end(), modelLess);
    if (payload->forModelList) {
        if (payload->providerId != settings_.activeProvider) {
            showToast(L"供应商已切换，已忽略旧模型列");
            return;
        }
        if (!modelCandidatesLoaded_ ||
            modelCandidatesProvider_ != settings_.activeProvider) {
            reloadModelCandidates();
        }
        applyModelCandidateFields();
        for (const auto& id : payload->models) {
            const auto found =
                std::find_if(modelCandidates_.begin(), modelCandidates_.end(),
                             [&](const ModelCandidate& candidate) {
                                 return candidate.id == id;
                             });
            if (found == modelCandidates_.end()) {
                ModelCandidate candidate;
                candidate.id = id;
                candidate.name = id;
                candidate.checked = false;
                modelCandidates_.push_back(std::move(candidate));
            }
        }
        const std::string selectedId =
            modelEditIndex_ >= 0 &&
                    modelEditIndex_ < static_cast<int>(modelCandidates_.size())
                ? modelCandidates_[static_cast<size_t>(modelEditIndex_)].id
                : settings_.connection.model;
        std::stable_sort(modelCandidates_.begin(), modelCandidates_.end(),
                         [&](const ModelCandidate& a, const ModelCandidate& b) {
                             return modelLess(a.id, b.id);
                         });
        int selectedIndex = -1;
        for (size_t i = 0; i < modelCandidates_.size(); ++i) {
            if (modelCandidates_[i].id == selectedId) {
                selectedIndex = static_cast<int>(i);
                break;
            }
        }
        modelEditIndex_ = selectedIndex;
        refreshModelList();
        if (selectedIndex < 0) {
            loadModelCandidate(0);
        } else {
            loadModelCandidate(selectedIndex);
        }
        showToast(L"已获取 " + std::to_wstring(payload->models.size()) +
                  L" 个模型，勾选后保存");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const size_t count = std::min<size_t>(payload->models.size(), 80);
    for (size_t i = 0; i < count; ++i) {
        ::AppendMenuW(menu, MF_STRING, static_cast<UINT_PTR>(i + 1),
                      core::toWide(payload->models[i]).c_str());
    }
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command >= 1 && command <= count && edModel_ != nullptr) {
        ::SetWindowTextW(edModel_,
                         core::toWide(payload->models[command - 1]).c_str());
        refreshContextFieldFromModel();
    }
}

void AppWindow::startMcpReload() {
    if (mcpLoading_) {
        showToast(L"MCP 正在连接，请稍候");
        return;
    }
    if (mcpTestPending_) {
        showToast(L"MCP 正在测试，请稍候");
        return;
    }
    mcpLoading_ = true;
    const HWND target = hwnd_;
    const std::wstring path = core::joinPath(core::appDataDir(), L"mcp.json");
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    std::thread([target, path]() {
        auto errors = agent::McpManager::instance().load(path);
        auto* payload = new McpPayload{std::move(errors)};
        if (!::PostMessageW(target, kMcpLoadedMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void AppWindow::testMcpServer() {
    if (mcpLoading_ || mcpTestPending_) {
        showToast(mcpLoading_ ? L"MCP 正在连接，请稍候" : L"MCP 正在测试，请稍候");
        return;
    }
    if (mcpIndex_ < 0 || mcpIndex_ >= static_cast<int>(mcpServers_.size())) {
        showToast(L"请先选择一个 MCP 服务");
        return;
    }
    storeMcpEditor();
    storage::McpServerConfig config = mcpServers_[static_cast<size_t>(mcpIndex_)];
    mcpTestPending_ = true;
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    const HWND target = hwnd_;
    std::thread([target, config = std::move(config)]() {
        agent::McpClient client;
        std::string error;
        bool ok = false;
        if (config.transport == "stdio") {
            if (config.command.empty()) {
                error = "command is empty";
            } else {
                ok = client.start(config.command, config.args, error, config.env,
                                  config.cwd);
            }
        } else if (config.url.empty()) {
            error = "URL is empty";
        } else {
            ok = client.startHttp(config.url, config.headers,
                                  config.transport == "sse", error);
        }
        auto* payload = new McpTestPayload();
        payload->name = config.name.empty()
                            ? (config.command.empty() ? config.url : config.command)
                            : config.name;
        payload->transport = config.transport;
        if (ok) {
            std::vector<core::Json> tools;
            ok = client.listTools(tools, error);
            if (ok) {
                for (const auto& tool : tools) {
                    agent::McpToolInfo info;
                    if (const core::Json* name = tool.find("name");
                        name != nullptr && name->isString()) {
                        info.name = name->string();
                    }
                    if (info.name.empty()) continue;
                    if (const core::Json* description = tool.find("description");
                        description != nullptr && description->isString()) {
                        info.description = description->string();
                    }
                    if (const core::Json* schema = tool.find("inputSchema");
                        schema != nullptr && schema->isObject()) {
                        info.inputSchema = *schema;
                    }
                    payload->tools.push_back(std::move(info));
                }
                payload->toolCount = static_cast<int>(payload->tools.size());
            }
        }
        payload->ok = ok;
        payload->error = error;
        if (!::PostMessageW(target, kMcpTestDoneMessage, 0,
                            reinterpret_cast<LPARAM>(payload))) {
            delete payload;
        }
    }).detach();
}

void AppWindow::onMcpTestDone(LPARAM lParam) {
    std::unique_ptr<McpTestPayload> payload(
        reinterpret_cast<McpTestPayload*>(lParam));
    if (!payload) return;
    mcpTestPending_ = false;
    const std::wstring name = core::toWide(payload->name);
    if (payload->ok) {
        core::logInfo("mcp test ok: " + payload->name + " [" + payload->transport +
                      "] tools=" + std::to_string(payload->toolCount));
        mcpTestTools_[payload->name] = payload->tools;
        std::wstring detail =
            std::to_wstring(payload->toolCount) + L" 个工具";
        if (!payload->tools.empty()) {
            detail += L" · ";
            const size_t limit = std::min<size_t>(payload->tools.size(), 5);
            for (size_t i = 0; i < limit; ++i) {
                if (i != 0) detail += L", ";
                detail += core::toWide(payload->tools[i].name);
            }
        }
        showToast(L"MCP 测试通过 · " + name + L" · " +
                  std::to_wstring(payload->toolCount) + L" 个工具");
        addActivity(L"MCP 测试通过", detail, 2);
    } else {
        core::logWarn("mcp test failed: " + payload->name + " [" +
                      payload->transport + "]: " + payload->error);
        const std::wstring error =
            core::toWide(payload->error.empty() ? "unknown error" : payload->error);
        showToast(L"MCP 测试失败 · " + name + L" · " + error);
        addActivity(L"MCP 测试失败", name + L" · " + error, 1);
    }
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    if (mcpToolsView_) refreshMcpTools();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::onMcpLoaded(LPARAM lParam) {
    std::unique_ptr<McpPayload> payload(reinterpret_cast<McpPayload*>(lParam));
    if (!payload) return;
    mcpLoading_ = false;
    const size_t connected = agent::McpManager::instance().connectedCount();
    const size_t tools = agent::McpManager::instance().toolCount();
    if (!payload->errors.empty()) {
        for (const auto& error : payload->errors) {
            core::logWarn("mcp: " + error);
        }
        showToast(L"MCP 部分服务失败：" + core::toWide(payload->errors.front()));
        addActivity(L"MCP 连接失败", core::toWide(payload->errors.front()), 1);
    } else {
        addActivity(L"MCP 已连接",
                    std::to_wstring(connected) + L" 个服务器 · " +
                        std::to_wstring(tools) + L" 个工具",
                    2);
    }
    if (listMcp_ != nullptr) ::InvalidateRect(listMcp_, nullptr, TRUE);
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
    applyToolSettings();
    if (settingsOpen_ && settingsTab_ == 2) refreshToolList();
    if (settingsOpen_ && settingsTab_ == 4 && mcpToolsView_) refreshMcpTools();
}

void AppWindow::onSubagentUpdate(LPARAM lParam) {
    std::unique_ptr<SubagentPayload> payload(
        reinterpret_cast<SubagentPayload*>(lParam));
    if (!payload) return;
    if (payload->snapshot.sessionId == session_.uuid) {
        if (activeTab_ == Hit::Tab9) {
            ::InvalidateRect(hwnd_, &inspector_, FALSE);
        }
        const std::wstring status =
            core::toWide(domain::subagentStatusName(payload->snapshot.status));
        if (payload->snapshot.status == domain::SubagentStatus::Completed) {
            addActivity(L"子代理完成 · " + core::toWide(payload->snapshot.name),
                        status, 2);
        } else if (payload->snapshot.status == domain::SubagentStatus::Failed) {
            addActivity(L"子代理失败 · " + core::toWide(payload->snapshot.name),
                        status, 3);
        }
    }
    ::InvalidateRect(hwnd_, &sidebar_, FALSE);
}

void AppWindow::onJobDone(LPARAM lParam) {
    std::unique_ptr<JobDonePayload> payload(reinterpret_cast<JobDonePayload*>(lParam));
    if (!payload) return;
    const agent::JobSnapshot& job = payload->job;
    const std::wstring title =
        job.status == "completed"
            ? L"后台任务完成"
            : (job.status == "killed" ? L"后台任务已停" : L"后台任务失败");
    const std::wstring detail =
        shortened(core::toWide(job.command), 48) + L" · " +
        jobStatusLabel(job.status);
    addActivity(title, detail, job.status == "completed" ? 2 : 1);
    showToast(title + L"" + shortened(core::toWide(job.command), 28));
    if (trayHidden_ || ::GetForegroundWindow() != hwnd_) {
        tray_.notify(title.c_str(), detail.c_str());
    }
    const int runningJobs = agent::JobManager::instance().runningCount();
    if (runningJobs > 0) {
        tray_.updateTip((L"Benben Agent · 后台 " + std::to_wstring(runningJobs) +
                         L" 个任")
                            .c_str());
    } else {
        tray_.updateTip(L"Benben Agent");
    }
    if (activeTab_ == Hit::Tab2) {
        ::InvalidateRect(hwnd_, &inspector_, FALSE);
    }
}

void AppWindow::refreshLogView() {
    if (edLog_ == nullptr) return;
    std::string text;
    const std::wstring path = core::joinPath(controller_->settingsDirectory(), L"logs\\app.log");
    std::ifstream input(std::filesystem::path(path), std::ios::binary);
    if (input) {
        std::ostringstream buffer;
        buffer << input.rdbuf();
        text = buffer.str();
        if (text.size() > 1024 * 1024) text = text.substr(text.size() - 1024 * 1024);
    } else {
        text = "(app.log is empty or missing)";
    }
    ::SetWindowTextW(edLog_, core::toWide(text).c_str());
    ::SendMessageW(edLog_, EM_SETSEL, static_cast<WPARAM>(text.size()),
                   static_cast<LPARAM>(text.size()));
}

domain::ApprovalMode AppWindow::activeApprovalMode() const {
    return settingsOpen_ ? approvalModeDraft_ : settings_.approvalMode;
}

bool AppWindow::effectiveToolApproval(bool toolNeedsApproval) const {
    return domain::approvalRequired(activeApprovalMode(), toolNeedsApproval);
}

void AppWindow::setApprovalModeDraft(domain::ApprovalMode mode) {
    if (mode == approvalModeDraft_) return;
    approvalModeDraft_ = mode;
    refreshToolList();
    refreshToolDetail();
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, TRUE);
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::commitApprovalMode(domain::ApprovalMode mode) {
    if (turnActive_) {
        showToast(L"生成中不能切换审批等");
        return;
    }
    if (mode == settings_.approvalMode) return;
    settings_.approvalMode = mode;
    approvalModeDraft_ = mode;
    for (auto& [id, runtime] : sessionRegistry_.all()) {
        (void)id;
        if (runtime->service) runtime->service->clearSessionApprovals();
    }
    applyToolSettings();
    if (controller_ != nullptr) controller_->saveSettings(settings_);
    showToast(L"审批等级" + approvalModeLabel(mode));
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::showApprovalMenu() {
    if (turnActive_) {
        showToast(L"生成中不能切换审批等");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const domain::ApprovalMode mode = settings_.approvalMode;
    const auto addMode = [&](int command, const wchar_t* label,
                             domain::ApprovalMode value) {
        ::AppendMenuW(menu, MF_STRING | (mode == value ? MF_CHECKED : 0),
                      static_cast<UINT_PTR>(command), label);
    };
    addMode(1, L"严格", domain::ApprovalMode::Strict);
    addMode(2, L"标准", domain::ApprovalMode::Standard);
    addMode(3, L"全权限（免审批）", domain::ApprovalMode::FullAccess);
    addMode(4, L"自定义（按工具）", domain::ApprovalMode::Custom);
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, 5, L"审批设置");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 1) commitApprovalMode(domain::ApprovalMode::Strict);
    else if (command == 2) commitApprovalMode(domain::ApprovalMode::Standard);
    else if (command == 3) commitApprovalMode(domain::ApprovalMode::FullAccess);
    else if (command == 4) commitApprovalMode(domain::ApprovalMode::Custom);
    else if (command == 5) {
        openSettings();
        setSettingsTab(2);
    }
}

void AppWindow::showChatModeMenu() {
    if (turnActive_) {
        showToast(L"生成中不能切换模式");
        return;
    }
    HMENU menu = ::CreatePopupMenu();
    if (menu == nullptr) return;
    const domain::ChatMode mode = session_.mode;
    ::AppendMenuW(menu, MF_STRING | (mode == domain::ChatMode::Plan ? MF_CHECKED : 0),
                  1, L"计划模式：调研与规划");
    ::AppendMenuW(menu, MF_STRING | (mode == domain::ChatMode::Execute ? MF_CHECKED : 0),
                  2, L"执行模式：正常修改与验证");
    POINT point{};
    ::GetCursorPos(&point);
    ::SetForegroundWindow(hwnd_);
    const UINT command = ::TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, point.x, point.y, 0,
        hwnd_, nullptr);
    ::DestroyMenu(menu);
    ::PostMessageW(hwnd_, WM_NULL, 0, 0);
    if (command == 1) setChatMode(domain::ChatMode::Plan);
    else if (command == 2) setChatMode(domain::ChatMode::Execute);
}

void AppWindow::setChatMode(domain::ChatMode mode) {
    if (turnActive_) {
        showToast(L"生成中不能切换模式");
        return;
    }
    session_.mode = mode;
    settings_.chatMode = mode;
    if (auto* runtime = activeRuntime(); runtime != nullptr) {
        runtime->meta.mode = mode;
        if (!runtime->meta.path.empty()) {
            std::string error;
            if (!controller_->saveSessionState(runtime->meta, error)) {
                core::logWarn("session mode save failed: " + error);
            }
        }
    } else if (!session_.path.empty()) {
        std::string error;
        if (!controller_->saveSessionState(session_, error)) {
            core::logWarn("session mode save failed: " + error);
        }
    }
    if (controller_ != nullptr) controller_->saveSettings(settings_);
    if (mode == domain::ChatMode::Plan) {
        if (inspectorCollapsed_) {
            inspectorCollapsed_ = false;
            savePanelState();
        }
        activeTab_ = Hit::Tab8;
        updateChildVisibility();
        layoutControls();
    }
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(mode == domain::ChatMode::Plan ? L"已切换到计划模式"
                                             : L"已切换到执行模式");
}

void AppWindow::startPlanExecution() {
    if (turnActive_ || session_.mode != domain::ChatMode::Plan) return;
    if (session_.todos.items.empty()) {
        if (edComposer_ != nullptr) {
            ::SetWindowTextW(
                edComposer_,
                L"计划已确认。请根据当前对话调用 todo_write 生成待办清单，保持 pending，不要执行。");
        }
        sendCurrent();
        return;
    }
    if (session_.todos.items.empty()) return;
    setChatMode(domain::ChatMode::Execute);
    if (edComposer_ != nullptr) {
        ::SetWindowTextW(edComposer_, L"按当前计划开始执行，并逐步更新待办。");
        ::SetFocus(edComposer_);
        const int length = ::GetWindowTextLengthW(edComposer_);
        ::SendMessageW(edComposer_, EM_SETSEL, static_cast<WPARAM>(length),
                       static_cast<LPARAM>(length));
    }
    layout();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::clearTodos() {
    if (turnActive_ || session_.todos.items.empty()) return;
    if (::MessageBoxW(hwnd_, L"清空当前待办列表？", L"清空待办",
                      MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    session_.todos = {};
    if (auto* runtime = activeRuntime(); runtime != nullptr) {
        runtime->meta.todos = {};
        if (!runtime->meta.path.empty()) {
            std::string error;
            if (!controller_->saveSessionState(runtime->meta, error)) {
                core::logWarn("todo clear save failed: " + error);
            }
        }
    } else if (!session_.path.empty()) {
        std::string error;
        if (!controller_->saveSessionState(session_, error)) {
            core::logWarn("todo clear save failed: " + error);
        }
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::openScratchDirectory() {
    const std::string path = sessionScratchDir(session_.uuid);
    if (path.empty()) {
        showToast(L"无法定位临时目录");
        return;
    }
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(core::toWide(path)), ec);
    if (ec) {
        showToast(L"无法创建临时目录");
        return;
    }
    const HINSTANCE result = ::ShellExecuteW(
        nullptr, L"open", core::toWide(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) <= 32) {
        showToast(L"无法打开临时目录");
    }
}

void AppWindow::toggleTodoItem(int index) {
    if (turnActive_ || index < 0 ||
        index >= static_cast<int>(session_.todos.items.size())) {
        return;
    }
    auto& todo = session_.todos.items[static_cast<size_t>(index)];
    if (todo.status == "completed") {
        todo.status = "pending";
        todo.evidence.clear();
    } else {
        todo.status = "completed";
        todo.evidence = "用户手动标记完成";
    }
    if (auto* runtime = activeRuntime(); runtime != nullptr) {
        runtime->meta.todos = session_.todos;
        if (!runtime->meta.path.empty()) {
            std::string error;
            if (!controller_->saveSessionState(runtime->meta, error)) {
                core::logWarn("todo update save failed: " + error);
            }
        }
    } else if (!session_.path.empty()) {
        std::string error;
        if (!controller_->saveSessionState(session_, error)) {
            core::logWarn("todo update save failed: " + error);
        }
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::createSubagentResearch() {
    if (!subagents_ || !subagents_->available()) {
        showToast(L"子代理未启用");
        return;
    }
    const domain::Persona* persona = activePersona();
    if (!personaAllowsSubagent(persona)) {
        showToast(L"当前人设未允许子代理工具");
        return;
    }
    if (session_.uuid.empty()) {
        showToast(L"请先创建会话");
        return;
    }
    std::wstring task;
    if (!platform::promptText(hwnd_, L"新建调研代理", L"调研任务", L"", task)) return;
    if (trimWhitespace(task).empty()) return;
    domain::SubagentParentContext parent;
    parent.sessionId = session_.uuid;
    parent.workspacePath = activeWorkspacePath();
    parent.connection = currentConnection();
    parent.toolPolicy = persona == nullptr ? domain::PersonaToolPolicy{}
                                           : persona->toolPolicy;
    parent.mode = session_.mode;
    parent.personaPrompt =
        persona == nullptr ? std::string()
                           : application::PromptBuilder::personaPrompt(*persona);
    domain::SubagentRequest request;
    request.kind = domain::SubagentKind::Explore;
    request.task = core::toUtf8(trimWhitespace(task));
    request.name = core::toUtf8(shortened(core::toWide(request.task), 30));
    std::string error;
    const std::string id = subagents_->delegate(request, parent, error);
    if (id.empty()) {
        showToast(L"派发子代理失败：" + core::toWide(error));
        return;
    }
    subagentSelectedId_ = id;
    activeTab_ = Hit::Tab9;
    if (inspectorCollapsed_) {
        inspectorCollapsed_ = false;
        savePanelState();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    showToast(L"子代理已加入队列");
}

void AppWindow::cancelSelectedSubagent() {
    if (!subagents_ || subagentSelectedId_.empty()) return;
    std::string error;
    if (!subagents_->cancel(subagentSelectedId_, error)) {
        showToast(L"取消失败：" + core::toWide(error));
        return;
    }
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::clearSubagents() {
    if (!subagents_) return;
    subagents_->clearCompleted(session_.uuid);
    subagentSelectedId_.clear();
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::selectSubagent(const std::string& id) {
    subagentSelectedId_ = id;
    ::InvalidateRect(hwnd_, &inspector_, FALSE);
}

void AppWindow::applyToolSettings() {
    auto& registry = agent::ToolRegistry::instance();
    const domain::ApprovalMode mode = activeApprovalMode();
    registry.resetSettingsToDefaults();
    for (const auto& [name, setting] : settings_.toolSettings) {
        registry.setEnabled(name, setting.enabled);
        if (mode == domain::ApprovalMode::Custom) {
            registry.setNeedsApproval(name, setting.needsApproval);
        }
    }
    for (const auto& tool : registry.tools()) {
        if (agent::toolpacks::normalize(tool.pack) ==
            agent::toolpacks::kComputer) {
            registry.setEnabled(tool.name, settings_.computerUse.enabled);
        }
    }
}

void AppWindow::toggleToolEnabled(int index) {
    if (index < 0 || index >= static_cast<int>(toolList_.size())) return;
    auto& tool = toolList_[static_cast<size_t>(index)];
    const bool enabled = !tool.enabled;
    agent::ToolRegistry::instance().setEnabled(tool.name, enabled);
    auto& setting = settings_.toolSettings[tool.name];
    setting.enabled = enabled;
    setting.needsApproval = tool.needsApproval;
    tool.enabled = enabled;
    controller_->saveSettings(settings_);
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, TRUE);
    refreshToolDetail();
}

void AppWindow::toggleToolPackEnabled(const std::string& pack) {
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    bool allEnabled = true;
    bool any = false;
    for (const auto& tool : toolList_) {
        if (groupKey(tool) != pack) continue;
        any = true;
        if (!tool.enabled) {
            allEnabled = false;
            break;
        }
    }
    if (!any) return;
    const bool enabled = !allEnabled;
    for (auto& tool : toolList_) {
        if (groupKey(tool) != pack) continue;
        agent::ToolRegistry::instance().setEnabled(tool.name, enabled);
        auto& setting = settings_.toolSettings[tool.name];
        setting.enabled = enabled;
        setting.needsApproval = tool.needsApproval;
        tool.enabled = enabled;
    }
    controller_->saveSettings(settings_);
    refreshToolGroupStates();
}

void AppWindow::refreshToolGroupStates() {
    if (listTools_ == nullptr) return;
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    const auto groupLabel = [](const std::string& key) -> std::wstring {
        if (key == "core") return L"核心工具";
        if (key == "plugin") return L"插件";
        if (key == "mcp") return L"MCP";
        if (key == "other") return L"其他";
        return core::toWide(agent::toolpacks::label(key)) + L"包";
    };
    for (size_t row = 0; row < toolRowGroupPacks_.size(); ++row) {
        const std::string& pack = toolRowGroupPacks_[row];
        if (pack.empty()) continue;
        int enabledCount = 0;
        int totalCount = 0;
        for (const auto& tool : toolList_) {
            if (groupKey(tool) != pack) continue;
            ++totalCount;
            if (tool.enabled) ++enabledCount;
        }
        std::wstring label = groupLabel(pack) + L"  " +
                             std::to_wstring(enabledCount) + L"/" +
                             std::to_wstring(totalCount);
        toolRowLabels_[row] = label;
        toolRowGroupStates_[row] =
            enabledCount == 0 ? 0 : (enabledCount == totalCount ? 1 : 2);
        RECT rect{};
        if (::SendMessageW(listTools_, LB_GETITEMRECT, static_cast<WPARAM>(row),
                           reinterpret_cast<LPARAM>(&rect)) != LB_ERR) {
            ::InvalidateRect(listTools_, &rect, FALSE);
        }
    }
    ::InvalidateRect(listTools_, nullptr, FALSE);
}

void AppWindow::setToolPackApproval(const std::string& pack, bool needsApproval) {
    const domain::ApprovalMode mode = activeApprovalMode();
    if (mode == domain::ApprovalMode::Strict ||
        mode == domain::ApprovalMode::FullAccess) {
        showToast(L"当前审批等级下不能按工具设置审批");
        return;
    }
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    bool any = false;
    for (auto& tool : toolList_) {
        if (groupKey(tool) != pack) continue;
        any = true;
        agent::ToolRegistry::instance().setNeedsApproval(tool.name, needsApproval);
        auto& setting = settings_.toolSettings[tool.name];
        setting.enabled = tool.enabled;
        setting.needsApproval = needsApproval;
        tool.needsApproval = needsApproval;
    }
    if (!any) return;
    controller_->saveSettings(settings_);
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, FALSE);
}

void AppWindow::toggleToolApproval(int index) {
    if (index < 0 || index >= static_cast<int>(toolList_.size())) return;
    const domain::ApprovalMode mode = activeApprovalMode();
    if (mode == domain::ApprovalMode::Strict || mode == domain::ApprovalMode::FullAccess) {
        showToast(L"当前审批等级已锁定单个工具；请切换到标准或自定义");
        return;
    }
    auto& tool = toolList_[static_cast<size_t>(index)];
    const bool needsApproval = !tool.needsApproval;
    auto& setting = settings_.toolSettings[tool.name];
    setting.enabled = tool.enabled;
    setting.needsApproval = needsApproval;
    tool.needsApproval = needsApproval;
    if (mode == domain::ApprovalMode::Standard) approvalModeDraft_ = domain::ApprovalMode::Custom;
    applyToolSettings();
    for (auto& item : toolList_) {
        const auto updated = agent::ToolRegistry::instance().find(item.name);
        if (updated) {
            item.enabled = updated->enabled;
            item.needsApproval = updated->needsApproval;
        }
    }
    controller_->saveSettings(settings_);
    if (listTools_ != nullptr) ::InvalidateRect(listTools_, nullptr, TRUE);
    refreshToolDetail();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

void AppWindow::refreshToolList() {
    if (listTools_ == nullptr || edToolList_ == nullptr) return;
    loadPluginTools();
    toolList_ = agent::ToolRegistry::instance().tools();
    toolList_.erase(std::remove_if(toolList_.begin(), toolList_.end(),
                                   [](const agent::Tool& tool) {
                                       return tool.source == "subagent";
                                   }),
                    toolList_.end());
    const auto groupKey = [](const agent::Tool& tool) {
        if (tool.source == "plugin") return std::string("plugin");
        if (tool.source == "mcp") return std::string("mcp");
        return agent::toolpacks::normalize(tool.pack);
    };
    const std::vector<std::string> groupOrder = {"core", "coding", "ops", "life",
                                                 "plugin", "mcp", "other"};
    const auto groupPriority = [&](const std::string& key) {
        const auto found = std::find(groupOrder.begin(), groupOrder.end(), key);
        return found == groupOrder.end()
                   ? static_cast<int>(groupOrder.size())
                   : static_cast<int>(found - groupOrder.begin());
    };
    std::sort(toolList_.begin(), toolList_.end(),
              [&](const agent::Tool& a, const agent::Tool& b) {
                  const std::string left = groupKey(a);
                  const std::string right = groupKey(b);
                  if (groupPriority(left) != groupPriority(right)) {
                      return groupPriority(left) < groupPriority(right);
                  }
                  return a.name < b.name;
              });
    const auto groupLabel = [](const std::string& key) -> std::wstring {
        if (key == "core") return L"核心工具";
        if (key == "plugin") return L"插件";
        if (key == "mcp") return L"MCP";
        if (key == "other") return L"其他";
        return core::toWide(agent::toolpacks::label(key)) + L"包";
    };
    toolRowToolIndex_.clear();
    toolRowLabels_.clear();
    toolRowGroupPacks_.clear();
    toolRowGroupStates_.clear();
    ::SendMessageW(listTools_, LB_RESETCONTENT, 0, 0);
    std::string currentGroup;
    for (size_t i = 0; i < toolList_.size(); ++i) {
        const auto& tool = toolList_[i];
        const std::string group = groupKey(tool);
        if (group != currentGroup) {
            currentGroup = group;
            int enabledCount = 0;
            int totalCount = 0;
            for (const auto& member : toolList_) {
                if (groupKey(member) != group) continue;
                ++totalCount;
                if (member.enabled) ++enabledCount;
            }
            std::wstring header = groupLabel(group);
            header += L"  " + std::to_wstring(enabledCount) + L"/" +
                      std::to_wstring(totalCount);
            ::SendMessageW(listTools_, LB_ADDSTRING, 0,
                           reinterpret_cast<LPARAM>(header.c_str()));
            toolRowToolIndex_.push_back(-1);
            toolRowLabels_.push_back(header);
            toolRowGroupPacks_.push_back(group);
            toolRowGroupStates_.push_back(enabledCount == 0 ? 0
                                           : enabledCount == totalCount ? 1
                                                                        : 2);
        }
        ::SendMessageW(listTools_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(core::toWide(tool.name).c_str()));
        toolRowToolIndex_.push_back(static_cast<int>(i));
        toolRowLabels_.push_back({});
        toolRowGroupPacks_.push_back({});
        toolRowGroupStates_.push_back(-1);
    }
    for (size_t row = 0; row < toolRowToolIndex_.size(); ++row) {
        if (toolRowToolIndex_[row] >= 0) {
            ::SendMessageW(listTools_, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
            break;
        }
    }
    refreshToolDetail();
}

int AppWindow::toolIndexForListRow(int row) const {
    if (row < 0 || row >= static_cast<int>(toolRowToolIndex_.size())) return -1;
    return toolRowToolIndex_[static_cast<size_t>(row)];
}

int AppWindow::listRowForToolIndex(int index) const {
    for (size_t row = 0; row < toolRowToolIndex_.size(); ++row) {
        if (toolRowToolIndex_[row] == index) return static_cast<int>(row);
    }
    return -1;
}

void AppWindow::refreshSkillDetail() {
    if (edToolList_ == nullptr) return;
    const auto& allSkills = skills_.all();
    if (allSkills.empty()) {
        settingsSkillIndex_ = 0;
        ::SetWindowTextW(edToolList_, L"选择左侧技能查看详情");
        return;
    }
    settingsSkillIndex_ = std::clamp(settingsSkillIndex_, 0,
                                     static_cast<int>(allSkills.size()) - 1);
    const auto& skill = allSkills[static_cast<size_t>(settingsSkillIndex_)];
    std::wstring text;
    text += L"名称  " + core::toWide(skill.name) + L"\r\n";
    text += L"来源  " + core::toWide(skill.source) + L"\r\n";
    text += L"路径  " + core::toWide(skill.path) + L"\r\n";
    text += L"脚本  " + std::wstring(skill.hasScripts ? L"" : L"") + L"\r\n\r\n";
    text += L"说明\r\n" + core::toWide(skill.description) + L"\r\n\r\n";
    text += L"内容\r\n";
    const std::wstring content = core::toWide(skill.content);
    std::wstring formatted;
    formatted.reserve(content.size() + content.size() / 8);
    for (size_t i = 0; i < content.size(); ++i) {
        if (content[i] == L'\n' && (i == 0 || content[i - 1] != L'\r')) {
            formatted.push_back(L'\r');
        }
        formatted.push_back(content[i]);
    }
    text += formatted;
    ::SetWindowTextW(edToolList_, text.c_str());
    ::SendMessageW(edToolList_, EM_SETSEL, 0, 0);
    ::SendMessageW(edToolList_, EM_SCROLLCARET, 0, 0);
}

void AppWindow::refreshToolDetail() {
    if (edToolList_ == nullptr) return;
    const int topIndex = listTools_ != nullptr
                             ? static_cast<int>(::SendMessageW(
                                   listTools_, LB_GETTOPINDEX, 0, 0))
                             : -1;
    const int row = listTools_ != nullptr
                        ? static_cast<int>(::SendMessageW(listTools_, LB_GETCURSEL, 0, 0))
                        : -1;
    const int index = toolIndexForListRow(row);
    if (index < 0 || index >= static_cast<int>(toolList_.size())) {
        ::SetWindowTextW(edToolList_, L"选择左侧工具查看详情");
        return;
    }
    const agent::Tool& tool = toolList_[static_cast<size_t>(index)];
    std::wstring source = L"其他";
    if (tool.source == "builtin") source = L"内置";
    else if (tool.source == "plugin") source = L"插件";
    else if (tool.source == "mcp") source = L"MCP";
    std::wstring text;
    text += L"名称  " + core::toWide(tool.name) + L"\r\n";
    text += L"来源  " + source + L"\r\n";
    text += L"分类  " + core::toWide(tool.category) + L"\r\n";
    if (tool.source == "builtin") {
        text += L"工具包  " + core::toWide(agent::toolpacks::label(tool.pack)) +
                L" (" + core::toWide(tool.pack) + L")\r\n";
    }
    text += L"\u72B6\u6001  " + std::wstring(tool.enabled ? L"\u5DF2\u542F\u7528" : L"\u5DF2\u7981\u7528") + L"\r\n";
    const bool needsApproval = effectiveToolApproval(tool.needsApproval);
    text += L"审批  " +
            std::wstring(needsApproval ? L"需要审批" : L"无需审批");
    switch (activeApprovalMode()) {
        case domain::ApprovalMode::Strict: text += L"（全局：严格）"; break;
        case domain::ApprovalMode::FullAccess: text += L"（全局：全权限）"; break;
        case domain::ApprovalMode::Custom: text += L"（自定义）"; break;
        default: text += L"（标准）"; break;
    }
    text += L"\r\n\r\n";
    text += L"说明\r\n" + core::toWide(tool.description) + L"\r\n\r\n";
    text += L"参数 Schema\r\n";
    if (!tool.parameters.isNull()) {
        const std::wstring schema = core::toWide(tool.parameters.dump(2));
        std::wstring formatted;
        formatted.reserve(schema.size() + schema.size() / 8);
        for (size_t i = 0; i < schema.size(); ++i) {
            if (schema[i] == L'\n' && (i == 0 || schema[i - 1] != L'\r')) {
                formatted.push_back(L'\r');
            }
            formatted.push_back(schema[i]);
        }
        text += formatted;
    } else {
        text += L"";
    }
    ::SetWindowTextW(edToolList_, text.c_str());
    ::SendMessageW(edToolList_, EM_SETSEL, 0, 0);
    ::SendMessageW(edToolList_, EM_SCROLLCARET, 0, 0);
    refreshPluginEditor();
    updateChildVisibility();
    layoutControls();
    if (listTools_ != nullptr && topIndex >= 0) {
        ::SendMessageW(listTools_, LB_SETTOPINDEX, static_cast<WPARAM>(topIndex), 0);
    }
}

void AppWindow::toggleToolView() {
    toolJsonView_ = !toolJsonView_;
    if (toolJsonView_) {
        previewPluginJson();
    } else {
        refreshToolList();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, &settingsCard_, FALSE);
}

bool AppWindow::saveScheduleTasks(const std::vector<storage::ScheduleTask>& tasks,
                                  std::string& error) {
    return scheduleService_ == nullptr || scheduleService_->save(tasks, error);
}

void AppWindow::refreshScheduleList() {
    if (scheduleService_ == nullptr || listSchedules_ == nullptr) return;
    const std::string previous = scheduleSelectedId_;
    scheduleTasks_ = scheduleService_->tasks();
    scheduleRowTaskIds_.clear();
    ::SendMessageW(listSchedules_, LB_RESETCONTENT, 0, 0);
    const std::string personaId = controller_->activePersonaId();
    for (const auto& task : scheduleTasks_) {
        if (!task.personaId.empty() && task.personaId != personaId) continue;
        std::wstring label = task.enabled ? L"● " : L"○ ";
        label += shortened(core::toWide(task.title.empty() ? task.id : task.title), 24);
        label += L" · ";
        label += scheduleWhenText(task);
        if (!task.allowedTools.empty()) {
            label += L" · 工具 " + std::to_wstring(task.allowedTools.size());
        }
        ::SendMessageW(listSchedules_, LB_ADDSTRING, 0,
                       reinterpret_cast<LPARAM>(label.c_str()));
        scheduleRowTaskIds_.push_back(task.id);
    }
    scheduleSelectedId_.clear();
    int selected = -1;
    for (size_t i = 0; i < scheduleRowTaskIds_.size(); ++i) {
        if (scheduleRowTaskIds_[i] == previous) {
            selected = static_cast<int>(i);
            break;
        }
    }
    if (selected < 0 && !scheduleRowTaskIds_.empty()) selected = 0;
    if (selected >= 0) {
        ::SendMessageW(listSchedules_, LB_SETCURSEL,
                       static_cast<WPARAM>(selected), 0);
        scheduleSelectedId_ = scheduleRowTaskIds_[static_cast<size_t>(selected)];
    }
    refreshScheduleEditor();
}

void AppWindow::refreshScheduleEditor() {
    if (edScheduleTitle_ == nullptr) return;
    const storage::ScheduleTask* selected = nullptr;
    for (const auto& task : scheduleTasks_) {
        if (task.id == scheduleSelectedId_) {
            selected = &task;
            break;
        }
    }
    if (selected == nullptr) {
        ::SetWindowTextW(edScheduleTitle_, L"");
        ::SetWindowTextW(edSchedulePrompt_, L"");
        ::SetWindowTextW(edScheduleWhen_, L"");
        ::SetWindowTextW(edScheduleTools_, L"继承人设工具");
        ::SendMessageW(comboScheduleType_, CB_SETCURSEL, 0, 0);
        ::SendMessageW(comboScheduleApproval_, CB_SETCURSEL, 0, 0);
        return;
    }
    const auto setText = [](HWND edit, const std::string& text) {
        if (edit != nullptr) ::SetWindowTextW(edit, core::toWide(text).c_str());
    };
    setText(edScheduleTitle_, selected->title);
    setText(edSchedulePrompt_, selected->prompt);
    int typeIndex = 1;
    if (selected->type == "every") typeIndex = 0;
    else if (selected->type == "once") typeIndex = 2;
    ::SendMessageW(comboScheduleType_, CB_SETCURSEL,
                   static_cast<WPARAM>(typeIndex), 0);
    if (selected->type == "every") {
        ::SetWindowTextW(edScheduleWhen_,
                         std::to_wstring(selected->intervalMinutes).c_str());
    } else if (selected->type == "once") {
        ::SetWindowTextW(edScheduleWhen_, core::toWide(selected->at).c_str());
    } else {
        ::SetWindowTextW(edScheduleWhen_, core::toWide(selected->time).c_str());
    }
    std::wstring tools;
    for (size_t i = 0; i < selected->allowedTools.size(); ++i) {
        if (i != 0) tools += L"";
        tools += core::toWide(selected->allowedTools[i]);
    }
    if (tools.empty()) tools = L"继承人设工具";
    ::SetWindowTextW(edScheduleTools_, tools.c_str());
    int approvalIndex = 0;
    switch (selected->approvalMode) {
        case domain::TaskApprovalMode::Strict: approvalIndex = 1; break;
        case domain::TaskApprovalMode::Standard: approvalIndex = 2; break;
        case domain::TaskApprovalMode::FullAccess: approvalIndex = 3; break;
        default: break;
    }
    ::SendMessageW(comboScheduleApproval_, CB_SETCURSEL,
                   static_cast<WPARAM>(approvalIndex), 0);
    ::InvalidateRect(hwnd_, &settingsScheduleDetail_, FALSE);
}

void AppWindow::storeScheduleEditor() {
    if (scheduleSelectedId_.empty() || edScheduleTitle_ == nullptr) return;
    const auto readEdit = [](HWND edit) -> std::string {
        if (edit == nullptr) return {};
        const int length = ::GetWindowTextLengthW(edit);
        std::wstring text(static_cast<size_t>(length) + 1, L'\0');
        ::GetWindowTextW(edit, text.data(), length + 1);
        text.resize(static_cast<size_t>(length));
        return core::trimAscii(core::toUtf8(text));
    };
    for (auto& task : scheduleTasks_) {
        if (task.id != scheduleSelectedId_) continue;
        task.title = readEdit(edScheduleTitle_);
        const int length = ::GetWindowTextLengthW(edSchedulePrompt_);
        std::wstring prompt(static_cast<size_t>(length) + 1, L'\0');
        if (length > 0) ::GetWindowTextW(edSchedulePrompt_, prompt.data(), length + 1);
        prompt.resize(static_cast<size_t>(length));
        task.prompt = core::toUtf8(prompt);
        const int typeIndex = static_cast<int>(
            ::SendMessageW(comboScheduleType_, CB_GETCURSEL, 0, 0));
        const std::string when = readEdit(edScheduleWhen_);
        if (typeIndex == 0) {
            task.type = "every";
            std::string number = when;
            const size_t space = number.find(' ');
            if (space != std::string::npos) number = number.substr(0, space);
            task.intervalMinutes = std::max(1, std::atoi(number.c_str()));
        } else if (typeIndex == 2) {
            task.type = "once";
            task.at = when;
        } else {
            task.type = "daily";
            task.time = when;
        }
        const int approvalIndex = static_cast<int>(
            ::SendMessageW(comboScheduleApproval_, CB_GETCURSEL, 0, 0));
        if (approvalIndex == 1) task.approvalMode = domain::TaskApprovalMode::Strict;
        else if (approvalIndex == 2) task.approvalMode = domain::TaskApprovalMode::Standard;
        else if (approvalIndex == 3) task.approvalMode = domain::TaskApprovalMode::FullAccess;
        else task.approvalMode = domain::TaskApprovalMode::Inherit;
        return;
    }
}

bool AppWindow::saveScheduleEditor() {
    if (scheduleSelectedId_.empty()) return false;
    storeScheduleEditor();
    const storage::ScheduleTask* selected = nullptr;
    for (const auto& task : scheduleTasks_) {
        if (task.id == scheduleSelectedId_) {
            selected = &task;
            break;
        }
    }
    if (selected == nullptr) return false;
    if (selected->title.empty()) {
        showToast(L"任务标题不能为空");
        return false;
    }
    if (selected->prompt.empty()) {
        showToast(L"任务 Prompt 不能为空");
        return false;
    }
    if (selected->type == "daily" && selected->time.empty()) {
        showToast(L"每天任务需使用 HH:MM 格式");
        return false;
    }
    if (selected->type == "once" && selected->at.empty()) {
        showToast(L"一次性任务需使用 YYYY-MM-DDTHH:MM 格式");
        return false;
    }
    std::string error;
    if (!saveScheduleTasks(scheduleTasks_, error)) {
        showToast(L"保存定时任务失败" + core::toWide(error));
        return false;
    }
    showToast(L"定时任务已保");
    refreshScheduleList();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

void AppWindow::deleteSelectedScheduleTask() {
    if (scheduleSelectedId_.empty()) return;
    if (::MessageBoxW(hwnd_, L"删除该定时任务？", L"删除定时任务",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    scheduleTasks_.erase(
        std::remove_if(scheduleTasks_.begin(), scheduleTasks_.end(),
                       [&](const storage::ScheduleTask& task) {
                           return task.id == scheduleSelectedId_;
                       }),
        scheduleTasks_.end());
    std::string error;
    if (!saveScheduleTasks(scheduleTasks_, error)) {
        showToast(L"删除定时任务失败" + core::toWide(error));
        return;
    }
    scheduleSelectedId_.clear();
    refreshScheduleList();
    showToast(L"定时任务已删");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::runSelectedScheduleTask() {
    if (scheduleSelectedId_.empty()) return;
    if (!saveScheduleEditor()) return;
    auto* payload = new ScheduleDuePayload{scheduleSelectedId_};
    if (!::PostMessageW(hwnd_, kScheduleDueMessage, 0,
                        reinterpret_cast<LPARAM>(payload))) {
        delete payload;
    }
    showToast(L"定时任务已提交运");
}

void AppWindow::pickScheduleTools() {
    if (scheduleSelectedId_.empty()) return;
    storage::ScheduleTask* selected = nullptr;
    for (auto& task : scheduleTasks_) {
        if (task.id == scheduleSelectedId_) {
            selected = &task;
            break;
        }
    }
    if (selected == nullptr) return;
    const domain::Persona* persona = controller_->findPersona(selected->personaId);
    if (persona == nullptr) persona = activePersona();
    if (persona == nullptr) return;
    std::vector<std::wstring> names;
    std::vector<std::string> ids;
    for (const auto& tool : agent::toolsForPolicy(persona->toolPolicy)) {
        if (tool.source == "subagent") continue;
        ids.push_back(tool.name);
        names.push_back(core::toWide(tool.category + " / " + tool.name));
    }
    std::vector<bool> checked;
    checked.reserve(ids.size());
    for (const auto& id : ids) {
        checked.push_back(std::find(selected->allowedTools.begin(),
                                    selected->allowedTools.end(),
                                    id) != selected->allowedTools.end());
    }
    if (!platform::pickCheckList(hwnd_, L"选择任务可用工具（全不选 = 继承人设）",
                                 names, checked)) {
        return;
    }
    selected->allowedTools.clear();
    for (size_t i = 0; i < ids.size() && i < checked.size(); ++i) {
        if (checked[i]) selected->allowedTools.push_back(ids[i]);
    }
    refreshScheduleEditor();
    ::InvalidateRect(hwnd_, &settingsScheduleDetail_, FALSE);
}

void AppWindow::selectScheduleTask(const std::string& id) {
    if (settingsOpen_ && !scheduleJsonView_) storeScheduleEditor();
    if (!settingsOpen_) openSettings();
    scheduleJsonView_ = false;
    scheduleSelectedId_ = id;
    setSettingsTab(6);
    if (!id.empty()) {
        for (size_t i = 0; i < scheduleRowTaskIds_.size(); ++i) {
            if (scheduleRowTaskIds_[i] == id) {
                ::SendMessageW(listSchedules_, LB_SETCURSEL,
                               static_cast<WPARAM>(i), 0);
                break;
            }
        }
        refreshScheduleEditor();
    }
    updateChildVisibility();
    layoutControls();
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::editScheduleTask(const std::string& id) {
    selectScheduleTask(id);
}

void AppWindow::toggleScheduleTask(const std::string& id) {
    if (scheduleService_ == nullptr) return;
    auto tasks = scheduleService_->tasks();
    for (auto& task : tasks) {
        if (task.id != id) continue;
        task.enabled = !task.enabled;
        std::string error;
        if (!saveScheduleTasks(tasks, error)) {
            showToast(L"更新定时任务失败" + core::toWide(error));
        } else {
            showToast(task.enabled ? L"定时任务已启" : L"定时任务已停");
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
}

void AppWindow::deleteScheduleTask(const std::string& id) {
    if (scheduleService_ == nullptr) return;
    if (::MessageBoxW(hwnd_, L"删除该定时任务？", L"删除定时任务",
                      MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }
    auto tasks = scheduleService_->tasks();
    tasks.erase(std::remove_if(tasks.begin(), tasks.end(),
                               [&](const storage::ScheduleTask& task) {
                                   return task.id == id;
                               }),
                tasks.end());
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        showToast(L"删除定时任务失败" + core::toWide(error));
        return;
    }
    showToast(L"定时任务已删");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::removeSchedulesForPersona(const std::string& personaId) {
    if (scheduleService_ == nullptr || personaId.empty()) return;
    auto tasks = scheduleService_->tasks();
    storage::removeTasksFor(tasks, personaId, {});
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        core::logWarn("schedule cascade failed: " + error);
    }
}

void AppWindow::removeSchedulesForWorkspace(const std::string& personaId,
                                            const std::string& workspaceId) {
    if (scheduleService_ == nullptr || personaId.empty()) return;
    auto tasks = scheduleService_->tasks();
    storage::removeTasksFor(tasks, personaId, workspaceId);
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        core::logWarn("schedule cascade failed: " + error);
    }
}

void AppWindow::createScheduleTask() {
    if (scheduleService_ == nullptr) return;
    if (!settingsOpen_) openSettings();
    if (!scheduleJsonView_) storeScheduleEditor();
    scheduleJsonView_ = false;
    setSettingsTab(6);
    const int64_t stamp =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    storage::ScheduleTask task;
    task.id = "task-" + std::to_string(stamp);
    task.title = "新任";
    task.prompt = "请填写定时任务要执行?Prompt";
    task.personaId = controller_->activePersonaId();
    task.workspaceId = activeWorkspaceId();
    task.workspace = activeWorkspacePath();
    task.type = "daily";
    task.time = "09:00";
    task.enabled = true;
    task.approvalMode = domain::TaskApprovalMode::Inherit;
    auto tasks = scheduleService_->tasks();
    tasks.push_back(task);
    std::string error;
    if (!saveScheduleTasks(tasks, error)) {
        showToast(L"新建定时任务失败" + core::toWide(error));
        return;
    }
    scheduleSelectedId_ = task.id;
    refreshScheduleList();
    if (edScheduleTitle_ != nullptr && ::IsWindowVisible(edScheduleTitle_)) {
        ::SetFocus(edScheduleTitle_);
        ::SendMessageW(edScheduleTitle_, EM_SETSEL, 0, -1);
    }
    showToast(L"定时任务已创");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppWindow::saveScheduleSettingsFromDialog() {
    if (edSchedule_ == nullptr) return;
    const int length = ::GetWindowTextLengthW(edSchedule_);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    ::GetWindowTextW(edSchedule_, text.data(), length + 1);
    text.resize(static_cast<size_t>(length));
    const std::string utf8 = core::toUtf8(text);
    std::string parseError;
    const core::Json root = core::Json::parse(utf8, &parseError);
    if (!parseError.empty() || !root.isObject()) {
        showToast(L"定时 JSON 无效" + core::toWide(parseError));
        return;
    }
    const core::Json* tasks = root.find("tasks");
    if (tasks == nullptr || !tasks->isArray()) {
        showToast(L"定时 JSON 必须包含 tasks 数组");
        return;
    }
    std::string error;
    if (scheduleService_ == nullptr ||
        !scheduleService_->saveText(utf8, error)) {
        showToast(L"保存定时任务失败" + core::toWide(error));
        return;
    }
    showToast(L"定时任务已保存并重载");
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

}  // namespace ui
