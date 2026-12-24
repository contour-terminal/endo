// SPDX-License-Identifier: Apache-2.0

/// @file Bridge.cpp
/// What JavaScript calls; run.mjs is the only caller.
///
/// Texts are in UTF-8 and end with a zero byte. What a function returns lives until the next call. Bytes are
/// named by where they stand in the memory: `{ at, size }` in JSON, and in a Result. For anything that a
/// function takes besides numbers, JavaScript asks for room with endo_space() and writes it there.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <expected>
#include <format>
#include <iterator>
#include <new>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <emscripten/emscripten.h>
#include <frontend/Diagnostic.hpp>
#include <nlohmann/json.hpp>
#include <playground/Compilation.hpp>
#include <playground/Natives.hpp>
#include <runtime/Bigint.hpp>
#include <runtime/Descriptions.hpp>
#include <runtime/FloatText.hpp>
#include <runtime/RuntimeModule.hpp>

namespace
{

using namespace endo;
using Json = nlohmann::json;
using runtime::bigint::Bigint;
using runtime::bigint::BigintView;

/// How a call ended.
enum class Status : int32_t
{
    Done = 0,
    OutOfMemory = 1, ///< Its result would be too large.
    Failed = 2,      ///< It cannot be computed; the result has the message.
};

/// What a call leaves for JavaScript. The three numbers stand one after the other.
struct Result
{
    int64_t number = 0; ///< A number or a `bool`; for a bigint, 1 if it is negative.
    int64_t at = 0;     ///< Where the bytes of a text, a description or the digits of a bigint are.
    int64_t size = 0;   ///< How many.
};

/// What stays until the next call, since JavaScript reads it. The modules stay until the next program.
struct State
{
    playground::Compilation compilation;
    std::vector<int64_t> space;
    std::string text;
    Bigint number;
    Result result;
};

State& state()
{
    static auto kept = State {};
    return kept;
}

int64_t addressOf(void const* place)
{
    return static_cast<int64_t>(std::bit_cast<std::uintptr_t>(place));
}

Json describe(std::span<std::byte const> bytes)
{
    return { { "at", addressOf(bytes.data()) }, { "size", bytes.size() } };
}

Json describe(typedtree::SourceRange const& range)
{
    return { { "line", range.line },
             { "column", range.column },
             { "endLine", range.endLine },
             { "endColumn", range.endColumn } };
}

char const* answer(std::string text)
{
    state().text = std::move(text);
    return state().text.c_str();
}

char const* answer(Json const& json)
{
    // A message can hold a part of the source, which need not be valid UTF-8.
    return answer(json.dump(-1, ' ', false, Json::error_handler_t::replace));
}

void giveText(std::string text)
{
    auto& kept = state();
    kept.text = std::move(text);
    kept.result = { .number = 0, .at = addressOf(kept.text.data()), .size = std::ssize(kept.text) };
}

void giveNumber(Bigint number)
{
    auto& kept = state();
    kept.number = std::move(number);
    auto const view = kept.number.view();
    kept.result = { .number = std::to_underlying(view.sign()),
                    .at = addressOf(view.digits().data()),
                    .size = std::ssize(view.digits()) };
}

/// Runs @p body, which can throw what a function of the library throws.
template <typename Body>
Status guarded(Body const& body)
{
    try
    {
        body();
        return Status::Done;
    }
    catch (std::bad_alloc const&)
    {
        return Status::OutOfMemory;
    }
    catch (std::length_error const&)
    {
        return Status::OutOfMemory;
    }
    catch (std::exception const& error)
    {
        giveText(error.what());
        return Status::Failed;
    }
}

/// Nobody can ask a program to stop: the page ends the worker that it runs in.
runtime::bigint::Continuation goOn()
{
    return runtime::bigint::Continuation::GoOn;
}

/// An operation on two bigints.
struct Operation
{
    std::string_view name; ///< The name of its host function.
    /// Computes it.
    std::expected<Bigint, runtime::bigint::Error> (*compute)(BigintView left, BigintView right);
};

constexpr auto Operations = std::to_array<Operation>({
    { .name = "bigint_add",
      .compute = [](BigintView left, BigintView right) -> std::expected<Bigint, runtime::bigint::Error> {
          return runtime::bigint::add(left, right);
      } },
    { .name = "bigint_subtract",
      .compute = [](BigintView left, BigintView right) -> std::expected<Bigint, runtime::bigint::Error> {
          return runtime::bigint::subtract(left, right);
      } },
    { .name = "bigint_multiply",
      .compute = [](BigintView left,
                    BigintView right) { return runtime::bigint::multiply(left, right, goOn); } },
    { .name = "bigint_divide",
      .compute = [](BigintView left,
                    BigintView right) { return runtime::bigint::divide(left, right, goOn); } },
    { .name = "bigint_remainder",
      .compute = [](BigintView left,
                    BigintView right) { return runtime::bigint::remainder(left, right, goOn); } },
    { .name = "bigint_power",
      .compute = [](BigintView left,
                    BigintView right) { return runtime::bigint::power(left, right, goOn); } },
});

BigintView viewOf(int32_t negative, uint32_t const* digits, uint32_t count)
{
    return BigintView { std::span { digits, count },
                        negative != 0 ? runtime::bigint::Sign::Negative
                                      : runtime::bigint::Sign::NonNegative };
}

/// @return `file:line:column: `, or nothing if there is no such mark.
std::string placeOf(codegen::CompiledModule const& module, typedtree::Mark const& mark)
{
    return std::format("{}:{}:{}: ", module.file, mark.range.line, mark.range.column);
}

/// Describes a check that failed, in the words of `endo`.
/// @param what What is said of it.
std::string describeFailure(int32_t module, int32_t mark, std::string_view what)
{
    if (auto const check = runtime::describeRuntimeCheck(module, mark))
        return std::format("{}: {}", what, *check);
    auto const& modules = state().compilation.modules;
    if (!std::cmp_less(module, modules.size()) || module < 0)
        return std::string { what };
    auto const& failed = modules[static_cast<std::size_t>(module)];
    if (!std::cmp_less(mark, failed.marks.size()) || mark < 0)
        return std::string { what };
    auto const& found = failed.marks[static_cast<std::size_t>(mark)];
    return std::format("{}{}: {}", placeOf(failed, found), what, typedtree::inWords(found.kind));
}

/// The names of a Passing and of a Carrier in JavaScript.
constexpr auto PassingNames = std::to_array<std::string_view>({ "nothing", "direct", "description" });
constexpr auto CarrierNames =
    std::to_array<std::string_view>({ "bool", "integer", "text", "value", "value" });

Json describe(playground::Native const& native)
{
    auto parameters = Json::array();
    for (auto const carrier: native.parameters)
        parameters.push_back(CarrierNames.at(std::to_underlying(carrier)));
    auto const isDirect = native.passing == runtime::Passing::Direct;
    return { { "name", native.name },
             { "parameters", std::move(parameters) },
             { "result",
               isDirect ? CarrierNames.at(std::to_underlying(native.result))
                        : PassingNames.at(std::to_underlying(native.passing)) } };
}

} // namespace

