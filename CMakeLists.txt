cmake_minimum_required(VERSION 3.20)
project(benben_agent_winui LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(BENBEN_STATIC "Link the runtime statically" ON)

function(benben_static_runtime target)
    if(BENBEN_STATIC)
        target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    if(MINGW AND CMAKE_BUILD_TYPE STREQUAL "Release")
        target_compile_options(${target} PRIVATE -Os -ffunction-sections -fdata-sections -fno-ident)
        target_link_options(${target} PRIVATE -Wl,--gc-sections -s -Wl,--no-insert-timestamp)
    endif()
endfunction()

function(benben_warnings target)
    target_compile_options(${target} PRIVATE
        -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type
        -Wno-missing-field-initializers
        -finput-charset=UTF-8 -fexec-charset=UTF-8
    )
endfunction()

set(BENBEN_SOURCES
    src/main.cpp
    src/core/json.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
    src/platform/win/system.cpp
    src/platform/win/tray.cpp
    src/platform/win/file_dialog.cpp
    src/platform/win/text_prompt.cpp
    src/platform/win/check_list.cpp
    src/platform/win/dpapi.cpp
    src/platform/win/desktop_control.cpp
    src/platform/win/ui_automation.cpp
    src/platform/win/winhttp_transport.cpp
    src/api/sse.cpp
    src/api/chat_client.cpp
    src/api/openai_chat.cpp
    src/api/anthropic_chat.cpp
    src/api/responses_chat.cpp
    src/domain/model.cpp
    src/app/compact.cpp
    src/app/agent_compaction.cpp
    src/app/agent_prompt.cpp
    src/app/agent_tool_runner.cpp
    src/app/compact_service.cpp
    src/app/approval.cpp
    src/app/agent_service.cpp
    src/app/agent_session_service.cpp
    src/application/app_controller.cpp
    src/application/persona_defaults.cpp
    src/application/persona_service.cpp
    src/application/prompt_builder.cpp
    src/app/scheduler.cpp
    src/app/scheduled_runner.cpp
    src/app/subagent_manager.cpp
    src/app/scratch_store.cpp
    src/app/persistence_worker.cpp
    src/app/schedule_service.cpp
    src/agent/workspace.cpp
    src/agent/image_input.cpp
    src/agent/checkpoints.cpp
    src/agent/repo_map.cpp
    src/agent/shell.cpp
    src/agent/jobs.cpp
    src/agent/mcp.cpp
    src/agent/ssh.cpp
    src/agent/remote_workspace.cpp
    src/agent/memory.cpp
    src/agent/skills.cpp
    src/agent/tools.cpp
    src/agent/tool_packs.cpp
    src/agent/professional_tools.cpp
    src/agent/computer_tools.cpp
    src/agent/plan_tools.cpp
    src/agent/subagent_tools.cpp
    src/storage/config_store.cpp
    src/storage/secret_store.cpp
    src/storage/session_store.cpp
    src/storage/subagent_store.cpp
    src/infrastructure/storage/persona_store.cpp
    src/storage/schedule_store.cpp
    src/storage/mcp_store.cpp
    src/storage/tool_plugin_store.cpp
    src/ui/app_window.cpp
    src/ui/app_window_settings.cpp
    src/ui/app_window_remote.cpp
    src/ui/remote_path_picker.cpp
    src/ui/markdown.cpp
    src/ui/terminal.cpp
    src/ui/renderer.cpp
    src/ui/theme_catalog.cpp
)

if(WIN32)
    enable_language(RC)
    list(APPEND BENBEN_SOURCES src/app.rc)
endif()

add_executable(benben-agent WIN32 ${BENBEN_SOURCES})
target_include_directories(benben-agent PRIVATE src)
target_compile_definitions(benben-agent PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
target_compile_options(benben-agent PRIVATE -municode)
target_link_options(benben-agent PRIVATE -municode)
target_link_libraries(benben-agent PRIVATE
    d2d1 dwrite windowscodecs winhttp shell32 ole32 oleaut32 user32 gdi32 comctl32
    dwmapi uiautomationcore ssh2 ssl crypto z ws2_32 crypt32 bcrypt
)
benben_warnings(benben-agent)
benben_static_runtime(benben-agent)

set(BENBEN_API_SOURCES
    src/api/chat_client.cpp
    src/api/openai_chat.cpp
    src/api/anthropic_chat.cpp
    src/api/responses_chat.cpp
    src/api/sse.cpp
    src/platform/win/winhttp_transport.cpp
    src/core/json.cpp
    src/platform/win/utf8_win.cpp
)

enable_testing()

add_executable(test_json tests/test_json.cpp src/core/json.cpp)
target_include_directories(test_json PRIVATE src)
benben_warnings(test_json)
benben_static_runtime(test_json)
add_test(NAME json COMMAND test_json)

add_executable(test_openai
    tests/test_openai.cpp
    tests/mock_http_server.cpp
    ${BENBEN_API_SOURCES}
)
target_include_directories(test_openai PRIVATE src tests)
target_compile_definitions(test_openai PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_openai)
benben_static_runtime(test_openai)
target_link_libraries(test_openai PRIVATE winhttp ws2_32)
add_test(NAME openai COMMAND test_openai)

add_executable(test_protocols
    tests/test_protocols.cpp
    tests/mock_http_server.cpp
    ${BENBEN_API_SOURCES}
)
target_include_directories(test_protocols PRIVATE src tests)
target_compile_definitions(test_protocols PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_protocols)
benben_static_runtime(test_protocols)
target_link_libraries(test_protocols PRIVATE winhttp ws2_32)
add_test(NAME protocols COMMAND test_protocols)

add_executable(test_models
    tests/test_models.cpp
    src/domain/model.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
    src/core/json.cpp
)
target_include_directories(test_models PRIVATE src)
target_compile_definitions(test_models PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_models)
benben_static_runtime(test_models)
add_test(NAME models COMMAND test_models)

add_executable(test_compact
    tests/test_compact.cpp
    src/app/compact.cpp
    src/domain/model.cpp
    src/platform/win/path_win.cpp
    ${BENBEN_API_SOURCES}
)
target_include_directories(test_compact PRIVATE src)
target_compile_definitions(test_compact PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_compact)
benben_static_runtime(test_compact)
target_link_libraries(test_compact PRIVATE winhttp)
add_test(NAME compact COMMAND test_compact)

add_executable(test_storage
    tests/test_storage.cpp
    src/platform/win/dpapi.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
    src/storage/secret_store.cpp
    src/storage/session_store.cpp
    src/storage/subagent_store.cpp
    src/infrastructure/storage/persona_store.cpp
    src/storage/config_store.cpp
    src/core/json.cpp
    src/core/log.cpp
)
target_include_directories(test_storage PRIVATE src)
target_compile_definitions(test_storage PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_storage)
benben_static_runtime(test_storage)
target_link_libraries(test_storage PRIVATE crypt32)
add_test(NAME storage COMMAND test_storage)

add_executable(test_scratch
    tests/test_scratch.cpp
    src/app/scratch_store.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_scratch PRIVATE src)
target_compile_definitions(test_scratch PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_scratch)
benben_static_runtime(test_scratch)
add_test(NAME scratch COMMAND test_scratch)

add_executable(test_markdown tests/test_markdown.cpp src/ui/markdown.cpp)
target_include_directories(test_markdown PRIVATE src)
target_compile_definitions(test_markdown PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_markdown)
benben_static_runtime(test_markdown)
add_test(NAME markdown COMMAND test_markdown)

add_executable(test_terminal tests/test_terminal.cpp src/ui/terminal.cpp)
target_include_directories(test_terminal PRIVATE src)
target_compile_definitions(test_terminal PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_terminal)
benben_static_runtime(test_terminal)
add_test(NAME terminal COMMAND test_terminal)

add_executable(test_theme tests/test_theme.cpp src/ui/theme_catalog.cpp)
target_include_directories(test_theme PRIVATE src)
target_compile_definitions(test_theme PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_theme)
benben_static_runtime(test_theme)
add_test(NAME theme COMMAND test_theme)

add_executable(test_agent_tools
    tests/test_agent_tools.cpp
    src/agent/workspace.cpp
    src/agent/image_input.cpp
    src/agent/checkpoints.cpp
    src/agent/repo_map.cpp
    src/agent/shell.cpp
    src/agent/jobs.cpp
    src/agent/mcp.cpp
    src/agent/ssh.cpp
    src/agent/remote_workspace.cpp
    src/agent/memory.cpp
    src/agent/skills.cpp
    src/agent/tools.cpp
    src/agent/tool_packs.cpp
    src/agent/professional_tools.cpp
    src/agent/computer_tools.cpp
    src/agent/plan_tools.cpp
    src/agent/subagent_tools.cpp
    src/app/agent_tool_runner.cpp
    src/app/approval.cpp
    src/api/sse.cpp
    src/platform/win/desktop_control.cpp
    src/platform/win/ui_automation.cpp
    src/platform/win/winhttp_transport.cpp
    src/core/json.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_agent_tools PRIVATE src)
target_compile_definitions(test_agent_tools PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_agent_tools)
benben_static_runtime(test_agent_tools)
target_link_libraries(test_agent_tools PRIVATE ssh2 ssl crypto z ws2_32 crypt32 bcrypt winhttp user32 gdi32 windowscodecs shell32 ole32 oleaut32 dwmapi uiautomationcore)
add_test(NAME agent_tools COMMAND test_agent_tools)

add_executable(test_mcp
    tests/test_mcp.cpp
    src/agent/workspace.cpp
    src/agent/image_input.cpp
    src/agent/checkpoints.cpp
    src/agent/repo_map.cpp
    src/agent/shell.cpp
    src/agent/jobs.cpp
    src/agent/mcp.cpp
    src/agent/ssh.cpp
    src/agent/remote_workspace.cpp
    src/agent/memory.cpp
    src/agent/skills.cpp
    src/agent/tools.cpp
    src/agent/tool_packs.cpp
    src/agent/professional_tools.cpp
    src/agent/computer_tools.cpp
    src/agent/plan_tools.cpp
    src/api/sse.cpp
    src/platform/win/desktop_control.cpp
    src/platform/win/ui_automation.cpp
    src/platform/win/winhttp_transport.cpp
    src/core/json.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_mcp PRIVATE src)
target_compile_definitions(test_mcp PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_mcp)
benben_static_runtime(test_mcp)
target_link_libraries(test_mcp PRIVATE ssh2 ssl crypto z ws2_32 crypt32 bcrypt winhttp user32 gdi32 windowscodecs shell32 ole32 oleaut32 dwmapi uiautomationcore)
add_test(NAME mcp COMMAND test_mcp)

add_executable(test_mcp_http
    tests/test_mcp_http.cpp
    tests/mock_http_server.cpp
    src/agent/workspace.cpp
    src/agent/image_input.cpp
    src/agent/checkpoints.cpp
    src/agent/repo_map.cpp
    src/agent/shell.cpp
    src/agent/jobs.cpp
    src/agent/mcp.cpp
    src/agent/ssh.cpp
    src/agent/remote_workspace.cpp
    src/agent/memory.cpp
    src/agent/skills.cpp
    src/agent/tools.cpp
    src/agent/tool_packs.cpp
    src/agent/professional_tools.cpp
    src/agent/computer_tools.cpp
    src/agent/plan_tools.cpp
    src/api/sse.cpp
    src/platform/win/desktop_control.cpp
    src/platform/win/ui_automation.cpp
    src/platform/win/winhttp_transport.cpp
    src/core/json.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_mcp_http PRIVATE src tests)
target_compile_definitions(test_mcp_http PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_mcp_http)
benben_static_runtime(test_mcp_http)
target_link_libraries(test_mcp_http PRIVATE ssh2 ssl crypto z ws2_32 crypt32 bcrypt winhttp user32 gdi32 windowscodecs shell32 ole32 oleaut32 dwmapi uiautomationcore)
add_test(NAME mcp_http COMMAND test_mcp_http)

add_executable(test_ssh
    tests/test_ssh.cpp
    src/agent/ssh.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_ssh PRIVATE src)
target_compile_definitions(test_ssh PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_ssh)
benben_static_runtime(test_ssh)
target_link_libraries(test_ssh PRIVATE ssh2 ssl crypto z ws2_32 crypt32 bcrypt)
add_test(NAME ssh COMMAND test_ssh)

add_executable(test_live_ssh EXCLUDE_FROM_ALL
    tests/test_live_ssh.cpp
    src/agent/ssh.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_live_ssh PRIVATE src)
target_compile_definitions(test_live_ssh PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_live_ssh)
benben_static_runtime(test_live_ssh)
target_link_libraries(test_live_ssh PRIVATE ssh2 ssl crypto z ws2_32 crypt32 bcrypt)

add_executable(test_live_remote_dev EXCLUDE_FROM_ALL
    tests/test_live_remote_dev.cpp
    src/agent/ssh.cpp
    src/agent/remote_workspace.cpp
    src/agent/checkpoints.cpp
    src/agent/repo_map.cpp
    src/agent/workspace.cpp
    src/core/json.cpp
    src/core/log.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_live_remote_dev PRIVATE src)
target_compile_definitions(test_live_remote_dev PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_live_remote_dev)
benben_static_runtime(test_live_remote_dev)
target_link_libraries(test_live_remote_dev PRIVATE ssh2 ssl crypto z ws2_32 crypt32 bcrypt)

add_executable(test_skills
    tests/test_skills.cpp
    src/agent/skills.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_skills PRIVATE src)
target_compile_definitions(test_skills PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_skills)
benben_static_runtime(test_skills)
add_test(NAME skills COMMAND test_skills)

add_executable(test_memory
    tests/test_memory.cpp
    src/agent/memory.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_memory PRIVATE src)
target_compile_definitions(test_memory PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_memory)
benben_static_runtime(test_memory)
add_test(NAME memory COMMAND test_memory)

add_executable(test_schedule
    tests/test_schedule.cpp
    src/app/scheduler.cpp
    src/storage/schedule_store.cpp
    src/storage/mcp_store.cpp
    src/storage/tool_plugin_store.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
    src/core/json.cpp
    src/core/log.cpp
)
target_include_directories(test_schedule PRIVATE src)
target_compile_definitions(test_schedule PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_schedule)
benben_static_runtime(test_schedule)
add_test(NAME schedule COMMAND test_schedule)

add_executable(test_persona
    tests/test_persona.cpp
    src/application/app_controller.cpp
    src/application/persona_defaults.cpp
    src/application/persona_service.cpp
    src/application/prompt_builder.cpp
    src/infrastructure/storage/persona_store.cpp
    src/storage/config_store.cpp
    src/platform/win/path_win.cpp
    src/platform/win/utf8_win.cpp
    src/core/json.cpp
    src/core/log.cpp
)
target_include_directories(test_persona PRIVATE src)
target_compile_definitions(test_persona PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_persona)
benben_static_runtime(test_persona)
add_test(NAME persona COMMAND test_persona)

add_executable(test_approval tests/test_approval.cpp src/app/approval.cpp)
target_include_directories(test_approval PRIVATE src)
target_compile_definitions(test_approval PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_approval)
benben_static_runtime(test_approval)
add_test(NAME approval COMMAND test_approval)

add_executable(test_app_launch tests/test_app_launch.cpp)
target_compile_options(test_app_launch PRIVATE -municode)
target_link_options(test_app_launch PRIVATE -municode)
benben_warnings(test_app_launch)
benben_static_runtime(test_app_launch)
add_test(NAME app_launch COMMAND test_app_launch $<TARGET_FILE:benben-agent>)
add_dependencies(test_app_launch benben-agent)

add_executable(test_computer_use
    tests/test_computer_use.cpp
    src/platform/win/desktop_control.cpp
    src/platform/win/ui_automation.cpp
    src/platform/win/utf8_win.cpp
)
target_include_directories(test_computer_use PRIVATE src)
target_compile_definitions(test_computer_use PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_computer_use)
benben_static_runtime(test_computer_use)
target_link_libraries(test_computer_use PRIVATE
    user32 gdi32 windowscodecs ole32 oleaut32 dwmapi uiautomationcore
)
add_test(NAME computer_use COMMAND test_computer_use)

# Developer utility: sends a real request using a Python-agent config file.
# Not registered with CTest so it never runs by accident.
add_executable(test_live_openai EXCLUDE_FROM_ALL tests/test_live_openai.cpp ${BENBEN_API_SOURCES})
target_include_directories(test_live_openai PRIVATE src)
target_compile_definitions(test_live_openai PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_live_openai)
benben_static_runtime(test_live_openai)
target_link_libraries(test_live_openai PRIVATE winhttp)

# Developer utility: live protocol checks for OpenAI Chat / Responses / Anthropic.
# Not registered with CTest.
add_executable(test_live_protocols EXCLUDE_FROM_ALL tests/test_live_protocols.cpp ${BENBEN_API_SOURCES})
target_include_directories(test_live_protocols PRIVATE src)
target_compile_definitions(test_live_protocols PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00
)
benben_warnings(test_live_protocols)
benben_static_runtime(test_live_protocols)
target_link_libraries(test_live_protocols PRIVATE winhttp)
