// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <ranges>
#include <utility>
#include <variant>

#include <codegen/Builtins.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/NotChecked.hpp>
#include <program/Program.hpp>
#include <typedtree/Tree.hpp>

namespace endo::program
{

namespace
{
    using frontend::Diagnostic;
    using frontend::Severity;

    /// The exit code of a program that Ctrl-C ended.
    constexpr auto CancelledExitCode = 130;

    /// The exit code of a program that was stopped because nobody reads its output: that of one that ended by
    /// `SIGPIPE`.
    constexpr auto NobodyReadsExitCode = 141;

    [[nodiscard]] bool isError(Diagnostic const& diagnostic)
    {
        return diagnostic.severity == Severity::Error;
    }

    /// @return How a message begins because of its severity. An error is the normal case.
    [[nodiscard]] constexpr std::string_view severityIn(Severity severity)
    {
        switch (severity)
        {
            case Severity::Error: return "";
            case Severity::Warning: return "warning: ";
            case Severity::Note: return "note: ";
        }
        std::unreachable();
    }

    /// @return The files of a program in the order in which they run; the file itself is last.
    [[nodiscard]] std::vector<frontend::CheckResult> checkAll(std::filesystem::path const& path,
                                                              std::string source,
                                                              frontend::ModuleSource& modules,
                                                              frontend::EffectChecks effects)
    {
        // A new one for each program: it leaves out modules that it has reported before.
        auto checker = frontend::Checker { frontend::Catalogue::builtIn(), modules, effects };
        auto files = checker.check(std::move(source), path);
        std::ranges::rotate(files, files.begin() + 1);
        return files;
    }

    /// @return Why a file without errors has no tree.
    [[nodiscard]] std::vector<Diagnostic> notSupportedIn(frontend::CheckResult const& file)
    {
        auto reasons = std::vector<Diagnostic> {};
        for (auto const& entry: file.notSupported)
            reasons.push_back({ .severity = Severity::Error,
                                .message = entry.what,
                                .file = file.file,
                                .range = entry.range,
                                .hint = {} });
        return reasons;
    }

    /// Proves what needs a proof.
    /// @param files The files of a program, each with a tree. Gets the errors about what is not proven.
    /// @return For each file what is proven in it, or why the program must not run. A file that needs no
    /// proof has
    ///         none.
    [[nodiscard]] std::expected<std::vector<typedtree::ProofTable>, Rejection> provenIn(
        std::vector<frontend::CheckResult>& files,
        frontend::EffectChecks effects,
        ProofRequest const& request)
    {
        auto tables = std::vector<typedtree::ProofTable>(files.size());
        auto const subjects = files | std::views::transform([](frontend::CheckResult const& file) {
                                  return proving::ProgramFile { .modules = { file.module },
                                                                .proof = file.proof,
                                                                .tree = file.tree };
                              })
                              | std::ranges::to<std::vector>();
        auto const needed = proving::needProof(subjects, request.choice.demand);
        auto const first = std::ranges::find(needed, true);
        if (first == needed.end())
            return tables;
        auto const isWaivable =
            request.choice.demand == proving::ProofDemand::UnlessWaived
            && std::ranges::none_of(proving::needProof(subjects, proving::ProofDemand::WhereAsked),
                                    std::identity {});
        auto const rejected = [&](std::vector<Diagnostic> reasons) {
            return std::unexpected { Rejection { .kind = RejectionKind::NotProven,
                                                 .diagnostics = std::move(reasons),
                                                 .isWaivable = isWaivable } };
        };
        auto const failed = [&](std::string_view reason) {
            auto const& file = files[static_cast<std::size_t>(first - needed.begin())];
            return rejected({ Diagnostic { .severity = Severity::Error,
                                           .message = std::format("nothing can be proven: {}", reason),
                                           .file = file.file,
                                           .range = file.proof ? file.proof->range : frontend::SourceRange {},
                                           .hint = {} } });
        };
        // Without them, nobody has looked for loops and recursion.
        if (effects != frontend::EffectChecks::On)
            return failed("effects are not checked");
        auto const solver =
            request.solver ? request.solver() : std::unexpected { verifier::SolverError::NotFound };
        constexpr auto NoSolver =
            std::string_view { "the solver Z3, which comes with endo, is missing or does not start" };
        if (!solver)
            return failed(NoSolver);

        auto modules = verifier::Modules {};
        for (auto const& file: files)
            if (!file.module.empty())
                modules.emplace(file.module, file.tree.get());
        auto unproven = std::vector<Diagnostic> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, files.size()))
        {
            auto& file = files[index];
            if (!needed[index])
                continue;
            // One that keeps proofs starts only now.
            auto counts = proving::addProofErrors(file, modules, **solver, proving::Assumptions::Refused);
            if (!counts)
                return failed(counts.error() == verifier::SolverError::NotUnderstood
                                  ? "the solver gave no answer that endo understands"
                                  : NoSolver);
            std::ranges::copy_if(file.diagnostics, std::back_inserter(unproven), isError);
            tables[index] = std::move(counts->table);
        }
        if (!unproven.empty())
            return rejected(std::move(unproven));
        return tables;
    }

    /// The error of the code generator about a file.
    [[nodiscard]] Rejection rejectionOf(codegen::CompileError error, std::string file)
    {
        auto const kind = error.kind == codegen::CompileErrorKind::NotSupported ? RejectionKind::NotSupported
                                                                                : RejectionKind::Defect;
        auto reason = Diagnostic {
            .severity = Severity::Error,
            .message = std::move(error.message),
            .file = std::move(file),
            .range = error.range.value_or(frontend::SourceRange {}),
            .hint = {},
        };
        return { .kind = kind, .diagnostics = { std::move(reason) } };
    }

    /// Compiles checked files.
    /// @param known For each file, which checks are left out.
    /// @param library Decides where the values are kept.
    [[nodiscard]] std::expected<Program, Rejection> generate(std::span<frontend::CheckResult const> files,
                                                             std::span<typedtree::ProofTable const> known,
                                                             LibraryModules& library,
                                                             codegen::InterruptChecks interrupts,
                                                             codegen::ValueEnd end)
    {
        auto compiled = std::vector<codegen::CompiledModule> {};
        for (auto const& [file, table]: std::views::zip(files, known))
        {
            auto module =
                library.memory() == codegen::ValueMemory::Counted
                    ? codegen::compileCounted(*file.tree, table, { .end = end, .interrupts = interrupts })
                    : codegen::compile(*file.tree, table, interrupts);
            if (!module)
                return std::unexpected { rejectionOf(std::move(module).error(), file.file) };
            // The code generator only knows the name of the file, not the folders in front of it.
            module->name = file.module;
            // Without a prompt, no later command uses what a session file leaves: it runs as a script does.
            module->session.reset();
            compiled.push_back(*std::move(module));
        }
        return link(std::move(compiled), library).transform_error([&](std::string message) {
            return rejectionOf({ .message = std::move(message), .range = std::nullopt }, files.back().file);
        });
    }

} // namespace

