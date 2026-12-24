// SPDX-License-Identifier: Apache-2.0
#include <core/platform/FileSystem.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <ranges>
#include <tuple>
#include <utility>

#include <frontend/SourcePosition.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/SessionPart.hpp>
#include <frontend/prompt/Prompt.hpp>
#include <frontend/prompt/PromptCheck.hpp>
#include <frontend/prompt/PromptHighlights.hpp>
#include <frontend/prompt/PromptViewContents.hpp>
#include <frontend/prompt/SessionFileCheck.hpp>
#include <frontend/prompt/SessionModules.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptBlock.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/PromptRest.hpp>
#include <frontend/syntax/PromptText.hpp>

namespace endo::frontend
{

namespace
{
    /// @return Whether a text has nothing but blanks and comments.
    [[nodiscard]] bool isEmptyInput(std::string_view source)
    {
        return std::ranges::all_of(std::views::split(source, '\n'), [](auto&& part) {
            auto const line = std::string_view { part };
            auto const start = line.find_first_not_of(" \t\r");
            return start == std::string_view::npos || line[start] == '#';
        });
    }

    [[nodiscard]] bool hasErrors(std::span<Diagnostic const> diagnostics)
    {
        return std::ranges::contains(diagnostics, Severity::Error, &Diagnostic::severity);
    }

    [[nodiscard]] std::vector<std::string> namesOfValues(ModuleInterface const& interface)
    {
        return interface.values | std::views::keys | std::ranges::to<std::vector>();
    }

    // {{{ Reading a line part by part

    /// Where a line goes on.
    struct NextPart
    {
        std::string text;                               ///< The line, with blanks for what is done.
        syntax::Joiner joiner = syntax::Joiner::Always; ///< When the first part of the text runs.
        SourceRange place { .line = 1, .column = 1, .endLine = 1, .endColumn = 1 }; ///< Where that starts.
        uint32_t freeLine = 0; ///< Up to this line, here-documents in front took the lines.
    };

    /// @return Up to which line here-documents in front of a place took the lines, at least `before`.
    [[nodiscard]] uint32_t freeLineBehind(std::span<syntax::HereLines const> taken,
                                          SourceRange const& place,
                                          uint32_t before)
    {
        for (auto const& lines: taken)
            if (std::pair { lines.word.line, lines.word.column } < std::pair { place.line, place.column })
                before = std::max(before, lines.last);
        return before;
    }

    /// The part that a line goes on with.
    struct ReadPart
    {
        std::optional<syntax::LinePart> part;   ///< Nothing after an error, or if there is no part any more.
        std::optional<syntax::LinePart> broken; ///< After an error: what could be read of the part.
        SourceRange place;                      ///< Where it stands, also after an error.
        std::optional<NextPart> next;           ///< What follows it. Nothing at the end and after an error.
        std::vector<Diagnostic> diagnostics;    ///< What is wrong or suspicious in the part.
        bool isIncomplete = false;              ///< Whether the error is that the text ends too early.
        std::vector<syntax::LineToken> tokens;  ///< The tokens up to the next part; after an error, all.
    };

    /// Reads one part. What is wrong behind it does not count yet, since the part can define names that
    /// change how the next ones are read.
    /// @param from Where to read.
    /// @param scope The names in scope.
    [[nodiscard]] ReadPart readPart(NextPart const& from, PromptScope const& scope)
    {
        auto diagnostics = Diagnostics { "" };
        auto [line, next] = syntax::parseFirstPart(from.text, scope, diagnostics, from.joiner, from.freeLine);
        auto result = ReadPart {};
        result.tokens = std::move(line.tokens);
        if (!line.parts.empty())
            result.place = line.parts.front().range;
        if (!next)
        {
            result.diagnostics = diagnostics.all() | std::ranges::to<std::vector>();
            result.isIncomplete = line.isIncomplete;
            if (!line.parts.empty())
                (diagnostics.hasErrors() ? result.broken : result.part) = std::move(line.parts.front());
            return result;
        }
        // The first token behind the part has been read, and there can be something suspicious in it.
        auto const isInPart = [&](Diagnostic const& diagnostic) {
            return diagnostic.severity != Severity::Error && startOf(diagnostic.range) < startOf(next->place);
        };
        result.diagnostics =
            diagnostics.all() | std::views::filter(isInPart) | std::ranges::to<std::vector>();
        // From the text of this part, in which the texts of the here-documents in front are empty already.
        result.next = NextPart { .text = syntax::sourceFrom(from.text, next->place, line.hereLines),
                                 .joiner = next->joiner,
                                 .place = next->place,
                                 .freeLine = freeLineBehind(line.hereLines, next->place, from.freeLine) };
        result.part = std::move(line.parts.front());
        return result;
    }

    /// @param interface What a part would define.
    /// @param brought What it would import and open.
    /// @return All names that are missing if the part does not run.
    [[nodiscard]] ModuleInterface missingOf(ModuleInterface interface, BroughtNames const& brought)
    {
        interface.lostNames.append_range(brought.names());
        return interface;
    }

    /// Where a line finds what it imports.
    struct ImportPlace
    {
        SessionModules& modules;             ///< The modules of the session.
        std::filesystem::path const& folder; ///< The working directory.
    };

    /// What each check of a part needs.
    struct Checking
    {
        Catalogue const& catalogue; ///< The built-in functions and types.
        EffectChecks effects {};    ///< Whether effects and endings are checked.
    };

    /// A part of a line that was checked, with the modules that it imports.
    struct PartWithModules
    {
        CheckedPart checked;           ///< The part. It has no tree if a module has an error.
        SessionModules::Loaded loaded; ///< The modules.
    };

    /// Loads what a part imports, and checks it.
    /// @param part The part. Its file is moved out of it.
    /// @param source The whole line.
    /// @param session The name of its tree.
    /// @param scope The names in scope.
    /// @param checking What checks need.
    /// @param imports Where to look; nothing if it does not matter what the modules are.
    [[nodiscard]] PartWithModules checkWithModules(syntax::LinePart& part,
                                                   std::string_view source,
                                                   std::string session,
                                                   PromptScope const& scope,
                                                   Checking const& checking,
                                                   std::optional<ImportPlace> const& imports)
    {
        auto const about = SessionPart { .session = std::move(session),
                                         .role = part.role,
                                         .deciding = part.deciding,
                                         .nameChange = part.nameChange };
        auto loaded = imports ? imports->modules.load(part.file, imports->folder, ImportOrigin::Typed)
                              : SessionModules::Loaded {};
        auto checked = checkPart(std::move(part.file),
                                 source,
                                 about,
                                 scope,
                                 checking.catalogue,
                                 loaded.imported,
                                 checking.effects,
                                 imports && !hasErrors(loaded.diagnostics) ? ImportedModules::Right
                                                                           : ImportedModules::Faulty);
        checked.brought.nameChangers = loaded.nameChangers;
        if (hasErrors(loaded.diagnostics))
            checked.tree.reset();
        checked.diagnostics.insert(
            checked.diagnostics.begin(), loaded.diagnostics.begin(), loaded.diagnostics.end());
        return { .checked = std::move(checked), .loaded = std::move(loaded) };
    }

    /// A part that was read and, without an error in its syntax, checked.
    struct ReadAndChecked
    {
        ReadPart read;                          ///< The part; its file is in `checked`.
        std::optional<PartWithModules> checked; ///< Its modules are not given out yet.
    };