extern "C"
{

    /// @return `{ runtime: { at, size }, forms, natives, operations }`: the runtime module, the arguments for
    /// its
    ///         `define_descriptor`, and the functions for endo_call() and endo_bigint(), whose numbers are
    ///         their positions.
    EMSCRIPTEN_KEEPALIVE char const* endo_host()
    {
        auto forms = Json::array();
        for (auto const& form: runtime::objectForms())
            forms.push_back({ { "id", std::to_underlying(form.id) },
                              { "layout", std::to_underlying(form.layout) },
                              { "kind", std::to_underlying(form.kind) },
                              { "caseNumber", form.caseNumber },
                              { "fields", form.fields },
                              { "names", form.names } });
        auto natives = Json::array();
        for (auto const& native: playground::natives())
            natives.push_back(describe(native));
        auto operations = Json::array();
        for (auto const& operation: Operations)
            operations.push_back(operation.name);
        return answer(Json { { "runtime", describe(runtime::runtimeModule()) },
                             { "forms", std::move(forms) },
                             { "natives", std::move(natives) },
                             { "operations", std::move(operations) } });
    }

    /// Compiles a program.
    /// @param source Its text.
    /// @param file Its name, for messages.
    /// @return `{ modules: [{ name, bytes: { at, size } }], diagnostics: [{ severity, message, text, hint,
    /// file, range }] }`. `text` is what a terminal shows, with the line. Without modules, the program has a
    /// mistake.
    EMSCRIPTEN_KEEPALIVE char const* endo_compile(char const* source, char const* file)
    {
        auto& compilation = state().compilation;
        compilation = playground::compile(source, file);
        auto modules = Json::array();
        for (auto const& module: compilation.modules)
            modules.push_back({ { "name", module.name }, { "bytes", describe(std::span { module.bytes }) } });
        auto diagnostics = Json::array();
        for (auto const& each: compilation.diagnostics)
            diagnostics.push_back({ { "severity", std::to_underlying(each.severity) },
                                    { "message", each.message },
                                    { "text", frontend::formatDiagnostic(each, source) },
                                    { "hint", each.hint },
                                    { "file", each.file },
                                    { "range", describe(each.range) } });
        return answer(Json { { "modules", std::move(modules) }, { "diagnostics", std::move(diagnostics) } });
    }

    /// Says how a program ended.
    /// @param kind What `enter` of the runtime module returned, with the two numbers.
    /// @return `{ code, message }`, with an empty message if there is nothing to say.
    EMSCRIPTEN_KEEPALIVE char const* endo_ending(int32_t kind, int32_t first, int32_t second)
    {
        auto const ended = [](int32_t code, std::string const& message) {
            return answer(Json { { "code", code }, { "message", message } });
        };
        switch (static_cast<runtime::EndingKind>(kind))
        {
            case runtime::EndingKind::Returned: return ended(EXIT_SUCCESS, {});
            case runtime::EndingKind::Failure:
                return ended(EXIT_FAILURE, describeFailure(first, second, "check failed"));
            case runtime::EndingKind::Exit:
            case runtime::EndingKind::Failed: return ended(first, {});
            case runtime::EndingKind::Cancelled:
            case runtime::EndingKind::Foreign: break;
        }
        return ended(EXIT_FAILURE, "the program threw an exception of its own");
    }

    /// @return What to print about a check that failed during cleanup.
    EMSCRIPTEN_KEEPALIVE char const* endo_cleanup_failure(int32_t module, int32_t mark)
    {
        return answer(describeFailure(module, mark, "check failed during cleanup") + "\n");
    }

    /// @return Where the Result of the last call is, always the same place.
    EMSCRIPTEN_KEEPALIVE Result const* endo_result()
    {
        return &state().result;
    }

    /// @return Room for @p size bytes, aligned for numbers of 64 bits.
    EMSCRIPTEN_KEEPALIVE void* endo_space(uint32_t size)
    {
        auto& space = state().space;
        space.resize(std::max(space.size(), std::size_t { size } / sizeof(int64_t) + 1));
        return space.data();
    }

    /// Calls a function of the library.
    /// @param number Its position in the list.
    /// @param cells Its arguments.
    EMSCRIPTEN_KEEPALIVE Status endo_call(uint32_t number, playground::Cell const* cells)
    {
        return guarded([&] {
            auto const& native = playground::natives().at(number);
            auto result = native.call(std::span { cells, native.parameters.size() });
            giveText(std::move(result.bytes));
            state().result.number = result.number;
        });
    }

    /// Computes an operation on two bigints. For each: whether it is negative, and its digits.
    EMSCRIPTEN_KEEPALIVE Status endo_bigint(uint32_t operation,
                                            int32_t leftNegative,
                                            uint32_t const* left,
                                            uint32_t leftCount,
                                            int32_t rightNegative,
                                            uint32_t const* right,
                                            uint32_t rightCount)
    {
        return guarded([&] {
            auto computed = Operations.at(operation).compute(viewOf(leftNegative, left, leftCount),
                                                             viewOf(rightNegative, right, rightCount));
            if (!computed && computed.error() == runtime::bigint::Error::TooLarge)
                throw std::bad_alloc {};
            // Generated code checks that before.
            if (!computed)
                throw std::domain_error { "an operand that the operation is not defined for" };
            giveNumber(*std::move(computed));
        });
    }

    EMSCRIPTEN_KEEPALIVE Status endo_bigint_to_text(int32_t negative, uint32_t const* digits, uint32_t count)
    {
        return guarded([&] {
            giveText(runtime::bigint::toText(viewOf(negative, digits, count), goOn).value_or(std::string {}));
        });
    }

    EMSCRIPTEN_KEEPALIVE float endo_bigint_to_f32(int32_t negative, uint32_t const* digits, uint32_t count)
    {
        return runtime::bigint::toFloat(viewOf(negative, digits, count));
    }

    EMSCRIPTEN_KEEPALIVE double endo_bigint_to_f64(int32_t negative, uint32_t const* digits, uint32_t count)
    {
        return runtime::bigint::toDouble(viewOf(negative, digits, count));
    }

    EMSCRIPTEN_KEEPALIVE Status endo_bigint_from_f64(double value)
    {
        return guarded([&] {
            auto number = runtime::bigint::fromFloat(value);
            // Generated code checks that before.
            if (!number)
                throw std::domain_error { "the number is not finite" };
            giveNumber(*std::move(number));
        });
    }

    EMSCRIPTEN_KEEPALIVE Status endo_format_f32(float value)
    {
        return guarded([&] { giveText(runtime::floatText(value)); });
    }

    EMSCRIPTEN_KEEPALIVE Status endo_format_f64(double value)
    {
        return guarded([&] { giveText(runtime::floatText(value)); });
    }

    EMSCRIPTEN_KEEPALIVE float endo_mod_f32(float left, float right)
    {
        return std::fmod(left, right);
    }

    EMSCRIPTEN_KEEPALIVE double endo_mod_f64(double left, double right)
    {
        return std::fmod(left, right);
    }

    EMSCRIPTEN_KEEPALIVE float endo_pow_f32(float base, float exponent)
    {
        return std::pow(base, exponent);
    }

    EMSCRIPTEN_KEEPALIVE double endo_pow_f64(double base, double exponent)
    {
        return std::pow(base, exponent);
    }
}
