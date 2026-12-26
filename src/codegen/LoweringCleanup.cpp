// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/CountedValues.hpp>
#include <codegen/Crossing.hpp>
#include <codegen/Exits.hpp>
#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// How the body of a scope was left; any other number is the position of an exit, from 1.
    constexpr auto Ended = int32_t { 0 };
    constexpr auto Thrown = int32_t { -1 };

    /// The number of the target of an `exitWith` that leaves the function.
    constexpr auto FunctionTarget = std::numeric_limits<uint32_t>::max();

    /// The number that stands for the exit @p found among @p exits.
    int32_t positionIn(std::vector<JumpTarget> const& exits, std::vector<JumpTarget>::const_iterator found)
    {
        return static_cast<int32_t>(std::ranges::distance(exits.begin(), found)) + 1;
    }

    void callRuntime(Lowering& lowering, std::string_view name)
    {
        lowering.call(lowering.module().runtimeFunction(name));
    }
} // namespace

// ---- KeptValue

KeptValue::KeptValue(FunctionBuilder& code, Representation const& representation):
    _code { code }, _representation { representation }
{
    if (representation.layout != Layout::Nothing)
        _local.emplace(code.temporary(LocalStorage::slotType(representation)));
}

void KeptValue::set() const
{
    if (_local)
        _code.emit(LocalSet, *_local);
}

void KeptValue::push() const
{
    if (!_local)
        return;
    _code.emit(LocalGet, *_local);
    if (LocalStorage::slotType(_representation) != _representation.value)
        _code.emit(RefAsNonNull);
}

// ---- Exits

JumpTarget Exits::target(std::function<void()> jump)
{
    return { .number = _targetCount++, .scopes = _scopes.size(), .jump = std::move(jump) };
}

void Exits::jumpTo(JumpTarget const& target)
{
    if (target.scopes == _scopes.size())
    {
        target.jump();
        return;
    }
    auto& scope = _scopes.back();
    auto const known = std::ranges::find(scope.exits, target.number, &JumpTarget::number);
    auto const position = positionIn(scope.exits, known);
    if (known == scope.exits.end())
        scope.exits.push_back(target);
    auto& code = _lowering.code();
    code.constI32(position);
    code.emit(LocalSet, scope.pending);
    _lowering.countdown().leave([&] { code.branch(scope.left); });
}

Lowered Exits::withCleanup(Representation const& result,
                           std::function<Lowered()> const& body,
                           Cleanup const& cleanup)
{
    auto& code = _lowering.code();
    auto const pending = code.temporary(wasm::I32);
    auto const exception = code.temporary(wasm::ExnRef);
    auto const value = KeptValue { code, result };
    auto exits = std::vector<JumpTarget> {};

    auto written = code.block({}, [&](Label left) {
        return code
            .block(wasm::ExnRef,
                   [&](Label threw) {
                       return code
                           .tryTable({},
                                     { catchAllRef(threw) },
                                     [&] {
                                         _scopes.push_back({ .pending = pending, .left = left, .exits = {} });
                                         auto lowered = body();
                                         exits = std::move(_scopes.back().exits);
                                         _scopes.pop_back();
                                         return lowered.transform([&] {
                                             value.set();
                                             code.constI32(Ended);
                                             code.emit(LocalSet, pending);
                                         });
                                     })
                           .transform([&] { code.branch(left); });
                   })
            .transform([&] {
                code.emit(LocalSet, exception);
                _lowering.countdown().load();
                code.constI32(Thrown);
                code.emit(LocalSet, pending);
            });
    });
    if (!written)
        return written;

    auto const run = [&] {
        return runCleanup(cleanup, pending, exception, exits);
    };
    if (cleanup.pushIsNeeded)
    {
        cleanup.pushIsNeeded();
        written = cleanup.otherwise ? code.ifElse({}, run, cleanup.otherwise) : code.ifThen(run);
    }
    else
    {
        written = run();
    }
    if (!written)
        return written;

    pushIsThrown(pending);
    code.ifThen([&] {
        code.emit(LocalGet, exception);
        _lowering.countdown().leave([&] { code.emit(ThrowRef); });
    });
    for (auto const& [index, exit]: std::views::enumerate(exits))
    {
        code.emit(LocalGet, pending);
        code.constI32(static_cast<int32_t>(index) + 1);
        code.emit(I32Eq);
        code.ifThen([&] {
            if (cleanup.behind)
                cleanup.behind(exit.number);
            jumpTo(exit);
        });
    }
    value.push();
    return {};
}