std::expected<Program, Rejection> compile(std::filesystem::path const& path,
                                          std::string source,
                                          frontend::ModuleSource& modules,
                                          Libraries libraries,
                                          frontend::EffectChecks effects,
                                          codegen::InterruptChecks interrupts,
                                          ProofRequest const& proofs,
                                          codegen::ValueEnd end)
{
    auto files = checkAll(path, std::move(source), modules, effects);
    auto reported = std::vector<Diagnostic> {};
    for (auto const& file: files)
        reported.append_range(file.diagnostics);
    if (std::ranges::any_of(reported, isError))
        return std::unexpected { Rejection { .kind = RejectionKind::Mistake,
                                             .diagnostics = std::move(reported) } };

    // Everything that is not supported is reported, not only what the first file uses.
    auto missing = std::vector<Diagnostic> {};
    for (auto const& file: files)
    {
        if (file.tree)
            continue;
        auto reasons = notSupportedIn(file);
        if (reasons.empty())
            return std::unexpected { rejectionOf(
                { .message = "the front end gives neither a tree nor a reason", .range = std::nullopt },
                file.file) };
        missing.append_range(std::move(reasons));
    }
    if (!missing.empty())
        return std::unexpected { Rejection { .kind = RejectionKind::NotSupported,
                                             .diagnostics = std::move(missing) } };

    auto proven = provenIn(files, effects, proofs);
    if (!proven)
        return std::unexpected { std::move(proven).error() };

    auto known = *std::move(proven);
    if (proofs.choice.checks != proving::ProvenChecks::Omitted)
        std::ranges::fill(known, typedtree::ProofTable {});
    auto program = generate(files, known, *libraries.preferred, interrupts, end);
    if (!program && program.error().kind == RejectionKind::NotSupported && libraries.otherwise != nullptr)
        program = generate(files, known, *libraries.otherwise, interrupts, end);
    if (program)
        program->warnings = std::move(reported);
    return program;
}

std::expected<std::vector<LibraryModule>, std::string> libraryOf(
    std::span<codegen::CompiledModule const> modules, LibraryModules& library)
{
    auto found = std::vector<LibraryModule> {};
    // The modules of the library import each other only in one direction, so this ends.
    auto const add = [&](this auto const& self,
                         codegen::CompiledModule const& importer) -> std::expected<void, std::string> {
        for (auto const& name: importer.imports)
        {
            auto const isKnown =
                std::ranges::contains(found, name, [](LibraryModule const& each) -> std::string const& {
                    return each->compiled().name;
                });
            if (!name.starts_with(codegen::LibraryPrefix) || isKnown)
                continue;
            auto module = library.find(name);
            if (!module)
                return std::unexpected { std::move(module).error() };
            if (auto added = self((*module)->compiled()); !added)
                return added;
            found.push_back(*std::move(module));
        }
        return {};
    };
    for (auto const& module: modules)
        if (auto added = add(module); !added)
            return std::unexpected { std::move(added).error() };
    return found;
}

