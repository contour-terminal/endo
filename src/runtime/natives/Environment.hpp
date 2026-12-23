// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/FileSystem.hpp>
#include <core/platform/ProcessEnvironment.hpp>

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/natives/System.hpp>

namespace endo::runtime::natives
{

/// `env`, `Env.set`, `which` and `Path.temporary_directory`.
class Environment
{
  public:
    /// @param variables The environment variables; must outlive this object.
    /// @param files Where programs are; must outlive this object.
    /// @param conventions What the system does its own way.
    Environment(core::platform::ProcessEnvironment& variables,
                core::platform::FileSystem const& files,
                SystemConventions conventions);

    /// @param name The name of a variable.
    /// @return Its value, or nothing if it is not set.
    [[nodiscard]] std::optional<std::string> get(std::string_view name) const;

    /// Sets a variable, also for the programs that are started from now on.
    /// @param name The name of the variable.
    /// @param value Its value.
    /// @return Nothing, or the message for standard error, without a line break, if it was not set
    ///         and has the value it had before.
    [[nodiscard]] std::expected<void, std::string> set(std::string_view name, std::string_view value);

    /// @param name The name of a program, or a path if it has a separator in it.
    /// @return The path of the program, or nothing.
    [[nodiscard]] std::optional<std::string> which(std::string_view name) const;

    /// Like which(), but keeps bytes in the path that are not UTF-8, so that it can be used.
    /// @param name The name of a program, or a path if it has a separator in it.
    /// @return The path of the program, or nothing.
    [[nodiscard]] std::optional<std::filesystem::path> findProgram(std::string_view name) const;

    /// @param name The name of a program or a path.
    /// @return Whether it is taken as a path.
    [[nodiscard]] bool isPath(std::string_view name) const;

    /// @return The directory for temporary files, which may not exist.
    [[nodiscard]] std::string temporaryDirectory() const;

  private:
    /// The names of the files that can be meant by the name of a program.
    [[nodiscard]] std::vector<std::string> fileNames(std::string_view name) const;

    core::platform::ProcessEnvironment* _variables; ///< Never null.
    core::platform::FileSystem const* _files;       ///< Never null.
    SystemConventions _conventions;                 ///< What the system does its own way.
};

} // namespace endo::runtime::natives