    /// Reads one part and checks it. Whether `f () && println "a"` is one value or two parts depends on the
    /// type of `f ()`, so such a part is read twice.
    /// @param from Where to read.
    /// @param session The name of the tree.
    /// @param scope The names in scope.
    /// @param checking What checks need.
    /// @param imports See checkWithModules().
    [[nodiscard]] ReadAndChecked readAndCheck(std::string_view source,
                                              NextPart const& from,
                                              std::string const& session,
                                              PromptScope const& scope,
                                              Checking const& checking,
                                              std::optional<ImportPlace> const& imports)
    {
        auto read = readPart(from, scope);
        if (!read.part)
            return { .read = std::move(read), .checked = std::nullopt };
        auto whole = checkWithModules(*read.part, source, session, scope, checking, imports);
        if (whole.checked.divided == DividedByType::Yes && from.joiner == syntax::Joiner::Always)
        {
            // Behind another part, every `&&` divides.
            auto behind = from;
            behind.joiner = syntax::Joiner::IfSucceeded;
            if (auto again = readPart(behind, scope); again.part)
            {
                read = std::move(again);
                // Each notice about a module comes only once, so those of the first time are kept.
                auto notices = std::move(whole.loaded.notices);
                whole = checkWithModules(*read.part, source, session, scope, checking, imports);
                whole.loaded.notices.insert_range(whole.loaded.notices.begin(), std::move(notices));
            }
        }
        return { .read = std::move(read), .checked = std::move(whole) };
    }

    /// @param checked A part that has a tree.
    /// @return Whether the names in scope can be others when it has run. The definition of a function that
    ///         changes them does not do that itself.
    [[nodiscard]] bool canChangeNames(CheckedPart const& checked)
    {
        return checked.uses.nameChange == syntax::NameChange::Possible
               && !checked.tree->main().statements.empty();
    }

    /// What the syntax of a line says about its end.
    enum class LineEnd : uint8_t
    {
        Complete,   ///< It is complete, and no further line can belong to it.
        Open,       ///< It is complete, but further lines can belong to it.
        Incomplete, ///< More text is needed.
        Broken,     ///< Behind an error, nothing is known.
    };

    /// What is known about a line before it runs.
    struct ReadLine
    {
        InputStatus status {};               ///< What can be done with it; never Open.
        std::vector<Diagnostic> diagnostics; ///< What is wrong or suspicious, up to the first error.
        LineEnd end {};                      ///< What the syntax says about its end.
        SourceRange lastPart;                ///< Where the last part that could be read stands.
        /// What each part defines. If the line is faulty, the first of these has the mistake.
        std::vector<std::vector<std::string>> definitions;
    };

    /// How much of a text is checked while it is typed, or where completion looks for a part. Each part needs
    /// a check of its own, and a longer text is pasted. Behind that, only the syntax counts.
    constexpr auto MostCheckedParts = uint32_t { 64 };
    constexpr auto MostCheckedBytes = std::size_t { 8192 };

    /// Reads the rest of a text at once, as if no part defines a name. So an error can be none, and only that
    /// the text ends too early is said. The others show when it runs.
    /// @param source The whole text.
    /// @param from Where to read.
    /// @param scope The names in scope.
    /// @param highlighter Gets the tokens.
    /// @param result Receives what can be done with the text.
    void readRest(std::string_view source,
                  NextPart const& from,
                  PromptScope const& scope,
                  PromptHighlighter& highlighter,
                  ReadLine& result)
    {
        auto diagnostics = Diagnostics { "" };
        auto const line = syntax::parseLine(from.text, scope, diagnostics, from.joiner);
        highlighter.addPart(line.tokens, nullptr);
        // With a `<<` in it, a mistake is not left for later: what stands below can be text, and must not
        // run.
        if (diagnostics.hasErrors() && !line.isIncomplete && source.contains("<<"))
        {
            std::ranges::copy(diagnostics.all(), std::back_inserter(result.diagnostics));
            result.status = InputStatus::Faulty;
        }
        if (line.isIncomplete)
            result.end = LineEnd::Incomplete;
        else if (diagnostics.hasErrors() || line.parts.empty())
            result.end = LineEnd::Broken;
        else
            result.end = syntax::canGoOn(source, line.parts.back()) ? LineEnd::Open : LineEnd::Complete;
        if (result.status != InputStatus::Faulty)
            result.status = line.isIncomplete ? InputStatus::Incomplete : InputStatus::Ready;
    }

    /// Whether the first mistake of a line is in a part.
    enum class IsMistake : uint8_t
    {
        No,
        Yes,
    };

    /// Adds what parts define. That of the part with the mistake comes first.
    void addDefinitions(std::vector<std::vector<std::string>>& definitions,
                        std::vector<std::vector<std::string>> added,
                        IsMistake isMistake)
    {
        if (isMistake == IsMistake::Yes)
            std::swap(definitions, added);
        std::ranges::move(added, std::back_inserter(definitions));
    }

    /// @param source A line, maybe an incomplete one.
    /// @return Whether the user has ended it with an empty line.
    [[nodiscard]] bool isEnded(std::string_view source)
    {
        auto const last = source.rfind('\n');
        return last != std::string_view::npos && syntax::withoutBlanks(source.substr(last + 1)).empty();
    }

    /// @return Whether a part is a `let rec`, below which an `and` can follow.
    [[nodiscard]] bool isRecursive(syntax::File const& part)
    {
        auto const* const let = std::get_if<syntax::Let>(&part.statements.front()->node);
        return let != nullptr && let->recursion == syntax::Recursion::Recursive;
    }

    /// @return Whether nothing but unknown names is wrong. One with an argument looks like a command.
    [[nodiscard]] bool lacksOnlyNames(std::span<Diagnostic const> diagnostics)
    {
        constexpr auto Starts =
            std::to_array<std::string_view>({ "unknown name '", "here, commands start with '&'" });
        return std::ranges::all_of(diagnostics, [&](Diagnostic const& diagnostic) {
            return diagnostic.severity != Severity::Error
                   || std::ranges::any_of(
                       Starts, [&](auto const start) { return diagnostic.message.starts_with(start); });
        });
    }

    /// Checks a whole line, as if each of its parts runs and succeeds. Only the first error counts.
    ///
    /// Behind a part that can change the names in scope, only the syntax counts.
    /// @param source The line.
    /// @param scope The names in scope; a copy, which gets those of the line.
    /// @param checking What checks need.
    /// @param imports Where to look for modules; gets those of the line. Without it, only the syntax counts
    ///                behind an `import`.
    /// @param highlighter Gets all parts, also those behind an error; null if nobody wants to see the line.
    ///                    If somebody does, not more than MostCheckedParts and MostCheckedBytes are checked.
    [[nodiscard]] ReadLine readThrough(std::string const& source,
                                       PromptScope scope,
                                       Checking const& checking,
                                       std::optional<ImportPlace> const& imports,
                                       PromptHighlighter* highlighter = nullptr)
    {
        auto result = ReadLine {};
        if (isEmptyInput(source))
            return result;
        auto next = std::optional { NextPart { .text = source } };
        auto isSyntaxOnly = false;
        auto count = uint32_t { 0 };
        while (next)
        {
            if (highlighter != nullptr && (count == MostCheckedParts || source.size() > MostCheckedBytes))
            {
                readRest(source, *next, scope, *highlighter, result);
                return result;
            }
            // No tree that runs has such a name.
            auto [read, whole] = readAndCheck(source,
                                              *next,
                                              std::format("session:check-{}", ++count),
                                              scope,
                                              checking,
                                              isSyntaxOnly ? std::nullopt : imports);
            next = std::move(read.next);
            auto const isBroken = hasErrors(read.diagnostics);
            auto const wasFaulty = result.status == InputStatus::Faulty;
            if (read.part || isBroken)
                result.lastPart = read.place;
            if (isBroken)
                result.end = read.isIncomplete ? LineEnd::Incomplete : LineEnd::Broken;
            if (result.status != InputStatus::Faulty)
            {
                std::ranges::move(read.diagnostics, std::back_inserter(result.diagnostics));
                if (isBroken)
                    result.status = read.isIncomplete ? InputStatus::Incomplete : InputStatus::Faulty;
            }
            if (!read.part)
            {
                if (highlighter != nullptr)
                    highlighter->addPart(read.tokens, nullptr);
                // Of the rest, there is only the text.
                auto rest = isBroken ? syntax::definitionsIn(syntax::textFrom(source, read.place))
                                     : std::vector<std::vector<std::string>> {};
                addDefinitions(
                    result.definitions, std::move(rest), wasFaulty ? IsMistake::No : IsMistake::Yes);
                return result;
            }
            if (!next)
                result.end = syntax::canGoOn(source, *read.part) ? LineEnd::Open : LineEnd::Complete;
            // What defines nothing says nothing any more. An `import` or `open` is a statement.
            if (isSyntaxOnly && highlighter == nullptr && read.part->role != syntax::PartRole::Statement)
                continue;

            auto& [checked, loaded] = *whole;
            auto const canDefineMore =
                !next && !isEnded(source) && checked.typed && isRecursive(checked.typed->resolved.file);
            if (highlighter != nullptr)
                highlighter->addPart(read.tokens, checked.typed ? &*checked.typed : nullptr);
            if (result.status == InputStatus::Empty)
                result.status = InputStatus::Ready;
            // The name can be that of a function in the next line.
            if (canDefineMore && !checked.tree && lacksOnlyNames(checked.diagnostics)
                && result.status != InputStatus::Faulty)
                result.end = LineEnd::Open;
            if (!isSyntaxOnly)
            {
                std::ranges::move(loaded.notices, std::back_inserter(result.diagnostics));
                std::ranges::move(checked.diagnostics, std::back_inserter(result.diagnostics));
                if (checked.tree && imports)
                    std::ignore = imports->modules.giveOut(std::move(loaded));
                if (!checked.tree)
                    result.status = InputStatus::Faulty;
            }
            addDefinitions(result.definitions,
                           { definedNamesOf(missingOf(*checked.interface, checked.brought)) },
                           !wasFaulty && result.status == InputStatus::Faulty ? IsMistake::Yes
                                                                              : IsMistake::No);
            isSyntaxOnly = isSyntaxOnly || !checked.tree || canChangeNames(checked)
                           || !checked.brought.failedImports.empty();
            std::ignore = scope.define(checked.interface,
                                       namesOfValues(*checked.interface),
                                       std::move(checked.uses),
                                       Layer::Prompt,
                                       checked.brought);
        }
        return result;
    }

