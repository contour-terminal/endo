// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <commands/CommandError.hpp>
#include <commands/Endings.hpp>
#include <commands/Patterns.hpp>
#include <commands/Pipeline.hpp>
#include <commands/SystemText.hpp>
#include <runtime/NativeFunctions.hpp>
#include <runtime/PureFunctions.hpp>
#include <runtime/Values.hpp>
#include <runtime/natives/Library.hpp>
#include <runtime/natives/SystemText.hpp>
#include <runtime/natives/Text.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

namespace
{
    using Outcome = std::expected<void, api::Abrupt>;

    /// Thrown to leave a native function when the program ends, for example because a function that it called
    /// back failed. Never leaves a host function.
    struct ProgramEnded
    {
        api::Abrupt reason; ///< How it ends.
    };

    /// A function value that a native function gets.
    /// @tparam Signature Its type.
    template <typename Signature>
    struct FunctionValue
    {
        api::Ref value; ///< Lives as long as the call.
    };

    /// What a native function returns that Ctrl-C can stop: nothing if it did.
    /// @tparam T Its result.
    template <typename T>
    struct Stoppable
    {
        std::optional<T> value;
    };

    /// One call of a native function, for those that need more than their arguments.
    class Call
    {
      public:
        Call(HostServices const& services, api::HostContext& context) noexcept:
            _services { services }, _context { context }
        {
        }

        [[nodiscard]] natives::Library& library() const { return *_services.library; }

        /// What running commands needs; null if the session cannot run any.
        [[nodiscard]] commands::Services const* commands() const
        {
            return _services.commands ? &*_services.commands : nullptr;
        }

        [[nodiscard]] SessionHost& host() const { return _services.host; }

        /// The memory of the program's buffers. Only functions that got an address in it may ask for it.
        [[nodiscard]] api::SharedMemory memory() const { return _services.memory->existing().value(); }

        /// Writes what the program prints.
        void write(Stream stream, std::string_view text) const
        {
            _services.interrupts.noteWritten(_services.host.write(stream, text));
        }

        /// Writes out what the program has printed so far.
        void flush() const { _services.interrupts.noteWritten(_services.host.flush()); }

        /// For a function that waits: writes out what the program has printed so far, now and at each
        /// question.
        /// @return The question whether Ctrl-C was pressed; must not outlive this object.
        [[nodiscard]] natives::StopQuestion stop()
        {
            flush();
            auto phase = std::array { api::Value { api::I32 {} } };
            invoke(_services.calls.phase, {}, phase);
            _phase = static_cast<InterruptPhase>(std::get<api::I32>(phase[0]).bits);
            return [this] {
                flush();
                auto const answer = _services.interrupts.answer(_phase);
                if (answer == InterruptAnswer::GoOn)
                    return false;
                _answer = answer;
                return answer != InterruptAnswer::StopAfterCleanup;
            };
        }

        /// Ends the program because stop() said so.
        [[noreturn]] void end()
        {
            obey();
            throw ValueMisuse {};
        }

        /// To be called at the end of every call. What a press means during cleanup does not depend on what
        /// the function made of it.
        void finish()
        {
            if (_answer == InterruptAnswer::StopAfterCleanup || _answer == InterruptAnswer::Abandon)
                obey();
        }

        /// Calls a function value.
        /// @param function The function.
        /// @param arguments Its arguments; none for `()`.
        /// @return Its result. Throws ProgramEnded if it does not return.
        template <typename Result, typename... Arguments>
        Result callBack(FunctionValue<Result(Arguments...)> const& function,
                        std::type_identity_t<Arguments> const&... arguments)
        {
            // A native function can do this very often.
            auto const scope = api::RootScope { _services.store };
            auto const code = makeBytes(_services.store, describeArguments<Arguments...>(arguments...));
            auto result = std::array { api::Value { api::Ref {} } };
            invoke(_services.calls.callDescribed,
                   std::array { api::Value { function.value }, api::Value { code } },
                   result);
            return Crossing<Result>::readGeneric(ValueReader { _services.store }, result[0]);
        }

        /// Keeps a function that completes the arguments of a command.
        void keepCompleter(std::string const& command, api::Ref const& function)
        {
            auto kept = _services.store.own(function);
            if (!kept)
                throw std::bad_alloc {};
            _services.completers.insert_or_assign(command,
                                                  std::make_shared<api::OwnedRoot const>(*std::move(kept)));
        }

