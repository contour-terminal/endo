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

    /// The statements that do not run although the status is Ready; none for a typed line. Of a file that
    /// runs others with `source`, they are known once next() has given nothing.
    [[nodiscard]] std::span<LeftOutStatement const> leftOut() const noexcept;

    /// What a session file runs: first the file itself, with exactly the text that runs, then every module
    /// that it needs, directly or not, sorted by path. Left out are only the modules that were found in the
    /// shell's own module folders (`moduleFolders` of the constructor) or in the library. What counts is the
    /// folder in which a name was found, not where a link there leads: a module behind a link in the folder
    /// of the config is in the list, one behind a link in a module folder is not. None for a typed line. The
    /// trust in a config covers exactly these texts: they are what next() gives out, even if a file changes
    /// in between.
    [[nodiscard]] std::span<NeededFile const> neededFiles() const noexcept;

    /// What to say once next() has given nothing: about a file that runs others with `source`, since not all
    /// of its mistakes are known before.
    [[nodiscard]] std::span<Diagnostic const> closing() const noexcept;

    /// @return Of a file that has ended early the parts that did not come to run any more; nothing if there
    /// are
    ///         none.
    [[nodiscard]] std::optional<SourceRange> notRun() const noexcept;

    /// @return Whether an `init.endo` that runs others has come to its end. That is also so if the last file
    /// that
    ///         it asked for has a mistake: this counts as one of its own, which is no failure.
    [[nodiscard]] bool hasEndedWell() const noexcept;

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

/// A directory config with its modules, read once. What is shown, what a decision is about and what runs come
/// from here, whatever the files hold later. Belongs to its PromptFrontEnd, which must outlive it. Can be
/// moved.
class PromptConfig
{
  public:
    PromptConfig(PromptConfig&& other) noexcept;
    PromptConfig& operator=(PromptConfig&& other) noexcept;
    ~PromptConfig();

    /// What a decision about the config has to cover, with all members of each file. See
    /// PromptInput::neededFiles().
    /// @return The config itself, and then its modules. One that is missing is left out. One that this shell
    ///         keeps has the text that it keeps, not that of the disk, so a new shell asks again if it
    ///         differs.
    [[nodiscard]] std::span<NeededFile const> files() const noexcept;

    /// The names that it brings to the prompt. Runs and remembers nothing.
    /// @return The names in the order of the config's text, without private ones; or why the config
    ///         does not run.
    [[nodiscard]] std::expected<std::vector<DefinedName>, std::string> definedNames() const;

    /// Makes it ready to run, as PromptFrontEnd::readFile() does with other files.
    /// @param layer One from PromptFrontEnd::openLayer().
    /// @return It, with files() as its neededFiles(). With a mistake if the shell has got another version of
    /// one
    ///         of the modules in the meantime, since it would run that one.
    [[nodiscard]] PromptInput read(Layer layer) const;

  private:
    friend class PromptFrontEnd;
    struct Contents;

    explicit PromptConfig(std::unique_ptr<Contents> contents);

    std::unique_ptr<Contents> _contents; ///< Never null, but after a move.
};

/// Tells what a text is without running it: what PromptFeed needs to put lines together. Each call reads the
/// whole text, so it takes as long as that is.
class PromptTextReader
{
  public:
    PromptTextReader() = default;
    PromptTextReader(PromptTextReader const&) = delete;
    PromptTextReader(PromptTextReader&&) = delete;
    PromptTextReader& operator=(PromptTextReader const&) = delete;
    PromptTextReader& operator=(PromptTextReader&&) = delete;
    virtual ~PromptTextReader() = default;

    /// The names in scope; for completion and for analyze() of the tools. Valid until the next change.
    [[nodiscard]] virtual PromptScope const& scope() const noexcept = 0;

    /// Looks at a line while it is typed. Changes nothing.
    [[nodiscard]] virtual PromptView look(std::string_view source) const = 0;

