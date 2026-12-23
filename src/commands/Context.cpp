// SPDX-License-Identifier: Apache-2.0
#include <string>
#include <tuple>

#include <commands/Context.hpp>
#include <commands/PipeSupport.hpp>

namespace endo::commands
{

bool Context::write(std::string_view text)
{
    if (written == platform::WriteResult::Complete)
    {
        auto const result = writeWait == WriteWait::UntilStopped ? writeUnlessStopped(output, text, stop)
                                                                 : platform::writeAll(output, text);
        wasWriteStopped = !result;
        written = result.value_or(platform::WriteResult::Closed);
    }
    return written == platform::WriteResult::Complete;
}

void Context::error(std::string_view message) const
{
    // In one piece, so that messages of commands that run at the same time do not mix.
    auto line = std::string { message };
    line += '\n';
    // There is nowhere left to report that errors cannot be written.
    if (writeWait == WriteWait::UntilStopped)
        std::ignore = writeUnlessStopped(errors, line, stop);
    else
        std::ignore = platform::writeAll(errors, line);
}

LineReader& Context::lines()
{
    if (!reader)
        reader.emplace(input, stop);
    return *reader;
}

} // namespace endo::commands