        /// Runs a function that goes to threads here instead.
        /// @param function The function.
        /// @param argument Its argument, as `copied_out` in runtime.wat writes it.
        /// @return What it returned, written in the same way. Throws ProgramEnded if it does not return.
        std::string runCopied(std::shared_ptr<ThreadFunction const> const& function,
                              std::string const& argument)
        {
            auto const scope = api::RootScope { _services.store };
            auto const place = _services.findThreadPlace(function->module, function->place);
            if (!place)
                throw ValueMisuse {};
            auto& made = _services.madeFunction;
            if (made.function != function)
            {
                auto value = std::array { api::Value { api::Ref {} } };
                invoke(place->make.address(),
                       std::array { api::Value { makeBytes(_services.store, function->held) } },
                       value);
                auto kept = _services.store.own(std::get<api::Ref>(value[0]));
                if (!kept)
                    throw std::bad_alloc {};
                made = { .function = function, .value = *std::move(kept) };
            }
            auto const callee = made.value->ref();
            auto result = std::array { api::Value { api::Ref {} } };
            invoke(_services.calls.callCopied,
                   std::array { api::Value { callee },
                                api::Value { makeBytes(_services.store, argument) },
                                place->kinds },
                   result);
            return textIn(result[0]);
        }

        /// @return The bytes that a program has passed.
        [[nodiscard]] std::string textIn(api::Value const& value) const
        {
            auto text = readText(_services.store, std::get<api::Ref>(value));
            if (!text)
                throw ValueMisuse {};
            return *std::move(text);
        }

        [[nodiscard]] Threads& threads() const { return _services.threads; }

        [[nodiscard]] Locks& locks() const { return *_services.locks; }

        /// The locks that this thread holds.
        [[nodiscard]] HeldLocks& heldLocks() const { return _services.heldLocks; }

        /// @return Whether this thread has taken a lock last that it still holds.
        [[nodiscard]] bool holds(int64_t lock) const
        {
            auto const& held = _services.heldLocks.locks;
            return !held.empty() && held.back().lock == lock;
        }

      private:
        void obey()
        {
            auto const argument = [](auto value) {
                return api::Value { api::I32 { static_cast<uint32_t>(std::to_underlying(value)) } };
            };
            invoke(_services.calls.obey, std::array { argument(_answer), argument(_phase) }, {});
        }

        void invoke(api::FuncAddr function,
                    std::span<api::Value const> arguments,
                    std::span<api::Value> results)
        {
            auto const reference = api::Ref { .kind = api::RefKind::Func, .address = function };
            if (auto called = endo::runtime::callBack(_context, reference, arguments, results); !called)
                throw ProgramEnded { called.error() };
        }

        HostServices const& _services;
        api::HostContext& _context;
        InterruptPhase _phase = InterruptPhase::Running;
        InterruptAnswer _answer = InterruptAnswer::GoOn; ///< The last one that asked for something.
    };

    // ---- From functions of C++ to host functions

    /// What the type @p T of a parameter is kept in.
    template <typename T>
    using Stored = std::conditional_t<std::is_same_v<std::remove_cvref_t<T>, std::string_view>,
                                      std::string,
                                      std::remove_cvref_t<T>>;

    template <typename T>
    struct IsStoppable: std::false_type
    {
    };

    template <typename T>
    struct IsStoppable<Stoppable<T>>: std::true_type
    {
        using Value = T;
    };

    /// The type that a native function returns in Endo's terms.
    template <typename Result>
    auto resultIdentity()
    {
        if constexpr (IsStoppable<Result>::value)
            return std::type_identity<typename IsStoppable<Result>::Value> {};
        else
            return std::type_identity<Result> {};
    }

    template <typename Result>
    using ResultOf = decltype(resultIdentity<Result>())::type;

    /// Writes the result of a native function.
    template <typename T>
    void writeResult(HostServices const& services, T const& value, std::span<api::Value> results)
    {
        if constexpr (std::is_same_v<T, std::string>)
        {
            results[0] = makeBytes(services.store, value);
        }
        else if constexpr (Crossing<T>::Way == Passing::Direct)
        {
            results[0] = direct(value);
        }
        else
        {
            auto writer = ValueWriter {};
            Crossing<T>::write(writer, value);
            results[0] = makeBytes(services.store, std::move(writer).take());
        }
    }

    /// Calls a native function and writes its result.
    template <typename Result, typename Function>
    void callAndWrite(HostServices const& services,
                      Call& call,
                      std::span<api::Value> results,
                      Function const& function)
    {
        if constexpr (std::is_void_v<Result>)
        {
            function();
        }
        else if constexpr (IsStoppable<Result>::value)
        {
            auto result = function();
            if (!result.value)
                call.end();
            writeResult(services, *result.value, results);
        }
        else
        {
            writeResult(services, function(), results);
        }
        call.finish();
    }

    /// Reads the arguments of a native function.
    template <typename... Arguments, std::size_t... Positions>
    std::tuple<Stored<Arguments>...> readArguments(HostServices const& services,
                                                   std::span<api::Value const> args,
                                                   std::index_sequence<Positions...> /*positions*/)
    {
        [[maybe_unused]] auto const reader = ValueReader { services.store };
        return { Crossing<Stored<Arguments>>::read(reader, args[Positions])... };
    }

