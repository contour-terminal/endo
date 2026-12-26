// SPDX-License-Identifier: Apache-2.0
//
// endo-precompile-library: the build tool that proves and compiles the built-in functions written in Endo,
// and writes them as a C++ source.
//
//     endo-precompile-library <output.cpp>
//
// A check that is not proven to hold fails the build. So the compiled functions have none, except for what
// programs could break.
//
// The output defines endo::program::embeddedModules() (EmbeddedLibrary.hpp). It has the WebAssembly modules
// for both kinds of memory, and their machine code for the kind of machine that the tool runs on. If that
// cannot be made, see module/Precompile.cpp in src/runtime, the source has only the WebAssembly modules, and
// endo makes the machine code when a program needs it.

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iostream>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/CompiledModule.hpp>
#include <frontend/catalogue/LibraryFile.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Lowering.hpp>
#include <program/Library.hpp>
#include <runtime/module/Precompiling.hpp>
#include <typedtree/Tree.hpp>
#include <verifier/DirectSolver.hpp>
#include <verifier/Proofs.hpp>
#include <verifier/Z3Library.hpp>

namespace
{

/// @return A name as a string literal.
/// @throws std::runtime_error if it has characters that no name of a library file has.
std::string literal(std::string_view name)
{
    constexpr auto Known =
        std::string_view { "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/._-" };
    if (name.find_first_not_of(Known) != std::string_view::npos)
        throw std::runtime_error { std::format("the name '{}' cannot be written", name) };
    return std::format("\"{}\"", name);
}

/// Compiles a module to machine code.
/// @return The object; empty, after a warning, if there is none.
std::vector<std::byte> objectOf(endo::codegen::CompiledModule const& module)
{
    auto object = endo::runtime::precompile(module.bytes);
    if (object)
        return *std::move(object);
    std::cerr << std::format(
        "endo-precompile-library: warning: endo will compile '{}' whenever it needs it: {}\n",
        module.name,
        object.error().message);
    return {};
}

/// Writes the constants of one module.
/// @param number Makes their names different from those of the others.
std::string constantsOf(endo::codegen::CompiledModule const& module, std::size_t number)
{
    auto source = std::format(
        "constexpr auto Imports{} = std::array<std::string_view, {}> {{", number, module.imports.size());
    for (auto const& import: module.imports)
        source += std::format(" {},", literal(import));
    // The pairs of braces that an array of structures needs are wrong for an empty one.
    auto const [open, close] = module.marks.empty() ? std::pair { "{", "};" } : std::pair { "{ {", "} };" };
    source += std::format(
        " }};\nconstexpr auto Marks{} = std::array<Mark, {}> {}\n", number, module.marks.size(), open);
    for (auto const& [kind, range]: module.marks)
        source += std::format("    {{ MarkKind {{ {} }}, {{ {}, {}, {}, {} }} }},\n",
                              std::to_underlying(kind),
                              range.line,
                              range.column,
                              range.endLine,
                              range.endColumn);
    source += std::format("{}\n", close);
    return source + endo::runtime::numbersWith(std::format("Module{}", number), module.bytes);
}

/// What the source says of some modules.
struct Written
{
    std::string constants;
    std::string entries;
    std::size_t count = 0;
};

/// @param modules The modules.
/// @param first The number of the first one, as each has its own.
Written written(std::span<endo::program::LibraryModule const> modules, std::size_t first)
{
    auto result = Written { .constants = {}, .entries = {}, .count = modules.size() };
    for (auto const& [index, shared]: std::views::enumerate(modules))
    {
        auto const& module = shared->compiled();
        if (!module.commands.empty() || !module.tables.empty() || module.session)
            throw std::runtime_error { std::format(
                "'{}' runs commands or shows values, which cannot be written yet", module.name) };
        auto const number = first + static_cast<std::size_t>(index);
        auto const object = objectOf(module);
        result.constants += constantsOf(module, number);
        result.constants += endo::runtime::numbersWith(std::format("Object{}", number), object);
        result.entries += std::format("    EmbeddedModule {{\n"
                                      "        .name = {1},\n"
                                      "        .file = {2},\n"
                                      "        .imports = Imports{0},\n"
                                      "        .marks = Marks{0},\n"
                                      "        .module = {{ .numbers = Module{0}, .size = {3} }},\n"
                                      "        .object = {{ .numbers = Object{0}, .size = {4} }},\n"
                                      "    }},\n",
                                      number,
                                      literal(module.name),
                                      literal(module.file),
                                      module.bytes.size(),
                                      object.size());
    }
    return result;
}

/// Writes the source.
/// @param collected The modules with collected values.
/// @param counted Those with counted values.
std::string sourceWith(std::span<endo::program::LibraryModule const> collected,
                       std::span<endo::program::LibraryModule const> counted)
{
    auto const first = written(collected, 0);
    auto const second = written(counted, first.count);
    return std::format("// Generated by endo-precompile-library. Do not edit.\n"
                       "#include <program/EmbeddedLibrary.hpp>\n"
                       "\n"
                       "#include <array>\n"
                       "#include <cstddef>\n"
                       "#include <cstdint>\n"
                       "#include <span>\n"
                       "#include <string_view>\n"
                       "\n"
                       "namespace\n"
                       "{{\n"
                       "using endo::program::EmbeddedModule;\n"
                       "using endo::typedtree::Mark;\n"
                       "using endo::typedtree::MarkKind;\n"
                       "\n"
                       "{}"
                       "constexpr auto Collected = std::array<EmbeddedModule, {}> {{\n"
                       "{}"
                       "}};\n"
                       "{}"
                       "constexpr auto Counted = std::array<EmbeddedModule, {}> {{\n"
                       "{}"
                       "}};\n"
                       "}} // namespace\n"
                       "\n"
                       "std::span<EmbeddedModule const> endo::program::embeddedModules(\n"
                       "    endo::codegen::ValueMemory memory) noexcept\n"
                       "{{\n"
                       "    if (memory == endo::codegen::ValueMemory::Counted)\n"
                       "        return Counted;\n"
                       "    return Collected;\n"
                       "}}\n",
                       first.constants,
                       first.count,
                       first.entries,
                       second.constants,
                       second.count,
                       second.entries);
}

/// Proves that no check in the library fails and that all of it ends, as `endo check --prove` does.
/// @return Whether that is so. If not, it has printed what is open.
bool proveLibrary()
{
    using namespace endo;
    auto z3 = verifier::loadZ3();
    if (!z3)
        throw std::runtime_error { "Z3, which has to prove the library, cannot be loaded" };
    auto solver = verifier::DirectSolver { std::move(z3) };
    auto const trees = frontend::lowerLibrary(frontend::builtInLibrary(), frontend::Promises::Checked);
    if (!trees)
        throw std::runtime_error { "the library has no trees" };
    auto open = 0;
    for (auto const& tree: *trees)
    {
        auto const proofs = verifier::prove(tree, {}, solver);
        if (!proofs)
            throw std::runtime_error { "Z3 ended without an answer" };
        for (auto const& proof: *proofs | std::views::filter(verifier::isMistake))
        {
            auto const mark = proof.mark ? tree.mark(*proof.mark) : typedtree::Mark {};
            auto const range = proof.place.value_or(mark.range);
            auto example = std::string {};
            for (auto const& [name, value]: proof.verdict.example)
                example += std::format(", {} = {}", name, value);
            std::cerr << std::format("{}:{}:{}: error: not proven: {}{}\n",
                                     tree.fileName(),
                                     range.line,
                                     range.column,
                                     typedtree::toString(mark.kind),
                                     example);
            ++open;
        }
    }
    return open == 0;
}

/// @return The modules of all library files that are written in Endo.
std::vector<endo::program::LibraryModule> compileLibrary(endo::program::LibraryCompiler& compiler)
{
    auto modules = std::vector<endo::program::LibraryModule> {};
    for (auto const& file: endo::frontend::embeddedLibraryFiles())
    {
        if (std::filesystem::path { file.name }.extension() != ".endo")
            continue;
        auto module = compiler.find(endo::codegen::libraryModuleOf(file.name));
        if (!module)
            throw std::runtime_error { module.error() };
        modules.push_back(*std::move(module));
    }
    return modules;
}

} // namespace

int main(int argc, char const* argv[])
{
    try
    {
        auto const arguments = std::span { argv, static_cast<std::size_t>(argc) };
        if (arguments.size() != 2)
        {
            std::cerr << "usage: endo-precompile-library <output.cpp>\n";
            return EXIT_FAILURE;
        }
        if (!proveLibrary())
            return EXIT_FAILURE;
        auto const source = sourceWith(compileLibrary(endo::program::LibraryCompiler::instance()),
                                       compileLibrary(endo::program::LibraryCompiler::counted()));
        auto const path = std::filesystem::path { arguments[1] };
        auto file = std::ofstream { path, std::ios::binary };
        file << source;
        file.close();
        if (!file)
        {
            std::cerr << path.string() << ": error: cannot write the file\n";
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
    catch (std::exception const& error)
    {
        std::cerr << "endo-precompile-library: error: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
