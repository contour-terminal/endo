// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/engine/Engine.hpp>
#include <shell/engine/SourceRequests.hpp>
#include <shell/engine/StopPlace.hpp>

#include <core/platform/WorkingDirectory.hpp>

#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <commands/Reader.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/prompt/PromptFeed.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <runtime/Host.hpp>
#include <typedtree/Tree.hpp>

/// @file PromptLines.hpp
/// The loop between the front end of the prompt, which makes trees, and the engine, which runs them.

namespace endo::frontend
{
class PromptFrontEnd;
}

namespace endo::engine
{

/// @param status What can be done with an input.
/// @return Whether it can run.
[[nodiscard]] constexpr bool canRun(frontend::InputStatus status) noexcept
{
    return status == frontend::InputStatus::Ready || status == frontend::InputStatus::Open;
}

/// A line or file that a PromptTrees has read. See frontend::PromptInput, which has the same functions.
class InputTrees
{
  public:
    InputTrees() = default;
    InputTrees(InputTrees const&) = delete;
    InputTrees(InputTrees&&) = delete;
    InputTrees& operator=(InputTrees const&) = delete;
    InputTrees& operator=(InputTrees&&) = delete;
    virtual ~InputTrees() = default;

    /// @return What can be done with it.
    [[nodiscard]] virtual frontend::InputStatus status() const = 0;

    /// @return What is wrong or suspicious.
    [[nodiscard]] virtual std::span<frontend::Diagnostic const> diagnostics() const = 0;

    /// @return What to say once next() has given nothing.
    [[nodiscard]] virtual std::span<frontend::Diagnostic const> closing() const { return {}; }

    /// @return Of a file that has ended early the parts that did not come to run any more.
    [[nodiscard]] virtual std::optional<frontend::SourceRange> notRun() const { return std::nullopt; }

    /// @return Whether it counts as succeeded once next() has given nothing, however the last part ended.
    [[nodiscard]] virtual bool hasEndedWell() const { return false; }

    /// @param previous How the last part ended; Succeeded for the first call.
    /// @param folder The working directory now.
    /// @return The next part to run, nothing at the end, or errors that appeared only now.
    [[nodiscard]] virtual std::expected<std::optional<frontend::PromptPart>,
                                        std::vector<frontend::Diagnostic>>
    next(frontend::PartEnd previous, std::filesystem::path const& folder) = 0;
};

/// A directory config with all that it is made of, read once. What the user is shown, what the decision is
/// about and what runs all come from here, so a file that changes meanwhile has no effect.
class ResolvedConfig
{
  public:
    ResolvedConfig() = default;
    ResolvedConfig(ResolvedConfig const&) = delete;
    ResolvedConfig(ResolvedConfig&&) = delete;
    ResolvedConfig& operator=(ResolvedConfig const&) = delete;
    ResolvedConfig& operator=(ResolvedConfig&&) = delete;
    virtual ~ResolvedConfig() = default;

    /// @return The config itself, and then the modules that a decision about it covers.
    [[nodiscard]] virtual std::span<frontend::NeededFile const> files() const = 0;

    /// @return The names that it brings to the prompt; or why it cannot run.
    [[nodiscard]] virtual std::expected<std::vector<frontend::DefinedName>, std::string> definedNames()
        const = 0;

    /// @param layer What its definitions belong to.
    /// @return It, ready to run. Of files(), nothing else can run.
    [[nodiscard]] virtual std::unique_ptr<InputTrees> read(frontend::Layer layer) const = 0;
};

/// What makes trees of lines: the front end, or a stand-in for tests. See frontend::PromptFrontEnd, which has
/// the same functions.
class PromptTrees
{
  public:
    PromptTrees() = default;
    PromptTrees(PromptTrees const&) = delete;
    PromptTrees(PromptTrees&&) = delete;
    PromptTrees& operator=(PromptTrees const&) = delete;
    PromptTrees& operator=(PromptTrees&&) = delete;
    virtual ~PromptTrees() = default;

    /// @param source The line.
    /// @param folder The working directory.
    /// @return What was read; must not outlive this object.
    [[nodiscard]] virtual std::unique_ptr<InputTrees> readLine(std::string source,
                                                               std::filesystem::path const& folder) = 0;

    /// @param source The text of a session file.
    /// @param path The file.
    /// @param kind What kind of file it is.
    /// @param layer What its definitions belong to.
    /// @return What was read; must not outlive this object.
    [[nodiscard]] virtual std::unique_ptr<InputTrees> readFile(std::string source,
                                                               std::filesystem::path const& path,
                                                               frontend::SessionFile kind,
                                                               frontend::Layer layer) = 0;

    /// @param session The name of a tree that has run.
    /// @param counted See Outcome::counted.
    /// @param end How it ended.
    /// @return What the engine can drop.
    [[nodiscard]] virtual std::vector<frontend::ReleasedDefinition> finished(
        std::string_view session,
        std::optional<std::vector<typedtree::BindingId>> const& counted,
        frontend::PartEnd end) = 0;