    /// Makes the host function around @p body, which may throw what this file and Values.hpp say.
    template <typename Body>
    auto makeNative(std::string_view name, Body body)
    {
        return [name, body](HostServices const& services) {
            return api::makeHostFunction(
                [name, body, services](api::HostContext& context,
                                       std::span<api::Value const> args,
                                       std::span<api::Value> results) noexcept -> Outcome {
                    try
                    {
                        try
                        {
                            auto call = Call { services, context };
                            body(services, call, args, results);
                            return {};
                        }
                        catch (ProgramEnded const& ended)
                        {
                            return std::unexpected { ended.reason };
                        }
                        catch (std::length_error const&)
                        {
                            // A text or list with more elements than there can be bytes.
                            return outOfMemory();
                        }
                        catch (std::bad_alloc const&)
                        {
                            return outOfMemory();
                        }
                        catch (std::exception const& error)
                        {
                            return hostFailure(services, name, error.what());
                        }
                    }
                    catch (std::bad_alloc const&)
                    {
                        // Even the message found no room.
                        return outOfMemory();
                    }
                });
        };
    }

    /// The type of a native function in Endo.
    template <typename Result, typename... Arguments>
    std::string typeText()
    {
        auto text = std::string {};
        ((text += Crossing<Stored<Arguments>>::name() + " -> "), ...);
        return (sizeof...(Arguments) == 0 ? "unit -> " : text) + Crossing<ResultOf<Result>>::name();
    }

    /// The type of the host function for it.
    template <typename Result, typename... Arguments>
    api::FuncType hostType()
    {
        using Written = Crossing<ResultOf<Result>>;
        auto type =
            api::FuncType { .params = { typeOf(Crossing<Stored<Arguments>>::Kind)... }, .results = {} };
        if constexpr (Written::Way == Passing::Direct)
            type.results.push_back(typeOf(Written::Kind));
        else if constexpr (Written::Way == Passing::Object)
            type.results.push_back(AnyArray);
        return type;
    }

    /// A row of the table: a function of C++ that needs only its arguments.
    template <typename Result, typename... Arguments>
    NativeFunction native(std::string_view name, Result (*function)(Arguments...))
    {
        auto const body = [function](HostServices const& services,
                                     Call& call,
                                     std::span<api::Value const> args,
                                     std::span<api::Value> results) {
            auto const arguments =
                readArguments<Arguments...>(services, args, std::index_sequence_for<Arguments...> {});
            callAndWrite<Result>(services, call, results, [&] { return std::apply(function, arguments); });
        };
        return { .type = typeText<Result, Arguments...>(),
                 .function = { .name = std::string { name },
                               .type = hostType<Result, Arguments...>(),
                               .make = makeNative(name, body) } };
    }

    /// A row of the table: a function that also gets its Call.
    template <typename Result, typename... Arguments>
    NativeFunction native(std::string_view name, Result (*function)(Call&, Arguments...))
    {
        auto const body = [function](HostServices const& services,
                                     Call& call,
                                     std::span<api::Value const> args,
                                     std::span<api::Value> results) {
            auto const arguments =
                readArguments<Arguments...>(services, args, std::index_sequence_for<Arguments...> {});
            callAndWrite<Result>(services, call, results, [&] {
                return std::apply([&](auto const&... each) { return function(call, each...); }, arguments);
            });
        };
        return { .type = typeText<Result, Arguments...>(),
                 .function = { .name = std::string { name },
                               .type = hostType<Result, Arguments...>(),
                               .make = makeNative(name, body) } };
    }

    /// A row for a value rather than a function.
    template <typename Result>
    NativeFunction nativeValue(std::string_view name, Result (*function)(Call&))
    {
        auto row = native(name, function);
        row.type = Crossing<Result>::name();
        return row;
    }

    /// A row whose function keeps a value of the program when it has returned.
    NativeFunction keeping(NativeFunction row)
    {
        row.function.handles = Handles::Kept;
        return row;
    }

    // ---- What the table needs

    using Text = std::string_view;
    using Texts = std::vector<std::string> const&;
    using std::expected;
    using std::optional;
    using std::string;
    using std::vector;

    int64_t httpServe(Call& call, int64_t port, FunctionValue<string(string)> handler)
    {
        if (port < 1 || !std::in_range<uint16_t>(port))
            return 1;
        // The server must not see what is thrown to end the program.
        auto thrown = std::exception_ptr {};
        auto const answer = [&](Text path) -> optional<string> {
            try
            {
                return call.callBack(handler, natives::toValidUtf8(string { path }));
            }
            catch (...)
            {
                thrown = std::current_exception();
                return std::nullopt;
            }
        };
        auto const served = call.library().server.serve(static_cast<uint16_t>(port), answer, call.stop());
        if (thrown)
            std::rethrow_exception(thrown);
        return served ? 0 : 1;
    }
} // namespace

