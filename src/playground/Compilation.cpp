// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <expected>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include <codegen/Builtins.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Checker.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <frontend/check/Modules.hpp>
#include <playground/Compilation.hpp>

namespace endo::playground
{

namespace
{
    using codegen::CompiledModule;
    using codegen::ValueMemory;
    using frontend::Diagnostic;
    using frontend::Severity;

    /// There are no other files in a browser.
    class NoModules final: public frontend::ModuleSource
    {
      public:
        [[nodiscard]] std::expected<frontend::LoadedModule, frontend::ImportError> load(
            std::string_view moduleName, std::filesystem::path const& /*importer*/) override
        {
            return std::unexpected { frontend::ImportError {
                .message =
                    std::format("there is no module '{}': the playground has only one file", moduleName),
                .searched = {},
                .hint = {} } };
        }

        [[nodiscard]] std::filesystem::path canonical(std::filesystem::path const& path) const override
        {
            return path;
        }

        void forgetFiles() override {}
    };

    [[nodiscard]] Diagnostic errorAt(std::string message, std::string file, frontend::SourceRange range)
    {
        return { .severity = Severity::Error,
                 .message = std::move(message),
                 .file = std::move(file),
                 .range = range,
                 .hint = {} };
    }

    [[nodiscard]] Diagnostic describe(codegen::CompileError error, std::string file)
    {
        return errorAt(
            std::move(error.message), std::move(file), error.range.value_or(frontend::SourceRange {}));
    }

    /// Compiles a module of the library when it is asked for the first time, and keeps it.
    /// @param memory Where the program keeps its values.
    [[nodiscard]] std::expected<CompiledModule, Diagnostic> libraryModule(std::string_view name,
                                                                          ValueMemory memory)
    {
        static auto const trees = frontend::lowerLibrary(frontend::builtInLibrary());
        static auto kept = std::map<ValueMemory, std::vector<CompiledModule>> {};
        auto& known = kept[memory];
        if (auto const found = std::ranges::find(known, name, &CompiledModule::name); found != known.end())
            return *found;
        if (!trees)
            return std::unexpected { trees.error().front() };
        auto const tree = std::ranges::find_if(*trees, [&](typedtree::Tree const& each) {
            return codegen::libraryModuleOf(each.fileName()) == name;
        });
        if (tree == trees->end())
            return std::unexpected { errorAt(std::format("there is no module '{}'", name), {}, {}) };
        // There is no solver in a browser, so all checks stay in.
        auto module = codegen::compileLibrary(*tree, {}, memory, codegen::MemorySharing::Unshared);
        if (!module)
            return std::unexpected { describe(std::move(module).error(), std::string { tree->fileName() }) };
        return known.emplace_back(*std::move(module));
    }

    /// Adds the modules of the library that a module imports, each behind those that it imports itself.
    [[nodiscard]] std::expected<void, Diagnostic> addLibrary(CompiledModule const& importer,
                                                             ValueMemory memory,
                                                             std::vector<CompiledModule>& modules)
    {
        for (auto const& name: importer.imports)
        {
            if (std::ranges::contains(modules, name, &CompiledModule::name))
                continue;
            auto module = libraryModule(name, memory);
            if (!module)
                return std::unexpected { std::move(module).error() };
            if (auto added = addLibrary(*module, memory, modules); !added)
                return added;
            modules.push_back(*std::move(module));
        }
        return {};
    }
} // namespace

Compilation compile(std::string source, std::string const& file)
{
    auto files = NoModules {};
    auto checker = frontend::Checker { frontend::Catalogue::builtIn(), files };
    auto results = checker.check(std::move(source), file);
    auto& checked = results.front();
    auto compilation = Compilation { .modules = {}, .diagnostics = std::move(checked.diagnostics) };
    auto& diagnostics = compilation.diagnostics;
    if (std::ranges::contains(diagnostics, Severity::Error, &Diagnostic::severity))
        return compilation;
    if (!checked.tree)
    {
        for (auto const& entry: checked.notSupported)
            diagnostics.push_back(errorAt(entry.what, file, entry.range));
        // Without modules there has to be an error, also if that is a defect.
        if (!std::ranges::contains(diagnostics, Severity::Error, &Diagnostic::severity))
            diagnostics.push_back(errorAt("the front end gives neither a tree nor a reason", file, {}));
        return compilation;
    }
    auto memory = ValueMemory::Counted;
    auto module = codegen::compileCounted(*checked.tree, {}, { .sharing = codegen::MemorySharing::Unshared });
    // As endo does, see program::compile().
    if (!module && module.error().kind == codegen::CompileErrorKind::NotSupported)
    {
        memory = ValueMemory::Collected;
        module = codegen::compile(*checked.tree, {});
    }
    if (!module)
    {
        diagnostics.push_back(describe(std::move(module).error(), file));
        return compilation;
    }
    if (auto added = addLibrary(*module, memory, compilation.modules); !added)
    {
        diagnostics.push_back(std::move(added).error());
        compilation.modules.clear();
        return compilation;
    }
    compilation.modules.push_back(*std::move(module));
    return compilation;
}

} // namespace endo::playground
