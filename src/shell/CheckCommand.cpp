// SPDX-License-Identifier: Apache-2.0
#include "CheckCommand.hpp"
#include <shell/output/FileTypeStyle.hpp>

#include <core/tui/Theme.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <ostream>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include "CheckFixes.hpp"
#include "CheckSignatures.hpp"
#include "ModuleFolders.hpp"
#include "SourceFolder.hpp"
#include <frontend/Diagnostic.hpp>
#include <frontend/Utf8.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/NotChecked.hpp>
#include <frontend/check/NotLowered.hpp>
#include <frontend/syntax/Parser.hpp>
#include <nlohmann/json.hpp>
#include <typedtree/Text.hpp>
#include <typedtree/Tree.hpp>
#include <verifier/Proofs.hpp>

namespace endo::check
{

using core::platform::FileSystem;
using frontend::CheckResult;
using frontend::Diagnostic;
using frontend::EffectChecks;
using frontend::EffectUse;
using frontend::NotSupported;
using frontend::Severity;
using frontend::SourceRange;
using frontend::Waiting;
using frontend::WaitingKind;

namespace
{
    /// The exit status for wrong usage, files that cannot be read and output that cannot be written.
    constexpr auto ExitUsage = 2;

    // {{{ Arguments

    /// What the command prints. The options for all but the first exclude each other.
    enum class Output : uint8_t
    {
        Summary, ///< Errors and a summary.
        Json,    ///< One JSON object.
        Tree,    ///< The typed tree of one file.
    };

    /// Whether the user asks for the help instead.
    enum class Help : uint8_t
    {
        No,
        Yes,
    };

    /// Whether the files are corrected first.
    enum class Fix : uint8_t
    {
        No,
        Yes,
    };

    /// Whether a solver is asked about the places that need a proof.
    enum class Prove : uint8_t
    {
        No,
        Yes,
    };

    /// Whether the signatures of the modules are written.
    enum class Signatures : uint8_t
    {
        No,
        Yes,
    };

    /// The arguments.
    struct CheckOptions
    {
        std::vector<std::filesystem::path> paths;       ///< The files and folders.
        std::vector<std::filesystem::path> modulePaths; ///< The folders of `--module-path`.
        std::set<Output> outputs;                       ///< What was asked for, instead of the summary.
        Fix fix {};                                     ///< Whether to correct the files.
        Signatures signatures {};                       ///< Whether to write signatures.
        Prove prove {};                                 ///< Whether to prove that nothing can fail.
        std::string solver;                             ///< The name of the solver; empty for the first one.
        Help help {};                                   ///< Whether the help was asked for.

        /// @return What to print.
        [[nodiscard]] Output output() const { return outputs.empty() ? Output::Summary : *outputs.begin(); }
    };

    /// An option of the command.
    struct OptionDef
    {
        std::string_view name;      ///< Its name.
        std::string_view shortName; ///< Another name; empty if it has none.
        std::string_view value;     ///< What its value is called in the help; empty if it takes none.
        std::string_view help;      ///< What it does.
        void (*apply)(CheckOptions& options, std::string_view value); ///< Notes that it was given.
    };

    constexpr auto OptionDefs = std::to_array<OptionDef>({
        { .name = "--module-path",
          .shortName = {},
          .value = "DIR",
          .help = "Look for modules in DIR too; can be given several times",
          .apply = [](CheckOptions& options,
                      std::string_view value) { options.modulePaths.emplace_back(value); } },
        { .name = "--fix",
          .shortName = {},
          .value = {},
          .help = "Write into the files what corrects their 'uses', then report what is left",
          .apply = [](CheckOptions& options, std::string_view) { options.fix = Fix::Yes; } },
        { .name = "--signatures",
          .shortName = {},
          .value = {},
          .help =
              "Write for each module Tools.endo what it offers and which effects that has into Tools.endoi",
          .apply = [](CheckOptions& options, std::string_view) { options.signatures = Signatures::Yes; } },
        { .name = "--prove",
          .shortName = {},
          .value = {},
          .help = "Prove that no check can fail while the files run; what is not proven is an error",
          .apply = [](CheckOptions& options, std::string_view) { options.prove = Prove::Yes; } },
        { .name = "--solver",
          .shortName = {},
          .value = "NAME",
          .help = "Ask this solver for the proofs, see below",
          .apply = [](CheckOptions& options, std::string_view value) { options.solver = value; } },
        { .name = "--json",
          .shortName = {},
          .value = {},
          .help = "Print one JSON object with all results instead of text",
          .apply = [](CheckOptions& options, std::string_view) { options.outputs.insert(Output::Json); } },
        { .name = "--tree",
          .shortName = {},
          .value = {},
          .help = "Print the typed tree of the file, of which there must be exactly one",
          .apply = [](CheckOptions& options, std::string_view) { options.outputs.insert(Output::Tree); } },
        { .name = "--help",
          .shortName = "-h",
          .value = {},
          .help = "Show this help message",
          .apply = [](CheckOptions& options, std::string_view) { options.help = Help::Yes; } },
    });

    /// @param args The arguments behind `endo check`.
    /// @return What they ask for, or what is wrong with one of them.
    [[nodiscard]] std::expected<CheckOptions, std::string> parseOptions(std::span<char const* const> args)
    {
        auto options = CheckOptions {};
        auto const defs = std::span { OptionDefs };
        while (!args.empty())
        {
            auto const argument = std::string_view { args.front() };
            args = args.subspan(1);
            if (!argument.starts_with('-'))
            {
                options.paths.emplace_back(argument);
                continue;
            }

            auto const equals = argument.find('=');
            auto const name = argument.substr(0, equals);
            auto const hasValue = equals != std::string_view::npos;
            auto const def = std::ranges::find_if(
                defs, [&](OptionDef const& each) { return each.name == name || each.shortName == name; });
            if (name.empty() || def == defs.end() || (hasValue && def->value.empty()))
                return std::unexpected(std::format("unknown option '{}'", argument));

            auto value = hasValue ? argument.substr(equals + 1) : std::string_view {};
            if (!def->value.empty() && !hasValue && !args.empty())
            {
                value = args.front();
                args = args.subspan(1);
            }
            if (!def->value.empty() && value.empty())
                return std::unexpected(std::format("'{}' needs a value", def->name));
            if (value.starts_with("--"))
                return std::unexpected(
                    std::format("'{}' needs a value, but '{}' looks like an option", def->name, value));
            def->apply(options, value);
        }
        return options;
    }

    /// What a file is called that is no module.
    struct OtherKind
    {
        typedtree::FileKind kind {}; ///< What it is.
        std::string_view name;       ///< Its name for the user.
    };

    constexpr auto OtherKinds = std::to_array<OtherKind>({
        { .kind = typedtree::FileKind::Script, .name = "script" },
        { .kind = typedtree::FileKind::Session, .name = "session file" },
    });

    /// @return Why a file or folder can have no signatures; nothing if it can.
    [[nodiscard]] std::optional<std::string> whyNoSignatures(FileSystem const& fs,
                                                             std::filesystem::path const& path)
    {
        auto const kinds = std::span { OtherKinds };
        auto const other = std::ranges::find(kinds, frontend::fileKindOf(path), &OtherKind::kind);
        if (other == kinds.end() || fs.isDirectory(path))
            return std::nullopt;
        auto name = path.filename();
        if (name.extension() == frontend::EndoExtension)
            name.replace_extension();
        return std::format(
            "'{}' is a {}, and has no signatures", frontend::pathForMessage(name), other->name);
    }

    /// @return The solver that the options name, or null if there is none of that name.
    [[nodiscard]] SolverChoice const* chosenSolver(CheckOptions const& options,
                                                   std::span<SolverChoice const> solvers)
    {
        auto const chosen = options.solver.empty()
                                ? solvers.begin()
                                : std::ranges::find(solvers, options.solver, &SolverChoice::name);
        return chosen == solvers.end() ? nullptr : &*chosen;
    }