/// A function value. Its arguments and its result are what Values.hpp can write and read.
template <typename Result, typename... Arguments>
struct Crossing<FunctionValue<Result(Arguments...)>>
{
    static constexpr auto Kind = Carrier::Object;

    static std::string name()
    {
        auto text = std::string {};
        ((text += Crossing<Arguments>::name() + " -> "), ...);
        return std::format("({}{})", sizeof...(Arguments) == 0 ? "unit -> " : text, Crossing<Result>::name());
    }

    static FunctionValue<Result(Arguments...)> read(ValueReader const& /*reader*/, api::Value const& value)
    {
        return { .value = ValueReader::as<api::Ref>(value) };
    }
};

namespace
{
    int32_t numberIn(api::Value const& value)
    {
        return static_cast<int32_t>(std::get<api::I32>(value).bits);
    }

    api::Value numberFrom(int32_t value)
    {
        return api::I32 { static_cast<uint32_t>(value) };
    }

    /// Does something at the end of a block.
    template <typename Action>
    class Finally
    {
      public:
        explicit Finally(Action action): _action { std::move(action) } {}

        Finally(Finally const&) = delete;
        Finally(Finally&&) = delete;
        Finally& operator=(Finally const&) = delete;
        Finally& operator=(Finally&&) = delete;

        ~Finally() { _action(); }

      private:
        Action _action;
    };

    /// @return What runs a call of another thread here.
    [[nodiscard]] Threads::RunHere runningHere(Call& call)
    {
        return [&call](std::shared_ptr<ThreadFunction const> const& function,
                       std::string const& argument,
                       std::atomic<bool> const& isStopped) {
            auto const outer = call.host().exchangeStop({ .isStopped = &isStopped });
            auto& hasMetBroken = call.heldLocks().hasMetBroken;
            hasMetBroken = false;
            try
            {
                auto ending = ThreadEnding { .result = call.runCopied(function, argument) };
                std::ignore = call.host().exchangeStop(outer);
                return ending;
            }
            catch (...)
            {
                auto const inner = call.host().exchangeStop(outer);
                auto const reason = inner.wasTold ? ThrownFor::Stop : ThrownFor::Itself;
                throw ThrownHere { .cause = std::current_exception(),
                                   .reason = hasMetBroken ? ThrownFor::BrokenLock : reason };
            }
        };
    }

    /// Ends the program if the wait for a call was given up, or if the call ended in a way that programs
    /// cannot see.
    /// @return How it ended.
    ThreadEnding const& endingFor(Call& call, std::optional<ThreadEnding> const& ending)
    {
        if (!ending)
            call.end();
        if (ending->trap)
            throw ProgramEnded { api::Abrupt { api::Trap { *ending->trap } } };
        if (!ending->complaint.empty())
            throw std::runtime_error { ending->complaint };
        // It goes on from here, perhaps through a call of another work.
        call.heldLocks().hasMetBroken = hasMetBrokenLock(*ending);
        return *ending;
    }

    /// Writes how a call ended, as `enter` in runtime.wat.
    void writeEnding(ThreadEnding const& ending, std::span<api::Value> results)
    {
        results[0] = numberFrom(std::to_underlying(ending.kind));
        results[1] = numberFrom(ending.first);
        results[2] = numberFrom(ending.second);
    }

    /// `thread_wait`
    void waitForFewer(HostServices const& /*services*/,
                      Call& call,
                      std::span<api::Value const> args,
                      std::span<api::Value> results)
    {
        auto const ending = call.threads().waitForFewer(
            numberIn(args[0]), static_cast<std::size_t>(numberIn(args[1])), runningHere(call), call.stop());
        writeEnding(endingFor(call, ending), results);
        call.finish();
    }

    /// `thread_finish`
    void finishWork(HostServices const& /*services*/,
                    Call& call,
                    std::span<api::Value const> args,
                    std::span<api::Value> /*results*/)
    {
        call.threads().end(numberIn(args[0]), runningHere(call));
        call.finish();
    }

    /// `thread_take`
    void takeResult(HostServices const& services,
                    Call& call,
                    std::span<api::Value const> args,
                    std::span<api::Value> results)
    {
        auto const ending = call.threads().take(numberIn(args[0]), runningHere(call), call.stop());
        writeEnding(endingFor(call, ending), results);
        results[3] = makeBytes(services.store, ending->result);
        call.finish();
    }
} // namespace