    /// Notes what a line would have defined that does not run.
    /// @param scope The names in scope.
    /// @param definitions The names that each part defines; the first of these has the mistake.
    void noteRefused(PromptScope& scope, std::vector<std::vector<std::string>> const& definitions)
    {
        auto reason = UndefinedReason::Mistake;
        for (auto const& names: definitions)
            scope.noteUndefined(names, std::exchange(reason, UndefinedReason::LineMistake), Layer::Prompt);
    }

    // }}}
    // {{{ Looking at a line

    /// @param lines A line.
    /// @param tokens The tokens of a part and of those in front of it.
    /// @return Whether a place is in a comment. The end of one like `# text` still is.
    [[nodiscard]] bool isInComment(PlaceTable const& lines,
                                   std::span<syntax::LineToken const> tokens,
                                   SourcePosition position)
    {
        return std::ranges::any_of(commentsIn(lines, tokens), [&](SourceRange const& comment) {
            auto const text = std::string_view { lines.source() }.substr(0, lines.offsetOf(endOf(comment)));
            auto const isClosed = text.ends_with("*)");
            return startOf(comment) < position
                   && (isClosed ? position < endOf(comment) : position <= endOf(comment));
        });
    }

    /// The part of a line around a place.
    struct FoundPart
    {
        CheckedPart checked;                 ///< The part.
        SessionModules modules;              ///< The modules, with those of the line.
        std::vector<Diagnostic> diagnostics; ///< What was found when it was read.
    };

    /// @return Where to start to look for the part around a place in a text that is too long to check all in
    /// front
    ///         of it: at that part. The names that the text itself defines are not known then.
    [[nodiscard]] NextPart startNear(std::string const& source,
                                     SourcePosition position,
                                     PromptScope const& scope)
    {
        auto diagnostics = Diagnostics { "" };
        auto const line = syntax::parseLine(source, scope, diagnostics);
        auto const behind = std::ranges::upper_bound(
            line.parts, position, {}, [](syntax::LinePart const& part) { return startOf(part.range); });
        if (behind == line.parts.begin())
            return { .text = source };
        auto const& part = *std::prev(behind);
        return { .text = syntax::sourceFrom(source, part.range, line.hereLines),
                 .joiner = part.joiner,
                 .place = part.range,
                 .freeLine = freeLineBehind(line.hereLines, part.range, 0) };
    }

    /// Reads a line up to the part around a place. Errors in the parts in front of it do not matter.
    /// @param source The line.
    /// @param position The place.
    /// @param scope The names in scope; a copy, which gets those of the line.
    /// @param checking What checks need.
    /// @param modules The modules of the session; a copy, which gets those of the line.
    /// @param folder The working directory.
    /// @return The part; nothing if there is none.
    [[nodiscard]] std::optional<FoundPart> partAt(std::string const& source,
                                                  SourcePosition position,
                                                  PromptScope scope,
                                                  Checking const& checking,
                                                  SessionModules modules,
                                                  std::filesystem::path const& folder)
    {
        auto const lines = PlaceTable { source };
        auto const imports = std::optional { ImportPlace { .modules = modules, .folder = folder } };
        auto next = std::optional { source.size() > MostCheckedBytes ? startNear(source, position, scope)
                                                                     : NextPart { .text = source } };
        auto tokens = std::vector<syntax::LineToken> {};
        auto count = uint32_t { 0 };
        while (next)
        {
            // No tree that runs has such a name.
            auto const session = std::format("session:check-{}", ++count);
            auto [read, whole] = readAndCheck(source, *next, session, scope, checking, imports);
            next = std::move(read.next);
            tokens.append_range(read.tokens);
            // Behind an error in the syntax nothing is read, so the part with it is the last one.
            auto const isBroken = !read.part;
            auto& part = isBroken ? read.broken : read.part;
            if (!part || position < startOf(part->range))
                return std::nullopt;
            auto const range = part->range;
            auto const isLast = !next || position < startOf(next->place);
            // Only statements define names. An `import` or `open` is one, too.
            if (!isLast && part->role != syntax::PartRole::Statement)
                continue;
            auto [checked, loaded] = whole
                                         ? *std::move(whole)
                                         : checkWithModules(*part, source, session, scope, checking, imports);
            if (checked.tree)
                std::ignore = modules.giveOut(std::move(loaded));
            if (!isLast)
            {
                std::ignore = scope.define(
                    checked.interface, namesOfValues(*checked.interface), {}, Layer::Prompt, checked.brought);
                continue;
            }
            // Behind `;` and the like, there is no part yet.
            auto const isBehind = !isBroken && std::ranges::any_of(read.tokens, [&](auto const& token) {
                return startOf(token.range) >= endOf(range) && startOf(token.range) < position;
            });
            if (isBehind || isInComment(lines, tokens, position))
                return std::nullopt;
            return FoundPart { .checked = std::move(checked),
                               .modules = std::move(modules),
                               .diagnostics = std::move(read.diagnostics) };
        }
        return std::nullopt;
    }

    // }}}
    // {{{ What outlives a line

    /// What the parts of one session file see of each other, and of the files that they run.
    struct FileNames
    {
        PromptScope scope;                            ///< The names.
        std::set<std::string, std::less<>> fromFiles; ///< Those that other files have defined, up to now.

        /// A file that did not run to its end, since it or one that it runs has a mistake.
        struct FaultyFile
        {
            std::string name;               ///< The one with the mistake.
            std::vector<std::string> names; ///< What should have been defined, but was not.
        };

        std::vector<FaultyFile> faulty; ///< Those that the last part has asked for.
        bool hasFailed = false;         ///< Whether something of these files failed while it ran.
    };

    /// A part that next() gave out.
    struct GivenPart
    {
        std::string session;                              ///< The name of its tree.
        std::shared_ptr<ModuleInterface const> interface; ///< What it defines if all of it counts.
        BroughtNames brought;                             ///< What it imports and opens.
        std::vector<std::string> modules;                 ///< The names of the modules that came with it.
        SessionUses uses;                                 ///< What its tree holds on to.
        std::vector<std::optional<std::string>> exportedNames; ///< See typedtree::exportNamesOf().
        Layer layer {};                                        ///< Where its names belong.
        std::optional<SessionFile> file = std::nullopt; ///< What file it is; nothing for a part of a line.
        FileNames const* fileNames = nullptr; ///< Of a file with several parts what these see; else null.
        /// What only the parts of that file see, by the names in the interface.
        std::vector<std::string> privateNames;
        ModuleInterface missing; ///< What it should have defined but did not, once it is finished.
    };