Lowered Exits::runCleanup(Cleanup const& cleanup,
                          Local pending,
                          Local exception,
                          std::vector<JumpTarget> const& exits)
{
    auto& code = _lowering.code();
    pushIsThrown(pending);
    code.ifElse(
        {},
        [&] { callRuntime(_lowering, "begin_unwinding_cleanup"); },
        [&] { callRuntime(_lowering, "begin_cleanup"); });
    auto written = code.block({}, [&](Label done) {
        return code
            .block(wasm::ExnRef,
                   [&](Label failed) {
                       return code.tryTable({}, { catchAllRef(failed) }, cleanup.run).transform([&] {
                           code.branch(done);
                       });
                   })
            .transform([&] {
                auto const second = code.temporary(wasm::ExnRef);
                code.emit(LocalSet, second);
                _lowering.countdown().load();
                pushIsThrown(pending);
                code.ifElse(
                    {},
                    [&] {
                        // What is under way stays.
                        code.emit(LocalGet, second);
                        callRuntime(_lowering, "print_dropped");
                    },
                    [&] {
                        auto const goOnWithIt = [&] {
                            code.emit(LocalGet, second);
                            code.emit(LocalSet, exception);
                            code.constI32(Thrown);
                            code.emit(LocalSet, pending);
                        };
                        auto const leaving = std::ranges::find(exits, FunctionTarget, &JumpTarget::number);
                        if (_lowering.kind() != BodyKind::Main || leaving == exits.end())
                        {
                            goOnWithIt();
                            return;
                        }
                        // An `exitWith` that leaves `main` ends the program already, so an `exit` changes
                        // nothing any more.
                        code.emit(LocalGet, second);
                        callRuntime(_lowering, "is_exit");
                        code.emit(LocalGet, pending);
                        code.constI32(positionIn(exits, leaving));
                        code.emit(I32Eq);
                        code.emit(I32And);
                        code.emit(I32Eqz);
                        code.ifThen(goOnWithIt);
                    });
            });
    });
    return written.transform([&] {
        callRuntime(_lowering, "end_cleanup");
        pushIsThrown(pending);
        code.emit(I32Eqz);
        code.ifThen([&] { callRuntime(_lowering, "cleaned"); });
    });
}

void Exits::pushIsThrown(Local pending)
{
    auto& code = _lowering.code();
    code.emit(LocalGet, pending);
    code.constI32(Thrown);
    code.emit(I32Eq);
}

Lowered Exits::duringTry(TryId number,
                         KeptValue const& caught,
                         Label handler,
                         std::function<Lowered()> const& body)
{
    auto const goToHandler = [this, handler] {
        _lowering.countdown().leave([&] { _lowering.code().branch(handler); });
    };
    _tries.emplace(number, Try { .caught = caught, .handler = target(goToHandler) });
    auto lowered = body();
    _tries.erase(number);
    return lowered;
}

uint32_t Exits::targetOf(std::optional<TryId> number) const
{
    return number ? _tries.at(*number).handler.number : FunctionTarget;
}

void Exits::leaveTry(TryId number)
{
    auto const& [caught, handler] = _tries.at(number);
    caught.set();
    jumpTo(handler);
}

void Exits::leaveFunction(Representation const& representation)
{
    auto const leave = [this] {
        _lowering.countdown().leave([&] { _lowering.code().emit(Return); });
    };
    if (_scopes.empty())
    {
        leave();
        return;
    }
    if (!_functionResult)
        _functionResult.emplace(_lowering.code(), representation);
    _functionResult->set();
    jumpTo({ .number = FunctionTarget, .scopes = 0, .jump = [this, leave] {
                _functionResult->push();
                leave();
            } });
}

void Exits::leaveMain()
{
    jumpTo({ .number = FunctionTarget, .scopes = 0, .jump = [this] {
                // Only a script ends its process with that. A module is loaded by a script or by a shell, and
                // that decides.
                auto const isScript = _lowering.module().tree().moduleName().empty();
                callRuntime(_lowering, isScript ? "leave_main" : "leave_loaded");
                _lowering.code().emit(Unreachable);
            } });
}

// ---- Closing

