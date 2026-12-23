// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <codegen/Builtins.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/syntax/Parser.hpp>
#include <program/Program.hpp>
#include <typedtree/Tree.hpp>

namespace endo::program
{

namespace
{
    using frontend::Diagnostic;
    using frontend::Diagnostics;
    using frontend::Severity;

    /// The exit code of a program that Ctrl-C ended.
    constexpr auto CancelledExitCode = 130;

    /// A file with its types and everything that was reported about it.
    struct CheckedFile
    {
        std::string module; ///< Its name in the whole program if it is a module; else empty.
        frontend::TypedFile file;
        frontend::ModuleExports imported; ///< What it imports.
        Diagnostics diagnostics;
    };

    [[nodiscard]] bool isError(Diagnostic const& diagnostic)
    {
        return diagnostic.severity == Severity::Error;
    }

    void append(std::vector<Diagnostic>& all, std::span<Diagnostic const> more)
    {
        all.insert(all.end(), more.begin(), more.end());
    }

    /// Checks a file that is parsed.
    /// @param module Its name in the whole program if it is a module; else empty.
    [[nodiscard]] CheckedFile check(std::string module,
                                    frontend::syntax::File file,
                                    typedtree::FileKind kind,
                                    frontend::ModuleExports imported,
                                    Diagnostics diagnostics)
    {
        auto const& catalogue = frontend::Catalogue::builtIn();
        auto names = frontend::resolve(std::move(file), kind, catalogue, imported, diagnostics);
        auto typed = frontend::infer(std::move(names), catalogue, imported, diagnostics);
        frontend::checkExhaustiveness(typed, diagnostics);
        frontend::checkRules(typed, catalogue, diagnostics);
        return { .module = std::move(module),
                 .file = std::move(typed),
                 .imported = std::move(imported),
                 .diagnostics = std::move(diagnostics) };
    }