    /// @return The options, or what is wrong with them together.
    [[nodiscard]] std::expected<CheckOptions, std::string> validateOptions(
        CheckOptions options, FileSystem const& fs, std::span<SolverChoice const> solvers)
    {
        if (options.help == Help::Yes)
            return options;
        if (options.outputs.size() > 1)
            return std::unexpected("'--json' and '--tree' exclude each other");
        auto const isWriting = options.fix == Fix::Yes || options.signatures == Signatures::Yes;
        if (isWriting && options.output() != Output::Summary)
            return std::unexpected(std::format("'{}' and '{}' exclude each other",
                                               options.fix == Fix::Yes ? "--fix" : "--signatures",
                                               options.output() == Output::Json ? "--json" : "--tree"));
        if (!options.solver.empty() && options.prove == Prove::No)
            return std::unexpected("'--solver' needs '--prove'");
        if (!options.solver.empty() && chosenSolver(options, solvers) == nullptr)
        {
            auto names = std::string {};
            for (auto const& each: solvers)
                names += std::format("{}'{}'", names.empty() ? "" : ", ", each.name);
            return std::unexpected(std::format("there is no solver '{}', only {}", options.solver, names));
        }
        if (options.paths.empty())
            return std::unexpected("no file or folder is given");
        if (options.output() == Output::Tree
            && (options.paths.size() != 1 || fs.isDirectory(options.paths.front())))
            return std::unexpected("'--tree' needs exactly one file");
        if (options.signatures == Signatures::Yes)
            for (auto const& path: options.paths)
                if (auto const reason = whyNoSignatures(fs, path))
                    return std::unexpected(*reason);
        return options;
    }

    /// @return The text for `--help`.
    [[nodiscard]] std::string helpText(std::span<SolverChoice const> solvers)
    {
        auto text = std::string {
            "Usage: endo check [OPTIONS] FILE...\n"
            "\n"
            "Checks programs without running them. Only --fix changes them, and only those that are\n"
            "given: a module that they import is named instead.\n"
            "FILE can be a folder: then every .endo file in it and below is checked, except in hidden\n"
            "folders and in those named build or node_modules.\n"
            "\n"
            "Options:\n"
        };
        for (auto const& def: OptionDefs)
        {
            auto const names = std::format("{}{}{}{}{}",
                                           def.shortName,
                                           def.shortName.empty() ? "" : ", ",
                                           def.name,
                                           def.value.empty() ? "" : "=",
                                           def.value);
            text += std::format("  {:<18} {}\n", names, def.help);
        }
        if (!solvers.empty())
            text += "\nSolvers, of which the first one is asked without --solver:\n";
        for (auto const& each: solvers)
            text += std::format("  {:<18} {}\n", each.name, each.help);
        text += "\n"
                "Modules are looked for next to the file that imports them, then in the folders of\n"
                "--module-path, then in ~/.config/endo/modules, then among those that come with Endo.\n"
                "\n"
                "Exit status: 0 without errors; 1 with errors, also if an imported module cannot be read,\n"
                "--tree finds no tree or --fix finds no good correction;\n"
                "2 for wrong usage, for a FILE that cannot be read or, with --fix, written, for\n"
                "signatures that cannot be written, or if the output cannot be written.\n"
                "\n"
                "To run a script named check in the current folder, write: endo ./check\n";
        return text;
    }

    // }}}
    // {{{ Files

    /// @return An error about a whole file or folder.
    [[nodiscard]] Diagnostic failure(std::string message, std::filesystem::path const& path)
    {
        return { .severity = Severity::Error,
                 .message = std::move(message),
                 .file = frontend::pathForMessage(path),
                 .range = {},
                 .hint = {} };
    }

    /// Searches a folder.
    /// @param signatures With Yes, only modules are looked for.
    /// @param leadingOut Receives the links that lead out of it.
    /// @return The files with Endo source in it and below, in order, or why there are none.
    [[nodiscard]] std::expected<std::vector<std::filesystem::path>, Diagnostic> filesBelow(
        FileSystem const& fs,
        std::filesystem::path const& root,
        Signatures signatures,
        std::set<std::filesystem::path>& leadingOut)
    {
        auto found = findSourceFiles(fs, root, SearchedFolders::Source);
        if (!found)
            return std::unexpected(failure("cannot read this folder", found.error().folder));
        leadingOut.insert(found->leadingOut.begin(), found->leadingOut.end());
        if (signatures == Signatures::Yes)
            std::erase_if(found->files, [](std::filesystem::path const& file) {
                return frontend::fileKindOf(file) != typedtree::FileKind::Module;
            });
        if (found->files.empty())
            return std::unexpected(failure(signatures == Signatures::Yes
                                               ? "there is no module in this folder"
                                               : "there is no .endo file in this folder",
                                           root));
        return std::move(found->files);
    }

    /// Reads the files.
    /// @param paths The files and folders that were asked for.
    /// @param signatures With Yes, only the modules in a folder count.
    /// @param leadingOut Receives the links that lead out of the folders.
    /// @return The files, or an error for each path that is of no use.
    [[nodiscard]] std::expected<std::vector<InputFile>, std::vector<Diagnostic>> readFiles(
        FileSystem const& fs,
        std::span<std::filesystem::path const> paths,
        Signatures signatures,
        std::set<std::filesystem::path>& leadingOut)
    {
        auto inputs = std::vector<InputFile> {};
        auto failures = std::vector<Diagnostic> {};
        for (auto const& path: paths)
        {
            auto files =
                fs.isDirectory(path) ? filesBelow(fs, path, signatures, leadingOut) : std::vector { path };
            if (!files)
            {
                failures.push_back(std::move(files.error()));
                continue;
            }
            for (auto& file: *files)
            {
                auto source = fs.readFile(file);
                if (source)
                    inputs.push_back({ .path = std::move(file), .source = std::move(*source) });
                else
                    failures.push_back(failure("cannot read this file", file));
            }
        }
        if (!failures.empty())
            return std::unexpected(std::move(failures));
        return inputs;
    }

    // }}}
    // {{{ Results

    /// Why a file was checked.
    enum class Origin : uint8_t
    {
        Asked,    ///< The user asked for it.
        Imported, ///< Only since another file imports it.
    };

    /// Whether a list for a file has all that there is.
    enum class Extent : uint8_t
    {
        All,  ///< Yes: if it is empty, there is nothing.
        Part, ///< No, there can be more.
    };

    /// All that came out for one file, over all programs that it belongs to.
    struct Report
    {
        Origin origin {}; ///< Why it was checked.
        /// The result. Its name is the one that the user gave, and its lists are those of all programs.
        CheckResult result;
        std::set<std::string> modules; ///< As which modules programs know it, see CheckResult::module.
        Extent proofs {};              ///< For duties(). They are in the tree, and not every file has one.
        Extent support {}; ///< For what is not supported yet, which is found only after all errors are gone.
        Extent text {};    ///< For the clauses and manual resources, which need text that can be parsed.
        /// For the effects, and for the loops and functions that wait for a proof. Without EffectChecks::On,
        /// nobody has looked for them.
        Extent effects {};
        EffectChecks checks {};  ///< Whether effects were checked.
        Extent imports {};       ///< Whether all modules that it imports were checked.
        std::size_t proven = 0;  ///< How many of duties() a solver has proven.
        std::size_t assumed = 0; ///< How many of the others are an `assume`, which needs no proof.

        /// @return How many diagnostics have the severity.
        [[nodiscard]] std::size_t count(Severity severity) const
        {
            return static_cast<std::size_t>(
                std::ranges::count(result.diagnostics, severity, &Diagnostic::severity));
        }

        /// @return The places that need a proof; none if the file has no tree.
        [[nodiscard]] std::vector<typedtree::Mark> duties() const
        {
            auto const needsProof = [](typedtree::Mark const& mark) {
                return mark.kind != typedtree::MarkKind::Known;
            };
            return (result.tree ? result.tree->marks() : std::span<typedtree::Mark const> {})
                   | std::views::filter(needsProof) | std::ranges::to<std::vector>();
        }
    };

    /// @return What is not supported, as `commands`.
    [[nodiscard]] std::string_view kindOf(NotSupported const& entry)
    {
        return std::string_view { entry.what }.substr(frontend::NotLoweredPrefix.size());
    }

    /// The results for one file, one for each program that it belongs to.
    struct FileResults
    {
        /// A result.
        struct Entry
        {
            typedtree::FileKind
                kind {};        ///< As what it was checked; a link can have another name than the file.
            Origin origin {};   ///< Whether it was checked for itself.
            CheckResult result; ///< What came out.
        };

        Origin origin {};           ///< Why it was checked.
        std::string name;           ///< The first name that the user gave, or its whole path.
        std::vector<Entry> entries; ///< The results, in the order in which they came.
    };

