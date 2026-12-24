// SPDX-License-Identifier: Apache-2.0
#include "CheckFixes.hpp"

#include <algorithm>
#include <cstddef>
#include <expected>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

#include "ReplaceFile.hpp"
#include <frontend/Diagnostic.hpp>
#include <frontend/Fixes.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/syntax/Parser.hpp>

namespace endo::check
{

namespace
{
    using core::platform::FileSystem;
    using frontend::CheckResult;
    using frontend::Diagnostic;
    using frontend::Severity;

    /// How often a file is corrected before that counts as a circle. A type that is corrected can ask the
    /// functions that use it for more, so one pass is not always enough.
    constexpr auto MostPasses = 10;

    /// Gives modules the texts that they are going to have.
    class ChangedModuleSource final: public frontend::ModuleSource
    {
      public:
        /// @param source Finds the modules; must outlive this object.
        explicit ChangedModuleSource(frontend::ModuleSource& source): _source { source } {}

        /// @param path The canonical path of a file.
        /// @param text What load() gives as its text from now on.
        void change(std::filesystem::path const& path, std::string text)
        {
            _texts.insert_or_assign(path, std::move(text));
        }

        [[nodiscard]] std::expected<frontend::LoadedModule, frontend::ImportError> load(
            std::string_view moduleName, std::filesystem::path const& importer) override
        {
            auto loaded = _source.load(moduleName, importer);
            if (loaded)
                if (auto const text = _texts.find(loaded->path); text != _texts.end())
                    loaded->source = text->second;
            return loaded;
        }

        [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
        {
            return _source.canonical(path);
        }

        void forgetFiles() override { _source.forgetFiles(); }

      private:
        frontend::ModuleSource& _source;
        std::map<std::filesystem::path, std::string> _texts;
    };

    /// What was replaced in one pass.
    using Replacements = std::vector<frontend::ReplacedPart>;

    /// An error of a file.
    struct ErrorTrace
    {
        std::string message;   ///< Without the numbers of lines.
        std::size_t start = 0; ///< The number of bytes in front of its place.
        std::string text;      ///< What stands there, up to the end of the line.
    };

    /// @return A message without the numbers of the lines in it, which corrections change.
    [[nodiscard]] std::string withoutLines(std::string_view message)
    {
        constexpr auto Word = std::string_view { "line " };
        auto text = std::string {};
        while (!message.empty())
        {
            auto const at = message.find(Word);
            auto const end = at == std::string_view::npos ? message.size() : at + Word.size();
            text += message.substr(0, end);
            message.remove_prefix(end);
            if (at != std::string_view::npos)
                message.remove_prefix(std::min(message.find_first_not_of("0123456789"), message.size()));
        }
        return text;
    }

    /// @return The errors of a file.
    [[nodiscard]] std::vector<ErrorTrace> errorsOf(CheckResult const& result)
    {
        auto const lines = frontend::SourceLines { result.source };
        auto errors = std::vector<ErrorTrace> {};
        for (auto const& each: result.diagnostics)
        {
            if (each.severity != Severity::Error)
                continue;
            auto const start = lines.offsetOf(frontend::startOf(each.range));
            auto const text =
                result.source.substr(start, lines.offsetOf(frontend::endOf(each.range)) - start);
            errors.push_back({ .message = withoutLines(each.message),
                               .start = start,
                               .text = text.substr(0, text.find_first_of("\r\n")) });
        }
        return errors;
    }

    /// @param before The result for the old text.
    /// @param after That for the new one.
    /// @param changes What was replaced in each pass, in their order.
    /// @return Tells of an error in the new text that is none of the old ones at their new places; nothing if
    ///         there is none.
    [[nodiscard]] std::optional<std::string> newError(CheckResult const& before,
                                                      CheckResult const& after,
                                                      std::span<Replacements const> changes)
    {
        auto known = errorsOf(before);
        for (auto& error: known)
            for (auto const& parts: changes)
                error.start = frontend::movedOffset(parts, error.start);
        for (auto const& error: errorsOf(after))
        {
            auto const same = std::ranges::find_if(known, [&](ErrorTrace const& each) {
                return each.start == error.start && each.message == error.message;
            });
            if (same == known.end())
            {
                auto const line = std::ranges::count(after.source.substr(0, error.start), '\n') + 1;
                return std::format("in line {} of the new text at '{}': {}", line, error.text, error.message);
            }
            known.erase(same);
        }
        return std::nullopt;
    }

    /// @return The texts of all comments; nothing if the source cannot be parsed.
    [[nodiscard]] std::optional<std::vector<std::string>> commentsIn(CheckResult const& result)
    {
        auto diagnostics = frontend::Diagnostics { result.file };
        auto const file = frontend::syntax::parse(result.source, result.file, diagnostics);
        if (diagnostics.hasErrors())
            return std::nullopt;
        return file.comments | std::views::transform(&frontend::syntax::Comment::text)
               | std::ranges::to<std::vector<std::string>>();
    }

