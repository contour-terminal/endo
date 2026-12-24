// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <frontend/SourcePosition.hpp>
#include <frontend/check/FileNames.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/ModuleCheck.hpp>
#include <frontend/check/NameTable.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/prompt/SessionFileCheck.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/PromptLine.hpp>
#include <frontend/syntax/PromptRest.hpp>
#include <frontend/syntax/PromptText.hpp>

namespace endo::frontend
{

namespace
{
    /// Whether a statement runs.
    enum class Verdict : uint8_t
    {
        Runs,
        Faulty,      ///< It has a mistake.
        NeedsFaulty, ///< It uses a name that a faulty one defines.
        Swallowed,   ///< It can be a line of a text that a faulty one leaves open.
    };

    /// @return The names that a statement defines, also the function `tryPort` of a type `Port`.
    [[nodiscard]] std::vector<std::string> namesOf(syntax::Stmt::Node const& statement)
    {
        auto names = syntax::namesDefinedBy(statement);
        if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement);
            type != nullptr && isCallable(describe(*type).form))
            if (auto name = tryNameOf(type->name.name); !name.empty())
                names.push_back(std::move(name));
        return names;
    }

    /// Adds the names of the types in an inline module, with those that belong to them.
    void addTypeNames(syntax::Stmt const& statement, std::set<std::string, std::less<>>& names)
    {
        if (std::holds_alternative<syntax::TypeDecl>(statement.node))
            names.insert_range(namesOf(statement.node));
        else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement.node))
            for (auto const& inner: statementsOf(*module))
                addTypeNames(*inner, names);
    }

    /// @return The first part of a name with dots.
    [[nodiscard]] std::string_view headOf(std::string_view name) noexcept
    {
        return name.substr(0, name.find('.'));
    }

    /// @return The name at the start of a text; empty if there is none.
    [[nodiscard]] std::string_view nameAtStart(std::string_view text) noexcept
    {
        auto const isNameCharacter = [](char character) {
            return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
                   || (character >= '0' && character <= '9') || character == '_' || character == '\''
                   || static_cast<unsigned char>(character) >= 0b1000'0000;
        };
        return { text.begin(), std::ranges::find_if_not(text, isNameCharacter) };
    }

    /// @return Whether a statement can only be a statement. A command or value can also be an element of a
    /// list
    ///         that is open above it.
    [[nodiscard]] bool isDefinition(syntax::Stmt const& statement) noexcept
    {
        return std::holds_alternative<syntax::Let>(statement.node)
               || std::holds_alternative<syntax::PropertyDecl>(statement.node)
               || std::holds_alternative<syntax::TypeDecl>(statement.node)
               || std::holds_alternative<syntax::ModuleDecl>(statement.node)
               || std::holds_alternative<syntax::ImportStmt>(statement.node)
               || std::holds_alternative<syntax::OpenStmt>(statement.node);
    }

    /// @return Whether a text has a line with nothing but blanks, not counting the first and the last one.
    [[nodiscard]] bool hasEmptyLine(std::string_view text)
    {
        auto lines = text | std::views::split('\n') | std::views::drop(1);
        auto const count = std::ranges::distance(lines);
        return std::ranges::any_of(
            lines | std::views::take(std::max(count - 1, std::ptrdiff_t { 0 })), [](auto&& line) {
                return std::string_view { line }.find_first_not_of(" \t\r") == std::string_view::npos;
            });
    }

    /// @param leftOut What does not run of a file; not empty.
    /// @return One line about it, for the start of the shell.
    [[nodiscard]] Diagnostic summaryOf(std::span<LeftOutStatement const> leftOut,
                                       std::filesystem::path const& path,
                                       std::optional<uint32_t> endedByLine)
    {
        // What is left out to the end of the file is told by itself.
        auto const listed = leftOut.first(leftOut.size() - (endedByLine ? 1 : 0));
        auto lines = std::string {};
        for ([[maybe_unused]] auto const& [range, reason, isToTheEnd]: listed)
        {
            lines += std::format("{}{}", lines.empty() ? "" : ", ", range.line);
            if (range.endLine != range.line)
                lines += std::format(" to {}", range.endLine);
        }
        auto message = std::string {};
        if (!listed.empty())
        {
            auto const isOne = listed.size() == 1;
            auto const isOneLine = isOne && listed.front().range.line == listed.front().range.endLine;
            message = std::format("{} statement{} did not run: line{} {}",
                                  listed.size(),
                                  isOne ? "" : "s",
                                  isOneLine ? "" : "s",
                                  lines);
        }
        if (endedByLine)
            message += std::format(
                "{}line {} to the end did not run, since line {} has a '<<' that is not understood",
                message.empty() ? "" : "; ",
                leftOut.back().range.line,
                *endedByLine);
        return { .severity = Severity::Warning,
                 .message = std::format("{}: {}", pathForMessage(path.filename()), message),
                 .file = pathForMessage(path),
                 .range = {},
                 .hint = {} };
    }

    /// @param text From the start of a statement to that of another one.
    /// @return It without the end of its last line. With it, endOfRest() would see an empty line, which ends
    ///         an open bracket.
    [[nodiscard]] std::string_view withoutLastBreak(std::string_view text) noexcept
    {
        auto const last = text.rfind('\n');
        auto const isAtLineStart =
            last != std::string_view::npos && syntax::withoutBlanks(text.substr(last + 1)).empty();
        return isAtLineStart ? text.substr(0, last) : text;
    }

    /// @param type A type as text.
    /// @return Whether it is that of a function.
    [[nodiscard]] bool isFunctionType(std::string_view type)
    {
        auto depth = 0;
        for (auto const& [index, character]: std::views::enumerate(type))
        {
            auto const isArrow =
                character == '>' && index > 0 && type[static_cast<std::size_t>(index) - 1] == '-';
            if (isArrow && depth == 0)
                return true;
            if (character == '(' || character == '<')
                ++depth;
            else if (character == ')' || (character == '>' && !isArrow))
                --depth;
        }
        return false;
    }

    /// @return What a name is for whoever decides about a config.
    [[nodiscard]] DefinedKind kindOf(VisibleName const& name)
    {
        switch (name.kind)
        {
            case NameKind::Type: return DefinedKind::Type;
            case NameKind::Module: return DefinedKind::Module;
            default: return isFunctionType(name.type) ? DefinedKind::Function : DefinedKind::Value;
        }
    }

    /// Makes names that a file opens usable for others: what refers to the file itself gets the name of its
    /// session.
    class NamePublisher
    {
      public:
        /// @param file The file, whose names are meant; must outlive this object.
        /// @param session The name of its tree.
        NamePublisher(ResolvedFile const& file, std::string_view session):
            _names { interfaceNamesOf(file) }, _session { session }
        {
        }

        [[nodiscard]] std::shared_ptr<NameTable> published(NameTable const& table) const
        {
            auto result = std::make_shared<NameTable>(table.path(), table.origin());
            if (table.isUnknown())
                result->setUnknown();
            for (auto const& [name, entries]: table.all())
            {
                auto kept = std::vector<NameEntry> {};
                for (auto entry: entries)
                {
                    if (!publish(entry.target) || !publish(entry.setter))
                        continue;
                    if (entry.inside)
                        entry.inside = published(*entry.inside);
                    kept.push_back(std::move(entry));
                }
                if (!kept.empty())
                    result->assign(name, std::move(kept));
            }
            return result;
        }

      private:
        /// @return Whether others can use the name at all.
        [[nodiscard]] bool publish(std::optional<Target>& target) const
        {
            if (!target)
                return true;
            auto const ofType = [&](TypeRef& type) {
                if (type.module.empty())
                    type.module = _session;
            };
            if (auto const* const own = std::get_if<typedtree::TopLevelRef>(&*target))
            {
                auto const& name = _names.at(std::to_underlying(own->binding));
                if (!name)
                    return false;
                target = ImportRef { .module = std::string { _session }, .name = *name };
            }
            else if (auto* const type = std::get_if<TypeRef>(&*target))
                ofType(*type);
            else if (auto* const item = std::get_if<CaseRef>(&*target))
                ofType(item->type);
            else if (auto* const attempt = std::get_if<TryRef>(&*target))
                ofType(attempt->type);
            return true;
        }

        std::vector<std::optional<std::string>> _names; ///< Those of the bindings for others.
        std::string_view _session;
    };

    /// Parses a file.
    /// @return Its statements. Left out is what the parser only adds to tell that the statement in front of
    /// it
    ///         has a mistake: it stands where the next statement starts, and defines nothing.
    [[nodiscard]] syntax::File parseStatements(std::string source,
                                               std::string const& name,
                                               Diagnostics& diagnostics)
    {
        auto file = syntax::parse(std::move(source), name, diagnostics);
        std::erase_if(file.statements, [](syntax::StmtPtr const& statement) {
            auto const* const lost = std::get_if<syntax::ErrorStmt>(&statement->node);
            return lost != nullptr && lost->names.empty();
        });
        return file;
    }

    /// Checks a file again and again, each time without the statements that turned out to be faulty.
    class FileChecker
    {
      public:
        FileChecker(std::string const& source,
                    std::filesystem::path const& path,
                    std::string session,
                    Catalogue const& catalogue,
                    SessionModules& modules,
                    PropertyAccess access,
                    ReadImports const* read):
            _lines { source },
            _code { source },
            _path { path },
            _name { pathForMessage(path) },
            _part { .session = std::move(session) },
            _catalogue { catalogue },
            _builtIns { catalogue },
            _modules { modules },
            _access { access },
            _read { read }
        {
            auto diagnostics = std::vector<Diagnostic> {};
            auto file = readStatements(diagnostics);
            auto starts = findFaulty(file, diagnostics);
            // Each turn is about another statement, further down.
            while (hideTextIn(starts, diagnostics))
            {
                file = readStatements(diagnostics);
                starts = findFaulty(file, diagnostics);
            }
            for (auto const& diagnostic: _hidden)
                if (auto const index = lastStatementTo(startOf(diagnostic.range));
                    !index || std::ranges::none_of(diagnostics, [&](Diagnostic const& each) {
                        return each.severity == Severity::Error && statementAt(each.range) == index;
                    }))
                    diagnostics.push_back(diagnostic);
            takeAlong(starts);
            _diagnostics = std::move(diagnostics);
            findSkippedLines(file);
        }

        [[nodiscard]] CheckedSessionFile check(OnMistake onMistake)
        {
            auto result = CheckedSessionFile {};
            if (!_places.empty())
                result.range = { .line = _places.front().line,
                                 .column = _places.front().column,
                                 .endLine = _places.back().endLine,
                                 .endColumn = _places.back().endColumn };
            // Also behind an error in the syntax, all others are worth knowing.
            auto hasMistake = haveErrors(_diagnostics);
            auto round = Round {};
            do
            {
                round = checkOnce();
                hasMistake = hasMistake || round.hasNewMistake;
            } while (round.hasNewMistake && onMistake == OnMistake::LeaveOut);
            result.loaded = std::move(round.loaded);
            result.checked = std::move(round.checked);
            auto const isAllOut = !_verdicts.empty() && !std::ranges::contains(_verdicts, Verdict::Runs);
            if (isAllOut || (onMistake == OnMistake::RunNothing && hasMistake))
                result.checked.tree.reset();
            finish(result, onMistake);
            return result;
        }

      private:
        /// What one pass has found.
        struct Round
        {
            CheckedPart checked;
            SessionModules::Loaded loaded;
            bool hasNewMistake = false; ///< Whether a statement is out now that was not before.
        };

        [[nodiscard]] std::string_view textAt(SourceRange const& place) const
        {
            auto const start = _lines.offsetOf(startOf(place));
            return std::string_view { _lines.source() }.substr(start, _lines.offsetOf(endOf(place)) - start);
        }

        [[nodiscard]] std::size_t startOfStatement(std::size_t index) const
        {
            return _lines.offsetOf(startOf(_places[index]));
        }

        /// @return The statement around a place; nothing if there is none.
        [[nodiscard]] std::optional<std::size_t> statementAt(SourceRange const& place) const
        {
            auto const found = std::ranges::find_if(_places, [&](SourceRange const& statement) {
                return startOf(statement) <= startOf(place) && startOf(place) < endOf(statement);
            });
            if (found == _places.end())
                return std::nullopt;
            return static_cast<std::size_t>(std::ranges::distance(_places.begin(), found));
        }

        /// @return The last statement that starts at a place or in front of it; nothing if there is none.
        [[nodiscard]] std::optional<std::size_t> lastStatementTo(SourcePosition place) const
        {
            auto const next = std::ranges::upper_bound(_places, place, {}, &startOf);
            if (next == _places.begin())
                return std::nullopt;
            return static_cast<std::size_t>(std::ranges::distance(_places.begin(), next)) - 1;
        }

        /// Parses the code, and remembers its statements.
        /// @param diagnostics Gets what is wrong with it.
        [[nodiscard]] syntax::File readStatements(std::vector<Diagnostic>& diagnostics)
        {
            auto found = Diagnostics { _name };
            auto file = parseStatements(_code, _name, found);
            diagnostics = listOf(found);
            _verdicts.assign(file.statements.size(), Verdict::Runs);
            _places.clear();
            _names.clear();
            _isDefinition.clear();
            _isOpen.clear();
            _imports.clear();
            _unread.clear();
            for (auto const& statement: file.statements)
            {
                _places.push_back(statement->range);
                _names.push_back(namesOf(statement->node));
                _isDefinition.push_back(isDefinition(*statement));
                _isOpen.push_back(textAt(statement->range).starts_with("open "));
                if (auto const* const lost = std::get_if<syntax::ErrorStmt>(&statement->node))
                    _names.back() = lost->names;
                auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node);
                _imports.push_back(import == nullptr ? std::string {} : import->module.name);
            }
            return file;
        }

        /// Replaces a here-document or a long string in something faulty by blanks, so that its lines are not
        /// read as code: a quote in them would take right statements below along.
        /// @param starts Where what cannot be read starts, in order.
        /// @param diagnostics What is wrong with the file.
        /// @return Whether there was one.
        bool hideTextIn(std::span<std::size_t const> starts, std::span<Diagnostic const> diagnostics)
        {
            for (auto const start: starts)
            {
                auto const text = _hiddenIn.contains(start)
                                      ? std::nullopt
                                      : syntax::refusedTextIn(std::string_view { _code }.substr(start));
                if (!text)
                    continue;
                _hiddenIn.insert(start);
                // Without the text, the mistake can be gone.
                for (auto const& diagnostic: diagnostics)
                    if (auto const place = _lines.offsetOf(startOf(diagnostic.range));
                        diagnostic.severity == Severity::Error && place >= start && place < start + text->end)
                    {
                        _hidden.push_back(diagnostic);
                        break;
                    }
                for (auto& character:
                     std::span { _code }.subspan(start + text->start, text->end - text->start))
                    if (character != '\n')
                        character = ' ';
                return true;
            }
            return false;
        }

        /// Finds the statements that cannot be read.
        /// @return Where they and other mistakes start, in order.
        [[nodiscard]] std::vector<std::size_t> findFaulty(syntax::File const& file,
                                                          std::span<Diagnostic const> diagnostics)
        {
            for (auto const& [index, statement]: std::views::enumerate(file.statements))
            {
                // A bracket that is missing is only noticed at the start of the next statement. Alone, each
                // of them shows its own mistakes.
                auto alone = Diagnostics { "" };
                std::ignore = syntax::parse(std::string { textAt(statement->range) }, {}, alone);
                auto const at = static_cast<std::size_t>(index);
                if (alone.hasErrors() || std::holds_alternative<syntax::ErrorStmt>(statement->node)
                    || _hiddenIn.contains(startOfStatement(at)))
                    _verdicts[at] = Verdict::Faulty;
            }
            auto starts = std::vector<std::size_t> {}; // Where what cannot be read starts.
            for (auto const& diagnostic: diagnostics)
            {
                if (diagnostic.severity != Severity::Error)
                    continue;
                auto const place = startOf(diagnostic.range);
                auto const last = lastStatementTo(place);
                // The end of a statement is missed where the next one starts, or behind it.
                auto const isBehind = last && endOf(_places[*last]) <= place;
                auto const isAtNext = last && *last > 0 && place == startOf(_places[*last])
                                      && _verdicts[*last - 1] == Verdict::Faulty;
                if (last && !isAtNext && (!isBehind || _places[*last].endLine == place.line))
                    _verdicts[*last] = Verdict::Faulty;
                if (!last || (isBehind && _verdicts[*last] != Verdict::Faulty))
                {
                    starts.push_back(_lines.offsetOf({ .line = place.line, .column = 1 }));
                    _unread.push_back(diagnostic.range);
                }
            }
            for (auto const& [index, verdict]: std::views::enumerate(_verdicts))
                if (verdict == Verdict::Faulty)
                    starts.push_back(startOfStatement(static_cast<std::size_t>(index)));
            std::ranges::sort(starts);
            return starts;
        }

        /// Takes out what faulty statements take along.
        /// @param starts Where these start, in order.
        void takeAlong(std::vector<std::size_t> const& starts)
        {
            auto taken = std::pair { std::size_t { 0 }, std::size_t { 0 } }; // From where to where.
            for (auto const start: starts)
            {
                // The lines of a text can look like mistakes, but open nothing.
                auto const isInText =
                    taken.first < start && start < taken.second
                    && syntax::endOfRest(withoutLastBreak(std::string_view { _lines.source() }.substr(
                                             taken.first, start - taken.first)),
                                         &_builtIns)
                           == syntax::RestEnd::InText;
                if (!isInText)
                    taken = { start, swallow(start) };
            }
        }

        /// Finds the lines that the parser has skipped, so that they are in no statement.
        void findSkippedLines(syntax::File const& file)
        {
            auto const count = static_cast<std::size_t>(std::ranges::count(_lines.source(), '\n')) + 1;
            auto isKnown = std::vector<bool>(count + 1, false);
            auto const add = [&](SourceRange const& range) {
                for (auto const line: std::views::iota(range.line, range.endLine + 1))
                    if (line < isKnown.size())
                        isKnown[line] = true;
            };
            std::ranges::for_each(_places, add);
            std::ranges::for_each(_unread, add);
            if (file.uses)
                add(file.uses->range);
            for (auto const& comment: file.comments)
                if (comment.place == syntax::CommentPlace::OwnLine)
                    add(comment.range);
            for (auto const line: std::views::iota(uint32_t { 1 }, static_cast<uint32_t>(isKnown.size())))
            {
                auto const text = _lines.line(line);
                auto const code = syntax::withoutBlanks(text);
                if (!isKnown[line] && !code.empty())
                    _skipped.push_back(
                        { .line = line,
                          .column = static_cast<uint32_t>(text.size() - code.size()) + 1,
                          .endLine = line,
                          .endColumn =
                              _lines.positionAt(_lines.offsetOf({ .line = line, .column = 1 }) + text.size())
                                  .column });
            }
        }

        /// Takes out the statements that can belong to something that is open.
        /// @param start Where the text starts that has the mistake.
        /// @return Where the text ends that was taken: at the next statement that does not belong to it.
        std::size_t swallow(std::size_t start)
        {
            // Nobody knows where the text of a `<<` that is not understood ends, so nothing below counts.
            if (auto const hereLine = lineOfHereOperator(start))
            {
                _endedByLine = std::min(*hereLine, _endedByLine.value_or(*hereLine));
                for (auto const index: std::views::iota(std::size_t { 0 }, _places.size()))
                    if (startOfStatement(index) > start)
                        _verdicts[index] = Verdict::Swallowed;
                return _lines.source().size();
            }
            // Whether a bracket or operator has taken a command along. Then it takes all up to an empty line,
            // whatever closes it: how those commands are divided is only a guess.
            auto isOpen = false;
            for (auto const index: std::views::iota(std::size_t { 0 }, _places.size()))
            {
                auto const next = startOfStatement(index);
                if (next <= start)
                    continue;
                auto const text = std::string_view { _lines.source() }.substr(start, next - start);
                // `& a &&` and `[` take the next command along, but no definition.
                auto const end = syntax::endOfRest(withoutLastBreak(text), &_builtIns);
                // A body or text has an end that is easy to tell, and commands run behind it.
                isOpen =
                    isOpen || end == syntax::RestEnd::BehindOperator || end == syntax::RestEnd::InBracket;
                auto const isElement = !_isDefinition[index]
                                       && (end == syntax::RestEnd::InBody || (isOpen && !hasEmptyLine(text)));
                // The body of `foo ()` as other shells write it. Alone, it would be a block.
                auto const isBody = syntax::isInShellBlock(text, textAt(_places[index]));
                if (!isElement && !isBody && end != syntax::RestEnd::InText)
                    return next;
                _verdicts[index] = Verdict::Swallowed;
            }
            return _lines.source().size();
        }

        /// @return The line of the first `<<` between the start of something with a mistake and the next
        /// statement,
        ///         in whatever it stands, also in a string or comment; nothing without one.
        [[nodiscard]] std::optional<uint32_t> lineOfHereOperator(std::size_t start) const
        {
            auto next = _lines.source().size();
            for (auto const index: std::views::iota(std::size_t { 0 }, _places.size()))
                if (auto const each = startOfStatement(index); each > start)
                {
                    next = each;
                    break;
                }
            auto const found = std::string_view { _lines.source() }.substr(start, next - start).find("<<");
            if (found == std::string_view::npos)
                return std::nullopt;
            return _lines.positionAt(start + found).line;
        }

        /// Takes a statement out.
        /// @return Whether it was still in.
        bool takeOut(std::size_t index, Verdict verdict)
        {
            if (_verdicts[index] != Verdict::Runs)
                return false;
            _verdicts[index] = verdict;
            return true;
        }

        /// Takes out the statements with errors, and keeps those errors.
        /// @return Whether there is an error.
        bool takeOutFaulty(std::span<Diagnostic const> diagnostics)
        {
            auto hasMistake = false;
            auto const before = _verdicts;
            for (auto const& diagnostic: diagnostics)
            {
                if (diagnostic.severity != Severity::Error)
                    continue;
                hasMistake = true;
                _diagnostics.push_back(diagnostic);
                // What is still wrong without the statement does not go away.
                auto const index = statementAt(diagnostic.range);
                if (!index || before[*index] != Verdict::Runs)
                    _isUnusable = true;
                else if (takeOut(*index, Verdict::Faulty))
                    // Without `&`, `cat <<EOF` can be read as an expression.
                    std::ignore = swallow(startOfStatement(*index));
            }
            return hasMistake;
        }

        /// @return Whether a statement stays in the file although it does not run. The resolver sees then
        /// that
        ///         its module is missing, and counts the names that it would bring as lost.
        [[nodiscard]] bool staysInFile(syntax::Stmt const& statement, Verdict verdict) const
        {
            if (std::holds_alternative<syntax::ImportStmt>(statement.node))
                return verdict == Verdict::Faulty;
            // An older module of that name would step in.
            auto const* const open = std::get_if<syntax::OpenStmt>(&statement.node);
            return open != nullptr && verdict == Verdict::NeedsFaulty
                   && std::ranges::none_of(std::views::zip(_verdicts, _names), [&](auto const& each) {
                          auto const& [other, names] = each;
                          return other == Verdict::Runs
                                 && std::ranges::contains(names, headOf(open->module.name));
                      });
        }

        /// @return The file with only those statements that run, and with what stands for the others.
        [[nodiscard]] syntax::File remainingFile() const
        {
            auto ignored = Diagnostics { _name };
            auto file = parseStatements(_code, _name, ignored);
            for (auto const& [index, statement]: std::views::enumerate(file.statements))
                if (auto const at = static_cast<std::size_t>(index);
                    _verdicts[at] != Verdict::Runs && !staysInFile(*statement, _verdicts[at]))
                    statement->node = syntax::ErrorStmt { .names = _names[at] };
            return file;
        }

        /// Loads what the remaining statements import.
        [[nodiscard]] SessionModules::Loaded load() const
        {
            auto file = remainingFile();
            auto runs = std::vector<syntax::StmtPtr> {};
            for (auto const& [index, statement]: std::views::enumerate(file.statements))
                if (_verdicts[static_cast<std::size_t>(index)] == Verdict::Runs)
                    runs.push_back(std::move(statement));
            file.statements = std::move(runs);
            return _modules.load(file, _path, ImportOrigin::File, _read);
        }

        [[nodiscard]] Round checkOnce()
        {
            auto round = Round {};
            round.loaded = load();
            if (takeOutFaulty(round.loaded.diagnostics))
            {
                // One import can have an error, and the others none.
                round.hasNewMistake = !_isUnusable;
                round.checked.interface = std::make_shared<ModuleInterface const>();
                return round;
            }
            auto const& imported = round.loaded.imported;
            auto diagnostics = Diagnostics { _name };
            auto typed = checkFile(remainingFile(),
                                   _lines.source(),
                                   typedtree::FileKind::Session,
                                   _access,
                                   _catalogue,
                                   imported,
                                   diagnostics);
            auto& checked = round.checked;
            if (!diagnostics.hasErrors() && !takeOutNeedy(typed.resolved))
                checked.tree = lower(typed, _catalogue, imported, diagnostics, &_part);
            else
                round.hasNewMistake = true;
            if (takeOutFaulty(listOf(diagnostics)))
            {
                round.hasNewMistake = true;
                checked.tree.reset();
            }
            checked.diagnostics = listOf(diagnostics);
            std::erase_if(checked.diagnostics, [](Diagnostic const& diagnostic) {
                return diagnostic.severity == Severity::Error;
            });
            checked.brought = broughtBy(typed.resolved, imported);
            checked.brought.nameChangers = round.loaded.nameChangers;
            if (checked.brought.opened)
                checked.brought.opened =
                    NamePublisher { typed.resolved, _part.session }.published(*checked.brought.opened);
            // Whoever calls this says why the names of faulty statements are not defined.
            checked.brought.failedImports.clear();
            auto interface = interfaceOf(typed, _part.session, imported);
            interface.lostNames.clear();
            checked.interface = std::make_shared<ModuleInterface const>(std::move(interface));
            if (checked.tree)
            {
                checked.uses = usesOf(*checked.tree);
                if (std::ranges::any_of(checked.tree->usedCommands(), syntax::changesNames)
                    || !round.loaded.nameChangers.empty())
                    checked.uses.nameChange = syntax::NameChange::Possible;
            }
            checked.typed = std::move(typed);
            // A mistake that belongs to no statement does not go away.
            if (_isUnusable)
            {
                round.hasNewMistake = false;
                checked.tree.reset();
            }
            return round;
        }

        /// Takes out the statements that use names of those that are out.
        /// @return Whether there are any.
        bool takeOutNeedy(ResolvedFile const& names)
        {
            auto isAny = false;
            auto const takeOutUser = [&](SourceRange const& place, std::string_view name) {
                auto const index = statementAt(place);
                if (!index || !takeOut(*index, Verdict::NeedsFaulty))
                    return;
                isAny = true;
                _diagnostics.push_back(
                    { .severity = Severity::Error,
                      .message = std::format("this does not run, since the statement that brings '{}' has a "
                                             "mistake",
                                             name),
                      .file = _name,
                      .range = place,
                      .hint = {} });
            };
            for (auto const& lost: names.lost)
                takeOutUser(lost.range, lost.name);
            for (auto const& lost: hiddenNames(names))
                takeOutUser(lost.range, lost.name);
            return isAny;
        }

        /// @return Whether a statement would define a name, or a module of that name.
        [[nodiscard]] bool defines(std::size_t index, std::string_view name) const
        {
            return std::ranges::contains(_names[index], name) || headOf(_imports[index]) == name;
        }

        /// @param name The first part of a name, as it is written.
        /// @param user The statement that uses it.
        /// @return Whether what the resolver finds can be another definition than the one that is meant,
        /// since
        ///         a statement in between does not run.
        [[nodiscard]] bool isHidden(std::string_view name, std::size_t user) const
        {
            auto const above = std::views::iota(std::size_t { 0 }, user) | std::views::reverse;
            auto const last =
                std::ranges::find_if(above, [&](std::size_t index) { return defines(index, name); });
            if (last != above.end())
                return _verdicts[*last] != Verdict::Runs;
            // The file does not define it, so an `open` has brought it. A later one can bring it again.
            return std::ranges::any_of(above, [&](std::size_t index) {
                return _verdicts[index] != Verdict::Runs && _isOpen[index];
            });
        }

        /// @return The uses of names behind a faulty statement that should have defined them again. The
        ///         resolver finds the older definition, which must not step in.
        [[nodiscard]] std::vector<LostName> hiddenNames(ResolvedFile const& names) const
        {
            auto hidden = std::vector<LostName> {};
            for (auto const& [index, statement]: std::views::enumerate(names.file.statements))
            {
                auto const user = static_cast<std::size_t>(index);
                auto ownPatterns = std::set<syntax::NodeId> {};
                auto ownTypes = std::set<std::string, std::less<>> {};
                addTypeNames(*statement, ownTypes);
                auto const collect = [&](this auto const& self, auto const& node) -> void {
                    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::Pattern>)
                        ownPatterns.insert(node.id);
                    syntax::forEachChild(node, self);
                };
                collect(*statement);

                /// @return Whether a use refers to something outside of its statement that a file defines.
                auto const isFromOutside = [&](Target const& target, std::string_view name) {
                    if (auto const* const own = std::get_if<typedtree::TopLevelRef>(&target))
                        return !ownPatterns.contains(
                            names.bindings.at(std::to_underlying(own->binding)).node);
                    auto const* const type = std::get_if<TypeRef>(&target);
                    if (type != nullptr && type->module == BuiltinModule)
                        return false;
                    if (type != nullptr || std::holds_alternative<CaseRef>(target)
                        || std::holds_alternative<TryRef>(target))
                        return !ownTypes.contains(name);
                    return std::holds_alternative<ImportRef>(target);
                };
                auto const add = [&](SourceRange const& place, std::string_view name) {
                    if (isHidden(name, user))
                        hidden.push_back({ .range = place, .name = std::string { name } });
                };
                auto const visit = [&](this auto const& self, auto const& node) -> void {
                    if (auto const target = names.targets.find(node.id); target != names.targets.end())
                    {
                        auto const name = nameAtStart(textAt(node.range));
                        if (isFromOutside(target->second, name))
                            add(node.range, name);
                    }
                    syntax::forEachChild(node, self);
                };
                visit(*statement);
                if (auto const* const open = std::get_if<syntax::OpenStmt>(&statement->node);
                    open != nullptr && _verdicts[user] == Verdict::Runs)
                    add(open->module.range, headOf(open->module.name));
            }
            return hidden;
        }

        /// Tells what does not run, and puts the diagnostics in order.
        void finish(CheckedSessionFile& result, OnMistake onMistake)
        {
            auto parts = std::vector<OutPart> {};
            for (auto const& place: _unread)
                parts.push_back({ .statement = { .range = place, .reason = LeftOutReason::Faulty } });
            for (auto const& [index, verdict]: std::views::enumerate(_verdicts))
            {
                auto const at = static_cast<std::size_t>(index);
                if (verdict == Verdict::Runs && result.checked.tree)
                    continue;
                result.undefined.append_range(_names[at]);
                if (auto const& module = _imports[at]; !module.empty())
                    result.undefined.emplace_back(headOf(module));
                if (verdict != Verdict::Runs)
                    parts.push_back({ .statement = { .range = _places[at],
                                                     .reason = verdict == Verdict::NeedsFaulty
                                                                   ? LeftOutReason::NeedsFaulty
                                                                   : LeftOutReason::Faulty },
                                      .isSwallowed = verdict == Verdict::Swallowed });
            }
            for (auto const& place: _skipped)
            {
                // It belongs to the statement above it, which has the mistake.
                auto const above = lastStatementTo(startOf(place));
                parts.push_back({ .statement = { .range = place, .reason = LeftOutReason::Faulty },
                                  .isSwallowed = above && _verdicts[*above] != Verdict::Runs });
            }
            result.leftOut = joined(std::move(parts));
            if (_endedByLine && !result.leftOut.empty())
                result.leftOut.back().isToTheEnd = true;
            if (onMistake == OnMistake::LeaveOut && !result.leftOut.empty())
                result.checked.diagnostics.push_back(summaryOf(result.leftOut, _path, _endedByLine));
            // What is wrong with the lines of an open text does not matter.
            std::erase_if(_diagnostics, [&](Diagnostic const& diagnostic) {
                auto const index = statementAt(diagnostic.range);
                return index && _verdicts[*index] == Verdict::Swallowed;
            });
            auto& diagnostics = result.checked.diagnostics;
            diagnostics.append_range(_diagnostics);
            diagnostics.append_range(_swallowed);
            std::ranges::stable_sort(diagnostics, {}, &Diagnostic::range);
        }

        /// Something that does not run.
        struct OutPart
        {
            LeftOutStatement statement;
            bool isSwallowed = false; ///< Whether it belongs to what stands in front of it.
        };

        /// Puts what does not run in order, so that each line is named once.
        [[nodiscard]] std::vector<LeftOutStatement> joined(std::vector<OutPart> parts)
        {
            for (auto& [statement, isSwallowed]: parts)
                // An end in front of the first column is that of the line above.
                if (auto& range = statement.range; range.endColumn == 1 && range.endLine > range.line)
                {
                    --range.endLine;
                    range.endColumn =
                        _lines.positionAt(_lines.offsetOf({ .line = range.endLine + 1 }) - 1).column;
                }
            std::ranges::stable_sort(
                parts, {}, [](OutPart const& part) { return startOf(part.statement.range); });
            auto result = std::vector<LeftOutStatement> {};
            auto ownEnds = std::vector<SourcePosition> {}; // Without what is swallowed.
            for (auto const& [statement, isSwallowed]: parts)
            {
                auto const isInside =
                    !result.empty() && startOf(statement.range) < endOf(result.back().range);
                // Two statements in one line are one that is left out.
                auto const isOnLine = !result.empty() && statement.range.line <= result.back().range.endLine;
                if (result.empty() || (!isInside && !isOnLine && !isSwallowed))
                {
                    result.push_back(statement);
                    ownEnds.push_back(endOf(statement.range));
                    continue;
                }
                auto& range = result.back().range;
                auto const end = std::max(endOf(range), endOf(statement.range));
                range.endLine = end.line;
                range.endColumn = end.column;
            }
            for (auto const& [statement, ownEnd]: std::views::zip(result, ownEnds))
                if (statement.range.endLine > ownEnd.line)
                    noteSwallowed(statement.range);
            return result;
        }

        /// Says which lines a statement takes along.
        void noteSwallowed(SourceRange const& range)
        {
            _swallowed.push_back({ .severity = Severity::Warning,
                                   .message = std::format(
                                       "the lines up to line {} do not run either, since they can belong to "
                                       "what is open here",
                                       range.endLine),
                                   .file = _name,
                                   .range = { .line = range.line,
                                              .column = range.column,
                                              .endLine = range.line,
                                              .endColumn = range.column + 1 },
                                   .hint = {} });
        }

        SourceLines _lines;
        std::string _code;               ///< The file, with blanks for the text in what is faulty.
        std::set<std::size_t> _hiddenIn; ///< Where the statements start whose text is hidden.
        std::vector<Diagnostic> _hidden; ///< The first mistake of each of them, as it was with the text.
        std::filesystem::path const& _path;
        std::string _name; ///< The name of the file in messages.
        SessionPart _part;
        Catalogue const& _catalogue;
        /// Tells whether a `<<` with a blank in a faulty statement composes functions. A name of the file
        /// itself is not in it, so such a statement takes rather too much along.
        PromptScope _builtIns;
        SessionModules& _modules;
        PropertyAccess _access;           ///< What the file can do with the properties of the shell.
        ReadImports const* _read;         ///< See SessionModules::load().
        std::vector<SourceRange> _places; ///< Where each statement stands.
        std::vector<std::vector<std::string>> _names; ///< What each defines.
        std::vector<bool> _isDefinition;              ///< See isDefinition().
        std::vector<bool> _isOpen;                    ///< Whether each is an `open`, also a faulty one.
        std::vector<std::string> _imports;            ///< The module that each imports, or nothing.
        std::vector<Verdict> _verdicts;               ///< Whether each runs.
        std::vector<SourceRange> _unread;             ///< Mistakes in the syntax outside of statements.
        /// The line of the `<<` behind which nothing counts.
        std::optional<uint32_t> _endedByLine;
        std::vector<SourceRange> _skipped;    ///< Lines that are in no statement, and not in _unread.
        std::vector<Diagnostic> _diagnostics; ///< The errors.
        std::vector<Diagnostic> _swallowed;   ///< What faulty statements take along.
        bool _isUnusable = false;             ///< Whether there is a mistake that belongs to no statement.
    };
} // namespace

