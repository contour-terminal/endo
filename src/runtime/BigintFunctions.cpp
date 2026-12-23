// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <runtime/Bigint.hpp>
#include <runtime/BigintFunctions.hpp>
#include <runtime/RuntimeModule.hpp>

namespace endo::runtime
{

namespace api = isoline::api;
namespace binary = isoline::binary;

namespace
{
    using bigint::Bigint;
    using bigint::BigintView;

    // Digits cross as their bytes, which are little-endian in WebAssembly.
    static_assert(std::endian::native == std::endian::little);

    constexpr auto I32 = api::ValueType { .kind = api::ValueKind::I32 };
    constexpr auto F32 = api::ValueType { .kind = api::ValueKind::F32 };
    constexpr auto F64 = api::ValueType { .kind = api::ValueKind::F64 };

    using Outcome = std::expected<void, api::Abrupt>;

    /// Ends the program as out of memory.
    std::unexpected<api::Abrupt> outOfMemory()
    {
        return std::unexpected { api::Abrupt { api::Trap { api::TrapCode::AllocationLimitExceeded } } };
    }

    /// Answers the question whether a long operation is to go on by the rules for Ctrl-C.
    class Asking
    {
      public:
        /// @param interrupts The rules; must outlive this object.
        /// @param phase What the program is doing.
        Asking(Interrupts& interrupts, api::Value const& phase):
            _interrupts { &interrupts },
            _phase { static_cast<InterruptPhase>(std::get<api::I32>(phase).bits) }
        {
        }

        /// What the operation is given; must not outlive this object.
        [[nodiscard]] bigint::StopQuestion question()
        {
            return [this] {
                auto const answer = _interrupts->answer(_phase);
                if (answer == InterruptAnswer::GoOn)
                    return bigint::Continuation::GoOn;
                _answer = answer;
                return answer == InterruptAnswer::StopAfterCleanup ? bigint::Continuation::GoOn
                                                                   : bigint::Continuation::Stop;
            };
        }

        /// What the program still has to do, as a result of a host function.
        [[nodiscard]] api::Value answer() const
        {
            return api::I32 { static_cast<uint32_t>(std::to_underlying(_answer)) };
        }

      private:
        Interrupts* _interrupts; ///< Never null.
        InterruptPhase _phase;
        InterruptAnswer _answer = InterruptAnswer::GoOn; ///< The last one that asked for something.
    };

    /// A number that a program passed.
    class Operand
    {
      public:
        /// Copies the digits of the number that starts at @p args.
        /// @return The number; nothing if its digits are no array of i32.
        [[nodiscard]] static std::optional<Operand> read(api::Store& store, std::span<api::Value const> args)
        {
            auto const& array = std::get<api::Ref>(args[1]);
            auto const length = store.arrayLength(array);
            if (!length)
                return std::nullopt;
            auto operand = Operand {};
            operand._digits.resize(*length);
            if (!store.arrayReadBytes(array, 0, std::as_writable_bytes(std::span { operand._digits })))
                return std::nullopt;
            operand._sign =
                std::get<api::I32>(args[0]).bits == 0 ? bigint::Sign::NonNegative : bigint::Sign::Negative;
            return operand;
        }

        /// The number, for as long as this object lives.
        [[nodiscard]] BigintView view() const { return BigintView { _digits, _sign }; }

      private:
        Operand() = default;

        std::vector<uint32_t> _digits;
        bigint::Sign _sign = bigint::Sign::NonNegative;
    };

    /// How many arguments an Operand takes.
    constexpr auto OperandSize = std::size_t { 2 };

    /// Writes a new array with the elements @p bytes into @p result.
    /// @param services The session's services.
    /// @param element What the array holds.
    /// @param bytes Its elements.
    /// @param result Receives the array.
    /// @return Nothing, or that memory ran out.
    Outcome writeArray(HostServices const& services,
                       binary::StorageType const& element,
                       std::span<std::byte const> bytes,
                       api::Value& result)
    {
        // The store knows equal types already, so this is only a lookup.
        auto const type = services.store.defineArrayType(
            api::ArrayType { .element = { .storage = element, .mutability = api::Mutability::Var } });
        if (!type)
            return outOfMemory();
        auto const array = services.store.newArrayFromBytes(*type, bytes);
        if (!array)
            return outOfMemory();
        result = *array;
        return {};
    }

    /// Writes digits and sign of @p number into @p results.
    Outcome writeNumber(HostServices const& services, BigintView number, std::span<api::Value> results)
    {
        results[1] = api::I32 { static_cast<uint32_t>(std::to_underlying(number.sign())) };
        return writeArray(
            services, binary::StorageType { .value = I32 }, std::as_bytes(number.digits()), results[0]);
    }

    /// Ends the program because of an error of an operation.
    std::unexpected<api::Abrupt> operationFailed(HostServices const& services,
                                                 std::string_view name,
                                                 bigint::Error error)
    {
        if (error == bigint::Error::TooLarge)
            return outOfMemory();
        // Generated code checks that before.
        return hostFailure(services, name, "an operand that the operation is not defined for");
    }

    /// Makes a host function that reads one or two numbers.
    /// @tparam Count How many numbers.
    /// @param name Its name.
    /// @param services The session's services.
    /// @param firstOperand The position of its first number.
    /// @param body Gets the arguments, the numbers and the results.
    template <std::size_t Count, typename Body>
    std::shared_ptr<api::IHostFunction> makeWithOperands(std::string const& name,
                                                         HostServices services,
                                                         std::size_t firstOperand,
                                                         Body body)
    {
        return api::makeHostFunction(
            [name, services, firstOperand, body](api::HostContext& /*context*/,
                                                 std::span<api::Value const> args,
                                                 std::span<api::Value> results) noexcept -> Outcome {
                auto operands = std::array<std::optional<Operand>, Count> {};
                auto rest = args.subspan(firstOperand);
                for (auto& operand: operands)
                {
                    operand = Operand::read(services.store, rest);
                    if (!operand)
                        return hostFailure(services, name, "the digits are not an array of i32");
                    rest = rest.subspan(OperandSize);
                }
                return body(args, std::span<std::optional<Operand> const, Count> { operands }, results);
            });
    }