    /// @return Why a corrected text must not replace the one before; nothing if it can.
    [[nodiscard]] std::optional<std::string> objectionTo(CheckResult const& before,
                                                         CheckResult const& after,
                                                         std::span<Replacements const> changes)
    {
        auto const comments = commentsIn(after);
        if (!comments)
            return "the corrected text cannot be parsed";
        if (comments != commentsIn(before))
            return "a comment stands in what the correction replaces";
        if (auto const error = newError(before, after, changes))
            return std::format("then it would have another error, {}", *error);
        if (before.tree && !after.tree)
            return "then it could not run any more";
        return std::nullopt;
    }

    /// How far a file is.
    enum class Step : uint8_t
    {
        Open,     ///< It can need corrections.
        Settled,  ///< Nothing is left to correct in its new text.
        Approved, ///< The new text can be written.
        Done,     ///< It has got its text, or stays as it is.
    };

    /// A file that was asked for.
    struct Target
    {
        std::filesystem::path path;        ///< As the user gave it.
        std::filesystem::path canonical;   ///< The path that tells it apart from others.
        typedtree::FileKind kind {};       ///< As what it is checked.
        std::string source;                ///< What the file has.
        std::string text;                  ///< What it is going to have.
        std::vector<Replacements> changes; ///< How the one becomes the other.
        std::optional<CheckResult> before; ///< The result for `source`, if it is known.
        std::optional<CheckResult> after;  ///< The result for `text`, if that is another one and it is known.
        std::vector<std::size_t> importers; ///< The files that need it, directly or not.
        Step step {};                       ///< How far it is.
    };

    /// Corrects files.
    class Fixer
    {
      public:
        Fixer(FileSystem const& fs, frontend::ModuleSource& modules, std::span<InputFile const> files):
            _fs { fs },
            _modules { modules },
            _checker { frontend::builtInLibrary().catalogue, _modules, frontend::EffectChecks::On }
        {
            collect(files);
        }

        /// Corrects and writes the files. Can be called once.
        [[nodiscard]] FixOutcome run()
        {
            // If a file has to stay as it is, those that import it can need something else.
            while (settle() && (refusesAny() || failsToWrite()))
                ;
            return std::move(_outcome);
        }

      private:
        /// Brings the files into an order in which each module is in front of the files that import it.
        void collect(std::span<InputFile const> files)
        {
            auto found = std::map<std::filesystem::path, Target> {};
            auto confused = std::set<std::filesystem::path> {};
            for (auto const& file: files)
            {
                auto target = Target { .path = file.path,
                                       .canonical = _modules.canonical(file.path),
                                       .kind = frontend::fileKindOf(file.path),
                                       .source = file.source,
                                       .text = file.source };
                auto const key = target.canonical;
                auto const [known, isNew] = found.try_emplace(key, std::move(target));
                if (!isNew && known->second.kind != frontend::fileKindOf(file.path))
                    confused.insert(key);
            }

            auto places = std::map<std::filesystem::path, std::size_t> {};
            auto const place = [&](std::filesystem::path const& key) {
                auto const [known, isNew] = places.try_emplace(key, _targets.size());
                if (isNew)
                    _targets.push_back(std::move(found.at(key)));
                return known->second;
            };
            auto names = std::map<std::string, std::filesystem::path> {};
            for (auto const& key: found | std::views::keys)
                names.emplace(frontend::pathForMessage(key), key);
            for (auto const& file: files)
            {
                auto const key = _modules.canonical(file.path);
                if (auto const known = places.find(key);
                    known != places.end() && _targets.at(known->second).before)
                    continue; // It was given twice.
                auto results = _checker.check(file.source, file.path);
                auto needed = std::vector<std::size_t> {};
                for (auto const& module: results | std::views::drop(1))
                {
                    auto const name = names.find(module.file);
                    if (name == names.end())
                        continue;
                    needed.push_back(place(name->second));
                    if (_targets.at(needed.back()).kind != typedtree::FileKind::Module)
                        confused.insert(name->second);
                }
                auto const own = place(key);
                for (auto const module: needed)
                    if (module != own)
                        _targets.at(module).importers.push_back(own);
                _targets.at(own).before = std::move(results.front());
            }

            for (auto& target: _targets)
                if (confused.contains(target.canonical))
                    leave(
                        target,
                        FixFailureKind::NotCorrected,
                        "it is a module under one name and none under another, and these declare effects in "
                        "different ways");
        }

        /// Leaves a file as it is. Those that import it start again.
        void leave(Target& target, FixFailureKind kind, std::string message)
        {
            restore(target);
            target.step = Step::Done;
            _outcome.failures.push_back({ .kind = kind, .path = target.path, .message = std::move(message) });
            for (auto const index: target.importers)
                if (auto& importer = _targets.at(index); importer.step != Step::Done)
                    restore(importer);
        }