    /// @param exported The name of a binding, as typedtree::exportNamesOf() has it.
    /// @param interface The interface of its tree.
    /// @return Its name there. The half of a property that sets it has the name of the property.
    [[nodiscard]] std::string nameInInterface(std::string const& exported, ModuleInterface const& interface)
    {
        constexpr auto Setter = std::string_view { ".set" };
        auto const mark = std::min(exported.find(SessionMark), exported.size());
        auto const written = std::string_view { exported }.substr(0, mark);
        if (interface.values.contains(exported) || !written.ends_with(Setter))
            return exported;
        return std::string { written.substr(0, written.size() - Setter.size()) } + exported.substr(mark);
    }

    /// @param file The file that did not run to its end; nothing for a part of a line.
    [[nodiscard]] UndefinedReason reasonOfFailure(std::optional<SessionFile> file) noexcept
    {
        if (!file)
            return UndefinedReason::Failure;
        return file == SessionFile::Init ? UndefinedReason::InitStopped : UndefinedReason::FileStopped;
    }

    /// What the front end remembers from one input to the next. Its inputs share it.
    class PromptMemory
    {
      public:
        /// See the constructor of PromptFrontEnd.
        PromptMemory(Catalogue const& builtIn,
                     core::platform::FileSystem const& files,
                     std::vector<std::filesystem::path> moduleFolders,
                     EffectChecks effects):
            catalogue { builtIn },
            checking { .catalogue = builtIn, .effects = effects },
            scope { builtIn },
            modules { builtIn, files, std::move(moduleFolders), effects }
        {
        }

        [[nodiscard]] std::string newSession() { return std::format("session:{}", ++_lastSession); }

        [[nodiscard]] Layer newLayer() { return Layer { ++_lastLayer }; }

        /// Notes that a part is about to run.
        /// @param part The part.
        /// @param source The text of its input.
        void give(std::shared_ptr<GivenPart> part, std::shared_ptr<PromptSource const> source)
        {
            _sources.insert_or_assign(part->session, std::move(source));
            _running = std::move(part);
        }

        [[nodiscard]] bool isRunning(GivenPart const& part) const noexcept { return _running.get() == &part; }

        /// See PromptFrontEnd::finished().
        std::vector<ReleasedDefinition> finish(
            std::string_view session,
            std::optional<std::vector<typedtree::BindingId>> const& counted,
            PartEnd end)
        {
            if (!_running || _running->session != session)
                return {};
            auto const part = std::exchange(_running, nullptr);
            auto const& interface = *part->interface;
            auto names = std::vector<std::string> {};
            for (auto const binding: counted.value_or(std::vector<typedtree::BindingId> {}))
                if (auto const& name = part->exportedNames.at(std::to_underlying(binding)))
                    if (auto inside = nameInInterface(*name, interface);
                        !std::ranges::contains(names, inside))
                        names.push_back(std::move(inside));

            // What a completer defines never reaches the prompt, and a config counts as a whole or not at
            // all.
            auto const isKeptOut =
                part->file == SessionFile::Completer
                || (part->file == SessionFile::DirectoryConfig && end != PartEnd::Succeeded);
            if (counted && isKeptOut)
            {
                auto const nothing =
                    std::make_shared<ModuleInterface const>(ModuleInterface { .name = interface.name });
                return scope.define(nothing, {}, std::move(part->uses), part->layer);
            }

            if (part->file == SessionFile::Sourced && end != PartEnd::Succeeded)
                for (auto* const file: _openFiles)
                    file->hasFailed = file->hasFailed || file != part->fileNames;

            part->missing = interface;
            for (auto const& name: names)
                part->missing.values.erase(name);
            // The types of a tree that ran count, whatever else does.
            auto defined = part->interface;
            if (counted)
            {
                part->missing.types.clear();
            }
            else
            {
                defined = std::make_shared<ModuleInterface const>(ModuleInterface { .name = interface.name });
                part->missing = missingOf(std::move(part->missing), part->brought);
                part->brought = {};
                modules.forget(part->modules);
            }
            if (names.empty())
                _sources.erase(part->session);
            // The files that have run this one see what it defines, but not its private names.
            auto publicNames = names;
            std::erase_if(publicNames, [&](std::string const& name) {
                return std::ranges::contains(part->privateNames, name);
            });
            // A directory config can come in between, but it is none of these.
            auto const isOfFiles = part->file != SessionFile::DirectoryConfig;
            for (auto* const file: isOfFiles ? _openFiles : std::vector<FileNames*> {})
            {
                auto const isOwn = file == part->fileNames;
                std::ignore = file->scope.define(
                    defined, isOwn ? names : publicNames, part->uses, part->layer, part->brought);
                if (!isOwn)
                    addNames(*defined, publicNames, part->brought, file->fromFiles);
            }
            // Also if nothing counts: it can hold on to what others define.
            auto released =
                scope.define(defined, publicNames, std::move(part->uses), part->layer, part->brought);
            if (end != PartEnd::Succeeded && !isKeptOut)
                scope.noteUndefined(definedNamesOf(part->missing), reasonOfFailure(part->file), part->layer);
            return released;
        }

        /// Tells the file that has asked for another one that this has a mistake.
        void noteFaulty(FileNames::FaultyFile file)
        {
            if (!_openFiles.empty())
                _openFiles.back()->faulty.push_back(std::move(file));
        }

        /// From now on, a session file sees what parts define: its own, and those of files that it runs.
        void openFile(FileNames& names) { _openFiles.push_back(&names); }

        /// The opposite, once the file has ended.
        void closeFile(FileNames const& names) { std::erase(_openFiles, &names); }

        [[nodiscard]] std::optional<PromptSource> sourceOf(std::string_view session) const
        {
            if (auto const found = _sources.find(session); found != _sources.end())
                return *found->second;
            auto const* const module = modules.find(session);
            return module == nullptr ? std::nullopt
                                     : std::optional { PromptSource { .file = pathForMessage(module->path),
                                                                      .text = module->source } };
        }

        Catalogue const& catalogue; ///< The built-in functions and types.
        Checking checking;          ///< How parts of lines are checked.
        PromptScope scope;          ///< The names in scope.
        SessionModules modules;     ///< The modules that parts have imported.

      private:
        /// Adds the names that a part defines, as they are written.
        /// @param counted Those of its values that count.
        static void addNames(ModuleInterface const& interface,
                             std::span<std::string const> counted,
                             BroughtNames const& brought,
                             std::set<std::string, std::less<>>& names)
        {
            auto visible = interface;
            std::erase_if(visible.values,
                          [&](auto const& value) { return !std::ranges::contains(counted, value.first); });
            names.insert_range(definedNamesOf(visible));
            names.insert_range(brought.names());
        }

        std::vector<FileNames*> _openFiles;  ///< The files with several parts that run, the outermost first.
        uint32_t _lastSession = 0;           ///< The number of the newest session. None is used twice.
        uint32_t _lastLayer = 0;             ///< The number of the newest layer.
        std::shared_ptr<GivenPart> _running; ///< The part that is not finished; null if there is none.
        /// The texts of the sessions that defined something, and of the one that runs.
        std::map<std::string, std::shared_ptr<PromptSource const>, std::less<>> _sources;
    };

    /// The names that parts of a line should have defined, but did not. They hide older ones as long as the
    /// line runs, so that a later part does not silently use an older value. They are in a layer of their
    /// own.
    class MissingNames
    {
      public:
        explicit MissingNames(PromptMemory& memory) noexcept: _memory { &memory } {}

        MissingNames(MissingNames const&) = delete;
        MissingNames& operator=(MissingNames const&) = delete;
        MissingNames(MissingNames&&) = delete;
        MissingNames& operator=(MissingNames&&) = delete;

