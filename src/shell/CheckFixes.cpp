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

    /// An error, as far as it can be found again in a text with corrections.
    struct ErrorTrace
    {
        std::string message; ///< Without the numbers of lines.
        std::string place;   ///< The text that it is about.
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
        for (auto const& diagnostic: result.diagnostics)
        {
            if (diagnostic.severity != Severity::Error)
                continue;
            auto const start = lines.offsetOf(frontend::startOf(diagnostic.range));
            auto const end = lines.offsetOf(frontend::endOf(diagnostic.range));
            errors.push_back({ .message = withoutLines(diagnostic.message),
                               .place = result.source.substr(start, end - start) });
        }
        return errors;
    }

    /// @return The message of an error that a file has only since it was corrected; nothing if there is none.
    [[nodiscard]] std::optional<std::string> newError(CheckResult const& before, CheckResult const& after)
    {
        auto known = errorsOf(before);
        for (auto const& error: errorsOf(after))
        {
            // One that is left can say less than before, but then it is about the same name.
            auto same = std::ranges::find(known, error.message, &ErrorTrace::message);
            if (same == known.end())
                same = std::ranges::find(known, error.place, &ErrorTrace::place);
            if (same == known.end())
                return error.message;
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
    [[nodiscard]] std::optional<std::string> objectionTo(CheckResult const& before, CheckResult const& after)
    {
        auto const comments = commentsIn(after);
        if (!comments)
            return "the corrected text cannot be parsed";
        if (comments != commentsIn(before))
            return "a comment stands in what the correction replaces";
        if (auto const error = newError(before, after))
            return std::format("then it would have another error: {}", *error);
        if (before.tree && !after.tree)
            return "then it could not run any more";
        return std::nullopt;
    }

    /// Whether a file is corrected.
    enum class Correction : uint8_t
    {
        Done,    ///< It stays as it is from now on.
        Pending, ///< It gets its corrections.
    };

    /// A file that was asked for.
    struct Target
    {
        std::filesystem::path path;                  ///< As the user gave it.
        std::filesystem::path canonical;             ///< The path that tells it apart from others.
        typedtree::FileKind kind {};                 ///< As what it is checked.
        std::string source;                          ///< What the file has.
        std::string text;                            ///< What it is going to have.
        Correction correction = Correction::Pending; ///< Whether it is corrected.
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
            // If one file has to stay as it is, others can need something else. What has been written is in
            // front of it, so it does not depend on it.
            while (settle() && (refusesOne() || failsToWrite()))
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

            auto order = std::vector<std::filesystem::path> {};
            auto const place = [&](std::filesystem::path const& key) {
                if (!std::ranges::contains(order, key))
                    order.push_back(key);
            };
            auto names = std::map<std::string, std::filesystem::path> {};
            for (auto const& key: found | std::views::keys)
                names.emplace(frontend::pathForMessage(key), key);
            for (auto const& file: files)
            {
                auto const results = _checker.check(file.source, file.path);
                for (auto const& module: results | std::views::drop(1))
                {
                    auto const name = names.find(module.file);
                    if (name == names.end())
                        continue;
                    place(name->second);
                    if (found.at(name->second).kind != typedtree::FileKind::Module)
                        confused.insert(name->second);
                }
                place(_modules.canonical(file.path));
            }

            for (auto const& key: order)
            {
                auto& target = _targets.emplace_back(std::move(found.at(key)));
                if (confused.contains(key))
                    leave(
                        target,
                        FixFailureKind::NotCorrected,
                        "it is a module under one name and none under another, and these declare effects in "
                        "different ways");
            }
        }

        /// Leaves a file as it is. The others start from what they have in the file system.
        void leave(Target& target, FixFailureKind kind, std::string message)
        {
            target.correction = Correction::Done;
            _outcome.failures.push_back({ .kind = kind, .path = target.path, .message = std::move(message) });
            for (auto& each: _targets)
                setText(each, each.source);
        }

        void setText(Target& target, std::string text)
        {
            target.text = std::move(text);
            _modules.change(target.canonical, target.text);
        }

        [[nodiscard]] CheckResult check(Target const& target, std::string const& text)
        {
            return std::move(_checker.check(text, target.path).front());
        }

        /// Corrects the texts until nothing changes.
        /// @return Whether that was reached. Otherwise nothing is to be written.
        [[nodiscard]] bool settle()
        {
            auto changed = std::vector<std::filesystem::path> {};
            for ([[maybe_unused]] auto const pass: std::views::iota(0, MostPasses))
            {
                changed.clear();
                for (auto& target: _targets)
                {
                    if (target.correction == Correction::Done)
                        continue;
                    auto text = frontend::applyFixes(target.text, check(target, target.text).diagnostics);
                    if (text == target.text)
                        continue;
                    setText(target, std::move(text));
                    changed.push_back(target.path);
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
                                                 frontend::pathForMessage(changed.front())) });
            return false;
        }

        /// Looks for a file whose corrections are no gain.
        /// @return Whether there is one. It is left as it is.
        [[nodiscard]] bool refusesOne()
        {
            for (auto& target: _targets)
            {
                if (target.text == target.source)
                    continue;
                // Both see the new texts of the modules, so only the corrections of the file itself count.
                if (auto const objection =
                        objectionTo(check(target, target.source), check(target, target.text)))
                {
                    leave(target, FixFailureKind::NotCorrected, *objection);
                    return true;
                }
            }
            return false;
        }

        /// Writes the files that have changed, up to the first one that cannot be written.
        /// @return Whether there is one. It is left as it is.
        [[nodiscard]] bool failsToWrite()
        {
            for (auto& target: _targets)
            {
                if (target.text == target.source)
                    continue;
                auto const written =
                    _fs.readFile(target.path)
                        .and_then([&](std::string const& now) {
                            return now == target.source ? std::expected<void, std::string> {}
                                                        : std::unexpected { std::string {
                                                              "another program has changed it meanwhile" } };
                        })
                        .and_then([&] { return replaceContent(_fs, target.path, target.text); });
                if (!written)
                {
                    leave(target, FixFailureKind::NotWritten, written.error());
                    return true;
                }
                target.source = target.text;
                _outcome.corrected.push_back(target.path);
            }
            return false;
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
