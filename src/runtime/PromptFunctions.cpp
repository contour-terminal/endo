// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Roots.hpp>
#include <runtime/PromptFunctions.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/ShellProperties.hpp>
#include <runtime/ValueDisplay.hpp>
#include <runtime/Values.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{
    constexpr auto I32 = api::ValueType { .kind = api::ValueKind::I32 };
    constexpr auto I64 = api::ValueType { .kind = api::ValueKind::I64 };

    constexpr auto LastExitCodeName = std::string_view { "prompt_last_exit_code" };
    constexpr auto SetNumberName = std::string_view { "prompt_set_number" };
    constexpr auto SetTextName = std::string_view { "prompt_set_text" };
    constexpr auto GetNumberName = std::string_view { "prompt_get_number" };
    constexpr auto ShowTableName = std::string_view { "prompt_show_table" };
    constexpr auto GetTextName = std::string_view { "prompt_get_text" };

    using Outcome = std::expected<void, api::Abrupt>;

    std::string textIn(HostServices const& services, api::Value const& value)
    {
        return readText(services.store, std::get<api::Ref>(value)).value_or(std::string {});
    }

    /// The value that a number of the kind @p kind stands for.
    PropertyValue valueOf(PropertyNumber kind, uint64_t bits)
    {
        switch (kind)
        {
            case PropertyNumber::Bool: return bits != 0;
            case PropertyNumber::Integer: return static_cast<int64_t>(bits);
            case PropertyNumber::Case: break;
        }
        return PropertyCase { static_cast<uint32_t>(bits) };
    }

    /// The number of the kind @p kind that stands for @p value; nothing if it is of another kind.
    std::optional<uint64_t> numberOf(PropertyNumber kind, PropertyValue const& value)
    {
        auto const only = [&](PropertyNumber its, uint64_t bits) {
            return its == kind ? std::optional { bits } : std::nullopt;
        };
        return std::visit(
            core::Overloaded {
                [&](bool flag) { return only(PropertyNumber::Bool, flag ? 1 : 0); },
                [&](int64_t number) { return only(PropertyNumber::Integer, static_cast<uint64_t>(number)); },
                [&](PropertyCase const& it) { return only(PropertyNumber::Case, it.number); },
                [](std::string const&) { return std::optional<uint64_t> {}; },
            },
            value);
    }

    Outcome set(HostServices const& services,
                std::string_view function,
                std::string const& name,
                PropertyValue const& value)
    {
        auto const change =
            services.properties != nullptr ? services.properties->set(name, value) : PropertyChange::Refused;
        if (change == PropertyChange::MadeWithoutFunctions)
            services.shellFunctions.clear();
        if (change == PropertyChange::Refused)
            return hostFailure(services, function, "there is no property '" + name + "' of this type");
        return {};
    }

    std::optional<PropertyValue> get(HostServices const& services, std::string const& name)
    {
        return services.properties != nullptr ? services.properties->get(name) : std::nullopt;
    }

    Outcome lastExitCode(HostServices const& services,
                         std::span<api::Value const> /*args*/,
                         std::span<api::Value> results)
    {
        results[0] = api::I64 { static_cast<uint64_t>(int64_t { services.lastExitCode }) };
        return {};
    }

    Outcome setNumber(HostServices const& services,
                      std::span<api::Value const> args,
                      std::span<api::Value> /*results*/)
    {
        auto const kind = static_cast<PropertyNumber>(std::get<api::I32>(args[1]).bits);
        return set(services,
                   SetNumberName,
                   textIn(services, args[0]),
                   valueOf(kind, std::get<api::I64>(args[2]).bits));
    }

    Outcome setText(HostServices const& services,
                    std::span<api::Value const> args,
                    std::span<api::Value> /*results*/)
    {
        return set(services, SetTextName, textIn(services, args[0]), textIn(services, args[1]));
    }

    Outcome getNumber(HostServices const& services,
                      std::span<api::Value const> args,
                      std::span<api::Value> results)
    {
        auto const name = textIn(services, args[0]);
        auto const kind = static_cast<PropertyNumber>(std::get<api::I32>(args[1]).bits);
        auto const number =
            get(services, name).and_then([&](PropertyValue const& value) { return numberOf(kind, value); });
        if (!number)
            return hostFailure(services, GetNumberName, "there is no property '" + name + "' of this type");
        results[0] = api::I64 { *number };
        return {};
    }

    Outcome getText(HostServices const& services,
                    std::span<api::Value const> args,
                    std::span<api::Value> results)
    {
        auto const name = textIn(services, args[0]);
        auto const value = get(services, name);
        auto const* const text = value ? std::get_if<std::string>(&*value) : nullptr;
        if (text == nullptr)
            return hostFailure(services, GetTextName, "there is no property '" + name + "' of this type");
        auto const array = newText(services.store, *text);
        if (!array)
            return outOfMemory();
        results[0] = *array;
        return {};
    }

    Outcome setFunction(HostServices const& services,
                        std::span<api::Value const> args,
                        std::span<api::Value> /*results*/)
    {
        auto kept = services.store.own(std::get<api::Ref>(args[1]));
        if (!kept)
            return outOfMemory();
        services.shellFunctions.insert_or_assign(textIn(services, args[0]),
                                                 std::make_shared<api::OwnedRoot const>(*std::move(kept)));
        return {};
    }

    /// Shows a value with @p show if there is a display, else as text.
    /// @param show Gets the display.
    void showWith(HostServices const& services,
                  std::string const& text,
                  platform::WriteResult (ValueDisplay::*show)(std::string_view) noexcept)
    {
        if (services.display == nullptr)
        {
            services.interrupts.noteWritten(services.host.write(Stream::Output, text + "\n"));
            return;
        }
        // The display writes to the same place.
        services.interrupts.noteWritten(services.host.flush());
        services.interrupts.noteWritten((services.display->*show)(text));
    }

    Outcome showText(HostServices const& services,
                     std::span<api::Value const> args,
                     std::span<api::Value> /*results*/)
    {
        showWith(services, textIn(services, args[0]), &ValueDisplay::text);
        return {};
    }

    Outcome zoneOffset(HostServices const& services,
                       std::span<api::Value const> args,
                       std::span<api::Value> results)
    {
        auto const epoch = static_cast<int64_t>(std::get<api::I64>(args[0]).bits);
        auto const offset = services.display != nullptr ? services.display->zoneOffset(epoch) : 0;
        results[0] = api::I64 { static_cast<uint64_t>(offset) };
        return {};
    }

    Outcome showMarkdown(HostServices const& services,
                         std::span<api::Value const> args,
                         std::span<api::Value> /*results*/)
    {
        showWith(services, textIn(services, args[0]), &ValueDisplay::markdown);
        return {};
    }

    Outcome showsTables(HostServices const& services,
                        std::span<api::Value const> /*args*/,
                        std::span<api::Value> results)
    {
        results[0] = api::I32 { services.display != nullptr ? 1U : 0U };
        return {};
    }

    /// What the look of a file needs of @p file, a `FileInfo`.
    TableFile fileOf(ValueReader const& reader, api::Value const& file)
    {
        // The fields as they are declared, behind the descriptor. Only an `i64` stands in a field without a
        // box.
        enum class Field : uint8_t
        {
            Mode = 3,
            IsDirectory = 5,
            IsSymlink = 6,
            Target = 7,
            Path = 8,
        };
        auto const get = [&](Field field) {
            return reader.field(file, uint32_t { std::to_underlying(field) });
        };
        auto const flag = [&](Field field) {
            return ValueReader::as<api::I32>(reader.field(get(field), 0)).bits != 0;
        };
        return { .path = reader.text(get(Field::Path)),
                 .target = reader.text(get(Field::Target)),
                 .isDirectory = flag(Field::IsDirectory),
                 .isSymlink = flag(Field::IsSymlink),
                 .mode = Crossing<natives::FileMode>::read(reader, get(Field::Mode)).bits };
    }

    Outcome showTable(HostServices const& services,
                      std::span<api::Value const> args,
                      std::span<api::Value> results)
    {
        auto const numberAt = [&](std::size_t position) {
            return static_cast<int32_t>(std::get<api::I32>(args[position]).bits);
        };
        auto const* const description = services.findTable(numberAt(0), numberAt(1));
        auto const& cells = std::get<api::Ref>(args[2]);
        auto const count = services.store.arrayLength(cells);
        if (services.display == nullptr || description == nullptr || !count
            || *count % description->columns.size() != 0)
            return hostFailure(services, ShowTableName, "there is no such table");

        auto table = Table { .columns = description->columns, .rows = {} };
        table.rows.resize(*count / table.columns.size());
        // Long lists take their time here, so Ctrl-C counts as in a loop of the program.
        constexpr auto Interval = uint32_t { 1024 };
        auto const phase = static_cast<InterruptPhase>(numberAt(4));
        auto answer = InterruptAnswer::GoOn;
        auto steps = uint32_t { 0 };
        auto const hasToEnd = [&] {
            return answer == InterruptAnswer::Cancel || answer == InterruptAnswer::Abandon;
        };
        auto const isStopped = [&] {
            if (!hasToEnd() && ++steps % Interval == 0)
                if (auto const given = services.interrupts.answer(phase); given != InterruptAnswer::GoOn)
                    answer = given;
            return hasToEnd();
        };
        auto const finish = [&] -> Outcome {
            results[0] = api::I32 { std::to_underlying(answer) };
            return {};
        };
        auto next = uint32_t { 0 };
        for (auto& row: table.rows)
            for ([[maybe_unused]] auto const& column: table.columns)
            {
                if (isStopped())
                    return finish();
                auto const scope = api::RootScope { services.store };
                auto const cell = services.store.arrayGet(cells, next++);
                if (!cell)
                    return outOfMemory();
                row.cells.push_back(textIn(services, *cell));
            }
        if (description->hasFiles)
        {
            auto row = table.rows.begin();
            ValueReader { services.store }.forEach(args[3], [&](api::Value const& file) {
                if (!isStopped() && row != table.rows.end())
                    (row++)->file = fileOf(ValueReader { services.store }, file);
            });
        }
        if (hasToEnd())
            return finish();
        services.interrupts.noteWritten(services.host.flush());
        services.interrupts.noteWritten(services.display->table(table));
        return finish();
    }

    Outcome formatCell(HostServices const& services,
                       std::span<api::Value const> args,
                       std::span<api::Value> results)
    {
        auto const number = std::bit_cast<double>(std::get<api::F64>(args[0]).bits);
        auto const array = newText(services.store, std::format("{:.1f}", number));
        if (!array)
            return outOfMemory();
        results[0] = *array;
        return {};
    }

    /// A host function with its type.
    HostFunction guarded(std::string_view name,
                         api::FuncType type,
                         GuardedFunction run,
                         Handles handles = Handles::Released)
    {
        return { .name = std::string { name },
                 .type = std::move(type),
                 .make = [name, run](HostServices services) { return makeGuarded(name, run, services); },
                 .handles = handles };
    }
} // namespace

