// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>
#include <core/platform/WorkingDirectory.hpp>

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <commands/CommandError.hpp>

namespace endo::engine
{

/// A session file that `source` asks for.
struct SourcedFile
{
    std::filesystem::path path; ///< Absolute.
    std::string text;
};

/// What `source` has asked for. The command runs inside of a program, and nothing else can run meanwhile. So
/// it only notes the file, and PromptLines runs it after the part that the command is in.
class SourceRequests
{
  public:
    /// @param files Where the files are; must outlive this object.
    /// @param directory Where relative paths start; must outlive this object.
    SourceRequests(core::platform::FileSystem const& files,
                   core::platform::WorkingDirectory const& directory) noexcept:
        _files { &files }, _directory { &directory }
    {
    }

    /// Reads a file and notes it: what commands::PromptCommands::run() does for `source`.
    /// @param file Its path, in UTF-8. If it does not end with `.endo`, nothing is read.
    /// @return What the command prints, which is nothing; or why the file cannot run.
    [[nodiscard]] std::expected<std::string, commands::CommandError> add(std::string_view file);

    /// @param path The path of a file.
    /// @return The one path by which it is told apart from others, whatever links lead to it.
    [[nodiscard]] std::filesystem::path identityOf(std::filesystem::path const& path) const
    {
        return _files->weaklyCanonical(path);
    }

    /// Decides whether `source` works from now on.
    /// @param reason Why it does not, for people; nothing if it does, as at the start.
    void setRefusal(std::optional<std::string> reason) { _refusal = std::move(reason); }

    /// @return The files since the last call, in their order.
    [[nodiscard]] std::vector<SourcedFile> take() { return std::exchange(_requested, {}); }

  private:
    core::platform::FileSystem const* _files;           ///< Never null.
    core::platform::WorkingDirectory const* _directory; ///< Never null.
    std::vector<SourcedFile> _requested;
    std::optional<std::string> _refusal; ///< See setRefusal().
};

} // namespace endo::engine