    /// @param session The name of a tree.
    /// @return The text it was made of, if it is known.
    [[nodiscard]] virtual std::optional<frontend::PromptSource> sourceOf(std::string_view session) const = 0;

    /// @return A new layer for a directory config.
    [[nodiscard]] virtual frontend::Layer openLayer() = 0;

    /// Takes the names of a layer out of scope. Engine::leave() comes first.
    /// @param layer The layer.
    /// @return What the engine can drop.
    [[nodiscard]] virtual std::vector<frontend::ReleasedDefinition> closeLayer(frontend::Layer layer) = 0;

    /// Reads a directory config and its modules, once. Runs nothing.
    /// @param path The config.
    /// @return It, which must not outlive this object; or why it cannot be read.
    [[nodiscard]] virtual std::expected<std::unique_ptr<ResolvedConfig>, std::string> resolveConfig(
        std::filesystem::path const& path) = 0;
};

/// @param frontEnd The front end; must outlive the result.
/// @return It as what PromptLines works with.
[[nodiscard]] std::unique_ptr<PromptTrees> treesOf(frontend::PromptFrontEnd& frontEnd);

/// Shows the user what the loop has to say.
class PromptMessages
{
  public:
    PromptMessages() = default;
    PromptMessages(PromptMessages const&) = delete;
    PromptMessages(PromptMessages&&) = delete;
    PromptMessages& operator=(PromptMessages const&) = delete;
    PromptMessages& operator=(PromptMessages&&) = delete;
    virtual ~PromptMessages() = default;

    /// Shows a mistake in a line or file, or something that is worth knowing about it.
    /// @param diagnostic What to show.
    /// @param source The whole text that it is about; empty if that is not known.
    virtual void show(frontend::Diagnostic const& diagnostic, std::string_view source) = 0;

    /// Shows why a part failed that has no place in a text.
    /// @param text One or more lines, without the last line end.
    virtual void show(std::string_view text) = 0;
};

/// Reads the next line of an input, with its line feed. At the end of the input the line feed can be missing,
/// or all of it.
using LineSource = std::function<std::expected<std::string, commands::ReadError>()>;

class PartFollower;

/// Runs lines and session files, part by part.
class PromptLines
{
  public:
    /// What became of a line or file.
    struct Result
    {
        /// Whether it could run. If it is Incomplete, nothing was shown, and the caller can ask for more.
        frontend::InputStatus status {};
        int exitCode = 0;         ///< `$?`; unchanged, so 0 here, if it was Empty or Incomplete.
        frontend::PartEnd end {}; ///< How its last part ended.
        std::optional<int> shellExit = std::nullopt;  ///< Set if the shell has to end, with this exit code.
        std::optional<StopPlace> stop = std::nullopt; ///< Where a file has stopped before its end.
    };

    /// All of these must outlive this object.
    /// @param engine Runs the trees.
    /// @param trees Makes them.
    /// @param directory The working directory, which commands change between the parts.
    /// @param messages Shows what went wrong.
    /// @param requests What `source` asks for, which this object runs.
    /// @param follower What to do after each part; null for nothing.
    PromptLines(Engine& engine,
                PromptTrees& trees,
                core::platform::WorkingDirectory const& directory,
                PromptMessages& messages,
                SourceRequests& requests,
                PartFollower* follower = nullptr) noexcept:
        _engine { &engine },
        _trees { &trees },
        _directory { &directory },
        _messages { &messages },
        _requests { &requests },
        _follower { follower }
    {
    }

    /// Says that a line follows, which runLine() gets after some work of the caller: Ctrl-C is meant for it
    /// from now on. Without this, from the call of runLine() on.
    void expectLine();

    /// Reads and runs a typed line.
    /// @param source The line, or several that belong together.
    [[nodiscard]] Result runLine(std::string const& source);

    /// Reads a session file and runs nothing. So what will run can be looked at first, see
    /// InputTrees::neededFiles(). To drop the result has no effect.
    /// @param source Its text.
    /// @param path The file.
    /// @param kind What kind of file it is.
    /// @param layer What its definitions belong to.
    /// @return What was read, for runRead(); must not outlive the PromptTrees of this object.
    [[nodiscard]] std::unique_ptr<InputTrees> readFile(std::string const& source,
                                                       std::filesystem::path const& path,
                                                       frontend::SessionFile kind,
                                                       frontend::Layer layer);

    /// Runs exactly what readFile() has read. A file that is incomplete is shown as faulty.
    /// @param input What was read; is used up.
    /// @param source Its text and its name as the front end writes it, frontend::pathForMessage() of the path
    /// given
    ///               to readFile(); for messages.
    [[nodiscard]] Result runRead(InputTrees& input, frontend::PromptSource const& source);