std::vector<HostFunction> promptFunctions()
{
    return {
        guarded(LastExitCodeName, { .params = {}, .results = { I64 } }, lastExitCode),
        guarded(SetNumberName, { .params = { AnyArray, I32, I64 }, .results = {} }, setNumber),
        guarded(SetTextName, { .params = { AnyArray, AnyArray }, .results = {} }, setText),
        guarded(GetNumberName, { .params = { AnyArray, I32 }, .results = { I64 } }, getNumber),
        guarded(GetTextName, { .params = { AnyArray }, .results = { AnyArray } }, getText),
        guarded("prompt_set_function",
                { .params = { AnyArray, AnyStruct }, .results = {} },
                setFunction,
                Handles::Kept),
        guarded("prompt_show_text", { .params = { AnyArray }, .results = {} }, showText),
        guarded("prompt_zone_offset", { .params = { I64 }, .results = { I64 } }, zoneOffset),
        guarded("prompt_show_markdown", { .params = { AnyArray }, .results = {} }, showMarkdown),
        guarded("prompt_shows_tables", { .params = {}, .results = { I32 } }, showsTables),
        guarded(
            ShowTableName, { .params = { I32, I32, AnyArray, AnyList, I32 }, .results = { I32 } }, showTable),
        guarded("prompt_format_cell",
                { .params = { { .kind = api::ValueKind::F64 } }, .results = { AnyArray } },
                formatCell),
    };
}

} // namespace endo::runtime