std::expected<std::vector<LibraryModule>, std::string> wholeLibrary(LibraryModules& library)
{
    // As if one module used all of them.
    auto user = codegen::CompiledModule {};
    for (auto const& file: frontend::embeddedLibraryFiles())
        if (file.name.ends_with(".endo"))
            user.imports.push_back(codegen::libraryModuleOf(file.name));
    return libraryOf(std::span { &user, 1 }, library);
}

std::expected<Program, std::string> link(std::vector<codegen::CompiledModule> modules,
                                         LibraryModules& library)
{
    return libraryOf(modules, library).transform([&](std::vector<LibraryModule> used) {
        return Program { .library = std::move(used), .modules = std::move(modules), .warnings = {} };
    });
}

std::string toLine(Diagnostic const& diagnostic)
{
    auto const place =
        diagnostic.range.line == 0
            ? diagnostic.file
            : std::format("{}:{}:{}", diagnostic.file, diagnostic.range.line, diagnostic.range.column);
    auto const severity = severityIn(diagnostic.severity);
    auto const hint = diagnostic.hint.empty() ? std::string {} : std::format(" ({})", diagnostic.hint);
    return std::format("{}: {}{}{}", place, severity, diagnostic.message, hint);
}

std::expected<runtime::Ending, std::string> run(runtime::Session& session, Program program)
{
    auto ending = std::expected<runtime::Ending, std::string> { runtime::Completed {} };
    auto const isCompleted = [&] {
        return ending && std::holds_alternative<runtime::Completed>(*ending);
    };
    for (auto const& module: program.library)
        if (isCompleted() && !session.isLoaded(module->compiled().name))
            ending = session.run(*module);
    for (auto& module: program.modules)
        if (isCompleted())
            ending = session.run(std::move(module));
    return ending;
}

std::expected<runtime::Ending, std::string> run(runtime::Session& session,
                                                Program program,
                                                MakeThreadSession makeSession)
{
    if (std::ranges::none_of(program.modules, &codegen::CompiledModule::usesThreads))
        return run(session, std::move(program));
    // The threads use the modules too, so each is loaded only once for all.
    auto modules = std::make_shared<std::vector<LibraryModule>>(std::move(program.library));
    for (auto& module: program.modules)
        modules->push_back(std::make_shared<runtime::SharedModule const>(std::move(module)));
    session.provideThreads(
        [modules, make = std::move(makeSession), memory = session.memory()](runtime::Host& host) {
            return make(host).and_then(
                [&](runtime::ThreadSession made) -> std::expected<runtime::ThreadSession, std::string> {
                    made.session.useMemory(memory);
                    // Modules have no effects, but the program itself must not run again.
                    for (auto const& module: *modules | std::views::take(modules->size() - 1))
                    {
                        auto const ending = made.session.run(*module);
                        if (!ending)
                            return std::unexpected { ending.error() };
                        if (!std::holds_alternative<runtime::Completed>(*ending))
                            return std::unexpected { std::string { "a module did not complete" } };
                    }
                    if (auto const linked = made.session.instantiateBeside(*modules->back()); !linked)
                        return std::unexpected { linked.error() };
                    return made;
                });
        });
    for (auto const& module: *modules)
    {
        auto ending = session.run(*module);
        if (!ending || !std::holds_alternative<runtime::Completed>(*ending) || module == modules->back())
            return ending;
    }
    return runtime::Completed {};
}

Exit exitOf(runtime::Ending const& ending, std::string_view file)
{
    auto const failed = [](std::string message) {
        return Exit { .code = EXIT_FAILURE, .message = std::move(message) };
    };
    return std::visit(
        core::Overloaded {
            [](runtime::Completed const&) { return Exit {}; },
            [&](runtime::Failure const& failure) {
                // A command typed at the prompt is in no file.
                auto const place =
                    failure.file.empty()
                        ? std::string {}
                        : std::format("{}:{}:{}: ", failure.file, failure.range.line, failure.range.column);
                return failed(std::format("{}check failed: {}", place, inWords(failure.kind)));
            },
            [&](runtime::RuntimeFailure const& failure) {
                return failed(std::format("{}: check failed: {}", file, failure.message));
            },
            [](runtime::Failed const& left) { return Exit { .code = left.code, .message = left.message }; },
            [](runtime::Exited const& exited) { return Exit { .code = exited.code, .message = {} }; },
            [](runtime::Cancelled const&) { return Exit { .code = CancelledExitCode, .message = {} }; },
            [](runtime::NobodyReads const&) { return Exit { .code = NobodyReadsExitCode, .message = {} }; },
            // Only calls of kept functions end like this, not programs.
            [](runtime::LimitReached const&) { return Exit { .code = EXIT_FAILURE, .message = {} }; },
            [&](runtime::Abandoned const& abandoned) {
                return failed(std::format("{}: {}", file, abandoned.reason));
            },
        },
        ending);
}

} // namespace endo::program
