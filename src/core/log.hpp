#pragma once

#include <string>

namespace core {

void logInit(const std::wstring& logDir);
void logInfo(const std::string& message);
void logWarn(const std::string& message);
void logError(const std::string& message);
const std::wstring& logFilePath();

}  // namespace core