    /// Both together: readFile() and runRead().
    /// @param source Its text.
    /// @param path The file.
    /// @param kind What kind of file it is.
    /// @param layer What its definitions belong to.
    [[nodiscard]] Result runFile(std::string const& source,
                                 std::filesystem::path const& path,
                                 frontend::SessionFile kind,
                                 frontend::Layer layer);

    /// Shows what is wrong with a line that stays incomplete, and sets `$?` to 1.
    /// @param source The line.
    void refuseIncomplete(std::string const& source);

    /// Runs all lines of an input, joining those that belong together, and leaves all layers at its end.
    /// @param readLine Reads the input.
    /// @param feed Knows which lines belong together.
    /// @param host Where the output of the lines goes; is flushed after each of them.
    /// @return The exit code of the shell.
    [[nodiscard]] int runInput(LineSource const& readLine, frontend::PromptFeed& feed, runtime::Host& host);

    /// @return Whether a part of a typed line runs at this moment, and not a file that it has asked for.
    [[nodiscard]] bool isRunningTyped() const noexcept { return _isRunningTyped; }

    /// Leaves all layers and shows what was not closed properly. For the end of the shell.
    void leaveAll();

    /// Shows what was not closed properly.
    /// @param failures What Engine::leave() has returned.
    void show(std::span<ClosingFailure const> failures);

    /// Shows what is wrong or suspicious in a line or file.
    /// @param diagnostics What to show.
    /// @param source What they are about.
    void show(std::span<frontend::Diagnostic const> diagnostics, frontend::PromptSource const& source);

  private:
    /// Ctrl-C from before a line or file was not meant for it. One between two parts is meant for the second.
    void forgetEarlierPress();

    /// Whether Incomplete is for the caller or a mistake.
    enum class Ending : uint8_t
    {
        CanFollow,
        IsMissing,
    };

    /// How deep files can source each other. Each level needs a part of the stack.
    static constexpr auto DeepestSource = 50;

    Result run(InputTrees& input, frontend::PromptSource const& source, Ending ending);

    /// Runs the files that the last part has asked for, one after the other also after a failure, as if they
    /// stood in its place.
    /// @param result That of the part; gets that of the last file.
    /// @return If the last file did not run to its end, why and how; the place is that in the file. Nothing
    ///         otherwise, and if the shell has to end.
    [[nodiscard]] std::optional<StopPlace> runRequested(Result& result);

    /// Calls the follower, unless it is this that runs the part.
    void follow(Result& result);

    /// @param file A file that `source` asks for.
    /// @return How it runs itself, as `a.endo -> b.endo -> a.endo`; empty if it does not.
    [[nodiscard]] std::string circleOf(SourcedFile const& file) const;

    /// Ends the last part as a failure.
    /// @return The cause, for runRequested().
    [[nodiscard]] StopPlace fail(Result& result, std::string_view message);

    void show(std::string const& message, std::optional<FailurePlace> const& place);
    /// @return The working directory; empty if it was deleted, so that only imports of a typed line fail.
    [[nodiscard]] std::filesystem::path folder() const;

    Engine* _engine;                                    ///< Never null.
    PromptTrees* _trees;                                ///< Never null.
    core::platform::WorkingDirectory const* _directory; ///< Never null.
    PromptMessages* _messages;                          ///< Never null.
    SourceRequests* _requests;                          ///< Never null.
    PartFollower* _follower;                            ///< Null if there is none.
    int _depth = 0; ///< How many files are running that `source` asked for.
    /// The files that are running, each one run by the one in front of it. For comparing, see
    /// SourceRequests::identityOf().
    std::vector<std::filesystem::path> _files;
    bool _isFollowing = false;    ///< Whether the follower is at work.
    bool _isLineExpected = false; ///< See expectLine().
    bool _isRunningTyped = false; ///< See isRunningTyped().
};

/// Does something after each part, such as to leave and enter directory configs once a part has changed the
/// directory.
class PartFollower
{
  public:
    PartFollower() = default;
    PartFollower(PartFollower const&) = delete;
    PartFollower(PartFollower&&) = delete;
    PartFollower& operator=(PartFollower const&) = delete;
    PartFollower& operator=(PartFollower&&) = delete;
    virtual ~PartFollower() = default;

    /// Called after each part, however it ended, and after the files that `source` in it has asked for; also
    /// for the parts of those files. Not called once the shell has to end, nor for what this function itself
    /// runs. A Ctrl-C is not forgotten meanwhile.
    /// @param lines Can run more, such as a config.
    /// @param result How the part ended. What is changed here counts: with PartEnd::Stopped or a `shellExit`
    ///               nothing of the line follows.
    virtual void follow(PromptLines& lines, PromptLines::Result& result) = 0;
};

} // namespace endo::engine