    /// @return Whether the whole text can be parsed.
    [[nodiscard]] bool canBeParsed(CheckResult const& result)
    {
        auto rest = std::string_view { result.source };
        while (!rest.empty())
        {
            auto const character = frontend::firstCharacterOf(rest);
            if (character.value == frontend::ReplacementCharacter && character.length == 1)
                return false;
            rest.remove_prefix(character.length);
        }
        auto diagnostics = frontend::Diagnostics { result.file };
        std::ignore = frontend::syntax::parse(result.source, result.file, diagnostics);
        return !diagnostics.hasErrors();
    }

    /// Adds the diagnostics of a further result for the same file, except those that were reported before.
    class DiagnosticMerger
    {
      public:
        /// @param report Receives the diagnostics; must outlive this object.
        explicit DiagnosticMerger(std::vector<Diagnostic>& report): _report { report } {}

        /// @param kind As what the file was checked.
        /// @param diagnostics What was found.
        void add(typedtree::FileKind kind, std::vector<Diagnostic> diagnostics)
        {
            auto const places = _places;
            auto const messages = _messages;
            auto isNews = false;
            for (auto& diagnostic: diagnostics)
            {
                // A note belongs to what stands in front of it.
                if (diagnostic.severity != Severity::Note)
                {
                    auto place = Place { kind, diagnostic.severity, diagnostic.range };
                    auto message = Message { diagnostic.severity, diagnostic.range, diagnostic.message };
                    isNews = !places.contains(place) && !messages.contains(message);
                    _places.insert(place);
                    _messages.insert(std::move(message));
                }
                if (isNews)
                    _report.push_back(std::move(diagnostic));
            }
        }

      private:
        /// For the same kind of file the place decides: names of types in a message differ between programs.
        using Place = std::tuple<typedtree::FileKind, Severity, SourceRange>;
        /// For different kinds the messages at one place can be about different things.
        using Message = std::tuple<Severity, SourceRange, std::string>;

        std::vector<Diagnostic>& _report;
        std::set<Place> _places;
        std::set<Message> _messages;
    };

    /// Orders diagnostics by their places. The checker reports them step by step: names before types.
    void sortByPlace(std::vector<Diagnostic>& diagnostics)
    {
        auto placed = std::vector<std::pair<SourceRange, Diagnostic>> {};
        for (auto& diagnostic: diagnostics)
        {
            // A note stays behind what it belongs to.
            auto const isNote = diagnostic.severity == Severity::Note && !placed.empty();
            auto const place = isNote ? placed.back().first : diagnostic.range;
            placed.emplace_back(place, std::move(diagnostic));
        }
        std::ranges::stable_sort(placed, {}, &std::pair<SourceRange, Diagnostic>::first);
        diagnostics.clear();
        for (auto& [_, diagnostic]: placed)
            diagnostics.push_back(std::move(diagnostic));
    }

    /// Adds what a list does not have yet.
    template <typename Entry>
    void merge(std::vector<Entry>& all, std::vector<Entry> more)
    {
        // Not std::ranges::contains: with clang, Microsoft's library does not compile it for SourceRange.
        for (auto& entry: more)
            if (std::ranges::none_of(all, [&](Entry const& known) { return known == entry; }))
                all.push_back(std::move(entry));
    }

    /// Puts the results for a file together. `effects` tells whether effects were checked. The order in which
    /// they came does not matter for the lists.
    [[nodiscard]] Report reportOf(FileResults file, EffectChecks effects)
    {
        // What was checked for itself comes first among those of its kind: that is the whole result.
        std::ranges::stable_sort(file.entries, {}, [](FileResults::Entry const& entry) {
            return std::pair { entry.kind, entry.origin };
        });

        auto report = Report { .origin = file.origin, .result = {}, .checks = effects };
        auto& whole = report.result;
        whole.file = std::move(file.name);
        auto diagnostics = DiagnosticMerger { whole.diagnostics };
        for (auto& [kind, origin, result]: file.entries)
        {
            if (!result.module.empty())
                report.modules.insert(result.module);
            if (!result.tree)
                report.proofs = Extent::Part;
            if (!result.tree && result.notSupported.empty())
                report.support = Extent::Part;
            if (!whole.tree || (result.tree && result.tree->marks().size() > whole.tree->marks().size()))
                whole.tree = std::move(result.tree);
            if (!result.effects)
                report.effects = Extent::Part;
            else if (!whole.effects)
                whole.effects = result.effects;
            merge(whole.waiting, std::move(result.waiting));
            merge(whole.notSupported, std::move(result.notSupported));
            merge(whole.manualResources, std::move(result.manualResources));
            merge(whole.unlimitedEffects, std::move(result.unlimitedEffects));
            diagnostics.add(kind, std::move(result.diagnostics));
            whole.source = std::move(result.source);
        }
        for (auto& diagnostic: whole.diagnostics)
            diagnostic.file = whole.file;
        sortByPlace(whole.diagnostics);
        std::ranges::stable_sort(whole.waiting, {}, &Waiting::range);
        std::ranges::stable_sort(whole.notSupported, {}, &NotSupported::range);
        std::ranges::sort(whole.unlimitedEffects);
        std::ranges::sort(whole.manualResources);
        if (report.count(Severity::Error) > 0 && !canBeParsed(whole))
            report.text = Extent::Part;
        return report;
    }

    /// Notes which modules a check asks for, so that those without a result are known.
    class RecordingModuleSource final: public frontend::ModuleSource
    {
      public:
        /// @param source Finds the modules; must outlive this object.
        explicit RecordingModuleSource(frontend::ModuleSource& source): _source { source } {}

        [[nodiscard]] std::expected<frontend::LoadedModule, frontend::ImportError> load(
            std::string_view moduleName, std::filesystem::path const& importer) override
        {
            auto loaded = _source.load(moduleName, importer);
            auto const path = loaded ? std::optional { loaded->path } : std::nullopt;
            _imports.emplace(canonical(importer), path);
            return loaded;
        }

        [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
        {
            return _source.canonical(path);
        }

        void forgetFiles() override { _source.forgetFiles(); }

        /// @param isChecked Tells of the canonical path of a module whether there is a result for it.
        /// @return The files that import a module without one: it is missing, cannot be read, or its name is
        ///         taken by another one.
        template <typename Predicate>
        [[nodiscard]] std::set<std::filesystem::path> incompleteImporters(Predicate const& isChecked) const
        {
            auto importers = std::set<std::filesystem::path> {};
            for (auto const& [importer, module]: _imports)
                if (!module || !isChecked(*module))
                    importers.insert(importer);
            return importers;
        }

      private:
        frontend::ModuleSource& _source;
        /// Each file with a module that it imports; that is nothing if it could not be loaded.
        std::set<std::pair<std::filesystem::path, std::optional<std::filesystem::path>>> _imports;
    };

    /// Checks the files and the modules that they need.
    /// @return A report on each file that was asked for, in their order, followed by those on other modules.
    [[nodiscard]] std::vector<Report> checkFiles(frontend::ModuleSource& source,
                                                 std::vector<InputFile> inputs,
                                                 EffectChecks effects)
    {
        auto modules = RecordingModuleSource { source };

        // A module has its canonical path as name. The user can have asked for it too, by another path.
        auto const keyOf = [&](InputFile const& input) {
            return frontend::pathForMessage(modules.canonical(input.path));
        };
        auto files = std::vector<FileResults> {};
        auto places = std::map<std::string, std::size_t> {};
        auto const fileFor = [&](std::string const& key, Origin origin, std::string name) -> FileResults& {
            auto const [place, isNew] = places.try_emplace(key, files.size());
            if (isNew)
                files.push_back({ .origin = origin, .name = std::move(name), .entries = {} });
            return files.at(place->second);
        };
        for (auto const& input: inputs)
            fileFor(keyOf(input), Origin::Asked, frontend::pathForMessage(input.path));

        auto checker = frontend::Checker { frontend::builtInLibrary().catalogue, modules, effects };
        for (auto& input: inputs)
        {
            for (auto& result: checker.check(std::move(input.source), input.path))
            {
                auto const isInput = result.module.empty();
                auto const key = isInput ? keyOf(input) : result.file;
                auto& file = fileFor(key, Origin::Imported, key);
                file.entries.push_back(
                    { .kind = isInput ? frontend::fileKindOf(input.path) : typedtree::FileKind::Module,
                      .origin = isInput ? Origin::Asked : Origin::Imported,
                      .result = std::move(result) });
            }
        }
        auto const isChecked = [&](std::filesystem::path const& module) {
            return places.contains(frontend::pathForMessage(module));
        };
        auto reports =
            files | std::views::as_rvalue
            | std::views::transform([&](FileResults file) { return reportOf(std::move(file), effects); })
            | std::ranges::to<std::vector>();
        for (auto const& importer: modules.incompleteImporters(isChecked))
            reports.at(places.at(frontend::pathForMessage(importer))).imports = Extent::Part;
        return reports;
    }

