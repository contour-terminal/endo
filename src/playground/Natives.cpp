// SPDX-License-Identifier: Apache-2.0
#include <cstddef>
#include <functional>
#include <tuple>
#include <type_traits>
#include <utility>

#include <emscripten/em_js.h>
#include <playground/Natives.hpp>
#include <runtime/PureFunctions.hpp>

// Module.values is what run.mjs has set.
// clang-format off
EM_JS(int64_t, endo_field, (int64_t object, uint32_t index), { return Module.values.field(object, index); });
EM_JS(uint32_t, endo_text_size, (int64_t text), { return Module.values.textSize(text); });
EM_JS(void, endo_read_text, (int64_t text, char* to), { Module.values.readText(text, to); });
// clang-format on

namespace endo::playground
{

namespace
{
    using runtime::Crossing;
    using runtime::Passing;

    /// Reads values of a program, which JavaScript holds. See Crossing.
    class HeldReader
    {
      public:
        using Value = Cell; ///< What it reads.

        [[nodiscard]] static int64_t integer(Cell number) { return number; }

        [[nodiscard]] static Cell field(Cell object, uint32_t index) { return endo_field(object, index); }

        [[nodiscard]] static std::string text(Cell text)
        {
            auto result = std::string(endo_text_size(text), '\0');
            endo_read_text(text, result.data());
            return result;
        }

        static void forEach(Cell list, std::function<void(Cell const&)> const& function)
        {
            auto cell = list;
            while (cell != 0)
            {
                function(field(cell, 0));
                cell = field(cell, 1);
            }
        }
    };

    /// What the type @p T of a parameter is kept in.
    template <typename T>
    using Stored = std::conditional_t<std::is_same_v<std::remove_cvref_t<T>, std::string_view>,
                                      std::string,
                                      std::remove_cvref_t<T>>;

    template <typename T>
    [[nodiscard]] NativeResult resultOf(T value)
    {
        if constexpr (std::is_same_v<T, std::string>)
            return { .bytes = std::move(value) };
        else if constexpr (Crossing<T>::Way == Passing::Direct)
            return { .number = Cell { value }, .bytes = {} };
        else
        {
            auto writer = runtime::ValueWriter {};
            Crossing<T>::write(writer, value);
            return { .bytes = std::move(writer).take() };
        }
    }

    template <typename Result, typename... Arguments>
    [[nodiscard]] Native native(std::string_view name, Result (*function)(Arguments...))
    {
        auto row = Native {
            .name = name,
            .parameters = { Crossing<Stored<Arguments>>::Kind... },
            .call =
                [function](std::span<Cell const> cells) {
                    return [&]<std::size_t... Positions>(std::index_sequence<Positions...> /*positions*/) {
                        auto const arguments = std::tuple<Stored<Arguments>...> {
                            Crossing<Stored<Arguments>>::read(HeldReader {}, cells[Positions])...
                        };
                        return resultOf(std::apply(function, arguments));
                    }(std::index_sequence_for<Arguments...> {});
                },
            .passing = Crossing<Result>::Way,
        };
        if constexpr (Crossing<Result>::Way == Passing::Direct)
            row.result = Crossing<Result>::Kind;
        return row;
    }
} // namespace

std::vector<Native> const& natives()
{
    static auto const all = [] {
        auto rows = std::vector<Native> {};
        runtime::forEachPureFunction(
            [&](std::string_view name, auto function) { rows.push_back(native(name, function)); });
        return rows;
    }();
    return all;
}

} // namespace endo::playground
