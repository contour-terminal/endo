// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/prompt/PromptScope.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/prompt/PromptView.hpp>
#include <typedtree/Tree.hpp>

namespace core::platform
{
class FileSystem;
}

namespace endo::frontend
{

class Catalogue;

/// A line or file that is being run. Belongs to its PromptFrontEnd, which must outlive it. Can be moved.
class PromptInput
{
  public:
    PromptInput(PromptInput&& other) noexcept;
    PromptInput& operator=(PromptInput&& other) noexcept;
    ~PromptInput();

    [[nodiscard]] InputStatus status() const noexcept;

    /// What is wrong or suspicious, in the order of the places. With Incomplete: why it is not complete.
    [[nodiscard]] std::span<Diagnostic const> diagnostics() const noexcept;

    /// The statements that do not run although the status is Ready; none for a typed line.
    [[nodiscard]] std::span<LeftOutStatement const> leftOut() const noexcept;

    /// What a session file runs: first the file itself, with exactly the text that runs, then every module
    /// that it needs, directly or not, sorted by path. Left out are only the modules that were found in the
    /// shell's own module folders (`moduleFolders` of the constructor) or in the library. What counts is the
    /// folder in which a name was found, not where a link there leads: a module behind a link in the folder
    /// of the config is in the list, one behind a link in a module folder is not. None for a typed line. The
    /// trust in a config covers exactly these texts: they are what next() gives out, even if a file changes
    /// in between.
    [[nodiscard]] std::span<NeededFile const> neededFiles() const noexcept;

    /// Finds the next part that has to run, and leaves out those that `&&` and `||` skip.
    /// @param previous How the last part ended; Succeeded for the first call.
    /// @param folder The working directory now. Imports of a typed line are looked for there; a file ignores
    ///               it.
    /// @return The part; nothing at the end; or errors that appeared only now. After errors the caller shows
    ///         them, sets `$?` to 1 and calls next(PartEnd::Failed, …), which then gives nothing: a mistake
    ///         ends the line, also in front of a `||`.
    [[nodiscard]] std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> next(
        PartEnd previous, std::filesystem::path const& folder);

  private:
    friend class PromptFrontEnd;
    struct Contents;

    explicit PromptInput(std::unique_ptr<Contents> contents);

    std::unique_ptr<Contents> _contents; ///< Never null, but after a move.
};

/// Makes trees of what is typed, and knows which names are in scope. Belongs to one thread.
class PromptFrontEnd
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object.
    /// @param files Where modules are read from; must outlive this object.
    /// @param moduleFolders The user's folders for modules and those that come with Endo, in this order.
    PromptFrontEnd(Catalogue const& catalogue,
                   core::platform::FileSystem const& files,
                   std::vector<std::filesystem::path> moduleFolders);
    PromptFrontEnd(PromptFrontEnd const&) = delete;
    PromptFrontEnd& operator=(PromptFrontEnd const&) = delete;
    PromptFrontEnd(PromptFrontEnd&&) = delete; ///< Inputs refer to it.
    PromptFrontEnd& operator=(PromptFrontEnd&&) = delete;
    ~PromptFrontEnd();

    /// Reads and checks a typed line, or the text of `endo -c`. Runs nothing and defines nothing. What a
    /// faulty line would have defined is noted: as long as nothing else has such a name, its use is an error,
    /// so that no program of that name runs instead. The same for an incomplete text whose last line is
    /// empty.
    /// @param source The text without its last line break; several lines have breaks only between them.
    /// @param folder The working directory.
    [[nodiscard]] PromptInput readLine(std::string source, std::filesystem::path const& folder);

    /// The same for a session file, which is one part. The shell compares the hash of neededFiles() with the
    /// trusted one before it calls next(). If they differ, it drops the result, which then had no effect.
    /// @param layer Layer::Prompt for Init, Sourced and Completer; for a config one from openLayer().
    [[nodiscard]] PromptInput readFile(std::string source,
                                       std::filesystem::path const& path,
                                       SessionFile kind,
                                       Layer layer);

