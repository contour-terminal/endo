// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <frontend/check/Exhaustiveness.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/ImportGraph.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Library.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Rules.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/TestCorpus.hpp>

/// Helpers for tests with a program and all its modules.
namespace endo::frontend::testing
{

/// How far a program is checked.
enum class CheckedUntil : uint8_t
{
    Names, ///< What each name refers to.
    Rules, ///< Also the types, the patterns and the rules of the language.
};

/// Checks a program of the corpus with its modules.
/// @param source Finds the modules. The program lies in its folder `/`.
/// @return The messages of all its files.
[[nodiscard]] inline std::string messagesOf(syntax::testing::Program const& program,
                                            ModuleSource& source,
                                            CheckedUntil until)
{
    auto diagnostics = Diagnostics { program.name };
    auto file = syntax::parse(program.source, program.name, diagnostics);
    auto graph = loadImports(file, "/" + program.name, source, diagnostics);
    auto interfaces = std::vector<std::shared_ptr<ModuleInterface const>> {};
    auto text = std::string {};
    auto const check = [&](syntax::File parsed,
                           typedtree::FileKind kind,
                           std::string const& name,
                           ModuleImports const& imports,
                           Diagnostics& messages) {
        auto imported = ModuleExports {};
        for (auto const& [importName, index]: imports)
            imported.emplace(importName, interfaces.at(index));
        auto resolved = resolve(std::move(parsed),
                                kind,
                                builtInLibrary().catalogue,
                                imported,
                                messages,
                                propertyAccessOf(program.name));
        if (until == CheckedUntil::Names)
            return interfaceOf(resolved, name);
        auto const typed = infer(std::move(resolved), builtInLibrary().catalogue, imported, messages);
        checkExhaustiveness(typed, builtInLibrary().catalogue, imported, messages);
        checkRules(typed, builtInLibrary().catalogue, imported, messages);
        return interfaceOf(typed, name, imported);
    };
    auto const write = [&](Diagnostics const& messages, std::string const& content) {
        for (auto const& diagnostic: messages.all())
            text += formatDiagnostic(diagnostic, content);
    };
    for (auto& module: graph.modules)
    {
        interfaces.push_back(std::make_shared<ModuleInterface>(check(std::move(module.file),
                                                                     typedtree::FileKind::Module,
                                                                     module.name,
                                                                     module.imports,
                                                                     module.diagnostics)));
        write(module.diagnostics, module.source);
    }
    std::ignore = check(std::move(file), fileKindOf(program.name), graph.name, graph.imports, diagnostics);
    write(diagnostics, program.source);
    return text;
}

} // namespace endo::frontend::testing