        ~MissingNames() { clear(); }

        /// @param interface What did not run.
        void add(ModuleInterface interface)
        {
            if (interface.values.empty() && interface.types.empty() && interface.lostNames.empty())
                return;
            if (!_layer)
                _layer = _memory->newLayer();
            interface.name = std::format("{}{}", NotRunPrefix, ++_count);
            auto const names = namesOfValues(interface);
            std::ignore = _memory->scope.define(
                std::make_shared<ModuleInterface const>(std::move(interface)), names, {}, *_layer);
        }

        /// Makes the older meanings visible again.
        void clear()
        {
            if (_layer)
                std::ignore = _memory->scope.close(*_layer);
            _layer.reset();
        }

      private:
        PromptMemory* _memory;
        std::optional<Layer> _layer; ///< Nothing as long as no name is missing.
        uint32_t _count = 0;         ///< How many interfaces there were.
    };

    // }}}
} // namespace

// {{{ PromptInput

namespace
{
    /// The run of a typed line.
    class LineRun
    {
      public:
        /// @param memory What the front end remembers; must outlive this object.
        /// @param source The line.
        /// @param shown What was said about the line before it runs.
        LineRun(PromptMemory& memory, std::string source, std::vector<Diagnostic> shown):
            _memory { &memory },
            _source { std::make_shared<PromptSource const>(
                PromptSource { .file = {}, .text = std::move(source) }) },
            _shown { std::move(shown) },
            _next { NextPart { .text = _source->text } },
            _missing { memory }
        {
        }

        /// See PromptInput::next().
        [[nodiscard]] std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> next(
            PartEnd previous, std::filesystem::path const& folder)
        {
            noteLast();
            if (previous == PartEnd::Stopped)
                _next.reset();
            while (_next)
            {
                // The names can be others than when the line was read. A mistake that appears now ends the
                // line: what follows was not meant for it, also not behind `||`.
                auto const joiner = _next->joiner;
                auto const isLeftOut = isSkipped(joiner, previous);
                auto const session = _memory->newSession();
                // What a part that is left out would import is not known: the part in front of it can be a
                // `cd` that failed. Behind an `open` that is not known, nothing runs any more.
                auto const imports =
                    isLeftOut || _unknownOpen
                        ? std::nullopt
                        : std::optional { ImportPlace { .modules = _memory->modules, .folder = folder } };
                auto [read, result] =
                    readAndCheck(_source->text, *_next, session, _memory->scope, _memory->checking, imports);
                _next = std::move(read.next);
                if (!read.part && !hasErrors(read.diagnostics))
                    break;
                if (!read.part)
                {
                    noteRefused(_memory->scope,
                                syntax::definitionsIn(syntax::textFrom(_source->text, read.place)));
                    return std::unexpected { std::move(read.diagnostics) };
                }
                if (_unknownOpen && !isLeftOut)
                {
                    noteRefused(_memory->scope,
                                syntax::definitionsIn(syntax::textFrom(_source->text, read.place)));
                    _next.reset();
                    return std::unexpected { std::vector { restIsUnknown(read.part->range) } };
                }

                auto& [checked, loaded] = *result;
                if (isLeftOut)
                {
                    _unknownOpen = _unknownOpen || checked.brought.opensUnknown();
                    _missing.add(missingOf(*checked.interface, checked.brought));
                    continue;
                }
                if (!checked.tree)
                {
                    refuse(missingOf(*checked.interface, checked.brought));
                    checked.diagnostics.insert(
                        checked.diagnostics.begin(), loaded.notices.begin(), loaded.notices.end());
                    return std::unexpected { std::move(checked.diagnostics) };
                }
                std::ranges::move(loaded.notices, std::back_inserter(read.diagnostics));
                std::ranges::move(checked.diagnostics, std::back_inserter(read.diagnostics));
                std::erase_if(read.diagnostics, [&](Diagnostic const& notice) { return wasShown(notice); });
                return give(std::move(checked),
                            _memory->modules.giveOut(std::move(loaded)),
                            session,
                            read.part->range,
                            std::move(read.diagnostics));
            }
            _missing.clear();
            return std::nullopt;
        }

      private:
        [[nodiscard]] static bool isSkipped(syntax::Joiner joiner, PartEnd previous) noexcept
        {
            return (joiner == syntax::Joiner::IfSucceeded && previous != PartEnd::Succeeded)
                   || (joiner == syntax::Joiner::IfFailed && previous == PartEnd::Succeeded);
        }

        /// @return The error for what stands behind an `open` that did not run and whose names are not known:
        ///         each word can be one of them, so an older meaning or a program would be a guess.
        [[nodiscard]] static Diagnostic restIsUnknown(SourceRange const& place)
        {
            return { .severity = Severity::Error,
                     .message = "the rest of the line does not run, since the 'open' in front of it did not "
                                "run, and its names are not known",
                     .file = {},
                     .range = place,
                     .hint = "write it as a line of its own" };
        }

        /// Ends the line at a part with a mistake.
        /// @param interface What the part would have defined.
        void refuse(ModuleInterface const& interface)
        {
            auto definitions = std::vector<std::vector<std::string>> { definedNamesOf(interface) };
            if (auto const next = std::exchange(_next, std::nullopt))
                std::ranges::move(syntax::definitionsIn(syntax::textFrom(_source->text, next->place)),
                                  std::back_inserter(definitions));
            noteRefused(_memory->scope, definitions);
        }

        /// Notes which names the last part did not define.
        void noteLast()
        {
            if (!_last)
                return;
            // Whoever does not say how it ended gets none of its names.
            if (_memory->isRunning(*_last))
                std::ignore = _memory->finish(_last->session, std::nullopt, PartEnd::Failed);
            _missing.add(std::move(_last->missing));
            _last.reset();
        }

        [[nodiscard]] bool wasShown(Diagnostic const& notice) const
        {
            return std::ranges::any_of(_shown, [&](Diagnostic const& shown) {
                return shown.range == notice.range && shown.message == notice.message;
            });
        }

        [[nodiscard]] PromptPart give(CheckedPart checked,
                                      std::vector<typedtree::Tree> modules,
                                      std::string session,
                                      SourceRange range,
                                      std::vector<Diagnostic> notices)
        {
            _last = std::make_shared<GivenPart>(
                GivenPart { .session = session,
                            .interface = std::move(checked.interface),
                            .brought = std::move(checked.brought),
                            .modules = modules | std::views::transform(&typedtree::Tree::moduleName)
                                       | std::ranges::to<std::vector<std::string>>(),
                            .uses = std::move(checked.uses),
                            .exportedNames = typedtree::exportNamesOf(*checked.tree),
                            .layer = Layer::Prompt,
                            .missing = {} });
            _memory->give(_last, _source);
            auto const effects = checked.typed ? topLevelEffectsOf(*checked.typed) : std::nullopt;
            return { .session = std::move(session),
                     .layer = Layer::Prompt,
                     .range = range,
                     .tree = *std::move(checked.tree),
                     .modules = std::move(modules),
                     .notices = std::move(notices),
                     .effects = effects };
        }

        PromptMemory* _memory;
        std::shared_ptr<PromptSource const> _source; ///< The whole line.
        std::vector<Diagnostic> _shown;              ///< What was said before the line runs.
        std::optional<NextPart> _next;               ///< What has not run yet; nothing at the end.
        std::shared_ptr<GivenPart> _last;            ///< The part that was given out last.
        MissingNames _missing;                       ///< What did not run.
        bool _unknownOpen = false; ///< Whether there was an `open` among it whose names are not known.
    };

    /// How a session file is to run.
    struct FileUse
    {
        SessionFile kind {};
        Layer layer {}; ///< Where its names belong.
        std::filesystem::path path;
    };

    /// Notes what a session file leaves without a definition. A name of the user that is missing must not
    /// become a program. A config has no such say.
    void noteUndefinedIn(PromptMemory& memory,
                         FileUse const& use,
                         std::span<std::string const> names,
                         UndefinedReason reason)
    {
        if (use.kind == SessionFile::Init || use.kind == SessionFile::Sourced)
        {
            auto const isMistake =
                reason == UndefinedReason::Mistake || reason == UndefinedReason::FileMistake;
            memory.scope.noteUndefined(
                names, reason, use.layer, isMistake ? pathForMessage(use.path.filename()) : std::string {});
        }
    }

