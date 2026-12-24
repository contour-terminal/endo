// SPDX-License-Identifier: Apache-2.0
#include <shell/ScriptSource.hpp>

#include <cerrno>
#include <cstring>
#include <format>
#include <fstream>
#include <sstream>

namespace endo
{

std::expected<std::string, std::string> readScriptSource(std::string_view scriptPath)
{
    auto const file = std::ifstream { std::string { scriptPath } };
    if (!file)
        return std::unexpected { std::format("{}: {}", scriptPath, std::strerror(errno)) };

    auto text = std::ostringstream {};
    text << file.rdbuf();
    auto content = text.str();
    if (content.starts_with("#!"))
    {
        auto const end = content.find('\n');
        content = end != std::string::npos ? content.substr(end + 1) : std::string {};
    }
    return content;
}

} // namespace endo