    // }}}
    // {{{ Text

    /// How much of a line gets a style.
    enum class Styled : uint8_t
    {
        Start, ///< Only what it starts with.
        Line,  ///< All of it.
    };

    /// How a line of formatDiagnostic() behind the first one is colored.
    struct LineStyle
    {
        std::string_view start; ///< What the line starts with.
        core::tui::Style style; ///< The style.
        Styled styled {};       ///< What gets it.
    };

    /// @return The style of the word that opens a diagnostic.
    [[nodiscard]] core::tui::Style styleOf(Severity severity, core::tui::ColorPalette const& colors)
    {
        switch (severity)
        {
            case Severity::Error: return { .fg = colors.error, .bold = true };
            case Severity::Warning: return { .fg = colors.warning, .bold = true };
            case Severity::Note: return { .fg = colors.info, .bold = true };
        }
        return {};
    }

    /// @param text What formatDiagnostic() returns.
    /// @return The same with colors.
    [[nodiscard]] std::string colored(std::string_view text, Severity severity)
    {
        auto const theme = core::tui::darkTheme();
        auto const muted = core::tui::Style { .fg = theme.colors.textMuted };
        auto const main = styleOf(severity, theme.colors);
        auto const lineStyles = std::to_array<LineStyle>({
            { .start = "  --> ", .style = muted, .styled = Styled::Start },
            { .start = "  | ", .style = muted, .styled = Styled::Start },
            { .start = "  fix:",
              .style = { .fg = theme.colors.info, .bold = true },
              .styled = Styled::Start },
            { .start = "    ", .style = main, .styled = Styled::Line },
        });
        auto const styles = std::span { lineStyles };

        auto result = std::string {};
        auto const add = [&](std::string_view line, std::size_t length, core::tui::Style const& style) {
            result += std::format(
                "{}{}\033[m{}\n", sgrSequence(style), line.substr(0, length), line.substr(length));
        };

        // The first line opens with the severity and a colon.
        auto const firstEnd = text.find('\n');
        add(text.substr(0, firstEnd), text.find(':'), main);
        text.remove_prefix(firstEnd + 1);
        while (!text.empty())
        {
            auto const end = text.find('\n');
            auto const line = text.substr(0, end);
            text.remove_prefix(end + 1);
            auto const found = std::ranges::find_if(
                styles, [&](LineStyle const& each) { return line.starts_with(each.start); });
            if (found != styles.end())
                add(line, found->styled == Styled::Line ? line.size() : found->start.size(), found->style);
            else
                result += std::format("{}\n", line);
        }
        return result;
    }

    /// Prints a diagnostic.
    /// @param source The text of its file.
    void print(std::ostream& err, Diagnostic const& diagnostic, std::string_view source, ErrorStyle style)
    {
        auto const text = frontend::formatDiagnostic(diagnostic, source);
        err << (style == ErrorStyle::Colored ? colored(text, diagnostic.severity) : text);
    }

    /// Prints what was found in the files.
    void printDiagnostics(std::ostream& err, std::span<Report const> reports, ErrorStyle style)
    {
        for (auto const& report: reports)
            for (auto const& diagnostic: report.result.diagnostics)
                print(err, diagnostic, report.result.source, style);
    }

    /// @return The number with the word for one or several.
    [[nodiscard]] std::string counted(std::size_t count, std::string_view one, std::string_view several)
    {
        return std::format("{}{}", count, count == 1 ? one : several);
    }

    /// Words for one and for several.
    struct Words
    {
        std::string_view one;     ///< What stands behind the number 1.
        std::string_view several; ///< What stands behind another number.

        /// @return The number with its word.
        [[nodiscard]] std::string with(std::size_t count) const { return counted(count, one, several); }
    };

    /// @return The sum of what `count` finds in the reports.
    template <typename Count>
    [[nodiscard]] std::size_t sumOf(std::span<Report const> reports, Count const& count)
    {
        auto sum = std::size_t { 0 };
        for (auto const& report: reports)
            sum += count(report);
        return sum;
    }

    /// What the summary knows about something.
    struct Known
    {
        std::string all;     ///< The text if that is all there is; empty if there is nothing.
        std::string atLeast; ///< The text if there can be more.
    };

    /// @param words What stands behind the number.
    /// @param count Counts in a report.
    /// @return The sum over the reports.
    template <typename Count>
    [[nodiscard]] Known numberOf(std::span<Report const> reports, Words const& words, Count const& count)
    {
        auto const sum = sumOf(reports, count);
        if (sum == 0)
            return { .all = {}, .atLeast = "number unknown" };
        return { .all = words.with(sum), .atLeast = "at least " + words.with(sum) };
    }

    /// @return What is not supported yet, by name: the checker reports only the first place of each kind in a
    ///         file, so there is no number of places.
    [[nodiscard]] Known kindsNotSupported(std::span<Report const> reports)
    {
        auto files = std::map<std::string_view, std::size_t> {};
        for (auto const& report: reports)
            for (auto const& entry: report.result.notSupported)
                ++files[kindOf(entry)];
        auto text = std::string {};
        for (auto const& [kind, count]: files)
            text += std::format("{}{}{}",
                                text.empty() ? "" : ", ",
                                kind,
                                count == 1 ? "" : std::format(" ({} files)", count));
        if (text.empty())
            return { .all = {}, .atLeast = "unknown" };
        // The checker does not look inside of what is not supported.
        text += "; there may be more inside them";
        return { .all = text, .atLeast = text };
    }

    /// @return Whether everything that needs the types is known, or missing for another reason than an error.
    [[nodiscard]] bool areTypesKnown(Report const& report)
    {
        return report.support == Extent::All;
    }

    /// @return Whether everything that stands in the text is known, with that of the modules it imports.
    [[nodiscard]] bool isTextKnown(Report const& report)
    {
        return report.text == Extent::All && report.imports == Extent::All;
    }

    /// @return Whether the effects are known, and what ends.
    [[nodiscard]] bool areEffectsKnown(Report const& report)
    {
        return report.effects == Extent::All && report.imports == Extent::All;
    }

    /// @return What waits for a proof: clauses, and loops and functions with a measure.
    [[nodiscard]] Known waitingIn(std::span<Report const> reports)
    {
        struct Row
        {
            WaitingKind kind {};
            Words words;
        };

        constexpr auto Rows = std::to_array<Row>({
            { .kind = WaitingKind::Clause, .words = { .one = " clause", .several = " clauses" } },
            { .kind = WaitingKind::Ending,
              .words = { .one = " loop or recursion", .several = " loops or recursions" } },
        });
        auto text = std::string {};
        for (auto const& [kind, words]: Rows)
        {
            auto const count = sumOf(reports, [&](Report const& report) {
                return static_cast<std::size_t>(
                    std::ranges::count(report.result.waiting, kind, &Waiting::kind));
            });
            if (count > 0)
                text += std::format("{}{}", text.empty() ? "" : ", ", words.with(count));
        }
        if (text.empty())
            return { .all = {}, .atLeast = "number unknown" };
        return { .all = text, .atLeast = "at least " + text };
    }

    /// @return A line for each loop and function that waits for a proof: a number alone would not say where
    /// to
    ///         look.
    [[nodiscard]] std::string waitingPlaces(std::span<Report const> reports)
    {
        auto text = std::string {};
        for (auto const& report: reports)
            for (auto const& entry: report.result.waiting)
                if (entry.kind == WaitingKind::Ending)
                    text += std::format("  {}:{}:{}: whether {} ends\n",
                                        report.result.file,
                                        entry.range.line,
                                        entry.range.column,
                                        entry.name.empty() ? "this loop" : std::format("'{}'", entry.name));
        return text;
    }

    /// @return How many files declare or have an effect.
    template <typedtree::Effect Which>
    [[nodiscard]] Known filesWith(std::span<Report const> reports)
    {
        auto const name = typedtree::toString(typedtree::EffectSet { Which });
        auto const one = std::format(" file uses {}", name);
        auto const several = std::format(" files use {}", name);
        return numberOf(reports, { .one = one, .several = several }, [](Report const& report) {
            return std::ranges::contains(report.result.unlimitedEffects, Which, &EffectUse::effect)
                       ? std::size_t { 1 }
                       : std::size_t { 0 };
        });
    }