std::vector<HostFunction> lockFunctions()
{
    using Values = std::span<api::Value const>;
    using Results = std::span<api::Value>;
    constexpr auto Refusal = api::ValueType { .kind = api::ValueKind::I32 };
    constexpr auto Number = api::ValueType { .kind = api::ValueKind::I64 };
    auto const lockIn = [](api::Value const& value) {
        return static_cast<int64_t>(std::get<api::I64>(value).bits);
    };
    return {
        { .name = "lock_make",
          .type = { .params = { AnyArray, Number }, .results = { Number } },
          .make = makeNative("lock_make",
                             [=](HostServices const&, Call& call, Values args, Results results) {
                                 auto const lock = call.locks().make(call.textIn(args[0]),
                                                                     static_cast<uint32_t>(lockIn(args[1])));
                                 results[0] = api::I64 { static_cast<uint64_t>(lock) };
                             }) },
        { .name = "lock_take",
          .type = { .params = { Number }, .results = { Refusal, AnyArray } },
          .make = makeNative("lock_take",
                             [=](HostServices const& services, Call& call, Values args, Results results) {
                                 auto const content =
                                     call.locks().take(lockIn(args[0]), call.heldLocks(), call.stop());
                                 if (!content && content.error() == LockRefusal::Stopped)
                                     call.end();
                                 results[0] = numberFrom(content ? 0 : std::to_underlying(content.error()));
                                 results[1] = makeBytes(services.store, content.value_or(std::string {}));
                                 call.finish();
                             }) },
        // The others do nothing if taking the lock has failed.
        { .name = "lock_leave",
          .type = { .params = { Number }, .results = {} },
          .make = makeNative("lock_leave",
                             [=](HostServices const&, Call& call, Values args, Results) {
                                 if (call.holds(lockIn(args[0])))
                                     call.locks().leave(lockIn(args[0]), call.heldLocks());
                             }) },
        { .name = "lock_change",
          .type = { .params = { Number, AnyArray }, .results = {} },
          .make = makeNative("lock_change",
                             [=](HostServices const&, Call& call, Values args, Results) {
                                 call.locks().change(lockIn(args[0]), call.heldLocks(), call.textIn(args[1]));
                             }) },
        { .name = "lock_break",
          .type = { .params = { Number }, .results = {} },
          .make = makeNative("lock_break",
                             [=](HostServices const&, Call& call, Values args, Results) {
                                 if (call.holds(lockIn(args[0])))
                                     call.locks().breakFrom(call.heldLocks(),
                                                            call.heldLocks().locks.size() - 1);
                             }) },
    };
}

std::vector<HostFunction> threadFunctions()
{
    using Values = std::span<api::Value const>;
    using Results = std::span<api::Value>;
    auto const number = api::ValueType { .kind = api::ValueKind::I32 };
    return {
        { .name = "thread_begin",
          .type = { .params = { number, number, AnyArray }, .results = { number } },
          .make = makeNative("thread_begin",
                             [](HostServices const&, Call& call, Values args, Results results) {
                                 results[0] =
                                     numberFrom(call.threads().begin({ .module = numberIn(args[0]),
                                                                       .place = numberIn(args[1]),
                                                                       .held = call.textIn(args[2]) }));
                             }) },
        { .name = "thread_give",
          .type = { .params = { number, AnyArray }, .results = {} },
          .make = makeNative("thread_give",
                             [](HostServices const&, Call& call, Values args, Results) {
                                 call.threads().give(numberIn(args[0]), call.textIn(args[1]));
                             }) },
        { .name = "thread_take",
          .type = { .params = { number }, .results = { number, number, number, AnyArray } },
          .make = makeNative("thread_take", takeResult),
          // The function that it runs here is kept for the next call.
          .handles = Handles::Kept },
        { .name = "thread_wait",
          .type = { .params = { number, number }, .results = { number, number, number } },
          .make = makeNative("thread_wait", waitForFewer),
          .handles = Handles::Kept },
        { .name = "thread_finish",
          .type = { .params = { number }, .results = {} },
          .make = makeNative("thread_finish", finishWork),
          .handles = Handles::Kept },
        { .name = "thread_end",
          .type = { .params = { number }, .results = {} },
          .make = makeNative("thread_end",
                             [](HostServices const&, Call& call, Values args, Results) {
                                 call.threads().end(numberIn(args[0]));
                             }) },
    };
}

namespace
{
    /// How many bytes go between the memory of a program and the system at once.
    constexpr auto BytesAtOnce = std::size_t { 65536 };

    /// Reads the next bytes of a file into a buffer.
    /// @param address Where they go. There is room for @p most of them.
    /// @return How many there were; fewer than @p most only at the end of the file.
    std::expected<int64_t, std::string> readBytes(Call& call,
                                                  natives::FileHandle file,
                                                  int64_t address,
                                                  int64_t most)
    {
        auto piece =
            std::vector<char>(std::min(BytesAtOnce, static_cast<std::size_t>(std::max<int64_t>(most, 0))));
        auto done = int64_t { 0 };
        while (done < most)
        {
            auto const wanted = std::min(piece.size(), static_cast<std::size_t>(most - done));
            auto const count = call.library().files.read(file.number, std::span { piece }.first(wanted));
            if (!count)
                return std::unexpected { count.error() };
            auto const bytes = std::as_bytes(std::span { piece }.first(*count));
            if (!call.memory().write(static_cast<uint64_t>(address + done), bytes))
                throw std::logic_error { "a file was read into memory that is not there" };
            done += static_cast<int64_t>(*count);
            if (*count < wanted)
                break;
        }
        return done;
    }