    /// Parses and checks a file and everything that it imports.
    /// @return The files in the order in which they run; the file itself is last.
    [[nodiscard]] std::vector<CheckedFile> checkAll(std::filesystem::path const& path,
                                                    std::string source,
                                                    frontend::ModuleSource& modules)
    {
        auto name = frontend::pathForMessage(path);
        auto diagnostics = Diagnostics { name };
        auto file = frontend::syntax::parse(std::move(source), std::move(name), diagnostics);
        auto graph = frontend::loadImports(file, path, modules, diagnostics);

        auto checked = std::vector<CheckedFile> {};
        auto interfaces = std::vector<std::shared_ptr<frontend::ModuleInterface const>> {};
        auto const exportsOf = [&](frontend::ModuleImports const& imports) {
            auto exports = frontend::ModuleExports {};
            for (auto const& [imported, index]: imports)
                exports.emplace(imported, interfaces.at(index));
            return exports;
        };
        for (auto& module: graph.modules)
        {
            checked.push_back(check(std::move(module.name),
                                    std::move(module.file),
                                    typedtree::FileKind::Module,
                                    exportsOf(module.imports),
                                    std::move(module.diagnostics)));
            auto const& last = checked.back();
            interfaces.push_back(std::make_shared<frontend::ModuleInterface>(
                frontend::interfaceOf(last.file, last.module, last.imported)));
        }
        checked.push_back(check(std::move(graph.name),
                                std::move(file),
                                frontend::fileKindOf(path),
                                exportsOf(graph.imports),
                                std::move(diagnostics)));
        return checked;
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

} // namespace

std::expected<Program, Rejection> compile(std::filesystem::path const& path,
                                          std::string source,
                                          frontend::ModuleSource& modules,
                                          LibraryModules& library)
{
    auto files = checkAll(path, std::move(source), modules);
    auto reported = std::vector<Diagnostic> {};
    for (auto const& file: files)
        append(reported, file.diagnostics.all());
    if (std::ranges::any_of(reported, isError))
        return std::unexpected { Rejection { .kind = RejectionKind::Mistake,
                                             .diagnostics = std::move(reported) } };

    // Everything that is not supported is reported, not only what the first file uses.
    auto trees = std::vector<typedtree::Tree> {};
    auto missing = std::vector<Diagnostic> {};
    for (auto const& [module, file, imported, unused]: files)
    {
        auto diagnostics = Diagnostics { file.resolved.file.name };
        if (auto tree = frontend::lower(file, frontend::Catalogue::builtIn(), imported, diagnostics))
            trees.push_back(*std::move(tree));
        else
            append(missing, diagnostics.all());
    }
    if (trees.size() != files.size())
        return std::unexpected { Rejection { .kind = RejectionKind::NotSupported,
                                             .diagnostics = std::move(missing) } };

    auto compiled = std::vector<codegen::CompiledModule> {};
    for (auto const& [file, tree]: std::views::zip(files, trees))
    {
        auto module = codegen::compile(tree, {});
        if (!module)
            return std::unexpected { rejectionOf(std::move(module).error(), tree.fileName()) };
        // The code generator only knows the name of the file, not the folders in front of it.
        module->name = file.module;
        compiled.push_back(*std::move(module));
    }
    return link(std::move(compiled), library)
        .transform([&](Program program) {
            program.warnings = std::move(reported);
            return program;
        })
        .transform_error([&](std::string message) {
            return rejectionOf({ .message = std::move(message), .range = std::nullopt },
                               files.back().file.resolved.file.name);
        });
}

std::expected<Program, std::string> link(std::vector<codegen::CompiledModule> modules,
                                         LibraryModules& library)
{
    auto program = Program {};
    // The modules of the library import each other only in one direction, so this ends.
    auto const add = [&](this auto const& self,
                         codegen::CompiledModule const& importer) -> std::expected<void, std::string> {
        for (auto const& name: importer.imports)
        {
            auto const isKnown = std::ranges::contains(
                program.library, name, [](LibraryModule const& each) -> std::string const& {
                    return each->compiled().name;
                });
            if (!name.starts_with(codegen::LibraryPrefix) || isKnown)
                continue;
            auto module = library.find(name);
            if (!module)
                return std::unexpected { std::move(module).error() };
            if (auto added = self((*module)->compiled()); !added)
                return added;
            program.library.push_back(*std::move(module));
        }
        return {};
    };
    for (auto const& module: modules)
        if (auto added = add(module); !added)
            return std::unexpected { std::move(added).error() };
    program.modules = std::move(modules);
    return program;
}

std::string toLine(Diagnostic const& diagnostic)
{
    auto const place =
        diagnostic.range.line == 0
            ? diagnostic.file
            : std::format("{}:{}:{}", diagnostic.file, diagnostic.range.line, diagnostic.range.column);
    auto const hint = diagnostic.hint.empty() ? std::string {} : std::format(" ({})", diagnostic.hint);
    return std::format("{}: {}{}", place, diagnostic.message, hint);
}

std::expected<runtime::Ending, std::string> run(runtime::Session& session, Program program)
{
    auto ending = std::expected<runtime::Ending, std::string> { runtime::Completed {} };
    auto const isCompleted = [&] {
        return ending && std::holds_alternative<runtime::Completed>(*ending);
    };
    for (auto const& module: program.library)
        if (isCompleted() && !session.hasModule(module->compiled().name))
            ending = session.run(*module);
    for (auto& module: program.modules)
        if (isCompleted())
            ending = session.run(std::move(module));
    return ending;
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
                return failed(std::format("{}:{}:{}: check failed: {}",
                                          failure.file,
                                          failure.range.line,
                                          failure.range.column,
                                          toString(failure.kind)));
            },
            [&](runtime::RuntimeFailure const& failure) {
                return failed(std::format("{}: check failed: {}", file, failure.message));
            },
            [](runtime::Exited const& exited) { return Exit { .code = exited.code, .message = {} }; },
            [](runtime::Cancelled const&) { return Exit { .code = CancelledExitCode, .message = {} }; },
            [&](runtime::Abandoned const& abandoned) {
                return failed(std::format("{}: {}", file, abandoned.reason));
            },
        },
        ending);
}

} // namespace endo::program