    /// Does this for a mistake. Only init.endo runs in part; another file has the mistake as a whole, and
    /// whoever runs it has to know.
    void noteMistakeIn(PromptMemory& memory,
                       FileUse const& use,
                       std::vector<std::string> names,
                       bool isFaulty)
    {
        auto const isSourced = use.kind == SessionFile::Sourced;
        noteUndefinedIn(
            memory, use, names, isSourced ? UndefinedReason::FileMistake : UndefinedReason::Mistake);
        if (isSourced && isFaulty)
            memory.noteFaulty({ .name = pathForMessage(use.path.filename()), .names = std::move(names) });
    }

    /// The run of a session file. It is one part, unless it runs others with `source`.
    class FileRun
    {
      public:
        /// @param memory What the front end remembers; must outlive this object.
        /// @param source The file.
        /// @param use How it is to run.
        /// @param first Its first part, with a tree.
        /// @param parts Gives the other ones; null if there are none.
        /// @param names What they see; null as well then.
        FileRun(PromptMemory& memory,
                PromptSource source,
                FileUse use,
                CheckedSessionFile first,
                std::unique_ptr<SessionFileParts> parts,
                std::unique_ptr<FileNames> names):
            _memory { &memory },
            _source { std::make_shared<PromptSource const>(std::move(source)) },
            _use { std::move(use) },
            _first { std::move(first) },
            _parts { std::move(parts) },
            _names { std::move(names) }
        {
        }

        FileRun(FileRun const&) = delete;
        FileRun(FileRun&&) = delete;
        FileRun& operator=(FileRun const&) = delete;
        FileRun& operator=(FileRun&&) = delete;

        ~FileRun()
        {
            if (_names)
                _memory->closeFile(*_names);
        }

        /// See PromptInput::next().
        [[nodiscard]] std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> next(PartEnd previous)
        {
            // Whoever does not say how it ended gets none of its names.
            if (_given && _memory->isRunning(*_given))
                std::ignore = _memory->finish(_given->session, std::nullopt, PartEnd::Failed);
            if (_first && previous != PartEnd::Stopped)
            {
                if (_names)
                    _memory->openFile(*_names);
                return give(*std::exchange(_first, std::nullopt), {});
            }
            _first.reset();
            if (!_parts)
                return std::nullopt;

            auto const faulty = std::exchange(_names->faulty, {});
            auto const hasFailed = std::exchange(_names->hasFailed, false);
            auto const isOnlyMistake = previous == PartEnd::Failed && !faulty.empty() && !hasFailed;
            if (previous != PartEnd::Succeeded && !isOnlyMistake)
            {
                noteUndefinedIn(*_memory, _use, _parts->restOfNames(), reasonOfFailure(_use.kind));
                _notRun = _parts->rest();
                end({});
                return std::nullopt;
            }
            if (!faulty.empty() && _use.kind != SessionFile::Init)
                return stopAt(faulty);

            _parts->noteDefined(std::exchange(_names->fromFiles, {}));
            for (auto const& file: faulty)
                _parts->noteFaultyFile(file.names);
            auto shown = std::vector<Diagnostic> {};
            while (!_parts->isAtEnd())
            {
                auto part = _parts->next(_memory->newSession(), &_names->scope);
                shown.append_range(part.loaded.notices);
                shown.append_range(part.checked.diagnostics);
                auto const isStopped = !part.checked.tree && _use.kind != SessionFile::Init;
                if (isStopped)
                    end({});
                noteMistakeIn(*_memory, _use, part.undefined, isStopped);
                if (isStopped)
                    return std::unexpected { std::move(shown) };
                if (part.checked.tree)
                    return give(std::move(part), std::move(shown));
            }
            _hasEndedWell = true;
            end(std::move(shown));
            return std::nullopt;
        }

        /// See PromptInput::notRun().
        [[nodiscard]] std::optional<SourceRange> const& notRun() const noexcept { return _notRun; }

        /// See PromptInput::hasEndedWell().
        [[nodiscard]] bool hasEndedWell() const noexcept { return _hasEndedWell; }

        /// See PromptInput::closing().
        [[nodiscard]] std::span<Diagnostic const> closing() const noexcept { return _closing; }

        /// @return What did not run, once the file has ended; nothing before, or if it was one part.
        [[nodiscard]] std::optional<std::vector<LeftOutStatement>> const& leftOut() const noexcept
        {
            return _leftOut;
        }

      private:
        /// Stops a sourced file, since one that it runs has a mistake: it only runs as a whole.
        [[nodiscard]] std::unexpected<std::vector<Diagnostic>> stopAt(
            std::span<FileNames::FaultyFile const> faulty)
        {
            auto rest = _parts->restOfNames();
            end({});
            auto const& name = faulty.front().name;
            _memory->scope.noteUndefined(rest, UndefinedReason::FileMistake, _use.layer, name);
            for (auto const& file: faulty)
                rest.append_range(file.names);
            _memory->noteFaulty({ .name = name, .names = std::move(rest) });
            // The mistakes have been shown.
            return std::unexpected { std::vector<Diagnostic> {} };
        }

        /// @param shown What was found in a part that does not run, and was not shown yet.
        void end(std::vector<Diagnostic> shown)
        {
            auto summary = _parts->end();
            _leftOut = std::move(summary.leftOut);
            _closing = std::move(shown);
            _closing.append_range(summary.diagnostics);
            _memory->closeFile(*_names);
            _parts.reset();
            _names.reset();
        }

        [[nodiscard]] PromptPart give(CheckedSessionFile file, std::vector<Diagnostic> notices)
        {
            auto& checked = file.checked;
            auto modules = _memory->modules.giveOut(std::move(file.loaded));
            auto session = std::string { checked.tree->sessionName() };
            _given = std::make_shared<GivenPart>(
                GivenPart { .session = session,
                            .interface = std::move(checked.interface),
                            .brought = std::move(checked.brought),
                            .modules = modules | std::views::transform(&typedtree::Tree::moduleName)
                                       | std::ranges::to<std::vector<std::string>>(),
                            .uses = std::move(checked.uses),
                            .exportedNames = typedtree::exportNamesOf(*checked.tree),
                            .layer = _use.layer,
                            .file = _use.kind,
                            .fileNames = _names.get(),
                            .privateNames = std::move(file.privateNames),
                            .missing = {} });
            _memory->give(_given, _source);
            auto const effects = checked.typed ? topLevelEffectsOf(*checked.typed) : std::nullopt;
            return PromptPart { .session = std::move(session),
                                .layer = _use.layer,
                                .range = file.range,
                                .tree = *std::move(checked.tree),
                                .modules = std::move(modules),
                                .notices = std::move(notices),
                                .effects = effects };
        }

        PromptMemory* _memory;
        std::shared_ptr<PromptSource const> _source; ///< The file and its text.
        FileUse _use;
        std::optional<CheckedSessionFile> _first; ///< Nothing once it was given out.
        std::unique_ptr<SessionFileParts> _parts; ///< Null if there is only one, and at the end.
        std::unique_ptr<FileNames> _names;        ///< The same.
        std::shared_ptr<GivenPart> _given;        ///< The part that was given out last.
        std::vector<Diagnostic> _closing;
        std::optional<SourceRange> _notRun;
        bool _hasEndedWell = false;
        std::optional<std::vector<LeftOutStatement>> _leftOut;
    };