    /// Gives the bytes of a buffer to a function, piece by piece.
    /// @param take Gets a piece; returns why it cannot go on, if it cannot.
    /// @return Nothing, or what @p take has returned.
    template <typename Take>
    std::expected<void, std::string> forBytes(Call& call, int64_t address, int64_t size, Take const& take)
    {
        auto piece = std::string(std::min(BytesAtOnce, static_cast<std::size_t>(size)), ' ');
        for (auto done = int64_t { 0 }; done < size;)
        {
            auto const bytes =
                std::span { piece }.first(std::min(piece.size(), static_cast<std::size_t>(size - done)));
            if (!call.memory().read(static_cast<uint64_t>(address + done), std::as_writable_bytes(bytes)))
                throw std::logic_error { "a buffer is not in the memory of the program" };
            if (auto const taken = take(std::string_view { bytes }); !taken)
                return taken;
            done += static_cast<int64_t>(bytes.size());
        }
        return {};
    }
} // namespace

std::vector<NativeFunction> pureFunctions()
{
    auto functions = std::vector<NativeFunction> {};
    forEachPureFunction(
        [&](std::string_view name, auto function) { functions.push_back(native(name, function)); });
    functions.push_back(keeping(native(
        "Completion.register",
        +[](Call& call,
            Text command,
            FunctionValue<vector<natives::Completion>(vector<string>, string)> function) {
            call.keepCompleter(string { command }, function.value);
        })));
    return functions;
}

