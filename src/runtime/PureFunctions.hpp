// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <runtime/natives/Calendar.hpp>
#include <runtime/natives/Json.hpp>
#include <runtime/natives/Markdown.hpp>
#include <runtime/natives/Records.hpp>
#include <runtime/natives/Text.hpp>

namespace endo::runtime
{

/// @param text A text, or nothing if it would be too long.
/// @return The text. Throws std::bad_alloc if there is none.
[[nodiscard]] inline std::string orOutOfMemory(std::optional<std::string> text)
{
    if (!text)
        throw std::bad_alloc {};
    return *std::move(text);
}

/// The table of the built-in functions that only compute. It does not know the engine, so endo and the
/// playground have the same ones; each makes host functions of them in its own way, by the types of their
/// parameters and results. Those have a Crossing, see Descriptions.hpp.
/// @param each Called with each name in the catalogue (library/Natives.endoi), and the pointer to its
///             function.
template <typename Each>
void forEachPureFunction(Each const& each)
{
    using namespace natives;
    using Text = std::string_view;
    using Texts = std::vector<std::string> const&;
    using std::string;

    // They only mark what a command gets, so whoever does not look for the mark has the value itself.
    each("Command.data", +[](Text text) { return string { text }; });
    each("Command.dataWords", +[](Texts texts) { return std::vector<string> { texts }; });
    each("trim", trim);
    each("toLower", toLower);
    each("toUpper", toUpper);
    each("contains", contains);
    each("startsWith", startsWith);
    each("endsWith", endsWith);
    each("replace", +[](Text part, Text by, Text text) { return orOutOfMemory(replace(part, by, text)); });
    each("split", split);
    each("lines", lines);
    each("join", +[](Text separator, Texts texts) { return orOutOfMemory(join(separator, texts)); });
    each("repeat", +[](int64_t count, Text text) { return orOutOfMemory(repeat(count, text)); });
    each("bytes", bytes);
    each("codepoints", codepoints);
    each("graphemes", graphemes);
    each("grapheme_length", graphemeLength);
    each("parseI64", parseI64);
    each("parseF64", parseF64);
    each("formatNumber", formatNumber);
    each("formatDateTime", formatDateTime);
    each("formatMode", +[](FileMode mode) { return formatMode(mode.bits); });
    each("formatTimeSpan", +[](TimeSpan time) { return formatTimeSpan(time.milliseconds); });
    each("markdown", +[](Text text) { return Markdown { string { text } }; });
    each("Markdown.toHtml", +[](Markdown const& text) { return markdownToHtml(text.content); });
    each("Markdown.toText", +[](Markdown const& text) { return markdownToText(text.content); });
    each("Json.query", jsonQuery);
    each("charRange", charRange);
    each("isReadable", +[](FileMode mode) { return isReadable(mode.bits); });
    each("isWritable", +[](FileMode mode) { return isWritable(mode.bits); });
    each("isExecutable", +[](FileMode mode) { return isExecutable(mode.bits); });
    each("DateTime.fromEpoch", dateTimeFromEpoch);
    each(
        "Completion.entry",
        +[](Text text) { return Completion { .text = string { text }, .description = {}, .detail = {} }; });
    each(
        "Completion.described", +[](Text text, Text description) {
            return Completion { .text = string { text },
                                .description = string { description },
                                .detail = {} };
        });
    each(
        "Completion.detailed", +[](Text text, Text description, Text detail) {
            return Completion { .text = string { text },
                                .description = string { description },
                                .detail = string { detail } };
        });
    each("Completion.text", +[](Completion const& completion) { return completion.text; });
}

} // namespace endo::runtime
