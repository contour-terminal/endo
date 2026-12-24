// SPDX-License-Identifier: Apache-2.0

/// @file Bridge.cpp
/// What JavaScript calls. Texts are in UTF-8 and end with a zero byte. The bytes of modules are named by
/// where they stand in the memory; run.mjs copies them.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>

#include <emscripten/emscripten.h>
#include <nlohmann/json.hpp>
#include <playground/Compilation.hpp>
#include <runtime/RuntimeModule.hpp>

namespace
{

using Json = nlohmann::json;

/// What stays until the next call, since JavaScript reads it.
struct State
{
    endo::playground::Compilation compilation;
    std::string answer;
};

State& state()
{
    static auto kept = State {};
    return kept;
}

Json describe(std::span<std::byte const> bytes)
{
    return { { "at", std::bit_cast<std::uintptr_t>(bytes.data()) }, { "size", bytes.size() } };
}

Json describe(endo::typedtree::SourceRange const& range)
{
    return { { "line", range.line },
             { "column", range.column },
             { "endLine", range.endLine },
             { "endColumn", range.endColumn } };
}

char const* answer(Json const& json)
{
    // A message can hold a part of the source, which need not be valid UTF-8.
    state().answer = json.dump(-1, ' ', false, Json::error_handler_t::replace);
    return state().answer.c_str();
}

} // namespace

extern "C"
{

    /// @return The bytes of the runtime module, as `{ at, size }`.
    EMSCRIPTEN_KEEPALIVE char const* endo_runtime()
    {
        return answer(describe(endo::runtime::runtimeModule()));
    }

    /// Compiles a program.
    /// @param source Its text.
    /// @return `{ modules: [{ name, file, bytes: { at, size }, marks }], diagnostics: [{ severity, message,
    /// hint, file,
    ///         range }] }`. Without modules, the program has a mistake.
    EMSCRIPTEN_KEEPALIVE char const* endo_compile(char const* source)
    {
        auto& compilation = state().compilation;
        compilation = endo::playground::compile(source, "playground.endo");
        auto modules = Json::array();
        for (auto const& module: compilation.modules)
        {
            auto marks = Json::array();
            for (auto const& mark: module.marks)
                marks.push_back(
                    { { "kind", std::to_underlying(mark.kind) }, { "range", describe(mark.range) } });
            modules.push_back({ { "name", module.name },
                                { "file", module.file },
                                { "bytes", describe(std::span { module.bytes }) },
                                { "marks", std::move(marks) } });
        }
        auto diagnostics = Json::array();
        for (auto const& each: compilation.diagnostics)
            diagnostics.push_back({ { "severity", std::to_underlying(each.severity) },
                                    { "message", each.message },
                                    { "hint", each.hint },
                                    { "file", each.file },
                                    { "range", describe(each.range) } });
        return answer({ { "modules", std::move(modules) }, { "diagnostics", std::move(diagnostics) } });
    }
}