std::vector<NativeFunction> systemFunctions()
{
    using namespace natives;
    // In the order of the catalogue, after one that belongs to the language.
    return {
        nativeValue(
            "args", +[](Call& call) { return call.library().arguments; }),
        native(
            "env", +[](Call& call, Text name) { return call.library().environment.get(name); }),
        native(
            "Env.set",
            +[](Call& call, Text name, Text value) {
                if (auto const set = call.library().environment.set(name, value); !set)
                    call.write(Stream::Error, set.error() + "\n");
            }),
        native(
            "which", +[](Call& call, Text name) { return call.library().environment.which(name); }),
        native(
            "exec",
            +[](Call& call, Text program, Texts arguments) -> Stoppable<expected<void, CommandError>> {
                auto& processes = call.library().processes;
                if (call.host().mode() != SessionHost::Mode::Detached)
                    return { processes.exec(program, arguments, call.stop()) };
                auto errors = string {};
                auto result = processes.execDetached(program, arguments, call.stop(), errors);
                call.write(Stream::Error, errors);
                return { std::move(result) };
            }),
        native(
            "ps",
            +[](Call& call) -> Stoppable<std::vector<ProcessInfo>> {
                return { call.library().processes.list(call.stop()) };
            }),
        native(
            "ls", +[](Call& call, Text path) { return call.library().files.list(path); }),
        native(
            "Process.kill",
            +[](Call& call, int64_t process) { return call.library().processes.kill(process); }),
        native(
            "Process.signal",
            +[](Call& call, int64_t signal, int64_t process) {
                return call.library().processes.signal(signal, process);
            }),
        native(
            "rand",
            +[](Call& call, int64_t first, int64_t last) {
                return call.library().random.between(first, last);
            }),
        native(
            "sleep",
            +[](Call& call, TimeSpan time) {
                if (call.library().clock.sleep(time.milliseconds, call.stop()) == WaitEnd::Stopped)
                    call.end();
            }),
        native(
            "time",
            +[](Call& call, FunctionValue<Anything()> function) {
                auto const start = call.library().clock.mark();
                call.callBack(function);
                return TimeSpan { call.library().clock.millisecondsSince(start) };
            }),
        native(
            "fetch",
            +[](Call& call, Text url) -> Stoppable<expected<string, string>> {
                return { call.library().fetcher.fetch(url, call.stop()) };
            }),
        native("httpServe", httpServe),
        native(
            "Server.listen",
            +[](Call& call, int64_t port) -> expected<Server, string> {
                if (!std::in_range<uint16_t>(port))
                    return std::unexpected { std::format("{} is no port", port) };
                return call.library()
                    .connections.listen(static_cast<uint16_t>(port))
                    .transform([](int64_t number) { return Server { number }; });
            }),
        native(
            "Server.port",
            +[](Call& call, Server server) {
                return int64_t { call.library().connections.port(server.number) };
            }),
        native(
            "Server.next",
            +[](Call& call, Server server) {
                auto const number = call.library().connections.next(server.number, call.stop());
                if (!number)
                    call.end();
                return optional { Connection { *number } };
            }),
        native(
            "Server.close",
            +[](Call& call, Server server) { call.library().connections.closeServer(server.number); }),
        native(
            "Connection.path",
            +[](Call& call, Connection connection) -> Stoppable<expected<string, string>> {
                return {
                    call.library().connections.path(connection.number, call.stop()).transform(&toValidUtf8)
                };
            }),
        native(
            "Connection.answer",
            +[](Call& call, Connection connection, Text body) {
                auto& connections = call.library().connections;
                auto answered = connections.answer(connection.number, body, call.stop());
                connections.close(connection.number);
                return answered;
            }),
        native(
            "Connection.answerAt",
            +[](Call& call, Connection connection, int64_t address, int64_t size) {
                auto& connections = call.library().connections;
                auto const back = Finally { [&] { connections.close(connection.number); } };
                auto body = std::string {};
                return forBytes(call,
                                address,
                                size,
                                [&](std::string_view bytes) -> std::expected<void, std::string> {
                                    body += bytes;
                                    return {};
                                })
                    .and_then([&] { return connections.answer(connection.number, body, call.stop()); });
            }),
        native(
            "Connection.close",
            +[](Call& call, Connection connection) { call.library().connections.close(connection.number); }),
        native(
            "Markdown.render",
            +[](Call& call, Markdown const& text) {
                call.write(Stream::Output, renderMarkdown(text.content, call.library().colors));
            }),
        native(
            "File.open",
            +[](Call& call, Text path, Text mode) {
                return call.library().files.open(path, mode).transform([](Files::Handle handle) {
                    return FileHandle { handle };
                });
            }),
        native(
            "File.close", +[](Call& call, FileHandle file) { call.library().files.close(file.number); }),
        native(
            "File.readAt",
            +[](Call& call, FileHandle file, int64_t address, int64_t most) {
                return readBytes(call, file, address, most);
            }),
        native(
            "File.writeAt",
            +[](Call& call, FileHandle file, int64_t address, int64_t size) {
                return forBytes(call, address, size, [&](std::string_view bytes) {
                    return call.library().files.write(file.number, bytes);
                });
            }),
        native(
            "File.readLine",
            +[](Call& call, FileHandle file) { return call.library().files.readLine(file.number); }),
        native(
            "File.readAll", +[](Call& call, Text path) { return call.library().files.readAll(path); }),
        native(
            "File.writeAll",
            +[](Call& call, Text path, Text content) {
                return call.library().files.writeAll(path, content);
            }),
        native(
            "File.appendAll",
            +[](Call& call, Text path, Text content) {
                return call.library().files.appendAll(path, content);
            }),
        native(
            "File.size", +[](Call& call, Text path) { return call.library().files.size(path); }),
        native(
            "File.exists", +[](Call& call, Text path) { return call.library().files.exists(path); }),
        native(
            "File.delete", +[](Call& call, Text path) { return call.library().files.remove(path); }),
        native(
            "Path.temporary_directory",
            +[](Call& call) { return call.library().environment.temporaryDirectory(); }),
        native(
            "Path.join",
            +[](Call& call, Text first, Text second) {
                return pathJoin(call.library().pathStyle, first, second);
            }),
        native(
            "Path.dirname",
            +[](Call& call, Text path) { return pathDirname(call.library().pathStyle, path); }),
        native(
            "Path.basename",
            +[](Call& call, Text path) { return pathBasename(call.library().pathStyle, path); }),
        native(
            "Path.normalize",
            +[](Call& call, Text path) { return pathNormalize(call.library().pathStyle, path); }),
        native(
            "Path.isAbsolute",
            +[](Call& call, Text path) { return pathIsAbsolute(call.library().pathStyle, path); }),
        nativeValue(
            "Path.separator", +[](Call& call) { return string { pathSeparator(call.library().pathStyle) }; }),
        nativeValue(
            "Path.delimiter", +[](Call& call) { return string { pathDelimiter(call.library().pathStyle) }; }),
        native(
            "DateTime.now", +[](Call& call) { return call.library().clock.now(); }),
    };
}

namespace
{
    /// `Prompt.words`: what stands between blanks, tabs and line breaks.
    vector<string> splitWords(Text text)
    {
        constexpr auto Blanks = std::string_view { " \t\r\n" };
        auto words = vector<string> {};
        for (auto start = text.find_first_not_of(Blanks); start != Text::npos;
             start = text.find_first_not_of(Blanks))
        {
            text.remove_prefix(start);
            auto const length = std::min(text.find_first_of(Blanks), text.size());
            words.emplace_back(text.substr(0, length));
            text.remove_prefix(length);
        }
        return words;
    }

    using Paths = expected<vector<string>, natives::CommandError>;