    /// What `endo check` does not look at while effects are not checked, so that a report without errors does
    /// not promise it. It does not depend on what a file declares: who leaves out a `uses` would get no hint
    /// otherwise. It goes with EffectChecks, as do its line in the summary and its field in the JSON.
    constexpr auto NeverChecked =
        std::to_array<std::string_view>({ "effects (uses)", "whether loops and recursion end" });

    /// Something that the summary has a line about. That is missing only if there is nothing to say.
    struct SummaryLine
    {
        std::string_view label;                          ///< What the line starts with.
        std::string_view name;                           ///< What is counted, for a line about several.
        Known (*known)(std::span<Report const> reports); ///< What is known.
        bool (*isKnown)(Report const& report);           ///< Whether no error of a file hides anything.
        /// What stands behind a number of files that lack something without an error; empty if none does.
        Words others;
        /// What stands below the line; null if nothing does.
        std::string (*places)(std::span<Report const> reports);
        EffectChecks needed {}; ///< With On, there is no such line unless effects are checked.
    };

    constexpr auto SummaryLines = std::to_array<SummaryLine>({
        { .label = "proven",
          .name = "places that are proven",
          .known =
              [](std::span<Report const> reports) {
                  return numberOf(reports,
                                  { .one = " place cannot fail", .several = " places cannot fail" },
                                  [](Report const& report) { return report.proven; });
              },
          // Without '--prove', there are none in any file, whatever errors it has.
          .isKnown = [](Report const&) { return true; },
          .others = {},
          .places = nullptr,
          .needed = {} },
        { .label = "not verified",
          .name = "places to prove",
          .known =
              [](std::span<Report const> reports) {
                  return numberOf(
                      reports,
                      { .one = " place still needs a proof", .several = " places still need a proof" },
                      [](Report const& report) {
                          return report.duties().size() - report.proven - report.assumed;
                      });
              },
          .isKnown = areTypesKnown,
          .others = { .one = " file has no tree yet", .several = " files have no tree yet" },
          .places = nullptr,
          .needed = {} },
        { .label = "assumed",
          .name = "what is assumed",
          .known =
              [](std::span<Report const> reports) {
                  return numberOf(reports,
                                  { .one = " 'assume' is checked only when the program runs",
                                    .several = " 'assume' lines are checked only when the program runs" },
                                  [](Report const& report) { return report.assumed; });
              },
          .isKnown = [](Report const&) { return true; },
          .others = {},
          .places = nullptr,
          .needed = {} },
        { .label = "not supported yet",
          .name = "kinds not supported yet",
          .known = kindsNotSupported,
          .isKnown = areTypesKnown,
          .others = {},
          .places = nullptr,
          .needed = {} },
        { .label = "waiting for a proof",
          .name = "what waits for a proof",
          .known = waitingIn,
          // Without the checks, the last line of the summary says that nobody looks for loops.
          .isKnown =
              [](Report const& report) {
                  return isTextKnown(report)
                         && (report.checks == EffectChecks::Off || report.effects == Extent::All);
              },
          .others = {},
          .places = waitingPlaces,
          .needed = {} },
        { .label = "may do anything",
          .name = "what may do anything",
          .known = filesWith<typedtree::Effect::Process>,
          .isKnown = areEffectsKnown,
          .others = {},
          .places = nullptr,
          .needed = EffectChecks::On },
        { .label = "may never finish",
          .name = "what may never finish",
          .known = filesWith<typedtree::Effect::Diverge>,
          .isKnown = areEffectsKnown,
          .others = {},
          .places = nullptr,
          .needed = EffectChecks::On },
        { .label = "manual resources",
          .name = "manual resources",
          .known =
              [](std::span<Report const> reports) {
                  return numberOf(
                      reports, {}, [](Report const& report) { return report.result.manualResources.size(); });
              },
          .isKnown = isTextKnown,
          .others = {},
          .places = nullptr,
          .needed = {} },
    });

    /// What can be said about a SummaryLine.
    struct Finding
    {
        SummaryLine line;            ///< The line.
        Known known;                 ///< What is known.
        std::string places;          ///< What stands below the line.
        std::size_t withErrors = 0;  ///< How many files have an error, if errors hide something.
        std::size_t withoutTree = 0; ///< How many files have no tree without an error, if that matters.

        /// @return Whether nothing is known, and only since there are errors.
        [[nodiscard]] bool isHiddenByErrors() const
        {
            return withErrors > 0 && withoutTree == 0 && known.all.empty();
        }
    };

    /// @return What can be said about the line.
    [[nodiscard]] Finding findingOf(SummaryLine const& line, std::span<Report const> reports)
    {
        auto finding = Finding { .line = line,
                                 .known = line.known(reports),
                                 .places = line.places == nullptr ? std::string {} : line.places(reports) };
        for (auto const& report: reports)
        {
            // A file without an error can lack a tree since a module has one: that is the file to name.
            if (!line.isKnown(report))
                finding.withErrors += report.count(Severity::Error) > 0 ? 1 : 0;
            else if (!line.others.one.empty() && report.proofs == Extent::Part)
                ++finding.withoutTree;
        }
        return finding;
    }

    /// @return The line with its line feed; nothing if there is nothing to say.
    [[nodiscard]] std::string textOf(Finding const& finding)
    {
        auto reasons = std::string {};
        if (finding.withErrors > 0)
            reasons += ", errors in " + counted(finding.withErrors, " file", " files");
        if (finding.withoutTree > 0)
            reasons += ", " + finding.line.others.with(finding.withoutTree);
        auto const& text = reasons.empty() ? finding.known.all : finding.known.atLeast;
        return text.empty() ? ""
                            : std::format("{}: {}{}\n{}", finding.line.label, text, reasons, finding.places);
    }

    /// Prints a line for each finding, and only one for those that are hidden by the same errors.
    void printFindings(std::ostream& out, std::span<Finding const> findings)
    {
        auto hidden = std::map<std::size_t, std::vector<std::string_view>> {}; // by the number of files
        for (auto const& finding: findings)
            if (finding.isHiddenByErrors())
                hidden[finding.withErrors].push_back(finding.line.name);

        for (auto const& finding: findings)
        {
            auto const group = finding.isHiddenByErrors() ? hidden.find(finding.withErrors) : hidden.end();
            if (group == hidden.end() || group->second.size() == 1)
            {
                out << textOf(finding);
                continue;
            }
            // The first of them stands for all.
            if (group->second.front() != finding.line.name)
                continue;
            auto names = std::string {};
            for (auto const name: group->second)
                names += std::format("{}{}", names.empty() ? "" : ", ", name);
            out << std::format("not counted because of errors in {}: {}\n",
                               counted(finding.withErrors, " file", " files"),
                               names);
        }
    }

    /// Names the files that nobody could check for effects, although they have no error themselves.
    void printUnexamined(std::ostream& out, std::span<Report const> reports)
    {
        for (auto const& report: reports)
            if (report.checks == EffectChecks::On && report.effects == Extent::Part
                && report.count(Severity::Error) == 0)
                out << std::format("effects not checked, since a module has errors: {}\n",
                                   report.result.file);
    }

    /// What is said about a place whose check can fail, or could, and what helps.
    struct FailureText
    {
        typedtree::MarkKind kind {};
        std::string_view what; ///< Behind `can` or `may`.
        std::string_view hint;
    };

