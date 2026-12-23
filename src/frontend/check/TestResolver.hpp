// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstdint>
#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Resolver.hpp>
#include <frontend/syntax/Parser.hpp>

/// Helpers for the tests of names.
namespace endo::frontend::testing
{

/// A module for a test.
struct TestModule
{
    std::string_view name;   ///< The name by which it is imported.
    std::string_view source; ///< Its text.
};

/// A resolved source with everything that was reported.
struct Resolved
{
    ResolvedFile file;
    std::vector<Diagnostic> diagnostics;
};

/// Parses and resolves a source.
/// @param source The source.
/// @param imported The modules that it can import.
/// @param kind What kind of file the source is.
/// @param access What it can do with the properties of the shell.
[[nodiscard]] inline Resolved resolvedWith(std::string_view source,
                                           ModuleExports const& imported,
                                           typedtree::FileKind kind = typedtree::FileKind::Script,
                                           PropertyAccess access = PropertyAccess::Full)
{
    auto diagnostics = Diagnostics { "t.endo" };
    auto file = resolve(syntax::parse(std::string { source }, "t.endo", diagnostics),
                        kind,
                        Catalogue::builtIn(),
                        imported,
                        diagnostics,
                        access);
    auto const all = diagnostics.all();
    return { .file = std::move(file), .diagnostics = { all.begin(), all.end() } };
}

/// Parses and resolves a source.
/// @param source The source.
/// @param modules The modules that it can import; each one can import those in front of it.
/// @param kind What kind of file the source is.
[[nodiscard]] inline Resolved resolved(std::string_view source,
                                       std::vector<TestModule> const& modules = {},
                                       typedtree::FileKind kind = typedtree::FileKind::Script)
{
    auto exports = ModuleExports {};
    for (auto const& module: modules)
    {
        auto const file = resolvedWith(module.source, exports, typedtree::FileKind::Module).file;
        exports.emplace(module.name,
                        std::make_shared<ModuleInterface>(interfaceOf(file, std::string { module.name })));
    }
    return resolvedWith(source, exports, kind);
}

/// @return One line for each diagnostic: its place, the message and, behind `->`, the hint.
[[nodiscard]] inline std::string messages(std::vector<Diagnostic> const& diagnostics)
{
    auto text = std::string {};
    for (auto const& diagnostic: diagnostics)
    {
        text += std::format("{}:{} {}", diagnostic.range.line, diagnostic.range.column, diagnostic.message);
        if (!diagnostic.hint.empty())
            text += std::format(" -> {}", diagnostic.hint);
        text += '\n';
    }
    return text;
}

/// @return What is reported for a source, see messages().
[[nodiscard]] inline std::string errorsIn(std::string_view source,
                                          std::vector<TestModule> const& modules = {})
{
    return messages(resolved(source, modules).diagnostics);
}

/// Writes a target as a short text.
struct TargetText
{
    [[nodiscard]] std::string operator()(LocalRef const& ref) const
    {
        return std::format("local {}", std::to_underlying(ref.local));
    }

    [[nodiscard]] std::string operator()(TopLevelRef const& ref) const
    {
        return std::format("top {}", std::to_underlying(ref.binding));
    }

    [[nodiscard]] std::string operator()(ImportRef const& ref) const
    {
        return std::format("import {}:{}", ref.module, ref.name);
    }

    [[nodiscard]] std::string operator()(BuiltinRef const& ref) const { return "builtin " + ref.name; }

    [[nodiscard]] std::string operator()(TypeRef const& ref) const
    {
        return std::format("type {}:{}", ref.module, ref.name);
    }

    [[nodiscard]] std::string operator()(CaseRef const& ref) const
    {
        return std::format("case {}:{}.{}", ref.type.module, ref.type.name, ref.name);
    }

    [[nodiscard]] std::string operator()(TryRef const& ref) const
    {
        return std::format("try {}:{}", ref.type.module, ref.type.name);
    }

    [[nodiscard]] std::string operator()(ConditionRef const& ref) const { return "condition " + ref.name; }
};

/// @return All targets in a source as `line:column target`, in the order of their places, with `, ` in
///         between; or the messages, if there are any.
[[nodiscard]] inline std::string targetsIn(std::string_view source,
                                           std::vector<TestModule> const& modules = {})
{
    auto const result = resolved(source, modules);
    if (!result.diagnostics.empty())
        return messages(result.diagnostics);
    auto found = std::vector<std::tuple<uint32_t, uint32_t, std::string>> {};
    auto const collect = [&](this auto const& self, auto const& node) -> void {
        if (auto const target = result.file.targets.find(node.id); target != result.file.targets.end())
            found.emplace_back(node.range.line, node.range.column, std::visit(TargetText {}, target->second));
        syntax::forEachChild(node, self);
    };
    for (auto const& statement: result.file.file.statements)
        collect(*statement);
    std::ranges::stable_sort(found);
    auto text = std::string {};
    for (auto const& [line, column, target]: found)
        text += std::format("{}{}:{} {}", text.empty() ? "" : ", ", line, column, target);
    return text;
}

} // namespace endo::frontend::testing