    /// `Prompt.expand`: the paths that a pattern matches.
    Stoppable<Paths> expandPattern(Call& call, Text pattern)
    {
        auto const* const services = call.commands();
        auto const fail = [](int64_t code, string message) {
            return Stoppable<Paths> { Paths {
                std::unexpect, natives::CommandError { .code = code, .message = std::move(message) } } };
        };
        if (services == nullptr)
            return fail(1, "this session cannot look for files");
        auto const directory = commands::currentDirectory(services->workingDirectory);
        if (!directory)
            return fail(1, directory.error());
        auto found =
            commands::expand(pattern, services->files, *directory, services->patternStyle, call.stop());
        if (!found)
        {
            auto const* const error = std::get_if<commands::CommandError>(&found.error());
            return error != nullptr ? fail(error->code, commands::toValidUtf8(error->message))
                                    : Stoppable<Paths> {};
        }
        // Names need not be UTF-8, but a `str` is.
        for (auto& path: *found)
            path = commands::toValidUtf8(std::move(path));
        return { Paths { *std::move(found) } };
    }

    using ShellResult = expected<void, natives::CommandError>;

    ShellResult shellError(int64_t code, string message)
    {
        return ShellResult { std::unexpect,
                             natives::CommandError { .code = code, .message = std::move(message) } };
    }

    /// The only one that a script can use too.
    constexpr auto UserVariableCommand = std::string_view { "set-user-var" };

    /// Does what a command of the prompt does. Prints what that prints.
    /// @param function The native function, for messages.
    Stoppable<ShellResult> askShell(Call& call,
                                    std::string_view function,
                                    std::string_view command,
                                    vector<string> const& arguments)
    {
        auto const* const known = call.commands();
        // A function that draws the prompt cannot change the shell.
        auto const isPossible = known != nullptr
                                && (known->promptCommands != nullptr
                                    || (command == UserVariableCommand && known->setUserVariable));
        if (!isPossible || call.host().mode() == SessionHost::Mode::Detached)
            return { shellError(commands::NotStarted, std::format("{}: there is no shell here", function)) };
        auto services = *known;
        services.takeInterrupt = [stop = call.stop()] {
            return stop() ? commands::Interrupt::Noted : commands::Interrupt::None;
        };
        auto stage = commands::Stage {
            .kind = commands::StageKind::Builtin, .name = string { command }, .arguments = {}, .redirects = {}
        };
        for (auto const& argument: arguments)
            stage.arguments.push_back({ .text = argument });
        auto result = commands::run(commands::Pipeline { .variables = {},
                                                         .input = std::nullopt,
                                                         .stages = { std::move(stage) },
                                                         .mode = commands::OutputMode::Capture,
                                                         .text = {} },
                                    services);
        return std::visit(core::Overloaded {
                              [&](string const& text) -> Stoppable<ShellResult> {
                                  if (!text.empty())
                                      call.write(Stream::Output, text + "\n");
                                  return { ShellResult {} };
                              },
                              [&](commands::CommandError& error) -> Stoppable<ShellResult> {
                                  return { shellError(error.code, std::move(error.message)) };
                              },
                              [&](commands::TooLarge const&) -> Stoppable<ShellResult> {
                                  return { shellError(1, std::format("{}: too much output", function)) };
                              },
                              [](auto const&) { return Stoppable<ShellResult> {}; },
                          },
                          result);
    }

    Stoppable<ShellResult> bindKey(Call& call, Text key, Text action)
    {
        // The command would take it for an option.
        if (key.size() > 1 && key.starts_with('-'))
            return { shellError(1, std::format("bind: invalid key chord: {}", key)) };
        return askShell(call, "Shell.bind", "bind", { string { key }, string { action } });
    }

    Stoppable<ShellResult> unbindKey(Call& call, Text key)
    {
        return askShell(call, "Shell.unbind", "bind", { "--remove", string { key } });
    }

    Stoppable<ShellResult> resetBindings(Call& call)
    {
        return askShell(call, "Shell.resetBindings", "bind", { "--reset" });
    }

    Stoppable<ShellResult> loadEnvironment(Call& call, Text script, Texts arguments)
    {
        auto all = vector<string> { string { script } };
        all.insert(all.end(), arguments.begin(), arguments.end());
        return askShell(call, "Shell.loadEnvironment", "source-env", all);
    }

    Stoppable<ShellResult> setUserVariable(Call& call, Text name, Text value)
    {
        return askShell(
            call, "Shell.setUserVariable", UserVariableCommand, { string { name }, string { value } });
    }
} // namespace

std::vector<NativeFunction> promptNatives()
{
    return {
        native("Prompt.words", splitWords),
        native("Prompt.expand", expandPattern),
        native("Shell.bind", bindKey),
        native("Shell.loadEnvironment", loadEnvironment),
        native("Shell.resetBindings", resetBindings),
        native("Shell.setUserVariable", setUserVariable),
        native("Shell.unbind", unbindKey),
    };
}

} // namespace endo::runtime