    constexpr auto FailureTexts = std::to_array<FailureText>({
        { .kind = typedtree::MarkKind::Overflow,
          .what = "give a number that does not fit",
          .hint = "limit the numbers, compute with 'bigint', or use a function such as 'checkedAdd'" },
        { .kind = typedtree::MarkKind::DivisionByZero,
          .what = "divide by zero",
          .hint = "look first whether the divisor is 0" },
        { .kind = typedtree::MarkKind::Index,
          .what = "be outside of the list",
          .hint = "compare the index with the length first" },
        { .kind = typedtree::MarkKind::Narrowing,
          .what = "get a number that does not fit",
          .hint = "look first whether it is in the range of the type" },
        { .kind = typedtree::MarkKind::ShiftAmount,
          .what = "shift by too many bits",
          .hint = "limit the amount first" },
        { .kind = typedtree::MarkKind::NegativeExponent,
          .what = "have a negative exponent",
          .hint = "look first whether the exponent is negative" },
        { .kind = typedtree::MarkKind::Unreachable, .what = "be reached", .hint = "handle this case" },
        { .kind = typedtree::MarkKind::Requires,
          .what = "break a 'requires' of the function",
          .hint = "look first whether its condition holds" },
        { .kind = typedtree::MarkKind::Ensures,
          .what = "be false",
          .hint = "add a 'requires' that it needs, or say less about the result" },
        { .kind = typedtree::MarkKind::Invariant,
          .what = "be false",
          .hint = "it has to hold in front of the loop, and each round has to keep it" },
        { .kind = typedtree::MarkKind::Assert,
          .what = "be false",
          .hint = "add an 'invariant' or 'requires' from which it follows" },
        { .kind = typedtree::MarkKind::Decreases,
          .what = "go on for ever",
          .hint = "the measure has to be at least 0, and smaller for the next round or call" },
        { .kind = typedtree::MarkKind::Where,
          .what = "break the condition of the type",
          .hint = "look first whether the value fulfils it, or use the function with 'try' in front of the "
                  "type" },
    });

    /// @param kind What had to be proven.
    /// @param range Where.
    /// @return The error about a place that is not proven.
    [[nodiscard]] Diagnostic errorAbout(typedtree::MarkKind kind,
                                        SourceRange const& range,
                                        verifier::Verdict const& verdict,
                                        std::string const& file)
    {
        auto const texts = std::span { FailureTexts };
        auto const& text = *std::ranges::find(texts, kind, &FailureText::kind);
        auto message = std::string {};
        if (verdict.answer == verifier::Answer::Disproven)
        {
            auto values = std::string {};
            for (auto const& each: verdict.example)
                values += std::format("{}{} = {}", values.empty() ? "" : ", ", each.name, each.value);
            message =
                std::format("this can {}{}", text.what, values.empty() ? "" : ", for example with " + values);
        }
        else
        {
            message = std::format("nothing proves that this cannot {}: {}", text.what, verdict.reason);
        }
        return { .severity = Severity::Error,
                 .message = std::move(message),
                 .file = file,
                 .range = range,
                 .hint = std::string { text.hint } };
    }

    /// Adds what the proofs about a file say to its report.
    void addProofs(Report& report, std::span<verifier::Proof const> proofs)
    {
        auto const& tree = *report.result.tree;
        auto open = std::set<typedtree::MarkId> {};
        auto reported = std::set<std::pair<typedtree::MarkKind, SourceRange>> {};
        for (auto const& proof: proofs)
        {
            if (!verifier::isMistake(proof))
                continue;
            if (proof.kind == verifier::QuestionKind::Contradiction)
            {
                report.result.diagnostics.push_back(
                    { .severity = Severity::Error,
                      .message = "the function can never be called: what it requires contradicts itself",
                      .file = report.result.file,
                      .range = tree.mark(proof.mark.value()).range,
                      .hint = "change one of the conditions" });
                continue;
            }
            if (proof.mark)
                open.insert(*proof.mark);
            // Only a `requires` can belong to another file.
            auto const kind = proof.mark ? tree.mark(*proof.mark).kind : typedtree::MarkKind::Requires;
            auto const range = proof.place ? *proof.place : tree.mark(proof.mark.value()).range;
            if (kind != typedtree::MarkKind::Assume && reported.emplace(kind, range).second)
                report.result.diagnostics.push_back(
                    errorAbout(kind, range, proof.verdict, report.result.file));
        }
        report.assumed = static_cast<std::size_t>(std::ranges::count_if(open, [&](typedtree::MarkId mark) {
            return tree.mark(mark).kind == typedtree::MarkKind::Assume;
        }));
        // What has a `decreases` with a mark is proven to end, or has an error by now.
        std::erase_if(report.result.waiting, [&](Waiting const& each) {
            return each.measure && std::ranges::any_of(tree.marks(), [&](typedtree::Mark const& mark) {
                       return mark.kind == typedtree::MarkKind::Decreases && mark.range == *each.measure;
                   });
        });
        report.proven = report.duties().size() - open.size();
        std::ranges::stable_sort(report.result.diagnostics, {}, [](Diagnostic const& each) {
            return std::pair { each.range.line, each.range.column };
        });
    }

    /// @return An error about something that no proof is about.
    [[nodiscard]] Diagnostic errorAboutGap(Report const& report,
                                           SourceRange const& range,
                                           std::string message,
                                           std::string hint = {})
    {
        return { .severity = Severity::Error,
                 .message = std::move(message),
                 .file = report.result.file,
                 .range = range,
                 .hint = std::move(hint) };
    }

    /// @return Where the tree of a file says that it has no checks for a clause, so that nothing can be
    /// proven.
    [[nodiscard]] std::vector<SourceRange> uncheckedPlaces(typedtree::Tree const& tree)
    {
        auto places = std::vector<SourceRange> {};
        auto const look = [&](std::vector<typedtree::ClauseKind> const& clauses, SourceRange const& range) {
            if (!clauses.empty())
                places.push_back(range);
        };
        for (auto const& binding: tree.bindings())
            if (auto const* const function = std::get_if<typedtree::Function>(&binding.definition))
                look(function->notChecked, tree.expr(function->body).range);
        for (auto const index: std::views::iota(std::uint32_t { 0 }) | std::views::take_while([&](auto id) {
                                   return tree.contains(typedtree::ExprId { id });
                               }))
            if (auto const& expr = tree.expr(typedtree::ExprId { index });
                auto const* const lambda = std::get_if<typedtree::LambdaExpr>(&expr.kind))
                look(lambda->notChecked, expr.range);
        look(tree.main().notChecked, { .line = 1, .column = 1, .endLine = 1, .endColumn = 2 });
        return places;
    }

    /// Adds an error for whatever keeps a file from being proven as a whole.
    void addGaps(Report& report)
    {
        auto gaps = std::vector<Diagnostic> {};
        if (!report.result.tree && report.count(Severity::Error) == 0)
            for (auto const& entry: report.result.notSupported)
                gaps.push_back(errorAboutGap(
                    report, entry.range, std::format("nothing here can be proven yet: {}", kindOf(entry))));
        if (report.result.tree)
            for (auto const& place: uncheckedPlaces(*report.result.tree))
                gaps.push_back(errorAboutGap(
                    report, place, "nothing can be proven here, since a condition is not checked yet"));
        for (auto const& entry: report.result.waiting)
            if (entry.kind == WaitingKind::Ending)
                gaps.push_back(errorAboutGap(
                    report,
                    entry.range,
                    entry.name.empty() ? std::format("nothing proves that this {} ends", entry.word)
                                       : std::format("nothing proves that '{}' ends", entry.name),
                    entry.measure ? "the 'decreases' has to be a whole number, or several in a tuple"
                                  : "write 'decreases' with a number that gets smaller, or: uses diverge"));
        std::erase_if(report.result.waiting,
                      [](Waiting const& entry) { return entry.kind == WaitingKind::Ending; });
        std::ranges::move(gaps, std::back_inserter(report.result.diagnostics));
        sortByPlace(report.result.diagnostics);
    }

    /// Adds an error for each place of the files that is not proven.
    /// @param choice The solver to ask, or null if there is none.
    /// @return Why nothing could be proven; nothing if the solver was asked.
    [[nodiscard]] std::optional<std::string> proveAll(std::span<Report> reports, SolverChoice const* choice)
    {
        auto solver = choice != nullptr ? choice->open() : std::unexpected(verifier::SolverError::NotFound);
        if (!solver)
            return "'--prove' needs the solver Z3, which comes with endo but is missing or does not start; "
                   "install endo again";
        auto modules = verifier::Modules {};
        for (auto const& report: reports)
            for (auto const& name: report.modules)
                // Two programs can have different modules of one name. Then nothing is known about them.
                if (auto const [known, isNew] = modules.try_emplace(name, nullptr);
                    isNew && report.result.tree)
                    known->second = &*report.result.tree;
                else
                    known->second = nullptr;
        for (auto& report: reports)
        {
            if (!report.result.tree)
            {
                addGaps(report);
                continue;
            }
            auto const proofs = verifier::prove(*report.result.tree, modules, **solver);
            if (!proofs)
                return "the solver ended without an answer";
            addProofs(report, *proofs);
            addGaps(report);
        }
        return std::nullopt;
    }

