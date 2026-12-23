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
        frontend::TypedFile file;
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
    [[nodiscard]] CheckedFile check(frontend::syntax::File file,
                                    typedtree::FileKind kind,
                                    frontend::ModuleExports const& imported,
                                    Diagnostics diagnostics)
    {
        auto const& catalogue = frontend::Catalogue::builtIn();
        auto names = frontend::resolve(std::move(file), kind, catalogue, imported, diagnostics);
        auto typed = frontend::infer(std::move(names), catalogue, imported, diagnostics);
        frontend::checkExhaustiveness(typed, diagnostics);
        frontend::checkRules(typed, catalogue, diagnostics);
        return { .file = std::move(typed), .diagnostics = std::move(diagnostics) };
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
            auto const imported = exportsOf(module.imports);
            checked.push_back(check(std::move(module.file),
                                    typedtree::FileKind::Module,
                                    imported,
                                    std::move(module.diagnostics)));
            interfaces.push_back(std::make_shared<frontend::ModuleInterface>(
                frontend::interfaceOf(checked.back().file, std::move(module.name), imported)));
        }
        checked.push_back(check(
            std::move(file), frontend::fileKindOf(path), exportsOf(graph.imports), std::move(diagnostics)));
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
                                          frontend::ModuleSource& modules)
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
    for (auto const& [file, unused]: files)
    {
        auto diagnostics = Diagnostics { file.resolved.file.name };
        if (auto tree = frontend::lower(file, frontend::Catalogue::builtIn(), diagnostics))
            trees.push_back(*std::move(tree));
        else
            append(missing, diagnostics.all());
    }
    if (trees.size() != files.size())
        return std::unexpected { Rejection { .kind = RejectionKind::NotSupported,
                                             .diagnostics = std::move(missing) } };

    auto program = Program { .modules = {}, .warnings = std::move(reported) };
    for (auto const& tree: trees)
    {
        auto module = codegen::compile(tree, {});
        if (!module)
            return std::unexpected { rejectionOf(std::move(module).error(),
                                                 std::string { tree.fileName() }) };
        program.modules.push_back(*std::move(module));
    }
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
    for (auto& module: program.modules)
    {
        ending = session.run(std::move(module));
        if (!ending || !std::holds_alternative<runtime::Completed>(*ending))
            break;
    }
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
