// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Analysis.hpp>

/// Where the names of a program are used, in one file and in several.
namespace endo::ide
{

/// What is done with a name at a place.
enum class OccurrenceKind : uint8_t
{
    Read,       ///< It is used, but not assigned to.
    Write,      ///< It is assigned to.
    Definition, ///< It is defined.
};

/// A place where a name stands.
struct Occurrence
{
    frontend::SourceRange range; ///< The name, without modules in front of it.
    OccurrenceKind kind {};      ///< What is done with it.
    bool operator==(Occurrence const&) const = default;
};

/// @param name The name of a symbol.
/// @return Whether a program can have it. The front end gives names with a space to what it adds itself.
[[nodiscard]] constexpr bool isWritten(std::string_view name) noexcept
{
    return !name.empty() && !name.contains(' ');
}

/// @param analysis A source.
/// @param symbol One of its symbols.
/// @return Every place where it stands in this file, in order.
[[nodiscard]] std::vector<Occurrence> occurrencesOf(frontend::Analysis const& analysis,
                                                    frontend::Symbol const& symbol);

/// @param analysis A source.
/// @param position A place in it.
/// @return Every place in the file where the same thing stands as at the place; none if that is no name.
[[nodiscard]] std::vector<Occurrence> occurrencesAt(frontend::Analysis const& analysis,
                                                    frontend::SourcePosition position);

/// A file that is searched together with others.
struct ProjectFile
{
    std::filesystem::path path;            ///< Its path, as ModuleSource::canonical() gives it.
    frontend::Analysis const* analysis {}; ///< What is known about it; never null.
};

/// Tells a symbol apart from all others, also in the analysis of another file.
class SymbolKey
{
  public:
    /// @param symbol The symbol.
    /// @param files Knows which paths lead to the same file.
    SymbolKey(frontend::Symbol const& symbol, frontend::ModuleSource const& files);

    /// @param definition Where something is defined.
    /// @param kind What it is.
    /// @param files Knows which paths lead to the same file.
    SymbolKey(frontend::DefinitionPlace definition,
              frontend::SymbolKind kind,
              frontend::ModuleSource const& files);

    /// @param analysis A file.
    /// @return Its symbol for the same thing; null if it does not mention it.
    [[nodiscard]] frontend::Symbol const* findIn(frontend::Analysis const& analysis) const;

    /// @return The file that defines it, by its canonical path; nothing for what is built in.
    [[nodiscard]] std::optional<std::filesystem::path> file() const;

  private:
    [[nodiscard]] bool matches(frontend::Symbol const& symbol) const;

    frontend::ModuleSource const* _files; ///< Never null.
    std::string _name;
    frontend::SymbolKind _kind;
    std::optional<frontend::Target> _target;
    std::optional<frontend::TypeRef> _owner;
    std::optional<frontend::DefinitionPlace> _definition; ///< With the canonical path.
};

/// @param symbol A symbol of a file.
/// @param path The path of that file.
/// @return Whether other files can mention it. Only modules can be imported.
[[nodiscard]] bool isSeenByOthers(frontend::Symbol const& symbol, std::filesystem::path const& path);

/// The places in one of several files.
struct FileOccurrences
{
    std::size_t file = 0;                ///< The index of the file.
    std::vector<Occurrence> occurrences; ///< The places, in order; at least one.
};

/// @param files Some files.
/// @param key What to look for.
/// @return Where it stands, for each file that mentions it.
[[nodiscard]] std::vector<FileOccurrences> occurrencesIn(std::span<ProjectFile const> files,
                                                         SymbolKey const& key);

} // namespace endo::ide