    /// Prints the summary. `uncorrected` is the number of files that `--fix` had to leave as they were: with
    /// one of them, it is not `ok`. Modules that were only imported count too, but not as files.
    void printSummary(std::ostream& out,
                      std::span<Report const> reports,
                      EffectChecks effects,
                      std::size_t uncorrected)
    {
        auto const files = std::ranges::count(reports, Origin::Asked, &Report::origin);
        auto const errors = sumOf(reports, [](Report const& each) { return each.count(Severity::Error); });
        auto const warnings =
            sumOf(reports, [](Report const& each) { return each.count(Severity::Warning); });
        out << std::format("{}: {}, {}{}{}\n",
                           errors == 0 && uncorrected == 0 ? "ok" : "failed",
                           counted(static_cast<std::size_t>(files), " file", " files"),
                           errors == 0 ? "no errors" : counted(errors, " error", " errors"),
                           warnings == 0 ? "" : ", " + counted(warnings, " warning", " warnings"),
                           uncorrected == 0 ? "" : std::format(", {} not corrected", uncorrected));
        auto findings = std::vector<Finding> {};
        for (auto const& line: SummaryLines)
            if (line.needed == EffectChecks::Off || effects == EffectChecks::On)
                findings.push_back(findingOf(line, reports));
        printFindings(out, findings);
        printUnexamined(out, reports);
        if (effects == EffectChecks::Off && !reports.empty())
            out << std::format("not checked yet in any file: {}\n",
                               NeverChecked | std::views::join_with(std::string_view { ", " })
                                   | std::ranges::to<std::string>());
    }

    /// Prints the tree of the first file or, if it has no error either, why there is none.
    void printTree(std::ostream& out, std::ostream& err, Report const& report, ErrorStyle style)
    {
        if (report.result.tree)
        {
            auto const text = typedtree::toText(*report.result.tree);
            out << text << (text.ends_with('\n') ? "" : "\n");
            return;
        }
        for (auto const& entry: report.result.notSupported)
            print(err,
                  { .severity = Severity::Error,
                    .message = std::format("there is no tree, {}", entry.what),
                    .file = report.result.file,
                    .range = entry.range,
                    .hint = {} },
                  report.result.source,
                  style);
    }

    // }}}
    // {{{ JSON

    /// @return The word for a severity.
    [[nodiscard]] std::string_view nameOf(Severity severity)
    {
        switch (severity)
        {
            case Severity::Error: return "error";
            case Severity::Warning: return "warning";
            case Severity::Note: return "note";
        }
        return {};
    }

    /// @return An object with a place. Lines and columns start at 1, and the end column is one past the end.
    [[nodiscard]] nlohmann::json jsonOf(SourceRange const& range)
    {
        return { { "line", range.line },
                 { "column", range.column },
                 { "endLine", range.endLine },
                 { "endColumn", range.endColumn } };
    }

    /// @return An object with a place and a text.
    [[nodiscard]] nlohmann::json jsonOf(SourceRange const& range, std::string_view key, std::string_view text)
    {
        auto object = jsonOf(range);
        object[key] = text;
        return object;
    }

    [[nodiscard]] nlohmann::json jsonOf(Diagnostic const& diagnostic)
    {
        auto object = jsonOf(diagnostic.range);
        object["severity"] = nameOf(diagnostic.severity);
        object["message"] = diagnostic.message;
        object["hint"] = diagnostic.hint;
        object["file"] = diagnostic.file;
        auto fix = nlohmann::json::array();
        for (auto const& edit: diagnostic.fix)
            fix.push_back(jsonOf(edit.range, "text", edit.text));
        object["fix"] = std::move(fix);
        return object;
    }

    /// @return The names of effects, in the order in which they are written.
    [[nodiscard]] nlohmann::json namesOf(typedtree::EffectSet effects)
    {
        auto names = nlohmann::json::array();
        for (auto const& each: typedtree::EffectInfos)
            if (effects.contains(each.effect))
                names.push_back(each.name);
        return names;
    }

    /// @return An object with all about a file. A list whose `…Known` is false can lack entries.
    [[nodiscard]] nlohmann::json jsonOf(Report const& report)
    {
        auto diagnostics = nlohmann::json::array();
        for (auto const& diagnostic: report.result.diagnostics)
            diagnostics.push_back(jsonOf(diagnostic));

        auto kindsNotSupported = nlohmann::json::array();
        for (auto const& entry: report.result.notSupported)
            kindsNotSupported.push_back({ { "kind", kindOf(entry) }, { "firstPlace", jsonOf(entry.range) } });

        auto waiting = nlohmann::json::array();
        for (auto const& entry: report.result.waiting)
        {
            auto& object = waiting.emplace_back(jsonOf(entry.range, "what", entry.word));
            if (!entry.name.empty())
                object["name"] = entry.name;
        }

        auto unlimited = nlohmann::json::array();
        for (auto const& use: report.result.unlimitedEffects)
        {
            auto& object = unlimited.emplace_back(
                jsonOf(use.range, "effect", typedtree::toString(typedtree::EffectSet { use.effect })));
            object["declared"] = use.origin == frontend::EffectOrigin::Declared;
        }

        auto manual = nlohmann::json::array();
        for (auto const& range: report.result.manualResources)
            manual.push_back(jsonOf(range));

        auto duties = nlohmann::json::array();
        for (auto const& mark: report.duties())
            duties.push_back(jsonOf(mark.range, "kind", typedtree::toString(mark.kind)));

        return { { "file", report.result.file },
                 { "diagnostics", std::move(diagnostics) },
                 { "kindsNotSupported", std::move(kindsNotSupported) },
                 { "waiting", std::move(waiting) },
                 // An empty list would say that there are none.
                 { "effects",
                   areEffectsKnown(report) && report.result.effects ? namesOf(*report.result.effects)
                                                                    : nlohmann::json {} },
                 { "unlimitedEffects", std::move(unlimited) },
                 { "manual", std::move(manual) },
                 { "duties", std::move(duties) },
                 { "dutiesKnown", report.proofs == Extent::All },
                 // Inside of something that is not supported, nobody looked for more.
                 { "kindsNotSupportedKnown", report.proofs == Extent::All },
                 { "waitingKnown", report.text == Extent::All && report.effects == Extent::All },
                 { "effectsKnown", areEffectsKnown(report) },
                 // What a file declares is known without the checks, what it does is not.
                 { "unlimitedEffectsKnown", areEffectsKnown(report) },
                 { "manualKnown", report.text == Extent::All } };
    }

    /// Prints all results as one object. Modules that were only imported have a list of their own.
    void printJson(std::ostream& out, std::span<Report const> reports, EffectChecks effects)
    {
        auto files = nlohmann::json::array();
        auto modules = nlohmann::json::array();
        for (auto const& report: reports)
            (report.origin == Origin::Asked ? files : modules).push_back(jsonOf(report));
        auto object =
            nlohmann::json { { "files", std::move(files) },
                             { "modules", std::move(modules) },
                             { "modulesKnown", std::ranges::none_of(reports, [](Report const& each) {
                                   return each.imports == Extent::Part;
                               }) } };
        if (effects == EffectChecks::Off)
            object["notCheckedInAnyFile"] = NeverChecked;
        // The name of a file need not be UTF-8.
        out << object.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) << '\n';
    }

    // }}}
    // {{{ Corrections

    /// What the corrections mean for the rest of the command.
    struct Corrections
    {
        int status = EXIT_SUCCESS;   ///< The exit status, as far as they decide it.
        std::size_t uncorrected = 0; ///< How many files were left as they were.
    };

    /// Corrects the files and tells what became of each.
    [[nodiscard]] Corrections correctFiles(std::ostream& out,
                                           std::ostream& err,
                                           FileSystem const& fs,
                                           frontend::ModuleSource& modules,
                                           std::span<InputFile const> inputs,
                                           CheckSettings const& settings)
    {
        // Afterwards, a file has lost its other names.
        auto shared = std::set<std::filesystem::path> {};
        if (settings.namesOf)
            for (auto const& input: inputs)
                if (settings.namesOf(input.path) > 1)
                    shared.insert(input.path);

        auto const outcome = fixFiles(fs, modules, inputs);
        auto result = Corrections { .uncorrected = outcome.failures.size() };
        for (auto const& [kind, path, message]: outcome.failures)
        {
            auto const isUnwritten = kind == FixFailureKind::NotWritten;
            auto const* const what = isUnwritten ? "cannot be written" : "is not corrected";
            print(
                err, failure(std::format("this file {}: {}", what, message), path), {}, settings.errorStyle);
            result.status = std::max(result.status, isUnwritten ? ExitUsage : EXIT_FAILURE);
        }
        for (auto const& path: outcome.corrected)
        {
            auto const target =
                fs.isSymlink(path)
                    ? std::format(" (a link to {})", frontend::pathForMessage(fs.weaklyCanonical(path)))
                    : std::string {};
            out << std::format("corrected: {}{}{}\n",
                               frontend::pathForMessage(path),
                               target,
                               shared.contains(path) ? "; its other names keep the old text" : "");
        }
        return result;
    }

