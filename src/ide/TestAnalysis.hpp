// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/platform/testing/InMemoryFileSystem.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <frontend/Analysis.hpp>

/// Helpers for the tests of the functions of editors.
namespace endo::ide::testing
{

/// A source with one `^` at the place that a test is about, which is not a part of it.
struct Marked
{
    std::string source;
    frontend::SourcePosition position;
};

[[nodiscard]] inline Marked marked(std::string_view text)
{
    auto const at = text.find('^');
    auto source = std::string { text.substr(0, at) }.append(text.substr(at + 1));
    auto const position = frontend::SourceLines { source }.positionAt(at);
    return { .source = std::move(source), .position = position };
}

/// Files in memory with an analyzer for them.
class Workspace
{
  public:
    /// @param files The files; the search path is `/lib`.
    /// @param effects Whether effects are checked.
    explicit Workspace(std::vector<core::platform::testing::FileEntry> const& files = {},
                       frontend::EffectChecks effects = frontend::DefaultEffectChecks):
        _analyzer { frontend::Catalogue::builtIn(), _modules, effects }
    {
        for (auto const& file: files)
            std::ignore = _files.writeFile(file.path, file.content);
    }

    [[nodiscard]] frontend::Analyzer& analyzer() noexcept { return _analyzer; }

  private:
    core::platform::testing::InMemoryFileSystem _files;
    frontend::FileModuleSource _modules { _files, { "/lib" } };
    frontend::Analyzer _analyzer;
};

} // namespace endo::ide::testing
