// SPDX-License-Identifier: Apache-2.0
#include <string>

#include <commands/Context.hpp>

namespace endo::commands
{

bool Context::write(std::string_view text)
{
    if (written == platform::WriteResult::Complete)
        written = platform::writeAll(output, text, stop);
    return written == platform::WriteResult::Complete;
}

void Context::error(std::string_view message)
{
    // In one piece, so that messages of commands that run at the same time do not mix.
    wroteError = true;
    auto line = std::string { message };
    line += '\n';
    auto const result = platform::writeAll(errors, line, stop);
    if (writtenErrors == platform::WriteResult::Complete)
        writtenErrors = result;
}

LineReader& Context::lines()
{
    if (!reader)
        reader.emplace(input, stop);
    return *reader;
}

} // namespace endo::commands