    /// An operation on two numbers.
    struct Operation
    {
        std::string_view name; ///< The name of its host function.
        /// Computes it.
        std::expected<Bigint, bigint::Error> (*compute)(BigintView left,
                                                        BigintView right,
                                                        bigint::StopQuestion const& question);
    };

    constexpr auto Operations = std::to_array<Operation>({
        { .name = "bigint_add",
          .compute = [](BigintView left, BigintView right, bigint::StopQuestion const& /*question*/)
              -> std::expected<Bigint, bigint::Error> { return bigint::add(left, right); } },
        { .name = "bigint_subtract",
          .compute = [](BigintView left, BigintView right, bigint::StopQuestion const& /*question*/)
              -> std::expected<Bigint, bigint::Error> { return bigint::subtract(left, right); } },
        { .name = "bigint_multiply", .compute = bigint::multiply },
        { .name = "bigint_divide", .compute = bigint::divide },
        { .name = "bigint_remainder", .compute = bigint::remainder },
        { .name = "bigint_power", .compute = bigint::power },
    });

    std::shared_ptr<api::IHostFunction> makeOperation(Operation const& operation, HostServices services)
    {
        return makeWithOperands<2>(std::string { operation.name },
                                   services,
                                   1,
                                   [operation, services](std::span<api::Value const> args,
                                                         std::span<std::optional<Operand> const, 2> operands,
                                                         std::span<api::Value> results) -> Outcome {
                                       auto asking = Asking { services.interrupts, args[0] };
                                       auto computed = operation.compute(
                                           operands[0]->view(), operands[1]->view(), asking.question());
                                       if (!computed && computed.error() != bigint::Error::Stopped)
                                           return operationFailed(services, operation.name, computed.error());
                                       results[2] = asking.answer();
                                       auto const number = std::move(computed).value_or(Bigint {});
                                       return writeNumber(services, number.view(), results);
                                   });
    }

    std::shared_ptr<api::IHostFunction> makeToText(HostServices services)
    {
        constexpr auto Name = std::string_view { "bigint_to_text" };
        return makeWithOperands<1>(
            std::string { Name },
            services,
            1,
            [services](std::span<api::Value const> args,
                       std::span<std::optional<Operand> const, 1> operands,
                       std::span<api::Value> results) -> Outcome {
                auto asking = Asking { services.interrupts, args[0] };
                auto const text = bigint::toText(operands[0]->view(), asking.question()).value_or("");
                results[1] = asking.answer();
                return writeArray(services,
                                  binary::StorageType { .packed = binary::PackedType::I8 },
                                  std::as_bytes(std::span { text }),
                                  results[0]);
            });
    }

    /// The host function that converts to a float with @p convert, whose bits are a @p Result.
    template <typename Result, typename Float>
    HostFunction toFloatFunction(std::string_view name,
                                 api::ValueType type,
                                 Float (*convert)(BigintView) noexcept)
    {
        return HostFunction {
            .name = std::string { name },
            .type = api::FuncType { .params = { I32, AnyArray }, .results = { type } },
            .make =
                [name, convert](HostServices const& services) {
                    return makeWithOperands<1>(std::string { name },
                                               services,
                                               0,
                                               [convert](std::span<api::Value const> /*args*/,
                                                         std::span<std::optional<Operand> const, 1> operands,
                                                         std::span<api::Value> results) -> Outcome {
                                                   results[0] =
                                                       Result { std::bit_cast<decltype(Result::bits)>(
                                                           convert(operands[0]->view())) };
                                                   return {};
                                               });
                },
        };
    }

    std::shared_ptr<api::IHostFunction> makeFromF64(HostServices services)
    {
        return api::makeHostFunction([services](api::HostContext& /*context*/,
                                                std::span<api::Value const> args,
                                                std::span<api::Value> results) noexcept -> Outcome {
            auto const number = bigint::fromFloat(std::bit_cast<double>(std::get<api::F64>(args[0]).bits));
            // Generated code checks that before.
            if (!number)
                return hostFailure(services, "bigint_from_f64", "the number is not finite");
            return writeNumber(services, number->view(), results);
        });
    }
} // namespace

std::vector<HostFunction> bigintFunctions()
{
    auto functions = std::vector<HostFunction> {};
    std::ranges::transform(Operations, std::back_inserter(functions), [](Operation const& operation) {
        return HostFunction {
            .name = std::string { operation.name },
            .type = api::FuncType { .params = { I32, I32, AnyArray, I32, AnyArray },
                                    .results = { AnyArray, I32, I32 } },
            .make = [operation](HostServices services) { return makeOperation(operation, services); },
        };
    });
    functions.push_back(HostFunction {
        .name = "bigint_to_text",
        .type = api::FuncType { .params = { I32, I32, AnyArray }, .results = { AnyArray, I32 } },
        .make = makeToText,
    });
    functions.push_back(toFloatFunction<api::F32>("bigint_to_f32", F32, bigint::toFloat));
    functions.push_back(toFloatFunction<api::F64>("bigint_to_f64", F64, bigint::toDouble));
    functions.push_back(HostFunction {
        .name = "bigint_from_f64",
        .type = api::FuncType { .params = { F64 }, .results = { AnyArray, I32 } },
        .make = makeFromF64,
    });
    return functions;
}

} // namespace endo::runtime