    /// @return The text of a module that a line imports: that of the module that was kept, or else that of
    /// the
    ///         earlier line; empty if neither is there.
    [[nodiscard]] std::string sourceTextOf(SessionModules::Module const* module,
                                           std::optional<PromptSource> const& known)
    {
        if (module != nullptr)
            return module->source;
        return known ? known->text : std::string {};
    }
} // namespace

/// What was read, and how far it has run.
struct PromptInput::Contents
{
    InputStatus status {};                 ///< What can be done with it.
    std::vector<Diagnostic> diagnostics;   ///< What is wrong or suspicious.
    std::vector<LeftOutStatement> leftOut; ///< The statements that do not run.
    std::vector<NeededFile> neededFiles;   ///< What a session file runs.
    std::optional<LineRun> run;            ///< How far it has run; nothing if nothing of it runs.
    std::optional<FileRun> fileRun;        ///< The same for a session file.
};

PromptInput::PromptInput(std::unique_ptr<Contents> contents): _contents { std::move(contents) }
{
}

PromptInput::PromptInput(PromptInput&& other) noexcept = default;
PromptInput& PromptInput::operator=(PromptInput&& other) noexcept = default;
PromptInput::~PromptInput() = default;

InputStatus PromptInput::status() const noexcept
{
    return _contents->status;
}

std::span<Diagnostic const> PromptInput::diagnostics() const noexcept
{
    return _contents->diagnostics;
}

std::span<LeftOutStatement const> PromptInput::leftOut() const noexcept
{
    if (_contents->fileRun && _contents->fileRun->leftOut())
        return *_contents->fileRun->leftOut();
    return _contents->leftOut;
}

std::optional<SourceRange> PromptInput::notRun() const noexcept
{
    return _contents->fileRun ? _contents->fileRun->notRun() : std::nullopt;
}

bool PromptInput::hasEndedWell() const noexcept
{
    return _contents->fileRun && _contents->fileRun->hasEndedWell();
}

std::span<Diagnostic const> PromptInput::closing() const noexcept
{
    return _contents->fileRun ? _contents->fileRun->closing() : std::span<Diagnostic const> {};
}

std::span<NeededFile const> PromptInput::neededFiles() const noexcept
{
    return _contents->neededFiles;
}

std::expected<std::optional<PromptPart>, std::vector<Diagnostic>> PromptInput::next(
    PartEnd previous, std::filesystem::path const& folder)
{
    if (_contents->fileRun)
        return _contents->fileRun->next(previous);
    if (!_contents->run)
        return std::nullopt;
    return _contents->run->next(previous, folder);
}

// }}}
// {{{ PromptFrontEnd and PromptConfig

/// What the front end remembers from one input to the next.
struct PromptFrontEnd::Contents
{
    core::platform::FileSystem const& files; ///< Where configs are read from.
    PromptMemory memory;                     ///< The names in scope, the modules, and what has run.
};

PromptFrontEnd::PromptFrontEnd(Catalogue const& catalogue,
                               core::platform::FileSystem const& files,
                               std::vector<std::filesystem::path> moduleFolders,
                               EffectChecks effects):
    _contents { std::make_unique<Contents>(Contents {
        .files = files, .memory = PromptMemory { catalogue, files, std::move(moduleFolders), effects } }) }
{
}

PromptFrontEnd::~PromptFrontEnd() = default;

namespace
{
    /// @return How a session file is checked. A completer runs while a line is typed, so it must not change
    /// the
    ///         shell. What nobody has trusted yet, or runs unseen, has to say what it does; the user's own
    ///         files run in any case.
    [[nodiscard]] SessionFileRules rulesFor(SessionFile kind, EffectChecks effects) noexcept
    {
        auto const isOwn = kind == SessionFile::Init || kind == SessionFile::Sourced;
        return { .access = { .properties = kind == SessionFile::Completer ? PropertyAccess::ReadOnly
                                                                          : PropertyAccess::Full,
                             .sources = isOwn ? SourceAccess::Allowed : SourceAccess::Refused },
                 .onMistake = kind == SessionFile::Init ? OnMistake::LeaveOut : OnMistake::RunNothing,
                 .effects = effects,
                 .place = isOwn ? EffectPlace::LoadedSession : EffectPlace::File };
    }

    /// @param path The file as it was given.
    /// @param canonical Its canonical path.
    /// @param loaded Its modules.
    /// @return What the trust in a session file covers: itself, and its modules.
    [[nodiscard]] std::vector<NeededFile> filesOf(std::filesystem::path const& path,
                                                  std::filesystem::path canonical,
                                                  std::string source,
                                                  SessionModules::Loaded& loaded)
    {
        auto files = std::exchange(loaded.files, {});
        files.insert(files.begin(),
                     { .path = std::move(canonical),
                       .text = std::move(source),
                       .location = path,
                       .imports = std::exchange(loaded.imports, {}) });
        return files;
    }

    /// @return Why something else than the resolved config would run.
    [[nodiscard]] std::string notAsReadMessage(std::filesystem::path const& path)
    {
        return std::format("this shell has other versions of the modules of '{}' by now",
                           pathForMessage(path));
    }

