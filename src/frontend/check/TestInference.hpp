// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <ctime>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <frontend/check/Inference.hpp>
#include <frontend/check/TestResolver.hpp>
#include <frontend/syntax/TestHint.hpp>

/// Helpers for the tests of types.
namespace endo::frontend::testing
{

/// A source with its types and everything that was reported.
struct Inferred
{
    TypedFile file;
    std::vector<Diagnostic> diagnostics;
};

/// Parses, resolves and infers a source.
[[nodiscard]] inline Inferred inferred(std::string_view source)
{
    auto names = resolved(source);
    auto diagnostics = Diagnostics { "t.endo" };
    auto file = infer(std::move(names.file), Catalogue::builtIn(), {}, diagnostics);
    auto const types = diagnostics.all();
    auto all = std::move(names.diagnostics);
    all.insert(all.end(), types.begin(), types.end());
    return { .file = std::move(file), .diagnostics = std::move(all) };
}

/// @return The type of the last function or value of a source, or the messages if there are any.
[[nodiscard]] inline std::string lastType(std::string_view source)
{
    auto const result = inferred(source);
    if (!result.diagnostics.empty())
        return messages(result.diagnostics);
    auto const& bindings = result.file.resolved.bindings;
    if (bindings.empty())
        return "no definition";
    auto const type = result.file.exports.find(bindings.back().name);
    return type == result.file.exports.end() ? "no type" : toString(type->second);
}

/// @return The type arguments of each use of something generic as `line:column types`, in the order of their
///         places, with `, ` in between; or the messages, if there are any.
[[nodiscard]] inline std::string argumentsIn(std::string_view source)
{
    auto const result = inferred(source);
    if (!result.diagnostics.empty())
        return messages(result.diagnostics);
    auto text = std::string {};
    auto const visit = [&](this auto const& self, auto const& node) -> void {
        if (auto const uses = result.file.typeArguments.find(node.id);
            uses != result.file.typeArguments.end())
        {
            text += std::format("{}{}:{}", text.empty() ? "" : ", ", node.range.line, node.range.column);
            for (auto const type: uses->second)
                text += " " + toString(Scheme { .types = result.file.types, .type = type, .variables = {} });
        }
        syntax::forEachChild(node, self);
    };
    for (auto const& statement: result.file.resolved.file.statements)
        visit(*statement);
    return text;
}

/// @return What is reported for a source, and which code in the hints does not parse.
[[nodiscard]] inline std::string typeErrorsIn(std::string_view source)
{
    auto const result = inferred(source);
    auto text = messages(result.diagnostics);
    for (auto const& diagnostic: result.diagnostics)
        for (auto const& code: syntax::testing::codeIn(diagnostic.hint))
            if (auto const mistake = syntax::testing::mistakeInCode(code); !mistake.empty())
                text += std::format("the hint does not parse: {}", mistake);
    return text;
}

/// Measures the time of a function. It is the time of the processor, so that other programs hardly matter,
/// and the shorter one of two runs.
/// @return The time in seconds.
[[nodiscard]] inline double timeOf(std::function<void()> const& body)
{
    auto const measure = [&] {
        auto const start = std::clock();
        body();
        return static_cast<double>(std::clock() - start) / CLOCKS_PER_SEC;
    };
    auto const first = measure();
    return std::min(first, measure());
}

} // namespace endo::frontend::testing