    /// Names the modules that need a correction and have not been given.
    void printUntouched(std::ostream& out, std::span<Report const> reports)
    {
        for (auto const& report: reports)
            if (report.origin == Origin::Imported
                && std::ranges::any_of(report.result.diagnostics,
                                       [](Diagnostic const& each) { return !each.fix.empty(); }))
                out << std::format("not corrected, since it is only imported: {}\n", report.result.file);
    }

    // }}}
    // {{{ Signatures

    /// Calls a function for each module that was asked for, once, with its report.
    template <typename Visit>
    void forEachModule(std::span<InputFile const> inputs, std::span<Report> reports, Visit const& visit)
    {
        for (auto& report: reports)
        {
            if (report.origin != Origin::Asked)
                continue;
            auto const input = std::ranges::find_if(inputs, [&](InputFile const& each) {
                return frontend::pathForMessage(each.path) == report.result.file;
            });
            if (input != inputs.end() && frontend::fileKindOf(input->path) == typedtree::FileKind::Module)
                visit(*input, report);
        }
    }

    /// Writes the signatures of the modules that were asked for, and tells which files are new or different.
    /// @return The exit status, as far as this decides it.
    [[nodiscard]] int writeSignatureFiles(std::ostream& out,
                                          std::ostream& err,
                                          FileSystem const& fs,
                                          frontend::Checker& checker,
                                          std::span<InputFile const> inputs,
                                          std::span<Report> reports,
                                          ErrorStyle style)
    {
        auto signatures = std::vector<ModuleSignatures> {};
        forEachModule(inputs, reports, [&](InputFile const& module, Report const& report) {
            if (report.count(Severity::Error) > 0)
                return;
            if (auto known = signaturesFor(checker, module))
                signatures.push_back(*std::move(known));
        });
        auto const outcome = writeSignatures(fs, signatures);
        for (auto const& [path, message]: outcome.failures)
            print(err, failure(std::format("this file cannot be written: {}", message), path), {}, style);
        for (auto const& path: outcome.written)
            out << std::format("written: {}\n", frontend::pathForMessage(path));
        return outcome.failures.empty() ? EXIT_SUCCESS : ExitUsage;
    }

    /// What to say about signatures that do not fit their module.
    struct SignatureWarning
    {
        SignatureState state {};  ///< Why they do not fit.
        std::string_view message; ///< What stands behind the name of their file.
        std::string_view option;  ///< The option of `endo check` that helps.
    };

    constexpr auto SignatureWarnings = std::to_array<SignatureWarning>({
        { .state = SignatureState::OutOfDate, .message = "is out of date", .option = "--signatures" },
        { .state = SignatureState::NotKnown, .message = "may be out of date", .option = "--fix" },
    });

    /// Adds a warning to the report on each module with signatures that it does not have now, or that cannot
    /// be compared with it because of an error.
    void warnOfOldSignatures(FileSystem const& fs,
                             frontend::Checker& checker,
                             std::span<InputFile const> inputs,
                             std::span<Report> reports)
    {
        forEachModule(inputs, reports, [&](InputFile const& module, Report& report) {
            auto const rows = std::span { SignatureWarnings };
            auto const row =
                std::ranges::find(rows, stateOfSignatures(fs, checker, module), &SignatureWarning::state);
            if (row != rows.end())
                report.result.diagnostics.push_back(
                    { .severity = Severity::Warning,
                      .message =
                          std::format("'{}' {}",
                                      frontend::pathForMessage(signatureFileOf(module.path).filename()),
                                      row->message),
                      .file = report.result.file,
                      .range = {},
                      .hint = std::format("run: endo check {} {}", row->option, report.result.file) });
        });
    }

    // }}}

    /// Runs the command, without a look at whether its output could be written.
    /// @return The exit status.
    [[nodiscard]] int runOptions(std::span<char const* const> args,
                                 FileSystem const& fs,
                                 std::ostream& out,
                                 std::ostream& err,
                                 CheckSettings const& settings)
    {
        auto const options = parseOptions(args).and_then(
            [&](CheckOptions parsed) { return validateOptions(std::move(parsed), fs, settings.solvers); });
        if (!options)
        {
            err << std::format("endo check: {}\nTry 'endo check --help' for more information.\n",
                               options.error());
            return ExitUsage;
        }
        if (options->help == Help::Yes)
        {
            out << helpText(settings.solvers);
            return EXIT_SUCCESS;
        }

        auto const isFixing = options->fix == Fix::Yes;
        auto leadingOut = std::set<std::filesystem::path> {};
        auto const read = [&] {
            return readFiles(fs, options->paths, options->signatures, leadingOut)
                .transform_error([&](std::vector<Diagnostic> const& failures) {
                    for (auto const& failure: failures)
                        print(err, failure, {}, settings.errorStyle);
                    return ExitUsage;
                });
        };
        auto inputs = read();
        for (auto const& link: leadingOut)
            err << leadsOutMessage(link, isFixing ? "correct" : "check");
        if (!inputs)
            return inputs.error();

        auto searchPaths = options->modulePaths;
        searchPaths.append_range(settings.modulePaths);
        auto modules = frontend::FileModuleSource { fs, std::move(searchPaths) };
        auto const isWritingSignatures = options->signatures == Signatures::Yes;
        auto const effects = isFixing || isWritingSignatures ? EffectChecks::On : settings.effects;
        auto corrections = Corrections {};
        if (isFixing)
        {
            corrections = correctFiles(out, err, fs, modules, *inputs, settings);
            // What the files have now is what counts.
            inputs = read();
            if (!inputs)
                return inputs.error();
        }
        auto status = corrections.status;
        auto reports = checkFiles(modules, *inputs, effects);
        // Signatures have effects in any case.
        auto checker = frontend::Checker { frontend::builtInLibrary().catalogue, modules, EffectChecks::On };
        if (isWritingSignatures)
            status = std::max(
                status, writeSignatureFiles(out, err, fs, checker, *inputs, reports, settings.errorStyle));
        // One that has just been written fits; that of a module with an error can be an old one.
        warnOfOldSignatures(fs, checker, *inputs, reports);

        if (options->prove == Prove::Yes)
            if (auto const reason = proveAll(reports, chosenSolver(*options, settings.solvers)))
            {
                err << std::format("endo check: {}\n", *reason);
                return ExitUsage;
            }

        switch (options->output())
        {
            case Output::Summary:
                printDiagnostics(err, reports, settings.errorStyle);
                if (isFixing)
                    printUntouched(out, reports);
                printSummary(out, reports, effects, corrections.uncorrected);
                break;
            case Output::Json: printJson(out, reports, effects); break;
            case Output::Tree:
                printDiagnostics(err, reports, settings.errorStyle);
                printTree(out, err, reports.front(), settings.errorStyle);
                break;
        }
        auto const hasErrors = std::ranges::any_of(
            reports, [](Report const& report) { return report.count(Severity::Error) > 0; });
        auto const lacksTree = options->output() == Output::Tree && !reports.front().result.tree;
        return std::max(status, hasErrors || lacksTree ? EXIT_FAILURE : EXIT_SUCCESS);
    }
} // namespace

CheckSettings checkSettingsFor(core::Environment const& environment, ErrorTarget target)
{
    auto settings = CheckSettings { .modulePaths = moduleFolders({}, environment) };
    if (target == ErrorTarget::Terminal && environment.get("NO_COLOR").value_or("").empty())
        settings.errorStyle = ErrorStyle::Colored;
    return settings;
}

int runCheckCommand(std::span<char const* const> args,
                    FileSystem const& fs,
                    std::ostream& out,
                    std::ostream& err,
                    CheckSettings const& settings)
{
    auto const status = runOptions(args, fs, out, err, settings);
    out.flush();
    if (out)
        return status;
    err << "endo check: cannot write the output\n";
    return ExitUsage;
}

} // namespace endo::check
