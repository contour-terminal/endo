// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include <codegen/Builtins.hpp>

namespace endo::codegen
{

namespace
{
    using enum BuiltinHome;
    using enum typedtree::MarkKind;

    constexpr auto DivisionMark = std::array { DivisionByZero };
    constexpr auto ExponentMark = std::array { NegativeExponent };
    constexpr auto OverflowMark = std::array { Overflow };
    constexpr auto ShiftMark = std::array { ShiftAmount };
    constexpr auto SumMarks = std::array { Overflow, NotANumber };

    constexpr auto PreludeModule = std::string_view { "library/Prelude" };
    constexpr auto SeqModule = std::string_view { "library/Seq" };
    constexpr auto BufferFile = std::string_view { "library/Buffer" };
    constexpr auto ConnectionFile = std::string_view { "library/Connection" };
    constexpr auto FileFile = std::string_view { "library/File" };

    /// The built-ins, by name.
    constexpr auto Builtins = std::to_array<Builtin>({
        { .name = "Atomic.change", .home = BuffersModule, .import = "atomic_change", .marks = {} },
        { .name = "Atomic.exchange", .home = BuffersModule, .import = "atomic_exchange", .marks = {} },
        { .name = "Atomic.get", .home = BuffersModule, .import = "atomic_get", .marks = {} },
        { .name = "Atomic.make", .home = BuffersModule, .import = "atomic_make", .marks = {} },
        { .name = "Atomic.replace", .home = BuffersModule, .import = "atomic_replace", .marks = {} },
        { .name = "Atomic.set", .home = BuffersModule, .import = "atomic_set", .marks = {} },
        { .name = "Buffer.address", .home = BuffersModule, .import = "address", .marks = {} },
        { .name = "Buffer.append", .home = BuffersModule, .import = "append", .marks = {} },
        { .name = "Buffer.extend", .home = BuffersModule, .import = "extend", .marks = {} },
        { .name = "Buffer.free", .home = BuffersModule, .import = "free", .marks = {} },
        { .name = "Buffer.get", .home = Library, .import = "get", .marks = {}, .module = BufferFile },
        { .name = "Buffer.itemAt", .home = BuffersModule, .import = "item_at", .marks = {} },
        { .name = "Buffer.length", .home = BuffersModule, .import = "length", .marks = {} },
        { .name = "Buffer.make", .home = BuffersModule, .import = "make", .marks = {} },
        { .name = "Buffer.ofList", .home = BuffersModule, .import = "of_list", .marks = {} },
        { .name = "Buffer.pop", .home = Library, .import = "pop", .marks = {}, .module = BufferFile },
        { .name = "Buffer.putAt", .home = BuffersModule, .import = "put_at", .marks = {} },
        { .name = "Buffer.reserve", .home = BuffersModule, .import = "reserve", .marks = {} },
        { .name = "Buffer.set", .home = Library, .import = "set", .marks = {}, .module = BufferFile },
        { .name = "Buffer.shorten", .home = BuffersModule, .import = "shorten", .marks = {} },
        { .name = "Buffer.swap", .home = Library, .import = "swap", .marks = {}, .module = BufferFile },
        { .name = "Buffer.toList", .home = BuffersModule, .import = "to_list", .marks = {} },
        { .name = "Command.data", .home = Host, .import = {}, .marks = {} },
        { .name = "Command.dataWords", .home = Host, .import = {}, .marks = {} },
        { .name = "Command.endLine", .home = RuntimeModule, .import = "command_end_line", .marks = {} },
        { .name = "Command.home", .home = RuntimeModule, .import = "command_home", .marks = {} },
        { .name = "Command.notEmpty",
          .home = Library,
          .import = "Command.notEmpty",
          .marks = {},
          .module = PreludeModule },
        { .name = "Command.quote", .home = RuntimeModule, .import = "command_quote", .marks = {} },
        { .name = "Completion.described", .home = Host, .import = {}, .marks = {} },
        { .name = "Completion.detailed", .home = Host, .import = {}, .marks = {} },
        { .name = "Completion.entry", .home = Host, .import = {}, .marks = {} },
        { .name = "Completion.register", .home = Host, .import = {}, .marks = {} },
        { .name = "Completion.text", .home = Host, .import = {}, .marks = {} },
        { .name = "Connection.answer", .home = Host, .import = {}, .marks = {} },
        { .name = "Connection.answerAt", .home = Host, .import = {}, .marks = {} },
        { .name = "Connection.answerBytes",
          .home = Library,
          .import = "answerBytes",
          .marks = {},
          .module = ConnectionFile },
        { .name = "Connection.close", .home = Host, .import = {}, .marks = {} },
        { .name = "Connection.path", .home = Host, .import = {}, .marks = {} },
        { .name = "DateTime.fromEpoch", .home = Host, .import = {}, .marks = {} },
        { .name = "DateTime.now", .home = Host, .import = {}, .marks = {} },
        { .name = "Env.set", .home = Host, .import = {}, .marks = {} },
        { .name = "File.appendAll", .home = Host, .import = {}, .marks = {} },
        { .name = "File.close", .home = Host, .import = {}, .marks = {} },
        { .name = "File.delete", .home = Host, .import = {}, .marks = {} },
        { .name = "File.exists", .home = Host, .import = {}, .marks = {} },
        { .name = "File.open", .home = Host, .import = {}, .marks = {} },
        { .name = "File.read", .home = Library, .import = "read", .marks = {}, .module = FileFile },
        { .name = "File.readAll", .home = Host, .import = {}, .marks = {} },
        { .name = "File.readAt", .home = Host, .import = {}, .marks = {} },
        { .name = "File.readLine", .home = Host, .import = {}, .marks = {} },
        { .name = "File.size", .home = Host, .import = {}, .marks = {} },
        { .name = "File.write", .home = Library, .import = "write", .marks = {}, .module = FileFile },
        { .name = "File.writeAll", .home = Host, .import = {}, .marks = {} },
        { .name = "File.writeAt", .home = Host, .import = {}, .marks = {} },
        { .name = "FileMode.fromBits", .home = InPlace, .import = {}, .marks = {} },
        { .name = "FileMode.group",
          .home = Library,
          .import = "FileMode.group",
          .marks = {},
          .module = PreludeModule },
        { .name = "FileMode.other",
          .home = Library,
          .import = "FileMode.other",
          .marks = {},
          .module = PreludeModule },
        { .name = "FileMode.owner",
          .home = Library,
          .import = "FileMode.owner",
          .marks = {},
          .module = PreludeModule },
        { .name = "Json.query", .home = Host, .import = {}, .marks = {} },
        { .name = "Lock.at", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Lock.change", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Lock.make", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Lock.read", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Markdown.render", .home = Host, .import = {}, .marks = {} },
        { .name = "Markdown.toHtml", .home = Host, .import = {}, .marks = {} },
        { .name = "Markdown.toText", .home = Host, .import = {}, .marks = {} },
        { .name = "Option.bind",
          .home = Library,
          .import = "Option.bind",
          .marks = {},
          .module = PreludeModule },
        { .name = "Option.defaultValue",
          .home = Library,
          .import = "Option.defaultValue",
          .marks = {},
          .module = PreludeModule },
        { .name = "Option.map",
          .home = Library,
          .import = "Option.map",
          .marks = {},
          .module = PreludeModule },
        { .name = "Path.basename", .home = Host, .import = {}, .marks = {} },
        { .name = "Path.delimiter", .home = Host, .import = {}, .marks = {} },
        { .name = "Path.dirname", .home = Host, .import = {}, .marks = {} },
        { .name = "Path.isAbsolute", .home = Host, .import = {}, .marks = {} },
        { .name = "Path.join", .home = Host, .import = {}, .marks = {} },
        { .name = "Path.normalize", .home = Host, .import = {}, .marks = {} },
        { .name = "Path.separator", .home = Host, .import = {}, .marks = {} },
        { .name = "Path.temporary_directory", .home = Host, .import = {}, .marks = {} },
        { .name = "Process.kill", .home = Host, .import = {}, .marks = {} },
        { .name = "Process.signal", .home = Host, .import = {}, .marks = {} },
        { .name = "Prompt.expand", .home = Host, .import = {}, .marks = {} },
        { .name = "Prompt.get", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Prompt.lastExitCode", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Prompt.set", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Prompt.setFunction", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Prompt.show", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Prompt.words", .home = Host, .import = {}, .marks = {} },
        { .name = "Seq.each", .home = Library, .import = "each", .marks = {}, .module = SeqModule },
        { .name = "Seq.take", .home = Library, .import = "take", .marks = {}, .module = SeqModule },
        { .name = "Seq.toList", .home = Library, .import = "toList", .marks = {}, .module = SeqModule },
        { .name = "Server.close", .home = Host, .import = {}, .marks = {} },
        { .name = "Server.listen", .home = Host, .import = {}, .marks = {} },
        { .name = "Server.next", .home = Host, .import = {}, .marks = {} },
        { .name = "Server.port", .home = Host, .import = {}, .marks = {} },
        { .name = "Shell.bind", .home = Host, .import = {}, .marks = {} },
        { .name = "Shell.loadEnvironment", .home = Host, .import = {}, .marks = {} },
        { .name = "Shell.resetBindings", .home = Host, .import = {}, .marks = {} },
        { .name = "Shell.setUserVariable", .home = Host, .import = {}, .marks = {} },
        { .name = "Shell.unbind", .home = Host, .import = {}, .marks = {} },
        { .name = "Size.fromBytes", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Size.fromGB", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "Size.fromKB", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "Size.fromMB", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "Size.fromTB", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "Thread.both", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Thread.each", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Thread.map", .home = InPlace, .import = {}, .marks = {} },
        { .name = "Thread.serve", .home = InPlace, .import = {}, .marks = {} },
        { .name = "TimeSpan.fromDays", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "TimeSpan.fromHours", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "TimeSpan.fromMilliseconds", .home = InPlace, .import = {}, .marks = {} },
        { .name = "TimeSpan.fromMinutes", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "TimeSpan.fromSeconds", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "abs", .home = InPlace, .import = {}, .marks = OverflowMark },
        { .name = "append", .home = InPlace, .import = {}, .marks = {} },
        { .name = "args", .home = Host, .import = {}, .marks = {} },
        { .name = "byte_length", .home = InPlace, .import = {}, .marks = {} },
        { .name = "bytes", .home = Host, .import = {}, .marks = {} },
        { .name = "charRange", .home = Host, .import = {}, .marks = {} },
        { .name = "checkedAdd", .home = InPlace, .import = {}, .marks = {} },
        { .name = "checkedDiv", .home = InPlace, .import = {}, .marks = {} },
        { .name = "checkedMod", .home = InPlace, .import = {}, .marks = {} },
        { .name = "checkedMul", .home = InPlace, .import = {}, .marks = {} },
        { .name = "checkedNeg", .home = InPlace, .import = {}, .marks = {} },
        { .name = "checkedPow", .home = InPlace, .import = {}, .marks = {} },
        { .name = "checkedSub", .home = InPlace, .import = {}, .marks = {} },
        { .name = "checkedSum", .home = InPlace, .import = {}, .marks = {} },
        { .name = "codepoint_length", .home = RuntimeModule, .import = "codepoint_length", .marks = {} },
        { .name = "codepoints", .home = Host, .import = {}, .marks = {} },
        { .name = "concat", .home = InPlace, .import = {}, .marks = {} },
        { .name = "contains", .home = Host, .import = {}, .marks = {} },
        { .name = "distinct", .home = Library, .import = "distinct", .marks = {}, .module = PreludeModule },
        { .name = "drop", .home = Library, .import = "drop", .marks = {}, .module = PreludeModule },
        { .name = "each", .home = Library, .import = "each", .marks = {}, .module = PreludeModule },
        { .name = "endsWith", .home = Host, .import = {}, .marks = {} },
        { .name = "env", .home = Host, .import = {}, .marks = {} },
        { .name = "exec", .home = Host, .import = {}, .marks = {} },
        { .name = "exists", .home = Library, .import = "exists", .marks = {}, .module = PreludeModule },
        { .name = "exit", .home = RuntimeModule, .import = "exit_with", .marks = {} },
        { .name = "fetch", .home = Host, .import = {}, .marks = {} },
        { .name = "filter", .home = Library, .import = "filter", .marks = {}, .module = PreludeModule },
        { .name = "find", .home = Library, .import = "find", .marks = {}, .module = PreludeModule },
        { .name = "flatten", .home = Library, .import = "flatten", .marks = {}, .module = PreludeModule },
        { .name = "fold", .home = Library, .import = "fold", .marks = {}, .module = PreludeModule },
        { .name = "forall", .home = Library, .import = "forall", .marks = {}, .module = PreludeModule },
        { .name = "force", .home = RuntimeModule, .import = "force", .marks = {} },
        { .name = "formatDateTime", .home = Host, .import = {}, .marks = {} },
        { .name = "formatMode", .home = Host, .import = {}, .marks = {} },
        { .name = "formatNumber", .home = Host, .import = {}, .marks = {} },
        { .name = "formatTimeSpan", .home = Host, .import = {}, .marks = {} },
        { .name = "fst", .home = Library, .import = "fst", .marks = {}, .module = PreludeModule },
        { .name = "grapheme_length", .home = Host, .import = {}, .marks = {} },
        { .name = "graphemes", .home = Host, .import = {}, .marks = {} },
        { .name = "groupBy", .home = Library, .import = "groupBy", .marks = {}, .module = PreludeModule },
        { .name = "head", .home = Library, .import = "head", .marks = {}, .module = PreludeModule },
        { .name = "httpServe", .home = Host, .import = {}, .marks = {} },
        { .name = "ignore", .home = Library, .import = "ignore", .marks = {}, .module = PreludeModule },
        { .name = "isEmpty", .home = Library, .import = "isEmpty", .marks = {}, .module = PreludeModule },
        { .name = "isExecutable", .home = Host, .import = {}, .marks = {} },
        { .name = "isReadable", .home = Host, .import = {}, .marks = {} },
        { .name = "isWritable", .home = Host, .import = {}, .marks = {} },
        { .name = "join", .home = Host, .import = {}, .marks = {} },
        { .name = "last", .home = Library, .import = "last", .marks = {}, .module = PreludeModule },
        { .name = "length", .home = RuntimeModule, .import = "length", .marks = {} },
        { .name = "lines", .home = Host, .import = {}, .marks = {} },
        { .name = "ls", .home = Host, .import = {}, .marks = {} },
        { .name = "map", .home = Library, .import = "map", .marks = {}, .module = PreludeModule },
        { .name = "markdown", .home = Host, .import = {}, .marks = {} },
        { .name = "max", .home = Library, .import = "max", .marks = {}, .module = PreludeModule },
        { .name = "min", .home = Library, .import = "min", .marks = {}, .module = PreludeModule },
        { .name = "not", .home = Library, .import = "not", .marks = {}, .module = PreludeModule },
        { .name = "nth", .home = Library, .import = "nth", .marks = {}, .module = PreludeModule },
        { .name = "old", .home = Library, .import = "old", .marks = {}, .module = PreludeModule },
        { .name = "parseF64", .home = Host, .import = {}, .marks = {} },
        { .name = "parseI64", .home = Host, .import = {}, .marks = {} },
        { .name = "print", .home = RuntimeModule, .import = "print", .marks = {} },
        { .name = "println", .home = RuntimeModule, .import = "println", .marks = {} },
        { .name = "ps", .home = Host, .import = {}, .marks = {} },
        { .name = "rand", .home = Host, .import = {}, .marks = {} },
        { .name = "range", .home = InPlace, .import = {}, .marks = {} },
        { .name = "rangeStep", .home = InPlace, .import = {}, .marks = {} },
        { .name = "reduce", .home = Library, .import = "reduce", .marks = {}, .module = PreludeModule },
        { .name = "repeat", .home = Host, .import = {}, .marks = {} },
        { .name = "replace", .home = Host, .import = {}, .marks = {} },
        { .name = "replicate", .home = Library, .import = "replicate", .marks = {}, .module = PreludeModule },
        { .name = "reverse", .home = Library, .import = "reverse", .marks = {}, .module = PreludeModule },
        { .name = "saturatingAdd", .home = InPlace, .import = {}, .marks = {} },
        { .name = "saturatingDiv", .home = InPlace, .import = {}, .marks = DivisionMark },
        { .name = "saturatingMul", .home = InPlace, .import = {}, .marks = {} },
        { .name = "saturatingNeg", .home = InPlace, .import = {}, .marks = {} },
        { .name = "saturatingPow", .home = InPlace, .import = {}, .marks = ExponentMark },
        { .name = "saturatingSub", .home = InPlace, .import = {}, .marks = {} },
        { .name = "shiftLeft", .home = InPlace, .import = {}, .marks = ShiftMark },
        { .name = "shiftRight", .home = InPlace, .import = {}, .marks = ShiftMark },
        { .name = "sleep", .home = Host, .import = {}, .marks = {} },
        { .name = "snd", .home = Library, .import = "snd", .marks = {}, .module = PreludeModule },
        { .name = "sort", .home = Library, .import = "sort", .marks = {}, .module = PreludeModule },
        { .name = "sortBy", .home = Library, .import = "sortBy", .marks = {}, .module = PreludeModule },
        { .name = "split", .home = Host, .import = {}, .marks = {} },
        { .name = "startsWith", .home = Host, .import = {}, .marks = {} },
        { .name = "sum", .home = InPlace, .import = {}, .marks = SumMarks },
        { .name = "tail", .home = Library, .import = "tail", .marks = {}, .module = PreludeModule },
        { .name = "take", .home = Library, .import = "take", .marks = {}, .module = PreludeModule },
        { .name = "time", .home = Host, .import = {}, .marks = {} },
        { .name = "toLower", .home = Host, .import = {}, .marks = {} },
        { .name = "toText", .home = RuntimeModule, .import = "to_text", .marks = {} },
        { .name = "toUpper", .home = Host, .import = {}, .marks = {} },
        { .name = "trd", .home = Library, .import = "trd", .marks = {}, .module = PreludeModule },
        { .name = "trim", .home = Host, .import = {}, .marks = {} },
        { .name = "tryBigint", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryI16", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryI32", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryI64", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryI8", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryU16", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryU32", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryU64", .home = InPlace, .import = {}, .marks = {} },
        { .name = "tryU8", .home = InPlace, .import = {}, .marks = {} },
        { .name = "turned", .home = RuntimeModule, .import = "turned", .marks = {} },
        { .name = "which", .home = Host, .import = {}, .marks = {} },
        { .name = "wrappingAdd", .home = InPlace, .import = {}, .marks = {} },
        { .name = "wrappingDiv", .home = InPlace, .import = {}, .marks = DivisionMark },
        { .name = "wrappingMul", .home = InPlace, .import = {}, .marks = {} },
        { .name = "wrappingNeg", .home = InPlace, .import = {}, .marks = {} },
        { .name = "wrappingPow", .home = InPlace, .import = {}, .marks = ExponentMark },
        { .name = "wrappingSub", .home = InPlace, .import = {}, .marks = {} },
        { .name = "zip", .home = Library, .import = "zip", .marks = {}, .module = PreludeModule },
    });
    // In order, and none twice.
    static_assert(std::ranges::adjacent_find(Builtins, std::ranges::greater_equal {}, &Builtin::name)
                  == Builtins.end());
    // The check of a mark is written where the built-in is called.
    static_assert(std::ranges::all_of(Builtins, [](Builtin const& it) {
        return it.home == InPlace || it.marks.empty();
    }));
    static_assert(std::ranges::all_of(Builtins, [](Builtin const& it) {
        return (it.home == Library) == it.module.starts_with(LibraryPrefix);
    }));
} // namespace

std::string libraryModuleOf(std::string_view fileName)
{
    constexpr auto Extension = std::string_view { ".endo" };
    if (fileName.ends_with(Extension))
        fileName.remove_suffix(Extension.size());
    return std::format("{}{}", LibraryPrefix, fileName);
}

Builtin const* findBuiltin(std::string_view name) noexcept
{
    auto const rows = std::span { Builtins };
    auto const row = std::ranges::lower_bound(rows, name, {}, &Builtin::name);
    return row != rows.end() && row->name == name ? &*row : nullptr;
}

std::span<Builtin const> builtins() noexcept
{
    return Builtins;
}

} // namespace endo::codegen