    /// For whoever reads lines one by one, such as PromptFeed: they must not run a text while the next line
    /// belongs to it. Changes nothing.
    /// @param source The text so far, without its last line break.
    /// @param line The next line, without its line break.
    /// @return Whether the line belongs to the last part of the text, as an indented one or an `else` below
    ///         an `if` does. Always for an empty line: only the one behind it can tell. Behind a mistake in
    ///         the syntax this is a guess, so that no rest of a faulty block runs.
    [[nodiscard]] virtual bool goesOnWith(std::string_view source, std::string_view line) const = 0;
};

/// Makes trees of what is typed, and knows which names are in scope. Belongs to one thread.
class PromptFrontEnd final: public PromptTextReader
{
  public:
    /// @param catalogue The built-in functions and types; must outlive this object.
    /// @param files Where modules are read from; must outlive this object.
    /// @param moduleFolders The user's folders for modules and those that come with Endo, in this order.
    /// @param effects Whether effects and endings are checked. Without that, PromptPart::effects is not
    /// known.
    PromptFrontEnd(Catalogue const& catalogue,
                   core::platform::FileSystem const& files,
                   std::vector<std::filesystem::path> moduleFolders,
                   EffectChecks effects = DefaultEffectChecks);
    PromptFrontEnd(PromptFrontEnd const&) = delete;
    PromptFrontEnd& operator=(PromptFrontEnd const&) = delete;
    PromptFrontEnd(PromptFrontEnd&&) = delete; ///< Inputs refer to it.
    PromptFrontEnd& operator=(PromptFrontEnd&&) = delete;
    ~PromptFrontEnd() override;

    /// Reads and checks a typed line, or the text of `endo -c`. Runs nothing and defines nothing. What a
    /// faulty line would have defined is noted: as long as nothing else has such a name, its use is an error,
    /// so that no program of that name runs instead. The same for an incomplete text whose last line is
    /// empty.
    /// @param source The text without its last line break; several lines have breaks only between them.
    /// @param folder The working directory.
    [[nodiscard]] PromptInput readLine(std::string source, std::filesystem::path const& folder);

    /// The same for a session file. It is one part, but `init.endo` and a sourced file end one behind each
    /// statement with a `source`: the files that it asks for have to run before the next call of next(). What
    /// follows sees their names. A part that fails ends the file, and so does something that fails in these
    /// files. If one of them has a mistake, a sourced file ends as well, but `init.endo` goes on.
    ///
    /// A directory config that needs the user's trust comes from resolveConfig() instead, since this reads
    /// its modules anew.
    /// @param layer Layer::Prompt for Init, Sourced and Completer; for a config one from openLayer().
    [[nodiscard]] PromptInput readFile(std::string source,
                                       std::filesystem::path const& path,
                                       SessionFile kind,
                                       Layer layer);

    /// Reads a directory config and its modules, once. Runs and remembers nothing.
    /// @param path The config.
    /// @return It, also if it has mistakes; or why it cannot be read.
    [[nodiscard]] std::expected<PromptConfig, std::string> resolveConfig(std::filesystem::path const& path);

    /// Has to be called after each part that next() gave out, before the next call of a function that changes
    /// something. The const functions sourceOf(), scope(), look(), examine(), those of
    /// PromptConfig, and resolveConfig() can be called in between; sourceOf() then knows the tree that just
    /// ran, also if it defined nothing.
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

    [[nodiscard]] PromptScope const& scope() const noexcept override;

    [[nodiscard]] PromptView look(std::string_view source) const override;

    [[nodiscard]] bool goesOnWith(std::string_view source, std::string_view line) const override;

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
    friend class PromptConfig;
    struct Contents;

    [[nodiscard]] PromptInput readSessionFile(std::string source,
                                              std::filesystem::path const& path,
                                              SessionFile kind,
                                              Layer layer,
                                              PromptConfig::Contents const* config);

    std::unique_ptr<Contents> _contents; ///< Never null.
};
} // namespace endo::frontend