        /// Gives a file the text back that it has in the file system.
        void restore(Target& target)
        {
            target.changes.clear();
            target.step = Step::Open;
            setText(target, target.source);
        }

        /// Changes the text of a file. What is known about those that import it does not count any more.
        void setText(Target& target, std::string text)
        {
            if (text == target.text)
                return;
            target.text = std::move(text);
            target.after.reset();
            _modules.change(target.canonical, target.text);
            for (auto const index: target.importers)
            {
                auto& importer = _targets.at(index);
                importer.before.reset();
                importer.after.reset();
                if (importer.step != Step::Done)
                    importer.step = Step::Open;
            }
        }

        /// @return The result for the old text of a file, with the modules as they are going to be.
        [[nodiscard]] CheckResult const& resultBefore(Target& target)
        {
            if (!target.before)
                target.before = std::move(_checker.check(target.source, target.path).front());
            return *target.before;
        }

        /// @return The same for its new text.
        [[nodiscard]] CheckResult const& resultAfter(Target& target)
        {
            if (target.text == target.source)
                return resultBefore(target);
            if (!target.after)
                target.after = std::move(_checker.check(target.text, target.path).front());
            return *target.after;
        }

        /// Corrects the texts until nothing changes.
        /// @return Whether that was reached. Otherwise nothing is to be written.
        [[nodiscard]] bool settle()
        {
            auto changed = std::filesystem::path {};
            for ([[maybe_unused]] auto const pass: std::views::iota(0, MostPasses))
            {
                changed.clear();
                for (auto& target: _targets)
                {
                    if (target.step != Step::Open)
                        continue;
                    auto corrected = frontend::correctText(target.text, resultAfter(target).diagnostics);
                    if (corrected.text == target.text)
                    {
                        target.step = Step::Settled;
                        continue;
                    }
                    target.changes.push_back(std::move(corrected.parts));
                    setText(target, std::move(corrected.text));
                    changed = target.path;
                }
                if (changed.empty())
                    return true;
            }
            for (auto const& target: _targets)
                if (target.text != target.source)
                    _outcome.failures.push_back(
                        { .kind = FixFailureKind::NotCorrected,
                          .path = target.path,
                          .message = std::format("after {} passes there was still something to correct in {}",
                                                 MostPasses,
                                                 frontend::pathForMessage(changed)) });
            return false;
        }

        /// Looks for files whose corrections are no gain, and leaves them as they are.
        /// @return Whether there is one.
        [[nodiscard]] bool refusesAny()
        {
            auto const known = _outcome.failures.size();
            for (auto& target: _targets)
            {
                if (target.step != Step::Settled)
                    continue;
                // Both see the new texts of the modules, so only the corrections of the file itself count.
                auto const objection =
                    target.text == target.source
                        ? std::nullopt
                        : objectionTo(resultBefore(target), resultAfter(target), target.changes);
                if (objection)
                    leave(target, FixFailureKind::NotCorrected, *objection);
                else
                    target.step = Step::Approved;
            }
            return _outcome.failures.size() > known;
        }

        /// Writes the files that have changed. One that cannot be written is left as it is.
        /// @return Whether there is one.
        [[nodiscard]] bool failsToWrite()
        {
            auto const known = _outcome.failures.size();
            for (auto& target: _targets)
            {
                // One that imports a file that was not written is open again.
                if (target.step != Step::Approved)
                    continue;
                if (target.text != target.source)
                {
                    if (auto const written = write(target); !written)
                    {
                        leave(target, FixFailureKind::NotWritten, written.error());
                        continue;
                    }
                    target.source = target.text;
                    _outcome.corrected.push_back(target.path);
                }
                target.step = Step::Done;
            }
            return _outcome.failures.size() > known;
        }

        /// Writes a file, unless it has another text than the one that was corrected.
        [[nodiscard]] std::expected<void, std::string> write(Target const& target) const
        {
            return _fs.readFile(target.path)
                .and_then([&](std::string const& now) {
                    return now == target.source ? std::expected<void, std::string> {}
                                                : std::unexpected { std::string {
                                                      "another program has changed it meanwhile" } };
                })
                .and_then([&] { return replaceContent(_fs, target.path, target.text); });
        }

        FileSystem const& _fs;
        ChangedModuleSource _modules;
        frontend::Checker _checker;
        std::vector<Target> _targets; ///< Each module is in front of the files that import it.
        FixOutcome _outcome;
    };
} // namespace

FixOutcome fixFiles(FileSystem const& fs, frontend::ModuleSource& modules, std::span<InputFile const> files)
{
    return Fixer { fs, modules, files }.run();
}

} // namespace endo::check