Lowered closeResource(Lowering& lowering, Target const& close, ExprKind resource, SourceRange range)
{
    auto const& tree = lowering.module().tree();
    auto const signature =
        std::visit(core::Overloaded {
                       [&](TopLevelRef const& target) {
                           auto const& function = std::get<Function>(tree.binding(target.binding).definition);
                           return FunctionType { .parameter = function.params.front().type,
                                                 .result = tree.expr(function.body).type };
                       },
                       [&](auto const& /*target*/) {
                           return std::get<FunctionType>(tree.types()[tree.findUsedFunction(close)->type]);
                       },
                   },
                   close);
    auto const argument = lowering.invent({ .kind = std::move(resource),
                                            .type = signature.parameter,
                                            .range = range,
                                            .children = {},
                                            .marks = {} });
    auto const call = lowering.invent({ .kind = CallDirectExpr { .target = close, .typeArguments = {} },
                                        .type = signature.result,
                                        .range = range,
                                        .children = { argument },
                                        .marks = {} });
    // Nobody else gets to see an error. The runtime prints it, which knows only collected values.
    if (std::holds_alternative<ResultType>(tree.types()[signature.result]))
        return (lowering.module().isCounted() ? lowerForIsland(lowering, call) : lowering.lower(call))
            .transform([&] { callRuntime(lowering, "print_error"); });
    return lowering.lower(call);
}

namespace
{
    /// @param resource What a block closes.
    /// @return What pushes whether it does; empty if it always does.
    [[nodiscard]] std::function<void()> pushFlagOf(Lowering& lowering, LocalCleanup const& resource)
    {
        if (!resource.when)
            return {};
        return [&lowering, flag = *resource.when] {
            lowering.storageOf(flag).read(lowering.code());
        };
    }

    /// @return What releases a counted value that a block does not close; empty if it always does, or values
    /// are
    ///         collected.
    [[nodiscard]] std::function<void()> releaseOf(Lowering& lowering, LocalCleanup const& resource)
    {
        if (!resource.when || !lowering.module().isCounted())
            return {};
        return [&lowering, local = resource.local] {
            releaseLocal(lowering, local);
        };
    }

    // ---- Nodes

    /// Writes the statements of a block, whose last is its value. What follows the binding of a resource is
    /// a scope that closes it.
    Lowered lowerStatements(Lowering& lowering,
                            std::span<ExprId const> statements,
                            std::span<LocalCleanup const> cleanup,
                            Representation const& result)
    {
        for (auto const& [index, statement]: std::views::enumerate(statements))
        {
            auto const position = static_cast<std::size_t>(index) + 1;
            auto const isLast = position == statements.size();
            if (auto lowered = isLast ? lowering.lowerAs(statement, result) : lowering.lower(statement);
                !lowered)
                return lowered;
            auto const& expr = lowering.expr(statement);
            auto const* const let = std::get_if<LetExpr>(&expr.kind);
            if (let == nullptr)
                continue;
            auto const resource = std::ranges::find(cleanup, let->local, &LocalCleanup::local);
            if (resource == cleanup.end())
                continue;
            return lowering.exits().withCleanup(
                result,
                [&] { return lowerStatements(lowering, statements.subspan(position), cleanup, result); },
                { .run =
                      [&] {
                          return closeResource(
                              lowering, resource->close, LocalExpr { resource->local }, expr.range);
                      },
                  .pushIsNeeded = pushFlagOf(lowering, *resource),
                  .otherwise = releaseOf(lowering, *resource),
                  .behind = {} });
        }
        return {};
    }

    Lowered lowerBlock(Lowering& lowering, Expr const& expr, BlockExpr const& block)
    {
        // All but the last are of type unit, which leaves nothing on the stack.
        if (block.cleanup.empty())
            return lowering.lowerAll(expr.children);
        auto const result = representationOf(lowering.module(), expr.type);
        if (!result)
            return std::unexpected { result.error() };

        // What the pattern of the arm around the block binds exists already.
        auto const isBoundHere = [&](LocalCleanup const& resource) {
            return std::ranges::any_of(expr.children, [&](ExprId statement) {
                auto const* const let = std::get_if<LetExpr>(&lowering.expr(statement).kind);
                return let != nullptr && let->local == resource.local;
            });
        };
        auto body = std::function<Lowered()> { [&] {
            return lowerStatements(lowering, expr.children, block.cleanup, *result);
        } };
        for (auto const& resource: block.cleanup | std::views::reverse)
        {
            if (isBoundHere(resource))
                continue;
            body = [&, inner = std::move(body)] {
                return lowering.exits().withCleanup(
                    *result,
                    inner,
                    { .run =
                          [&] {
                              return closeResource(
                                  lowering, resource.close, LocalExpr { resource.local }, expr.range);
                          },
                      .pushIsNeeded = pushFlagOf(lowering, resource),
                      .otherwise = releaseOf(lowering, resource),
                      .behind = {} });
            };
        }
        return body();
    }