    /// The files whose content belongs to the hash of a directory config. Runs and remembers nothing.
    /// @param path The config.
    /// @return The same list as PromptInput::neededFiles(), so the config itself comes first; or why the
    ///         config cannot be read. A module that is missing is left out. One that this shell keeps has the
    ///         text that it keeps, not that of the disk, so a new shell asks again if it differs.
    [[nodiscard]] std::expected<std::vector<NeededFile>, std::string> configFiles(
        std::filesystem::path const& path) const;

    /// The names that a directory config brings to the prompt. Runs and remembers nothing.
    /// @param files What configFiles() gave for the config. The config and these modules are not read
    ///              again, so the names belong to exactly these texts. A module that belongs in the list but
    ///              is not in it counts as missing.
    /// @return The names in the order of the config's text, without private ones and those of statements that
    ///         would be left out; or why there are none, as for an empty list.
    [[nodiscard]] std::expected<std::vector<DefinedName>, std::string> definedNames(
        std::span<NeededFile const> files) const;

    /// Has to be called after each part that next() gave out, before the next call of a function that changes
    /// something. The const functions sourceOf(), scope(), look(), examine(), configFiles() and
    /// definedNames() can be called in between; sourceOf() then knows the tree that just ran, also if it
    /// defined nothing.
    /// @param counted The numbers of the exported bindings that count. An empty list: the tree ran, but
    /// nothing
    ///                counts, as with a config that failed half way; its modules stay and are not given out
    ///                again. Nothing: the tree could not be run at all; then its modules are given out again.
    /// @return What the engine can drop.
    [[nodiscard]] std::vector<ReleasedDefinition> finished(
        std::string_view session,
        std::optional<std::vector<typedtree::BindingId>> const& counted,
        PartEnd end);

    /// @return A new layer for a directory config; never Layer::Prompt, and none twice.
    [[nodiscard]] Layer openLayer();

    /// Takes the names of a layer out of scope. The shell calls Engine::leave() itself, before this.
    /// @return What the engine can drop.
    [[nodiscard]] std::vector<ReleasedDefinition> closeLayer(Layer layer);

    /// The names in scope; for completion and for analyze() of the tools. Valid until the next change.
    [[nodiscard]] PromptScope const& scope() const noexcept;

    /// Looks at a line while it is typed. Changes nothing.
    [[nodiscard]] PromptView look(std::string_view source) const;

    /// For whoever reads lines one by one, such as PromptFeed: they must not run a text while the next line
    /// belongs to it. Changes nothing.
    /// @param source The text so far, without its last line break.
    /// @param line The next line, without its line break.
    /// @return Whether the line belongs to the last part of the text, as an indented one or an `else` below
    /// an
    ///         `if` does. Always for an empty line: only the one behind it can tell. Behind a mistake in the
    ///         syntax this is a guess, so that no rest of a faulty block runs.
    [[nodiscard]] bool goesOnWith(std::string_view source, std::string_view line) const;

    /// Reads and checks the part of a line around a place, for completion and hover. Changes nothing. The
    /// names of earlier commands count as in readLine().
    /// @param source The text of the line, as for readLine().
    /// @param position The place, for example that of the cursor.
    /// @param folder The working directory. Imports are looked for there.
    /// @return The part with its types and the places of the whole line, also behind an error or with one.
    ///         Nothing if no part is there, as in an empty line or a comment. `modules` and `imported` hold
    ///         only the sessions whose names the part uses and the modules that it imports.
    [[nodiscard]] std::optional<ExaminedFile> examine(std::string source,
                                                      SourcePosition position,
                                                      std::filesystem::path const& folder) const;

    /// @param session The name of a session tree, or of a module that was given out, or the file
    ///                of that module as a failure names it.
    /// @return The text that the tree was made of. That of a module is the one that ran, whatever its file
    /// has
    ///         now. Nothing for a session that defined nothing and is forgotten, which happens in finished()
    ///         or later.
    [[nodiscard]] std::optional<PromptSource> sourceOf(std::string_view session) const;

  private:
    struct Contents;

    std::unique_ptr<Contents> _contents; ///< Never null.
};
} // namespace endo::frontend
