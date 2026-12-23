// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <functional>
#include <span>

#include <codegen/Builtins.hpp>

namespace endo::codegen
{

namespace
{
    using enum BuiltinHome;
    using enum typedtree::MarkKind;

    constexpr auto ShiftMarks = std::array { ShiftAmount };

    /// The built-ins, by name.
    constexpr auto Builtins = std::to_array<Builtin>({
        { .name = "Command.endLine", .home = RuntimeModule, .import = "command_end_line", .marks = {} },
        { .name = "Command.home", .home = RuntimeModule, .import = "command_home", .marks = {} },
        { .name = "Command.quote", .home = RuntimeModule, .import = "command_quote", .marks = {} },
        { .name = "append", .home = InPlace, .import = {}, .marks = {} },
        { .name = "byte_length", .home = InPlace, .import = {}, .marks = {} },
        { .name = "codepoint_length", .home = RuntimeModule, .import = "codepoint_length", .marks = {} },
        { .name = "concat", .home = InPlace, .import = {}, .marks = {} },
        { .name = "exit", .home = RuntimeModule, .import = "exit_with", .marks = {} },
        { .name = "force", .home = RuntimeModule, .import = "force", .marks = {} },
        { .name = "length", .home = RuntimeModule, .import = "length", .marks = {} },
        { .name = "println", .home = RuntimeModule, .import = "println", .marks = {} },
        { .name = "range", .home = InPlace, .import = {}, .marks = {} },
        { .name = "shiftLeft", .home = InPlace, .import = {}, .marks = ShiftMarks },
        { .name = "shiftRight", .home = InPlace, .import = {}, .marks = ShiftMarks },
        { .name = "toText", .home = RuntimeModule, .import = "to_text", .marks = {} },
    });
    // In order, and none twice.
    static_assert(std::ranges::adjacent_find(Builtins, std::ranges::greater_equal {}, &Builtin::name)
                  == Builtins.end());
    // The check of a mark is written where the built-in is called.
    static_assert(std::ranges::all_of(Builtins, [](Builtin const& it) {
        return it.home == InPlace || it.marks.empty();
    }));
} // namespace

Builtin const* findBuiltin(std::string_view name) noexcept
{
    auto const rows = std::span { Builtins };
    auto const row = std::ranges::lower_bound(rows, name, {}, &Builtin::name);
    return row != rows.end() && row->name == name ? &*row : nullptr;
}

} // namespace endo::codegen