CheckedSessionFile checkSessionFile(std::string const& source,
                                    std::filesystem::path const& path,
                                    std::string session,
                                    Catalogue const& catalogue,
                                    SessionModules& modules,
                                    PropertyAccess access,
                                    OnMistake onMistake,
                                    ReadImports const* read)
{
    return FileChecker { source, path, std::move(session), catalogue, modules, access, read }.check(
        onMistake);
}

namespace
{
    /// Adds the variables of the environment that a definition of a session sets.
    /// @param definition The name of a value or of an inline module. A module in a file sets none.
    void addVariables(ModuleInterface const& interface,
                      std::string_view definition,
                      std::vector<DefinedName>& names)
    {
        for (auto const& [name, value]: interface.values)
        {
            auto const path = writtenName(name);
            if (value.visibility != syntax::Visibility::Exported || value.arity != 0
                || headOf(path) != definition)
                continue;
            auto const variable = DefinedName { .name = std::string { path.substr(path.rfind('.') + 1) },
                                                .kind = DefinedKind::EnvironmentVariable,
                                                .type = {} };
            if (!std::ranges::contains(names, variable))
                names.push_back(variable);
        }
    }
} // namespace

std::vector<DefinedName> namesBroughtBy(CheckedPart const& file, Catalogue const& catalogue)
{
    if (!file.typed)
        return {};
    // What the prompt would see if there was nothing else.
    auto scope = PromptScope { catalogue };
    auto const values = file.interface->values | std::views::keys | std::ranges::to<std::vector>();
    std::ignore = scope.define(file.interface, values, {}, Layer::Prompt, file.brought);
    auto const visible = scope.names();

    auto names = std::vector<DefinedName> {};
    auto const add = [&](std::string_view name, std::optional<DefinedKind> kind = std::nullopt) {
        for (auto const& each: visible)
        {
            if (each.name != name || each.kind == NameKind::Lost)
                continue;
            auto found = DefinedName { .name = each.name, .kind = kindOf(each), .type = each.type };
            if (kind && found.kind != DefinedKind::Type && found.kind != DefinedKind::Module)
                found.kind = *kind;
            if (!std::ranges::contains(names, found))
                names.push_back(std::move(found));
        }
    };
    for (auto const& statement: file.typed->resolved.file.statements)
    {
        auto const isProperty = std::holds_alternative<syntax::PropertyDecl>(statement->node);
        if (auto const* const import = std::get_if<syntax::ImportStmt>(&statement->node))
            add(headOf(import->module.name));
        if (std::holds_alternative<syntax::OpenStmt>(statement->node) && file.brought.opened)
            for (auto const& name: file.brought.opened->all() | std::views::keys)
                add(name);
        if (std::holds_alternative<syntax::ErrorStmt>(statement->node))
            continue;
        for (auto const& name: namesOf(statement->node))
        {
            add(name, isProperty ? std::optional { DefinedKind::Property } : std::nullopt);
            addVariables(*file.interface, name, names);
        }
    }
    return names;
}

} // namespace endo::frontend