    /// @return The errors, each on a line with its place, and behind each its hint on a line of its own.
    ///         Both can repeat code of a stranger, so nothing in them steers the terminal.
    /// @param file The file that they are about, for those without one.
    [[nodiscard]] std::string errorsIn(std::span<Diagnostic const> diagnostics,
                                       std::filesystem::path const& file)
    {
        auto text = std::string {};
        for (auto const& each: diagnostics)
            if (each.severity == Severity::Error)
                text += std::format("{}{}:{}:{}: {}{}{}",
                                    text.empty() ? "" : "\n",
                                    printable(each.file.empty() ? pathForMessage(file) : each.file),
                                    each.range.line,
                                    each.range.column,
                                    printable(each.message),
                                    each.hint.empty() ? "" : "\nfix: ",
                                    printable(each.hint));
        return text;
    }
} // namespace

/// See PromptConfig.
struct PromptConfig::Contents
{
    PromptFrontEnd* frontEnd;      ///< Never null.
    ReadImports read;              ///< What its imports have found.
    std::vector<NeededFile> files; ///< What a decision about it covers, itself first.
};

PromptInput PromptFrontEnd::readLine(std::string source, std::filesystem::path const& folder)
{
    auto& memory = _contents->memory;
    auto modules = memory.modules;
    auto read = readThrough(
        source, memory.scope, memory.checking, ImportPlace { .modules = modules, .folder = folder });
    // Whoever has to go on typing sees nothing yet.
    if (read.status != InputStatus::Incomplete)
        memory.modules.noteShown(modules);
    auto contents = std::make_unique<PromptInput::Contents>();
    contents->status = read.status;
    contents->diagnostics = std::move(read.diagnostics);
    if (read.status == InputStatus::Faulty || (read.status == InputStatus::Incomplete && isEnded(source)))
        noteRefused(memory.scope, read.definitions);
    if (contents->status == InputStatus::Ready)
    {
        contents->run.emplace(memory, std::move(source), contents->diagnostics);
        if (read.end == LineEnd::Open)
            contents->status = InputStatus::Open;
    }
    return PromptInput { std::move(contents) };
}

PromptInput PromptFrontEnd::readFile(std::string source,
                                     std::filesystem::path const& path,
                                     SessionFile kind,
                                     Layer layer)
{
    return readSessionFile(std::move(source), path, kind, layer, nullptr);
}

/// See readFile().
/// @param config If it is a config that was resolved, that one; else null.
PromptInput PromptFrontEnd::readSessionFile(std::string source,
                                            std::filesystem::path const& path,
                                            SessionFile kind,
                                            Layer layer,
                                            PromptConfig::Contents const* config)
{
    auto contents = std::make_unique<PromptInput::Contents>();
    if (isEmptyInput(source))
        return PromptInput { std::move(contents) };

    auto& memory = _contents->memory;
    auto parts = std::make_unique<SessionFileParts>(source,
                                                    path,
                                                    memory.catalogue,
                                                    memory.modules,
                                                    rulesFor(kind, memory.checking.effects),
                                                    config == nullptr ? nullptr : &config->read);
    auto names = parts->runsOthers()
                     ? std::make_unique<FileNames>(FileNames { .scope = PromptScope { memory.catalogue } })
                     : nullptr;
    auto file = parts->next(memory.newSession(), names ? &names->scope : nullptr);
    // The statement with the `source` can have turned out to be faulty.
    if (!file.checked.tree || !parts->runsOthers())
    {
        parts.reset();
        names.reset();
    }
    contents->diagnostics = std::move(file.checked.diagnostics);
    contents->diagnostics.append_range(file.loaded.notices);
    contents->leftOut = std::move(file.leftOut);
    contents->neededFiles =
        filesOf(path,
                config == nullptr ? memory.modules.canonical(path) : config->files.front().path,
                source,
                file.loaded);
    if (config != nullptr && file.checked.tree && contents->neededFiles != config->files)
    {
        contents->status = InputStatus::Faulty;
        contents->diagnostics.push_back({ .message = notAsReadMessage(path),
                                          .file = pathForMessage(path),
                                          .range = {},
                                          .hint = "start a new shell to use the new ones" });
        return PromptInput { std::move(contents) };
    }
    contents->status = file.checked.tree ? InputStatus::Ready : InputStatus::Faulty;
    auto use = FileUse { .kind = kind, .layer = layer, .path = path };
    noteMistakeIn(memory, use, file.undefined, !file.checked.tree);
    if (file.checked.tree)
        contents->fileRun.emplace(memory,
                                  PromptSource { .file = pathForMessage(path), .text = std::move(source) },
                                  std::move(use),
                                  std::move(file),
                                  std::move(parts),
                                  std::move(names));
    return PromptInput { std::move(contents) };
}

std::expected<PromptConfig, std::string> PromptFrontEnd::resolveConfig(std::filesystem::path const& path)
{
    auto source = _contents->files.readFile(path);
    if (!source)
        return std::unexpected { std::format("cannot read '{}': {}", pathForMessage(path), source.error()) };
    auto modules = _contents->memory.modules;
    auto diagnostics = Diagnostics { pathForMessage(path) };
    auto const file = syntax::parse(*source, pathForMessage(path), diagnostics);
    auto loaded = modules.load(file, path, ImportOrigin::File);
    auto files = filesOf(path, modules.canonical(path), *std::move(source), loaded);
    return PromptConfig { std::make_unique<PromptConfig::Contents>(PromptConfig::Contents {
        .frontEnd = this, .read = std::move(loaded.read), .files = std::move(files) }) };
}

std::vector<ReleasedDefinition> PromptFrontEnd::finished(
    std::string_view session, std::optional<std::vector<typedtree::BindingId>> const& counted, PartEnd end)
{
    return _contents->memory.finish(session, counted, end);
}

Layer PromptFrontEnd::openLayer()
{
    return _contents->memory.newLayer();
}

std::vector<ReleasedDefinition> PromptFrontEnd::closeLayer(Layer layer)
{
    return _contents->memory.scope.close(layer);
}

PromptScope const& PromptFrontEnd::scope() const noexcept
{
    return _contents->memory.scope;
}

PromptView PromptFrontEnd::look(std::string_view source) const
{
    auto const& memory = _contents->memory;
    auto highlighter = PromptHighlighter { std::string { source } };
    auto read =
        readThrough(std::string { source }, memory.scope, memory.checking, std::nullopt, &highlighter);
    if (read.status != InputStatus::Incomplete)
        highlighter.addErrors(read.diagnostics);
    auto contents = std::make_unique<PromptView::Contents>();
    contents->highlights = highlighter.highlights();
    // A mistake that the checks find can be mended by a further line, such as a missing arm of a `match`.
    contents->status = read.end == LineEnd::Open ? InputStatus::Open : read.status;
    if (contents->status != InputStatus::Incomplete)
        contents->diagnostics = std::move(read.diagnostics);
    return PromptView { std::move(contents) };
}

bool PromptFrontEnd::goesOnWith(std::string_view source, std::string_view line) const
{
    if (syntax::withoutBlanks(line).empty())
        return true;
    auto const& memory = _contents->memory;
    auto const read = [&](std::string const& text) {
        return readThrough(text, memory.scope, memory.checking, std::nullopt);
    };
    auto const before = read(std::string { source });
    // The text of a here-document never runs, whatever its line is refused for.
    if (before.status == InputStatus::Faulty && source.contains("<<")
        && (syntax::isHereTextOpen(source, memory.scope) || syntax::isOpenAtEnd(source, &memory.scope)))
        return true;
    if (before.status == InputStatus::Faulty && syntax::isInShellBlock(source, line))
        return true;
    if (before.end == LineEnd::Broken)
        return syntax::seemsToGoOn(source, before.lastPart, line, &memory.scope);
    // Behind another mistake, the end of the text can still be missing.
    if (before.end == LineEnd::Incomplete)
        return !isEnded(source) || syntax::seemsToGoOn(source, before.lastPart, line, &memory.scope);
    // The parser decides: the line belongs to the text if no part starts there.
    auto const lineCount = std::ranges::count(source, '\n') + 1;
    return std::cmp_less_equal(read(std::format("{}\n{}", source, line)).lastPart.line, lineCount);
}

std::optional<ExaminedFile> PromptFrontEnd::examine(std::string source,
                                                    SourcePosition position,
                                                    std::filesystem::path const& folder) const
{
    auto const& memory = _contents->memory;
    auto found = partAt(source, position, memory.scope, memory.checking, memory.modules, folder);
    if (!found || !found->checked.typed)
        return std::nullopt;
    auto& [checked, kept, diagnostics] = *found;
    std::ranges::move(checked.diagnostics, std::back_inserter(diagnostics));
    // An earlier line is a module without a path. The syntax trees of all of them are gone.
    auto modules = ImportGraph {};
    for (auto const& [name, interface]: checked.imported)
    {
        modules.imports.emplace(name, modules.modules.size());
        auto const known = memory.sourceOf(name);
        auto const* const module = kept.find(interface->name);
        modules.modules.push_back({ .name = interface->name,
                                    .path = module != nullptr ? module->path : std::filesystem::path {},
                                    .source = sourceTextOf(module, known),
                                    .file = {},
                                    .diagnostics = Diagnostics { "" },
                                    .imports = {} });
    }
    return ExaminedFile { .name = {},
                          .source = std::move(source),
                          .typed = *std::move(checked.typed),
                          .ownership = std::move(checked.ownership),
                          .imported = std::move(checked.imported),
                          .modules = std::move(modules),
                          .diagnostics = std::move(diagnostics),
                          .faultyModules = {},
                          .effects = memory.checking.effects };
}

std::optional<PromptSource> PromptFrontEnd::sourceOf(std::string_view session) const
{
    return _contents->memory.sourceOf(session);
}

PromptConfig::PromptConfig(std::unique_ptr<Contents> contents): _contents { std::move(contents) }
{
}

PromptConfig::PromptConfig(PromptConfig&& other) noexcept = default;
PromptConfig& PromptConfig::operator=(PromptConfig&& other) noexcept = default;
PromptConfig::~PromptConfig() = default;

std::span<NeededFile const> PromptConfig::files() const noexcept
{
    return _contents->files;
}

std::expected<std::vector<DefinedName>, std::string> PromptConfig::definedNames() const
{
    auto const& config = _contents->files.front();
    if (isEmptyInput(config.text))
        return std::vector<DefinedName> {};
    auto const& memory = _contents->frontEnd->_contents->memory;
    auto modules = memory.modules;
    // The same as read() does.
    auto checked = checkSessionFile(config.text,
                                    config.location,
                                    "session:check-names",
                                    memory.catalogue,
                                    modules,
                                    rulesFor(SessionFile::DirectoryConfig, memory.checking.effects),
                                    &_contents->read);
    if (!checked.checked.tree)
        return std::unexpected { errorsIn(checked.checked.diagnostics, config.location) };
    if (filesOf(config.location, config.path, config.text, checked.loaded) != _contents->files)
        return std::unexpected { notAsReadMessage(config.location) };
    return namesBroughtBy(checked.checked, memory.catalogue);
}

PromptInput PromptConfig::read(Layer layer) const
{
    auto const& config = _contents->files.front();
    return _contents->frontEnd->readSessionFile(
        config.text, config.location, SessionFile::DirectoryConfig, layer, _contents.get());
}

// }}}

} // namespace endo::frontend
