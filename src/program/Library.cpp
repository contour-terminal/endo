// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <ranges>
#include <utility>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/CompiledModule.hpp>
#include <codegen/Compiler.hpp>
#include <frontend/Diagnostic.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <program/Library.hpp>
#include <typedtree/Tree.hpp>
#include <verifier/Proofs.hpp>

namespace endo::program
{

namespace
{
    /// The trees of all library files, or why there are none.
    using Trees = std::expected<std::vector<typedtree::Tree>, std::vector<frontend::Diagnostic>>;

    /// @return The trees. They are made for the first module that is asked for.
    [[nodiscard]] Trees const& libraryTrees()
    {
        static auto const trees = frontend::lowerLibrary(frontend::builtInLibrary());
        return trees;
    }

    /// Compiles a module of the library. Its checks are left out: endo-precompile-library has proven them, or
    /// endo could not be built.
    [[nodiscard]] std::expected<LibraryModule, std::string> compiled(std::string_view name,
                                                                     codegen::ValueMemory memory)
    {
        auto const& trees = libraryTrees();
        if (!trees)
            return std::unexpected { std::format(
                "the library has no trees: {}", trees.error().empty() ? "" : trees.error().front().message) };
        auto const tree = std::ranges::find_if(*trees, [&](typedtree::Tree const& each) {
            return codegen::libraryModuleOf(each.fileName()) == name;
        });
        if (tree == trees->end())
            return std::unexpected { std::format("there is no module '{}'", name) };
        return codegen::compileLibrary(*tree, verifier::tableOfProven(*tree), memory)
            .transform([](codegen::CompiledModule module) -> LibraryModule {
                return std::make_shared<runtime::SharedModule const>(std::move(module));
            })
            .transform_error([&](codegen::CompileError const& error) {
                auto const line = error.range.value_or(frontend::SourceRange {}).line;
                return std::format("{}:{}: {}", tree->fileName(), line, error.message);
            });
    }
} // namespace

LibraryCompiler& LibraryCompiler::instance()
{
    static auto compiler = LibraryCompiler { codegen::ValueMemory::Collected };
    return compiler;
}

LibraryCompiler& LibraryCompiler::counted()
{
    static auto compiler = LibraryCompiler { codegen::ValueMemory::Counted };
    return compiler;
}

std::expected<LibraryModule, std::string> LibraryCompiler::find(std::string_view name)
{
    auto const lock = std::scoped_lock { _mutex };
    auto known = _modules.find(name);
    if (known == _modules.end())
        known = _modules.emplace(std::string { name }, compiled(name, _memory)).first;
    return known->second;
}

} // namespace endo::program