    Lowered lowerTryFinally(Lowering& lowering, Expr const& expr, TryFinallyExpr const& /*kind*/)
    {
        return representationOf(lowering.module(), expr.type).and_then([&](Representation const& result) {
            return lowering.exits().withCleanup(result,
                                                [&] { return lowering.lowerAs(expr.children[0], result); },
                                                { .run = [&] { return lowering.lower(expr.children[1]); },
                                                  .pushIsNeeded = {},
                                                  .otherwise = {},
                                                  .behind = {} });
        });
    }

    Lowered lowerTryWith(Lowering& lowering, Expr const& expr, TryWithExpr const& kind)
    {
        auto& code = lowering.code();
        auto const result = representationOf(lowering.module(), expr.type);
        auto const catches = representationOf(lowering.module(), kind.catches);
        if (!result || !catches)
            return std::unexpected { result ? catches.error() : result.error() };
        auto const caught = KeptValue { code, *catches };
        return code.block(shapeOf(*result), [&](Label done) {
            return code
                .block(
                    {},
                    [&](Label handler) {
                        auto const body = [&] {
                            return lowering.lowerAs(expr.children.front(), *result);
                        };
                        return lowering.exits().duringTry(kind.number, caught, handler, body).transform([&] {
                            code.branch(done);
                        });
                    })
                .and_then([&] {
                    return lowerHandlers(lowering, kind.arms, [&] { caught.push(); }, *result, done);
                });
        });
    }

    /// Whether a type is a result whose errors are the built-in record `Error`.
    bool hasBuiltinError(Tree const& tree, TypeId id)
    {
        auto const* const result = std::get_if<ResultType>(&tree.types()[id]);
        if (result == nullptr)
            return false;
        auto const* const error = std::get_if<NamedType>(&tree.types()[result->error]);
        return error != nullptr && error->module == BuiltinModule && error->name == "Error";
    }

    /// Leaves `main` with an `Error` or `None`.
    Lowered lowerExitOfMain(Lowering& lowering, Expr const& expr)
    {
        auto const& tree = lowering.module().tree();
        auto const value = expr.children.front();
        // The runtime module makes the text at once and keeps it until the cleanup has run.
        auto const leave = [&](std::string_view note) {
            callRuntime(lowering, note);
            lowering.exits().leaveMain();
        };
        if (!hasBuiltinError(tree, lowering.expr(value).type))
            return lowering.lower(value).transform([&] { leave("leaving_main"); });
        return lowering.lower(value).transform([&] {
            // A command typed at the prompt is in no file.
            pushLiteral(lowering,
                        tree.fileName().empty()
                            ? std::string {}
                            : std::format("{}:{}:{}: ", tree.fileName(), expr.range.line, expr.range.column));
            leave("leaving_main_from");
        });
    }

    Lowered lowerExitWith(Lowering& lowering, Expr const& expr, ExitWithExpr const& exit)
    {
        if (!exit.target && lowering.kind() == BodyKind::Main)
            return lowerExitOfMain(lowering, expr);
        auto const value = expr.children.front();
        auto const representation = exit.target
                                        ? representationOf(lowering.module(), lowering.expr(value).type)
                                        : std::expected<Representation, CompileError> { lowering.result() };
        if (!representation)
            return std::unexpected { representation.error() };
        return lowering.lowerAs(value, *representation).transform([&] {
            if (exit.target)
                lowering.exits().leaveTry(*exit.target);
            else
                lowering.exits().leaveFunction(*representation);
        });
    }

    constexpr auto Rules = std::array {
        rule<BlockExpr, lowerBlock>(),
        rule<TryFinallyExpr, lowerTryFinally>(),
        rule<TryWithExpr, lowerTryWith>(),
        rule<ExitWithExpr, lowerExitWith>(),
    };
} // namespace

std::span<LoweringRule const> cleanupRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
