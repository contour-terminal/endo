// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Builtins.hpp>
#include <codegen/Counted.hpp>
#include <codegen/CountedSequences.hpp>
#include <codegen/CountedValues.hpp>
#include <codegen/Crossing.hpp>
#include <codegen/LastUses.hpp>
#include <codegen/Linking.hpp>
#include <codegen/Loops.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>
#include <codegen/Objects.hpp>
#include <codegen/ThreadPlaces.hpp>
#include <codegen/TypeDescriptions.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    LastUses const& usesOf(Lowering const& lowering)
    {
        return lowering.lastUses();
    }

    /// Finds what is noted for an expression.
    template <typename Noted>
    Noted::mapped_type const* find(Noted const& noted, ExprId id)
    {
        auto const found = noted.find(id);
        return found != noted.end() ? &found->second : nullptr;
    }

    // ---- The heap

    void releaseLocals(Lowering& lowering, Locals const* locals)
    {
        if (locals == nullptr)
            return;
        for (auto const local: *locals)
            releaseLocal(lowering, local);
    }

    /// The operands of a node, each in a local of its own.
    struct Operands
    {
        std::vector<Representation> representations;
        std::vector<std::optional<Temporary>> values; ///< Nothing for one without a value.
    };

    std::expected<Operands, CompileError> evaluate(Lowering& lowering, std::span<ExprId const> ids)
    {
        auto operands = Operands {};
        for (auto const id: ids)
        {
            if (auto lowered = lowering.lower(id); !lowered)
                return std::unexpected { std::move(lowered).error() };
            auto const& representation =
                operands.representations.emplace_back(representationOfExpr(lowering, id));
            auto& value = operands.values.emplace_back();
            if (representation.layout == Layout::Nothing)
                continue;
            // Not where the work of the node begins, as other operands can follow.
            auto const added = lowering.code().adding();
            value.emplace(lowering.code().temporary(representation.value));
            lowering.code().emit(LocalSet, *value);
        }
        return operands;
    }

    template <typename Node, typename... Kinds>
    constexpr auto IsOneOf = (std::same_as<Node, Kinds> || ...);

    /// Whether computing an expression leaves all locals as they are, and always comes to its end, unless the
    /// program fails.
    bool isPlain(Tree const& tree, ExprId id)
    {
        auto const& expr = tree.expr(id);
        auto const isKind = std::visit(
            []<typename Node>(Node const&) {
                return IsOneOf<Node,
                               IntExpr,
                               FloatExpr,
                               StringExpr,
                               BoolExpr,
                               UnitExpr,
                               LocalExpr,
                               TopLevelExpr,
                               ImportExpr,
                               CallDirectExpr,
                               ArithExpr,
                               NegateExpr,
                               CompareExpr,
                               ConvertExpr,
                               TupleExpr,
                               RecordExpr,
                               CaseExpr,
                               FieldExpr>;
            },
            expr.kind);
        return isKind
               && std::ranges::all_of(expr.children, [&](ExprId child) { return isPlain(tree, child); });
    }

    /// @param id An expression.
    /// @return Where its value stays, if that is a local that is used again later or a top-level name that
    /// never changes: one
    ///         can look at it without being another user meanwhile.
    std::optional<LocalStorage> staysIn(Lowering& lowering, ExprId id)
    {
        auto const& kind = lowering.expr(id).kind;
        auto& module = lowering.module();
        if (auto const* const value = std::get_if<TopLevelExpr>(&kind))
        {
            auto const binding = value->target.binding;
            if (!value->typeArguments.empty() || module.tree().binding(binding).isMutable)
                return std::nullopt;
            return module.value(binding);
        }
        auto const* const local = std::get_if<LocalExpr>(&kind);
        auto const use = usesOf(lowering).uses.find(id);
        if (local == nullptr || use == usesOf(lowering).uses.end() || use->second == LocalUse::Moves)
            return std::nullopt;
        return lowering.storageOf(local->local);
    }

    /// A call with a local as its first argument, which it changes: `f (mut x) y`. In the tree, it is a block
    /// with a cell for the local, whose content the local gets back.
    struct ChangingCall
    {
        Expr const* call = nullptr; ///< The call.
        LocalId local {};           ///< What it changes.
        Locals ended;               ///< The locals that end behind it.
    };

    /// @param id An expression.
    /// @return The call, if the expression is one, and nothing else than the local and the cell has to end
    /// with it.
    std::optional<ChangingCall> changingCall(Lowering& lowering, ExprId id)
    {
        auto const& uses = usesOf(lowering);
        auto const isQuiet = [&](ExprId each) {
            return !uses.atStart.contains(each) && !uses.atEnd.contains(each) && !uses.atExit.contains(each)
                   && !uses.replacing.contains(each) && !uses.unused.contains(each);
        };
        // The only child of a node of this kind.
        auto const inside = [&]<typename Node>(std::type_identity<Node>,
                                               ExprId each) -> std::optional<ExprId> {
            auto const& expr = lowering.expr(each);
            if (!std::holds_alternative<Node>(expr.kind) || expr.children.size() != 1 || !isQuiet(each))
                return std::nullopt;
            return expr.children.front();
        };
        auto const localIn = [&](ExprId each) -> std::optional<LocalId> {
            auto const* const local = std::get_if<LocalExpr>(&lowering.expr(each).kind);
            return local != nullptr && isQuiet(each) ? std::optional { local->local } : std::nullopt;
        };

        auto const& block = lowering.expr(id);
        auto const* const kind = std::get_if<BlockExpr>(&block.kind);
        if (kind == nullptr || !kind->cleanup.empty() || block.children.size() != 2)
            return std::nullopt;
        auto const& both = lowering.expr(block.children[1]);
        if (!std::holds_alternative<TryFinallyExpr>(both.kind) || !isQuiet(block.children[1]))
            return std::nullopt;
        auto const& call = lowering.expr(both.children[0]);
        if (!std::holds_alternative<CallDirectExpr>(call.kind) || call.children.empty()
            || !isQuiet(both.children[0]))
            return std::nullopt;

        auto const* const let = std::get_if<LetExpr>(&lowering.expr(block.children[0]).kind);
        auto const cell = inside(std::type_identity<LetExpr> {}, block.children[0]);
        auto const given =
            cell.and_then([&](ExprId it) { return inside(std::type_identity<NewRefExpr> {}, it); });
        auto const local = given.and_then(localIn);
        auto const* const assign = std::get_if<AssignExpr>(&lowering.expr(both.children[1]).kind);
        auto const content =
            inside(std::type_identity<AssignExpr> {}, both.children[1]).and_then([&](ExprId it) {
                return inside(std::type_identity<ReadRefExpr> {}, it);
            });
        if (let == nullptr || assign == nullptr || !local || !content)
            return std::nullopt;
        // The local gives its value away, so that it has none until it gets it back.
        auto const use = uses.uses.find(*given);
        auto const isGiven = use != uses.uses.end() && use->second == LocalUse::Moves;
        auto const* const target = std::get_if<LocalRef>(&assign->target);
        auto const isSame = target != nullptr && target->local == *local && localIn(*content) == let->local
                            && localIn(call.children.front()) == let->local;
        auto const arePlain = std::ranges::all_of(call.children | std::views::drop(1), [&](ExprId each) {
            return isPlain(lowering.module().tree(), each);
        });
        if (!isGiven || !isSame || !arePlain)
            return std::nullopt;
        auto ended = Locals {};
        if (auto const* const noted = find(uses.afterFinally, block.children[1]))
            ended = *noted;
        // It is not even made.
        ended.erase(let->local);
        return ChangingCall { .call = &call, .local = *local, .ended = std::move(ended) };
    }

    /// Pushes an object whose slots are the children of a node.
    Lowered pushWithChildren(Lowering& lowering,
                             Expr const& expr,
                             std::size_t number,
                             ObjectKind kind = ObjectKind::Usual)
    {
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            auto const pushValue = [&](std::size_t slot) {
                lowering.code().emit(LocalGet, *operands.values[slot]);
            };
            pushObject(lowering, number, operands.representations, pushValue, kind);
        });
    }

    /// Notes that the value on the stack lives as long as the program.
    void keepForever(Lowering& lowering)
    {
        lowering.code().emit(Call,
                             lowering.module().countedFunction(
                                 "forever", { .params = { wasm::I32 }, .results = { wasm::I32 } }));
    }

    // ---- Locals

    Lowered lowerLocal(Lowering& lowering, Expr const& /*expr*/, LocalExpr const& local)
    {
        auto const id = lowering.current();
        auto const& storage = lowering.storageOf(local.local);
        auto& code = lowering.code();
        storage.read(code);
        auto const& representation = storage.representation();
        if (!canHaveUsers(representation))
            return {};
        // One that is not in the tree closes the local, and takes its value.
        auto const use = usesOf(lowering).uses.find(id);
        if (use == usesOf(lowering).uses.end() || use->second == LocalUse::Moves)
            return {};
        auto const value = code.temporary(representation.value);
        code.emit(LocalSet, value);
        keep(lowering, representation, value);
        code.emit(LocalGet, value);
        return {};
    }

    /// Writes a node that gives a local a value, and releases the value if nobody uses it.
    template <LowerFunction Default>
    Lowered givesValue(Lowering& lowering, Expr const& expr)
    {
        auto const id = lowering.current();
        return Default(lowering, expr).transform([&] {
            if (!usesOf(lowering).unused.contains(id))
                return;
            if (auto const* const let = std::get_if<LetExpr>(&expr.kind))
                releaseLocal(lowering, let->local);
            else if (auto const* const assign = std::get_if<AssignExpr>(&expr.kind))
                if (auto const* const local = std::get_if<LocalRef>(&assign->target))
                    releaseLocal(lowering, local->local);
        });
    }

    Lowered lowerAssignTo(Lowering& lowering, Expr const& expr)
    {
        auto const& assign = std::get<AssignExpr>(expr.kind);
        auto const value = expr.children.front();
        auto const representation = representationOfExpr(lowering, value);
        auto const* const local = std::get_if<LocalRef>(&assign.target);
        auto const isReplacing = local == nullptr || usesOf(lowering).replacing.contains(lowering.current());
        if (!isReplacing || !canHaveUsers(representation))
            return givesValue<collectedRule<AssignExpr>>(lowering, expr);
        // It has a value, as a top-level one always does, and that ends here.
        auto& module = lowering.module();
        auto const storage = [&] -> std::expected<LocalStorage, CompileError> {
            if (local != nullptr)
                return lowering.storageOf(local->local);
            if (auto const* const own = std::get_if<TopLevelRef>(&assign.target))
                return module.value(own->binding);
            return importValue(module, std::get<ImportRef>(assign.target));
        }();
        if (!storage)
            return std::unexpected { storage.error() };
        auto& code = lowering.code();
        auto const old = code.temporary(representation.value);
        return storage
            ->write(code,
                    [&] {
                        return lowering.lower(value).transform([&] {
                            // Only now, as the new value can depend on the old one.
                            storage->read(code);
                            code.emit(LocalSet, old);
                        });
                    })
            .transform([&] { release(lowering, representation, old); });
    }

    /// Writes a call of a function of the file whose arguments are on the stack.
    /// @param typeArguments The types of its generics.
    void callFunction(Lowering& lowering,
                      CallTarget const& target,
                      std::span<TypeId const> typeArguments,
                      CallPosition position)
    {
        if (typeArguments.size() != target.descriptions)
            throw BuilderMisuse { "a call has not one type for each generic" };
        for (auto const type: typeArguments)
            pushDescription(lowering, type);
        lowering.call(target.function, position);
    }

    /// Finds a function that is written in Endo.
    /// @return The function; nothing for one of the host or of the runtime.
    std::optional<CallTarget> functionOf(ModuleContext& module, Target const& target)
    {
        if (auto const* const own = std::get_if<TopLevelRef>(&target))
            return module.function(own->binding);
        auto imported = std::expected<CallTarget, CompileError> {};
        if (auto const* const import = std::get_if<ImportRef>(&target))
        {
            imported = importFunction(module, *import, CallPosition::Inner);
        }
        else
        {
            auto const& reference = std::get<BuiltinRef>(target);
            auto const* const builtin = findBuiltin(reference.name);
            auto const* const used = module.tree().findUsedFunction(reference);
            if (builtin == nullptr || used == nullptr || builtin->home != BuiltinHome::Library)
                return std::nullopt;
            imported = importFunction(module, *builtin, *used, CallPosition::Inner);
        }
        if (!imported)
            throw NotCountedYet { imported.error().message };
        return *std::move(imported);
    }

    // ---- Function values

    /// Where the number of its code is in a function value. What it keeps comes behind that, and then the
    /// descriptions of the type variables of the function in which it was made.
    constexpr auto CodeSlot = std::size_t { 0 };

    constexpr auto NumberOfCode =
        Representation { .layout = Layout::Unboxed, .value = wasm::I32, .runtimeType = "box_u32" };
    /// The same for the address of a description.
    constexpr auto AddressOfDescription = NumberOfCode;

    /// Something that a function value keeps.
    struct Kept
    {
        Representation representation;   ///< How it looks.
        std::function<void()> pushValue; ///< Pushes it where the function value is made, which takes it over.
    };

    /// What the code of a function value consists of.
    struct FunctionCode
    {
        std::string_view name; ///< Its name for debugging.
        std::size_t arity = 0; ///< How many arguments it takes.
        TypeId type;           ///< The type of the function value.
        SourceRange range;     ///< Where it stands.
        /// Takes something that the function value keeps, which @p push only looks at.
        std::function<Lowered(Lowering& body, std::size_t index, std::function<void()> const& push)> take;
        /// Writes the rest, which leaves a slot. The first argument is parameter 1.
        std::function<Lowered(Lowering& body)> write;
        /// The local that holds the function value itself in its code, if it calls itself.
        std::optional<LocalId> itself = std::nullopt;
        /// Runs when all is taken, while the function value still has it. Can be null.
        std::function<Lowered(Lowering& body)> prepare = nullptr;
    };

    /// Starts the code of a function value.
    FunctionBuilder& startFunctionCode(ModuleContext& module, FunctionCode const& source)
    {
        auto& builder = module.builder();
        auto& code = builder.addFunction(builder.internType(slotSignature(source.arity)), source.name);
        code.at(source.range);
        return code;
    }

    /// Writes the code of a function value.
    std::expected<FunctionRef, CompileError> addFunctionCode(Lowering& lowering,
                                                             FunctionBuilder& code,
                                                             std::span<Representation const> slots,
                                                             std::size_t keptCount,
                                                             FunctionCode const& source)
    {
        auto& module = lowering.module();
        auto body = Lowering { module, code, SlotRepresentation };
        auto const self = code.parameter(0);
        auto const push = [&](std::size_t slot) {
            code.emit(LocalGet, self);
            loadSlot(body, slots[slot], slot);
        };
        auto descriptions = std::vector<Temporary> {};
        for (auto const slot: std::views::iota(1 + keptCount, slots.size()))
        {
            auto description = code.temporary(wasm::I32);
            push(slot);
            code.emit(LocalSet, description);
            descriptions.push_back(std::move(description));
        }
        body.setDescriptions(descriptions
                             | std::views::transform([](Temporary const& it) { return it.local(); })
                             | std::ranges::to<std::vector>());
        for (auto const index: std::views::iota(std::size_t { 0 }, keptCount))
            if (auto taken = source.take(body, index, [&] { push(1 + index); }); !taken)
                return std::unexpected { std::move(taken).error() };
        if (source.itself)
        {
            // The code uses it like any other value, so it has a user more until then.
            keep(body, self);
            body.bind(*source.itself, LocalStorage { self, CountedRepresentation });
        }
        if (source.prepare)
            if (auto prepared = source.prepare(body); !prepared)
                return std::unexpected { std::move(prepared).error() };
        release(body, self);
        return source.write(body).transform([&] { return code.ref(); });
    }

    /// Code in front of that of a function value which takes more arguments than a call can have.
    ///
    /// The function value takes the first MostArguments of them, and gives another one that keeps itself and
    /// them, and takes the next ones. The last of these calls the code with all.
    class Entries
    {
      public:
        /// @param whole The code with all arguments.
        /// @param source What it consists of.
        /// @param slots What the function value keeps.
        /// @param keptCount How many of these are no descriptions.
        Entries(Lowering& lowering,
                FunctionRef whole,
                FunctionCode const& source,
                std::span<Representation const> slots,
                std::size_t keptCount):
            _module { lowering.module() },
            _whole { whole },
            _source { source },
            _slots { slots },
            _firstDescription { 1 + keptCount }
        {
            auto type = source.type;
            for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, source.arity))
            {
                auto const& curried = std::get<FunctionType>(_module.tree().types()[type]);
                _arguments.push_back(representationFor(lowering, curried.parameter));
                type = curried.result;
            }
        }

        /// @return The code that the function value gets.
        [[nodiscard]] FunctionRef write()
        {
            auto next = std::optional<FunctionRef> {};
            auto const last = (_arguments.size() - 1) / MostArguments;
            for (auto const step: std::views::iota(std::size_t { 0 }, last + 1) | std::views::reverse)
                next = writeStep(step, next);
            return next.value();
        }

      private:
        /// Where the function value that came before is in one that keeps arguments. These come behind it.
        static constexpr auto BeforeSlot = std::size_t { 1 };

        /// @return The arguments that one of the calls gives.
        [[nodiscard]] std::span<Representation const> argumentsOf(std::size_t step) const
        {
            auto const rest = std::span { _arguments }.subspan(step * MostArguments);
            return rest.first(std::min(rest.size(), MostArguments));
        }

        /// @param next The code of the next step, if there is one.
        [[nodiscard]] FunctionRef writeStep(std::size_t step, std::optional<FunctionRef> next)
        {
            auto& builder = _module.builder();
            auto const given = argumentsOf(step);
            auto& code = builder.addFunction(builder.internType(slotSignature(given.size())), _source.name);
            code.at(_source.range);
            code.addOnly();
            auto body = Lowering { _module, code, SlotRepresentation };
            // From the function value of this step to the first one.
            auto values = std::vector<Local> { code.parameter(0) };
            auto temporaries = std::vector<Temporary> {};
            auto const load = [&](Local from, Representation const& how, std::size_t slot) {
                temporaries.push_back(code.temporary(how.value));
                code.emit(LocalGet, from);
                loadSlot(body, how, slot);
                code.emit(LocalSet, temporaries.back());
                return temporaries.back().local();
            };
            for ([[maybe_unused]] auto const each: std::views::iota(std::size_t { 0 }, step))
                values.push_back(load(values.back(), CountedRepresentation, BeforeSlot));
            auto descriptions = std::vector<Local> {};
            for (auto const slot: std::views::iota(_firstDescription, _slots.size()))
                descriptions.push_back(load(values.back(), _slots[slot], slot));
            body.setDescriptions(std::move(descriptions));

            if (next)
                pushNext(body, given, argumentsOf(step + 1).size(), *next);
            else
                callWhole(body, values, given.size());
            return code.ref();
        }

        /// Pushes the function value that waits for the next arguments. It takes over what this step has got.
        void pushNext(Lowering& body,
                      std::span<Representation const> given,
                      std::size_t nextArity,
                      FunctionRef next)
        {
            auto& code = body.code();
            auto kept = std::vector { NumberOfCode, CountedRepresentation };
            kept.append_range(given);
            pushObject(body, nextArity, kept, [&](std::size_t slot) {
                if (slot == CodeSlot)
                {
                    pushNumberOf(body, next);
                }
                else if (slot == BeforeSlot)
                {
                    code.emit(LocalGet, code.parameter(0));
                }
                else if (auto const& how = kept[slot]; how.layout != Layout::Nothing)
                {
                    code.emit(LocalGet, code.parameter(static_cast<uint32_t>(slot - BeforeSlot)));
                    changeRepresentation(_module, code, SlotRepresentation, how);
                }
            });
            changeRepresentation(_module, code, CountedRepresentation, SlotRepresentation);
        }

        /// Calls the code with all arguments.
        /// @param values The function values, from that of the last step to the first one.
        void callWhole(Lowering& body, std::span<Local const> values, std::size_t given)
        {
            auto& code = body.code();
            auto arguments = std::vector<Temporary> {};
            for (auto const step: std::views::iota(std::size_t { 0 }, values.size() - 1))
                for (auto const& [index, how]: std::views::enumerate(argumentsOf(step)))
                {
                    arguments.push_back(code.temporary(wasm::I64));
                    if (how.layout == Layout::Nothing)
                    {
                        code.constI64(0);
                        code.emit(LocalSet, arguments.back());
                        continue;
                    }
                    auto const value = code.temporary(how.value);
                    code.emit(LocalGet, values[values.size() - 2 - step]);
                    loadSlot(body, how, BeforeSlot + 1 + static_cast<std::size_t>(index));
                    code.emit(LocalSet, value);
                    // The function values can have other users, so they still need theirs.
                    keep(body, how, value);
                    code.emit(LocalGet, value);
                    changeRepresentation(_module, code, how, SlotRepresentation);
                    code.emit(LocalSet, arguments.back());
                }
            keep(body, values.back());
            release(body, values.front());
            code.emit(LocalGet, values.back());
            for (auto const& argument: arguments)
                code.emit(LocalGet, argument);
            for (auto const index: std::views::iota(std::size_t { 0 }, given))
                code.emit(LocalGet, code.parameter(static_cast<uint32_t>(index) + 1));
            body.countdown().leave([&] { code.emit(ReturnCall, _whole); });
        }

        ModuleContext& _module;
        FunctionRef _whole;
        FunctionCode const& _source;
        std::span<Representation const> _slots;
        std::size_t _firstDescription; ///< Where it is among the slots.
        std::vector<Representation> _arguments;
    };

    /// @return The code that a function value gets, see Entries.
    FunctionRef entryOf(Lowering& lowering,
                        FunctionRef whole,
                        FunctionCode const& source,
                        std::span<Representation const> slots,
                        std::size_t keptCount)
    {
        return source.arity <= MostArguments ? whole
                                             : Entries { lowering, whole, source, slots, keptCount }.write();
    }

    /// Pushes a new function value.
    Lowered pushFunction(Lowering& lowering, std::span<Kept const> kept, FunctionCode const& source)
    {
        auto slots = std::vector { NumberOfCode };
        for (auto const& each: kept)
            slots.push_back(each.representation);
        auto const descriptions = lowering.descriptions();
        slots.insert(slots.end(), descriptions.size(), AddressOfDescription);
        auto& started = startFunctionCode(lowering.module(), source);
        return addFunctionCode(lowering, started, slots, kept.size(), source)
            .transform([&](FunctionRef whole) {
                auto const function = entryOf(lowering, whole, source, slots, kept.size());
                auto& code = lowering.code();
                auto const make = [&] {
                    pushObject(lowering, std::min(source.arity, MostArguments), slots, [&](std::size_t slot) {
                        if (slot == CodeSlot)
                            pushNumberOf(lowering, function);
                        else if (slot <= kept.size())
                            kept[slot - 1].pushValue();
                        else
                            code.emit(LocalGet, descriptions[slot - 1 - kept.size()]);
                    });
                };
                if (slots.size() > 1)
                {
                    make();
                    return;
                }
                // One that keeps nothing is made only once.
                auto const global = lowering.module().functionGlobal("value", function);
                code.emit(GlobalGet, global);
                code.emit(I32Eqz);
                code.ifThen([&] {
                    make();
                    keepForever(lowering);
                    code.emit(GlobalSet, global);
                });
                auto const value = code.temporary(wasm::I32);
                code.emit(GlobalGet, global);
                code.emit(LocalSet, value);
                keep(lowering, value);
                code.emit(LocalGet, value);
            });
    }

    /// Pushes a function value for a function of the host or of the runtime, with its first arguments if it
    /// has got some. Its code calls the function as the source would.
    Lowered pushBuiltin(Lowering& lowering,
                        Target const& target,
                        std::span<TypeId const> typeArguments,
                        Expr const& expr)
    {
        auto& module = lowering.module();
        auto const& types = module.tree().types();
        auto const* const used = module.tree().findUsedFunction(target);
        if (used == nullptr || used->arity <= expr.children.size())
            throw NotCountedYet { "not supported yet: such a built-in as a value" };
        auto parameters = std::vector<TypeId> {};
        for (auto const child: expr.children)
            parameters.push_back(lowering.expr(child).type);
        auto result = expr.type;
        while (parameters.size() < used->arity)
        {
            auto const& curried = std::get<FunctionType>(types[result]);
            parameters.push_back(curried.parameter);
            result = curried.result;
        }

        auto const given = expr.children.size();
        return evaluate(lowering, expr.children).and_then([&](Operands const& operands) {
            auto kept = std::vector<Kept> {};
            for (auto const& [representation, value]:
                 std::views::zip(operands.representations, operands.values))
                kept.push_back({ .representation = representation, .pushValue = [&] {
                                    if (value)
                                        lowering.code().emit(LocalGet, *value);
                                } });
            // Nothing else is in the code, so its locals have their positions as numbers.
            auto const declare = [&](Lowering& body, std::size_t index, std::function<void()> const& push) {
                return body
                    .declareLocal(LocalId { static_cast<uint32_t>(index) },
                                  {},
                                  representationFor(body, parameters[index]))
                    .write(body.code(), [&] {
                        push();
                        return Lowered {};
                    });
            };
            return pushFunction(
                lowering,
                kept,
                { .name = "builtin",
                  .arity = parameters.size() - given,
                  .type = expr.type,
                  .range = expr.range,
                  .take =
                      [&](Lowering& body, std::size_t index, std::function<void()> const& push) {
                          return declare(body, index, push).transform([&] {
                              changeUsers(body,
                                          LocalId { static_cast<uint32_t>(index) },
                                          [&](Representation const& representation, Local value) {
                                              keep(body, representation, value);
                                          });
                          });
                      },
                  .write = [&](Lowering& body) -> Lowered {
                      auto& inner = body.code();
                      inner.addOnly();
                      auto arguments = std::vector<ExprId> {};
                      for (auto const index: std::views::iota(std::size_t { 0 }, parameters.size()))
                      {
                          arguments.push_back(
                              body.invent({ .kind = LocalExpr { LocalId { static_cast<uint32_t>(index) } },
                                            .type = parameters[index],
                                            .range = expr.range,
                                            .children = {},
                                            .marks = {} }));
                          if (index < given)
                              continue;
                          auto const representation = representationFor(body, parameters[index]);
                          auto declared = declare(body, index, [&] {
                              if (representation.layout == Layout::Nothing)
                                  return;
                              inner.emit(LocalGet, inner.parameter(static_cast<uint32_t>(1 + index - given)));
                              changeRepresentation(module, inner, SlotRepresentation, representation);
                          });
                          if (!declared)
                              return declared;
                      }
                      auto const call =
                          body.invent({ .kind = CallDirectExpr { .target = target,
                                                                 .typeArguments = { typeArguments.begin(),
                                                                                    typeArguments.end() } },
                                        .type = result,
                                        .range = expr.range,
                                        .children = std::move(arguments),
                                        .marks = {} });
                      return body.lowerAs(call, SlotRepresentation);
                  } });
        });
    }

    /// Pushes a function value for a function of the file, with its first arguments if it has got some.
    /// @param type The type of the function value.
    Lowered pushPartial(Lowering& lowering,
                        Target const& target,
                        std::span<TypeId const> typeArguments,
                        Expr const& expr)
    {
        auto& module = lowering.module();
        auto const found = functionOf(module, target);
        if (!found)
            return pushBuiltin(lowering, target, typeArguments, expr);
        auto const& function = *found;
        auto const given = expr.children.size();
        auto const arity = function.parameters.size() - given;

        auto& code = lowering.code();
        auto arguments = std::vector<std::optional<Temporary>> {};
        auto kept = std::vector<Kept> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, given))
        {
            auto const& representation = function.parameters[index];
            if (auto lowered = lowering.lowerAs(expr.children[index], representation); !lowered)
                return lowered;
            auto& argument = arguments.emplace_back();
            if (representation.layout != Layout::Nothing)
            {
                argument.emplace(code.temporary(representation.value));
                code.emit(LocalSet, *argument);
            }
            // The type variables of the function are not those of this one, so here it is known by its own
            // type.
            kept.push_back(
                { .representation = representationOfExpr(lowering, expr.children[index]), .pushValue = {} });
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, given))
            kept[index].pushValue = [&, index] {
                if (!arguments[index])
                    return;
                code.emit(LocalGet, *arguments[index]);
                changeRepresentation(module, code, function.parameters[index], kept[index].representation);
            };

        auto taken = std::vector<std::optional<Temporary>> {};
        return pushFunction(
            lowering,
            kept,
            { .name = "value",
              .arity = arity,
              .type = expr.type,
              .range = expr.range,
              .take =
                  [&](Lowering& body, std::size_t index, std::function<void()> const& push) {
                      auto const& representation = kept[index].representation;
                      auto& value = taken.emplace_back();
                      if (representation.layout == Layout::Nothing)
                          return Lowered {};
                      value.emplace(body.code().temporary(representation.value));
                      push();
                      body.code().emit(LocalSet, *value);
                      keep(body, representation, *value);
                      return Lowered {};
                  },
              .write =
                  [&](Lowering& body) {
                      auto& inner = body.code();
                      inner.addOnly();
                      for (auto const index: std::views::iota(std::size_t { 0 }, function.parameters.size()))
                      {
                          auto const& parameter = function.parameters[index];
                          if (index >= given)
                          {
                              inner.emit(LocalGet, inner.parameter(static_cast<uint32_t>(1 + index - given)));
                              changeRepresentation(module, inner, SlotRepresentation, parameter);
                              continue;
                          }
                          if (taken[index])
                              inner.emit(LocalGet, *taken[index]);
                          changeRepresentation(module, inner, kept[index].representation, parameter);
                      }
                      auto const isTail = function.result == SlotRepresentation;
                      callFunction(
                          body, function, typeArguments, isTail ? CallPosition::Tail : CallPosition::Inner);
                      changeRepresentation(module, inner, function.result, SlotRepresentation);
                      taken.clear();
                      return Lowered {};
                  } });
    }

    Lowered lowerPartial(Lowering& lowering, Expr const& expr, PartialExpr const& partial)
    {
        return pushPartial(lowering, partial.target, partial.typeArguments, expr);
    }

    /// Declares a local in the code of a function value.
    Lowered declareIn(Lowering& body,
                      LocalId local,
                      std::string_view name,
                      Representation const& representation,
                      std::function<void()> const& push)
    {
        return body.declareLocal(local, name, representation).write(body.code(), [&] {
            push();
            return Lowered {};
        });
    }

    void keepLocal(Lowering& body, LocalId local)
    {
        changeUsers(body, local, [&](Representation const& representation, Local value) {
            keep(body, representation, value);
        });
    }

    /// Declares the parameters in the code of a function value, which gets them as slots.
    Lowered declareParameters(Lowering& body, std::span<Param const> params)
    {
        auto& code = body.code();
        for (auto const& [index, param]: std::views::enumerate(params))
        {
            auto const representation = representationFor(body, param.type);
            auto const slot = code.parameter(static_cast<uint32_t>(index) + 1);
            auto written = declareIn(body, param.local, param.name, representation, [&] {
                if (representation.layout == Layout::Nothing)
                    return;
                code.emit(LocalGet, slot);
                changeRepresentation(body.module(), code, SlotRepresentation, representation);
            });
            if (!written)
                return written;
        }
        return {};
    }

    /// What pushBody() writes a function value of.
    struct SourceBody
    {
        std::string_view name;             ///< Its name for debugging.
        SourceRange range;                 ///< Where it stands.
        std::span<Param const> params;     ///< Its parameters.
        std::span<LocalId const> captures; ///< The locals from outside that it uses.
        ExprId body {};                    ///< Its body.
        std::optional<LocalId> itself;     ///< The name by which it calls itself, if it has one.
        /// Writes the code instead, if the body is not what it computes. It leaves a slot.
        std::function<Lowered(Lowering&)> write = nullptr;
    };

    /// Pushes the function value of a `lambda`, or one that computes a `lazy`, or a `seq`.
    /// @param id The node, for what is known of its captures.
    Lowered pushBody(Lowering& lowering, ExprId id, SourceBody const& source)
    {
        auto& code = lowering.code();

        // It cannot keep itself, as it never ended then. Its code knows it anyway.
        auto captures = std::vector<LocalId> {};
        auto kept = std::vector<Kept> {};
        auto isRecursive = false;
        for (auto const& [local, use]: std::views::zip(source.captures, usesOf(lowering).captures.at(id)))
        {
            if (use == LocalUse::Itself)
            {
                isRecursive = true;
                continue;
            }
            auto const& storage = lowering.storageOf(local);
            captures.push_back(local);
            kept.push_back(
                { .representation = storage.representation(), .pushValue = [&lowering, &code, &storage, use] {
                     storage.read(code);
                     if (use == LocalUse::Moves || !canHaveUsers(storage.representation()))
                         return;
                     auto const value = code.temporary(storage.representation().value);
                     code.emit(LocalSet, value);
                     keep(lowering, storage.representation(), value);
                     code.emit(LocalGet, value);
                 } });
        }

        return pushFunction(
            lowering,
            kept,
            { .name = source.name,
              .arity = source.params.size(),
              .type = lowering.expr(id).type,
              .range = source.range,
              .take =
                  [&](Lowering& body, std::size_t index, std::function<void()> const& push) {
                      return declareIn(body, captures[index], {}, kept[index].representation, push)
                          .transform([&] { keepLocal(body, captures[index]); });
                  },
              .write = [&](Lowering& body) -> Lowered {
                  if (auto declared = declareParameters(body, source.params); !declared)
                      return declared;
                  if (isRecursive)
                      body.countdown().count();
                  return source.write ? source.write(body) : body.lowerAs(source.body, SlotRepresentation);
              },
              .itself = isRecursive ? source.itself : std::nullopt });
    }

    /// Pushes the function value of a lambda.
    /// @param id The lambda.
    /// @param itself The name by which it calls itself, if it has one.
    Lowered pushLambda(Lowering& lowering, ExprId id, std::optional<LocalId> itself)
    {
        auto const& expr = lowering.expr(id);
        auto const& lambda = std::get<LambdaExpr>(expr.kind);
        return requireChecked(lambda.notChecked, expr.range).and_then([&] {
            return pushBody(lowering,
                            id,
                            { .name = "lambda",
                              .range = expr.range,
                              .params = lambda.params,
                              .captures = lambda.captures,
                              .body = expr.children.front(),
                              .itself = itself });
        });
    }

    Lowered lowerLambda(Lowering& lowering, Expr const& /*expr*/, LambdaExpr const& /*kind*/)
    {
        return pushLambda(lowering, lowering.current(), std::nullopt);
    }

    /// Local functions that call each other.
    ///
    /// If each kept the others, they would be a circle. So each keeps what any of them uses, and its code
    /// makes those others anew that it uses, when it starts.
    class FunctionGroup
    {
      public:
        FunctionGroup(Lowering& lowering, Expr const& expr, LetRecExpr const& group):
            _lowering { lowering }, _group { group }, _lambdas { expr.children }
        {
            for (auto const lambda: _lambdas)
                for (auto const& [local, use]: capturesOf(lambda))
                {
                    if (use == LocalUse::Itself)
                        continue;
                    if (!std::ranges::contains(_kept, local))
                        _kept.push_back(local);
                    if (use == LocalUse::Moves)
                        _ending.push_back(local);
                }
            _slots.push_back(NumberOfCode);
            for (auto const local: _kept)
                _slots.push_back(lowering.storageOf(local).representation());
            _slots.insert(_slots.end(), lowering.descriptions().size(), AddressOfDescription);
        }

        /// Writes the code of all functions, and makes them.
        [[nodiscard]] Lowered write()
        {
            for (auto const lambda: _lambdas)
            {
                auto const source = codeOf(lambda);
                _codes.push_back(&startFunctionCode(_lowering.module(), source));
                _entries.push_back(entryOf(_lowering, _codes.back()->ref(), source, _slots, _kept.size()));
            }
            for (auto const& [lambda, code]: std::views::zip(_lambdas, _codes))
                if (auto written = writeCode(lambda, *code); !written)
                    return written;

            auto const pushOutside = [&](std::size_t index) {
                auto& code = _lowering.code();
                auto const& storage = _lowering.storageOf(_kept[index]);
                storage.read(code);
                if (!canHaveUsers(storage.representation()))
                    return;
                auto const value = code.temporary(storage.representation().value);
                code.emit(LocalSet, value);
                keep(_lowering, storage.representation(), value);
                code.emit(LocalGet, value);
            };
            for (auto const index: std::views::iota(std::size_t { 0 }, _lambdas.size()))
                if (auto declared = declare(_lowering, index, pushOutside); !declared)
                    return declared;
            // Each of them has got a user of its own.
            for (auto const local: _ending)
                releaseLocal(_lowering, local);
            return {};
        }

      private:
        [[nodiscard]] LambdaExpr const& sourceOf(ExprId lambda) const
        {
            return std::get<LambdaExpr>(_lowering.expr(lambda).kind);
        }

        /// @return What a function uses from outside, and how.
        [[nodiscard]] std::vector<std::pair<LocalId, LocalUse>> capturesOf(ExprId lambda) const
        {
            return std::views::zip(sourceOf(lambda).captures, usesOf(_lowering).captures.at(lambda))
                   | std::ranges::to<std::vector<std::pair<LocalId, LocalUse>>>();
        }

        [[nodiscard]] FunctionCode codeOf(ExprId lambda) const
        {
            return { .name = "lambda",
                     .arity = sourceOf(lambda).params.size(),
                     .type = _lowering.expr(lambda).type,
                     .range = _lowering.expr(lambda).range,
                     .take = {},
                     .write = {} };
        }

        /// Makes one of the functions, and binds its name to it.
        /// @param where The function under construction, with the same descriptions as the one around the
        /// group.
        /// @param pushKept Pushes what it keeps, with a user more.
        Lowered declare(Lowering& where, std::size_t index, std::function<void(std::size_t)> const& pushKept)
        {
            auto const& name = _group.names[index];
            return declareIn(where, name.local, name.name, CountedRepresentation, [&] {
                auto const arity = std::min(sourceOf(_lambdas[index]).params.size(), MostArguments);
                pushObject(where, arity, _slots, [&](std::size_t slot) {
                    if (slot == CodeSlot)
                        pushNumberOf(where, _entries[index]);
                    else if (slot <= _kept.size())
                        pushKept(slot - 1);
                    else
                        where.code().emit(LocalGet, where.descriptions()[slot - 1 - _kept.size()]);
                });
            });
        }

        [[nodiscard]] Lowered writeCode(ExprId lambda, FunctionBuilder& code)
        {
            auto const& source = sourceOf(lambda);
            if (auto checked = requireChecked(source.notChecked, _lowering.expr(lambda).range); !checked)
                return checked;
            auto const captures = capturesOf(lambda);
            auto lent =
                std::vector<std::optional<Temporary>>(_kept.size()); // while the function value has them
            auto parts = codeOf(lambda);
            parts.take =
                [&](Lowering& body, std::size_t index, std::function<void()> const& push) -> Lowered {
                auto const& representation = _slots[1 + index];
                if (representation.layout != Layout::Nothing)
                {
                    lent[index].emplace(code.temporary(representation.value));
                    push();
                    code.emit(LocalSet, *lent[index]);
                }
                if (!std::ranges::contains(captures, _kept[index], &std::pair<LocalId, LocalUse>::first))
                    return {};
                return declareIn(body, _kept[index], {}, representation, [&] { pushLent(code, lent[index]); })
                    .transform([&] { keepLocal(body, _kept[index]); });
            };
            parts.prepare = [&](Lowering& body) -> Lowered {
                auto const pushKept = [&](std::size_t index) {
                    if (lent[index] && canHaveUsers(_slots[1 + index]))
                        keep(body, _slots[1 + index], *lent[index]);
                    pushLent(code, lent[index]);
                };
                for (auto const index: std::views::iota(std::size_t { 0 }, _lambdas.size()))
                    if (std::ranges::contains(
                            captures, _group.names[index].local, &std::pair<LocalId, LocalUse>::first))
                        if (auto declared = declare(body, index, pushKept); !declared)
                            return declared;
                return {};
            };
            parts.write = [&](Lowering& body) {
                return declareParameters(body, source.params).and_then([&] {
                    body.countdown().count();
                    return body.lowerAs(_lowering.expr(lambda).children.front(), SlotRepresentation);
                });
            };
            return addFunctionCode(_lowering, code, _slots, _kept.size(), parts).transform([](FunctionRef) {
            });
        }

        static void pushLent(FunctionBuilder& code, std::optional<Temporary> const& value)
        {
            if (value)
                code.emit(LocalGet, *value);
        }

        Lowering& _lowering;
        LetRecExpr const& _group;
        std::span<ExprId const> _lambdas;
        std::vector<LocalId> _kept;           ///< What the functions use from outside of the group.
        std::vector<LocalId> _ending;         ///< Those that nobody uses afterwards.
        std::vector<Representation> _slots;   ///< How each of the functions looks.
        std::vector<FunctionBuilder*> _codes; ///< The code of each.
        std::vector<FunctionRef> _entries;    ///< What the function values get, see Entries.
    };

    Lowered pushFunctionGroup(Lowering& lowering, Expr const& expr, LetRecExpr const& group)
    {
        auto const id = lowering.current();
        return FunctionGroup { lowering, expr, group }.write().transform([&] {
            for (auto const local: usesOf(lowering).unusedFunctions.at(id))
                releaseLocal(lowering, local);
        });
    }

    Lowered lowerLetRec(Lowering& lowering, Expr const& expr, LetRecExpr const& group)
    {
        if (group.names.size() != 1)
            return pushFunctionGroup(lowering, expr, group);
        auto const id = lowering.current();
        auto const& name = group.names.front();
        return lowering.declareLocal(name.local, name.name, CountedRepresentation)
            .write(lowering.code(), [&] { return pushLambda(lowering, expr.children.front(), name.local); })
            .transform([&] {
                if (!usesOf(lowering).unusedFunctions.at(id).empty())
                    releaseLocal(lowering, name.local);
            });
    }

    /// Gives the value on the stack another user, as the global that it comes from keeps it.
    void keepPushed(Lowering& lowering, TypeId type)
    {
        if (representationFor(lowering, type).layout != Layout::Counted)
            return;
        auto const value = lowering.code().temporary(wasm::I32);
        lowering.code().emit(LocalSet, value);
        keep(lowering, value);
        lowering.code().emit(LocalGet, value);
    }

    Lowered lowerTopLevel(Lowering& lowering, Expr const& expr, TopLevelExpr const& topLevel)
    {
        auto& module = lowering.module();
        auto const id = topLevel.target.binding;
        if (std::holds_alternative<Function>(module.tree().binding(id).definition))
        {
            return pushPartial(lowering, topLevel.target, topLevel.typeArguments, expr);
        }
        return collectedRule<TopLevelExpr>(lowering, expr).transform([&] {
            keepPushed(lowering, expr.type);
        });
    }

    /// Reads a value or a function of another module, such as one that an earlier line of the prompt defines.
    Lowered lowerImport(Lowering& lowering, Expr const& expr, ImportExpr const& import)
    {
        auto const* const used = lowering.module().tree().findUsedFunction(import.target);
        if (used != nullptr && used->arity > 0)
            return pushPartial(lowering, import.target, import.typeArguments, expr);
        return collectedRule<ImportExpr>(lowering, expr).transform([&] { keepPushed(lowering, expr.type); });
    }

    // ---- Refs and lazy values

    /// The slots of a `lazy`, see `force` in counted.wat.
    constexpr auto LazyBodySlot = std::size_t { 1 };
    constexpr auto LazyValueSlot = std::size_t { 2 };

    Lowered lowerLazy(Lowering& lowering, Expr const& expr, LazyExpr const& lazy)
    {
        auto& code = lowering.code();
        auto const id = lowering.current();
        auto const value = std::get<LazyType>(lowering.module().tree().types()[expr.type]).value;
        auto const slots =
            std::array { NumberOfCode, CountedRepresentation, representationFor(lowering, value) };
        return pushBody(lowering,
                        id,
                        { .name = "lazy",
                          .range = expr.range,
                          .params = {},
                          .captures = lazy.captures,
                          .body = expr.children.front(),
                          .itself = std::nullopt })
            .transform([&] {
                auto const body = code.temporary(wasm::I32);
                code.emit(LocalSet, body);
                pushObject(lowering, 0, slots, [&](std::size_t slot) {
                    if (slot == LazyBodySlot)
                    {
                        code.emit(LocalGet, body);
                        return;
                    }
                    code.constI64(0);
                    changeRepresentation(lowering.module(), code, SlotRepresentation, slots.at(slot));
                });
            });
    }

    /// Replaces the object on the stack, which ends here, with the value of a slot.
    void takeSlot(Lowering& lowering, Representation const& wanted, std::size_t slot)
    {
        auto& code = lowering.code();
        auto const object = code.temporary(wasm::I32);
        code.emit(LocalSet, object);
        if (wanted.layout == Layout::Nothing)
        {
            release(lowering, object);
            return;
        }
        auto const result = code.temporary(wanted.value);
        code.emit(LocalGet, object);
        loadSlot(lowering, wanted, slot);
        code.emit(LocalSet, result);
        // Before the object ends, which can end what is in it.
        keep(lowering, wanted, result);
        release(lowering, object);
        code.emit(LocalGet, result);
    }

    Lowered lowerForce(Lowering& lowering, Expr const& expr)
    {
        return lowering.lower(expr.children.front()).transform([&] {
            auto& code = lowering.code();
            auto const lazy = code.temporary(wasm::I32);
            code.emit(LocalTee, lazy);
            code.emit(Call,
                      lowering.module().countedFunction("force", { .params = { wasm::I32 }, .results = {} }));
            code.emit(LocalGet, lazy);
            takeSlot(lowering, representationFor(lowering, expr.type), LazyValueSlot);
        });
    }

    Lowered lowerNewRef(Lowering& lowering, Expr const& expr, NewRefExpr const& /*kind*/)
    {
        auto const& module = lowering.module();
        auto const content = module.tree().expr(expr.children.front()).type;
        return pushWithChildren(
            lowering, expr, 0, canHoldCell(module, content) ? ObjectKind::Cell : ObjectKind::Usual);
    }

    Lowered lowerReadRef(Lowering& lowering, Expr const& expr, ReadRefExpr const& /*kind*/)
    {
        return lowering.lower(expr.children.front()).transform([&] {
            takeSlot(lowering, representationFor(lowering, expr.type), 0);
        });
    }

    Lowered lowerWriteRef(Lowering& lowering, Expr const& expr, WriteRefExpr const& /*kind*/)
    {
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            auto const& ref = *operands.values[0];
            auto const& representation = operands.representations[1];
            if (representation.layout != Layout::Nothing)
            {
                auto& code = lowering.code();
                auto const old = code.temporary(representation.value);
                code.emit(LocalGet, ref);
                loadSlot(lowering, representation, 0);
                code.emit(LocalSet, old);
                code.emit(LocalGet, ref);
                code.emit(LocalGet, *operands.values[1]);
                storeSlot(lowering, representation, 0);
                release(lowering, representation, old);
            }
            release(lowering, ref);
        });
    }

    // ---- Making values

    Lowered lowerTuple(Lowering& lowering, Expr const& expr, TupleExpr const& /*kind*/)
    {
        return pushWithChildren(lowering, expr, 0);
    }

    Lowered lowerCase(Lowering& lowering, Expr const& expr, CaseExpr const& kind)
    {
        if (kind.name == "::")
            return pushWithChildren(lowering, expr, 0);
        auto const forms = formsOf(lowering.module(), expr.type);
        auto const form = std::ranges::find(forms, kind.name, &ObjectForm::caseName);
        if (form == forms.end())
            throw BuilderMisuse { "a type lacks one of its cases" };
        if (!expr.children.empty())
            return pushWithChildren(lowering, expr, form->caseNumber);
        if (form->caseNumber >= UnsetCounted)
            throw NotCountedYet { "not supported yet: a type with so many cases" };
        lowering.code().constI32(static_cast<int32_t>(form->caseNumber));
        return {};
    }

    Lowered lowerList(Lowering& lowering, Expr const& expr, ListExpr const& /*kind*/)
    {
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            auto& code = lowering.code();
            auto const list = code.temporary(wasm::I32);
            code.constI32(0);
            code.emit(LocalSet, list);
            for (auto const index:
                 std::views::iota(std::size_t { 0 }, operands.values.size()) | std::views::reverse)
            {
                auto const parts = std::array {
                    operands.representations[index],
                    Representation {
                        .layout = Layout::Counted, .value = wasm::I32, .runtimeType = CountedType },
                };
                pushObject(lowering, 0, parts, [&](std::size_t slot) {
                    code.emit(LocalGet, slot == HeadSlot ? operands.values[index]->local() : list.local());
                });
                code.emit(LocalSet, list);
            }
            code.emit(LocalGet, list);
        });
    }

    // ---- Texts

    /// Pushes a literal, which the module keeps, so that the caller only looks at it.
    void pushLentLiteral(Lowering& lowering, std::string const& text)
    {
        auto& code = lowering.code();
        auto const global = lowering.module().countedLiteral(text);
        code.emit(GlobalGet, global);
        code.emit(I32Eqz);
        code.ifThen([&] {
            pushLiteral(lowering, text);
            auto const string = refTo(lowering.module().runtimeType("string"));
            code.emit(Call,
                      lowering.module().countedFunction("from_string",
                                                        { .params = { string }, .results = { wasm::I32 } }));
            keepForever(lowering);
            code.emit(GlobalSet, global);
        });
        code.emit(GlobalGet, global);
    }

    Lowered lowerString(Lowering& lowering, Expr const& /*expr*/, StringExpr const& literal)
    {
        auto& code = lowering.code();
        auto const value = code.temporary(wasm::I32);
        pushLentLiteral(lowering, literal.value);
        code.emit(LocalSet, value);
        keep(lowering, value);
        code.emit(LocalGet, value);
        return {};
    }

    /// A part of a text: a literal, or a text that ends when the whole is built.
    using TextPart = std::variant<std::string const*, Temporary>;

    /// Evaluates the parts of nested calls of `concat`, from left to right.
    Lowered lowerParts(Lowering& lowering, ExprId id, std::vector<TextPart>& parts)
    {
        auto const& expr = lowering.expr(id);
        if (auto const* const literal = std::get_if<StringExpr>(&expr.kind))
        {
            if (!literal->value.empty())
                parts.emplace_back(&literal->value);
            return {};
        }
        if (auto const* const call = std::get_if<CallDirectExpr>(&expr.kind);
            call != nullptr && call->target == Target { BuiltinRef { "concat" } })
        {
            for (auto const child: expr.children)
                if (auto lowered = lowerParts(lowering, child, parts); !lowered)
                    return lowered;
            return {};
        }
        return lowering.lower(id).transform([&] {
            auto const added = lowering.code().adding();
            auto part = lowering.code().temporary(wasm::I32);
            lowering.code().emit(LocalSet, part);
            parts.emplace_back(std::move(part));
        });
    }

    /// One text is built of all parts, and the ones in between are not.
    Lowered lowerConcat(Lowering& lowering, Expr const& expr)
    {
        auto parts = std::vector<TextPart> {};
        for (auto const child: expr.children)
            if (auto lowered = lowerParts(lowering, child, parts); !lowered)
                return lowered;
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const pushPart = [&](TextPart const& part) {
            if (auto const* const literal = std::get_if<std::string const*>(&part))
                pushLentLiteral(lowering, **literal);
            else
                code.emit(LocalGet, std::get<Temporary>(part));
        };
        code.constI64(0);
        for (auto const& part: parts)
        {
            if (auto const* const literal = std::get_if<std::string const*>(&part))
            {
                code.constI64(static_cast<int64_t>((*literal)->size()));
            }
            else
            {
                pushPart(part);
                accessSlot(lowering, I64Load, 0);
            }
            code.emit(I64Add);
        }
        code.emit(Call,
                  module.countedFunction("new_text", { .params = { wasm::I64 }, .results = { wasm::I32 } }));
        auto const whole = code.temporary(wasm::I32);
        code.emit(LocalTee, whole);
        code.constI32(static_cast<int32_t>(FirstSlot) + 8);
        code.emit(I32Add);
        for (auto const& part: parts)
        {
            pushPart(part);
            code.emit(Call,
                      module.countedFunction(
                          "append", { .params = { wasm::I32, wasm::I32 }, .results = { wasm::I32 } }));
        }
        code.emit(Drop);
        for (auto const& part: parts)
            if (auto const* const text = std::get_if<Temporary>(&part))
                release(lowering, *text);
        code.emit(LocalGet, whole);
        return {};
    }

    Lowered lowerByteLength(Lowering& lowering, Expr const& expr)
    {
        return lowering.lowerAll(expr.children).transform([&] {
            auto& code = lowering.code();
            auto const text = code.temporary(wasm::I32);
            code.emit(LocalTee, text);
            accessSlot(lowering, I64Load, 0);
            release(lowering, text);
        });
    }

    /// Replaces the two texts on the stack, which are only looked at, with whether the comparison holds.
    void compareTexts(Lowering& lowering, CompareOp op)
    {
        auto& code = lowering.code();
        auto const isEquality = op == CompareOp::Eq || op == CompareOp::Ne;
        code.emit(Call,
                  lowering.module().countedFunction(
                      isEquality ? "equal_texts" : "compare_texts",
                      { .params = { wasm::I32, wasm::I32 }, .results = { wasm::I32 } }));
        if (op == CompareOp::Ne)
            code.emit(I32Eqz);
        if (isEquality)
            return;
        // Less, equal or greater is told by a number below, equal to or above 0.
        code.constI32(0);
        code.emit(machineInfo(Machine::SmallSigned).comparison.at(std::to_underlying(op)));
    }

    /// The results of `order` in counted.wat for which each CompareOp holds. Bit 0 is less, bit 1 equal and
    /// bit 2 greater. Of a NaN, none is set.
    constexpr auto OrderBits = std::array { 0b010, 0b101, 0b001, 0b011, 0b100, 0b110 };

    /// Replaces the description of a type and two slots on the stack with whether the comparison holds.
    void compareSlots(Lowering& lowering, CompareOp op)
    {
        auto& code = lowering.code();
        auto const isEquality = op == CompareOp::Eq || op == CompareOp::Ne;
        code.emit(Call,
                  lowering.module().countedFunction(
                      isEquality ? "equal" : "order",
                      { .params = { wasm::I32, wasm::I64, wasm::I64 }, .results = { wasm::I32 } }));
        if (op == CompareOp::Ne)
            code.emit(I32Eqz);
        if (isEquality)
            return;
        code.constI32(OrderBits.at(std::to_underlying(op)));
        code.emit(I32And);
        code.constI32(0);
        code.emit(I32Ne);
    }

    Lowered lowerCompare(Lowering& lowering, Expr const& expr)
    {
        auto const representation = representationOfExpr(lowering, expr.children.front());
        if (!canHaveUsers(representation))
            return collectedRule<CompareExpr>(lowering, expr);
        auto const op = std::get<CompareExpr>(expr.kind).op;
        auto const type = lowering.expr(expr.children.front()).type;
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            auto& code = lowering.code();
            auto const isText = representation.runtimeType == CountedText;
            if (!isText)
                pushDescription(lowering, type);
            for (auto const& value: operands.values)
            {
                code.emit(LocalGet, *value);
                if (!isText)
                    changeRepresentation(lowering.module(), code, representation, SlotRepresentation);
            }
            if (isText)
                compareTexts(lowering, op);
            else
                compareSlots(lowering, op);
            for (auto const& value: operands.values)
                release(lowering, representation, *value);
        });
    }

    /// Replaces an object on the stack, which stays as it is, with the number of its case.
    void pushCaseNumber(Lowering& lowering)
    {
        auto& code = lowering.code();
        lowering.module().useHeap();
        code.emitAccess(I32Load, 4);
        code.constI32(24);
        code.emit(I32ShrU);
    }

    // ---- Records

    Lowered lowerRecord(Lowering& lowering, Expr const& expr, RecordExpr const& record)
    {
        auto const form = formsOf(lowering.module(), expr.type).front();
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            // The values are evaluated in the order written, and stored in that of the declaration.
            auto written = std::vector<std::size_t>(form.fieldNames.size());
            for (auto const index: std::views::iota(std::size_t { 0 }, record.fields.size()))
                written.at(form.positionOf(record.fields[index])) = index;
            auto const slots =
                written
                | std::views::transform([&](std::size_t index) { return operands.representations.at(index); })
                | std::ranges::to<std::vector>();
            pushObject(lowering, 0, slots, [&](std::size_t slot) {
                lowering.code().emit(LocalGet, *operands.values[written[slot]]);
            });
        });
    }

    /// How the fields of a record look.
    std::vector<Representation> fieldsOf(Lowering& lowering, TypeId type)
    {
        auto const& tree = lowering.module().tree();
        auto const& named = std::get<NamedType>(tree.types()[type]);
        auto const& declaration = *tree.findTypeDecl(named.module, named.name);
        return std::get<RecordDecl>(declaration.definition).fields
               | std::views::transform([&](Field const& field) {
                     // Only a field that is a type parameter looks as its argument does. Any other type looks
                     // the same with all arguments.
                     auto const* const parameter = std::get_if<TypeVariable>(&tree.types()[field.type]);
                     return representationFor(
                         lowering, parameter == nullptr ? field.type : named.arguments.at(parameter->index));
                 })
               | std::ranges::to<std::vector>();
    }

    Lowered lowerUpdateRecord(Lowering& lowering, Expr const& expr, UpdateRecordExpr const& update)
    {
        auto const form = formsOf(lowering.module(), expr.type).front();
        auto const slots = fieldsOf(lowering, expr.type);
        return evaluate(lowering, expr.children).transform([&](Operands const& operands) {
            auto& code = lowering.code();
            auto const& original = *operands.values.front();
            pushObject(lowering, 0, slots, [&](std::size_t slot) {
                auto const changed = std::ranges::find(update.fields, form.fieldNames[slot]);
                if (changed != update.fields.end())
                {
                    auto const index = std::ranges::distance(update.fields.begin(), changed);
                    code.emit(LocalGet, *operands.values.at(static_cast<std::size_t>(index) + 1));
                    return;
                }
                code.emit(LocalGet, original);
                loadSlot(lowering, slots[slot], slot);
                if (!canHaveUsers(slots[slot]))
                    return;
                auto const value = code.temporary(slots[slot].value);
                code.emit(LocalSet, value);
                keep(lowering, slots[slot], value);
                code.emit(LocalGet, value);
            });
            release(lowering, original);
        });
    }

    Lowered lowerField(Lowering& lowering, Expr const& expr, FieldExpr const& field)
    {
        auto const object = expr.children.front();
        auto const forms = formsOf(lowering.module(), lowering.expr(object).type);
        auto const wanted = representationFor(lowering, expr.type);
        auto const position = [&](ObjectForm const& form) {
            return form.positionOf(field.name);
        };
        auto const first = position(forms.front());
        return lowering.lower(object).transform([&] {
            if (std::ranges::all_of(forms, [&](std::size_t each) { return each == first; }, position))
            {
                takeSlot(lowering, wanted, first);
                return;
            }
            // Each case has the field, but not at the same place.
            auto& code = lowering.code();
            auto const value = code.temporary(wasm::I32);
            code.emit(LocalSet, value);
            code.block(shapeOf(wanted), [&](Label done) {
                for (auto const& form: forms)
                    code.block({}, [&](Label other) {
                        code.emit(LocalGet, value);
                        pushCaseNumber(lowering);
                        code.constI32(static_cast<int32_t>(form.caseNumber));
                        code.emit(I32Ne);
                        code.branchIf(other);
                        code.emit(LocalGet, value);
                        takeSlot(lowering, wanted, position(form));
                        code.branch(done);
                    });
                code.emit(Unreachable);
            });
        });
    }

    // ---- Taking values apart

    using PushValue = std::function<void()>;

    /// Writes the code of patterns. The value is only looked at, so nothing is counted until the arm is
    /// chosen.
    class CountedPatterns
    {
      public:
        explicit CountedPatterns(Lowering& lowering) noexcept:
            _lowering { lowering }, _code { lowering.code() }
        {
        }

        /// @param id The pattern.
        /// @param pushValue Pushes the value.
        /// @param fail Where to go if it does not match.
        Lowered match(PatternId id, PushValue const& pushValue, Label fail)
        {
            auto const& pattern = _lowering.module().tree().pattern(id);
            auto const scope = _code.within(pattern.range, InstructionRole::Work);
            if (std::holds_alternative<WildcardPattern>(pattern.kind))
                return {};
            if (auto const* const bind = std::get_if<BindPattern>(&pattern.kind))
                return this->bind(bind->local, bind->name, pattern.type, pushValue);
            if (auto const* const as = std::get_if<AsPattern>(&pattern.kind))
                return this->bind(as->local, as->name, pattern.type, pushValue).and_then([&] {
                    return match(pattern.children.front(), pushValue, fail);
                });
            if (auto const* const literal = std::get_if<LiteralPattern>(&pattern.kind))
                return matchLiteral(pattern, *literal, pushValue, fail);
            if (std::holds_alternative<OrPattern>(pattern.kind))
                return matchAny(pattern, pushValue, fail);
            if (std::holds_alternative<TuplePattern>(pattern.kind))
                return matchSlots(pattern, pushValue, fail);
            if (auto const* const record = std::get_if<RecordPattern>(&pattern.kind))
            {
                auto const form = formsOf(_lowering.module(), pattern.type).front();
                for (auto const& [child, name]: std::views::zip(pattern.children, record->fields))
                    if (auto matched = matchSlot(child, pushValue, form.positionOf(name), fail); !matched)
                        return matched;
                return {};
            }
            if (std::holds_alternative<ConsPattern>(pattern.kind))
                return failIfConstant(pushValue, fail).and_then([&] {
                    return matchSlots(pattern, pushValue, fail);
                });
            if (std::holds_alternative<ListPattern>(pattern.kind))
                return matchList(pattern, pushValue, fail);
            if (auto const* const which = std::get_if<CasePattern>(&pattern.kind))
                return matchCase(pattern, *which, pushValue, fail);
            throw NotCountedYet { std::format("not supported yet: the pattern '{}'",
                                              nodeInfo(pattern.kind).name) };
        }

        /// @return The locals that the patterns so far have bound to counted values.
        [[nodiscard]] Locals const& bound() const noexcept { return _bound; }

      private:
        Lowered bind(LocalId local, std::string_view name, TypeId type, PushValue const& pushValue)
        {
            auto const representation = representationFor(_lowering, type);
            if (canHaveUsers(representation))
                _bound.insert(local);
            return _lowering.declareLocal(local, name, representation).write(_code, [&] {
                pushValue();
                return Lowered {};
            });
        }

        /// Tries the alternatives of an `or`, which all bind the same locals, from left to right.
        Lowered matchAny(Pattern const& pattern, PushValue const& pushValue, Label fail)
        {
            return _code.block({}, [&](Label found) {
                auto const alternatives = std::span<PatternId const> { pattern.children };
                for (auto const alternative: alternatives.first(alternatives.size() - 1))
                {
                    auto matched = _code.block({}, [&](Label other) {
                        return match(alternative, pushValue, other).transform([&] { _code.branch(found); });
                    });
                    if (!matched)
                        return matched;
                }
                return match(alternatives.back(), pushValue, fail);
            });
        }

        Lowered matchLiteral(Pattern const& pattern,
                             LiteralPattern const& literal,
                             PushValue const& pushValue,
                             Label fail)
        {
            if (std::holds_alternative<UnitExpr>(literal.value))
                return {};
            if (auto const* const text = std::get_if<StringExpr>(&literal.value))
            {
                pushValue();
                pushLentLiteral(_lowering, text->value);
                compareTexts(_lowering, CompareOp::Eq);
                _code.emit(I32Eqz);
                _code.branchIf(fail);
                return {};
            }
            auto const number = numberOf(_lowering, pattern.type);
            auto const representation = representationFor(_lowering, pattern.type);
            auto const isBool = std::holds_alternative<BoolExpr>(literal.value);
            if (!number && !isBool && representation.runtimeType != CountedBigint)
                throw NotCountedYet { "not supported yet: a pattern with such a literal" };
            auto const expr = Expr {
                .kind = std::visit([](auto const& value) { return ExprKind { value }; }, literal.value),
                .type = pattern.type,
                .range = pattern.range,
                .children = {},
                .marks = {},
            };
            auto const written = _code.temporary(representation.value);
            return _lowering.lower(expr).transform([&] {
                _code.emit(LocalSet, written);
                if (representation.runtimeType == CountedBigint)
                    pushDescription(_lowering, pattern.type);
                for (auto const& push: { pushValue, PushValue { [&] { _code.emit(LocalGet, written); } } })
                {
                    push();
                    if (representation.runtimeType == CountedBigint)
                        changeRepresentation(_lowering.module(), _code, representation, SlotRepresentation);
                }
                if (number)
                    emitComparison(_code, *number, CompareOp::Eq);
                else if (isBool)
                    _code.emit(I32Eq);
                else
                    compareSlots(_lowering, CompareOp::Eq);
                release(_lowering, representation, written);
                _code.emit(I32Eqz);
                _code.branchIf(fail);
            });
        }

        /// Goes on only if the value has an object.
        Lowered failIfConstant(PushValue const& pushValue, Label fail)
        {
            pushValue();
            _code.emit(I32Eqz);
            _code.branchIf(fail);
            return {};
        }

        /// Matches the slots of an object with the children of a pattern.
        Lowered matchSlots(Pattern const& pattern, PushValue const& pushValue, Label fail)
        {
            for (auto const slot: std::views::iota(std::size_t { 0 }, pattern.children.size()))
                if (auto matched = matchSlot(pattern.children[slot], pushValue, slot, fail); !matched)
                    return matched;
            return {};
        }

        Lowered matchSlot(PatternId id, PushValue const& pushObject, std::size_t slot, Label fail)
        {
            auto const& pattern = _lowering.module().tree().pattern(id);
            if (std::holds_alternative<WildcardPattern>(pattern.kind))
                return {};
            auto const representation = representationFor(_lowering, pattern.type);
            auto const push = [&] {
                pushObject();
                loadSlot(_lowering, representation, slot);
            };
            if (std::holds_alternative<BindPattern>(pattern.kind) || representation.layout == Layout::Nothing)
                return match(id, push, fail);
            // It can be looked at several times.
            auto const value = _code.temporary(representation.value);
            push();
            _code.emit(LocalSet, value);
            return match(id, [&] { _code.emit(LocalGet, value); }, fail);
        }

        Lowered matchList(Pattern const& pattern, PushValue const& pushValue, Label fail)
        {
            auto const rest = _code.temporary(wasm::I32);
            pushValue();
            _code.emit(LocalSet, rest);
            auto const pushRest = [&] {
                _code.emit(LocalGet, rest);
            };
            for (auto const child: pattern.children)
            {
                auto matched = failIfConstant(pushRest, fail).and_then([&] {
                    return matchSlot(child, pushRest, HeadSlot, fail);
                });
                if (!matched)
                    return matched;
                pushRest();
                accessSlot(_lowering, I32Load, TailSlot);
                _code.emit(LocalSet, rest);
            }
            pushRest();
            _code.branchIf(fail);
            return {};
        }

        Lowered matchCase(Pattern const& pattern,
                          CasePattern const& kind,
                          PushValue const& pushValue,
                          Label fail)
        {
            auto const forms = formsOf(_lowering.module(), pattern.type);
            auto const form = std::ranges::find(forms, kind.name, &ObjectForm::caseName);
            if (form == forms.end())
                throw BuilderMisuse { "a type lacks one of its cases" };
            if (pattern.children.empty())
            {
                pushValue();
                _code.constI32(static_cast<int32_t>(form->caseNumber));
                _code.emit(I32Ne);
                _code.branchIf(fail);
                return {};
            }
            if (forms.size() > 1)
            {
                // One without an object is another case, since this one has fields.
                pushValue();
                _code.constI32(static_cast<int32_t>(FirstAddress));
                _code.emit(I32LtU);
                _code.branchIf(fail);
                pushValue();
                pushCaseNumber(_lowering);
                _code.constI32(static_cast<int32_t>(form->caseNumber));
                _code.emit(I32Ne);
                _code.branchIf(fail);
            }
            return matchSlots(pattern, pushValue, fail);
        }

        Lowering& _lowering;
        FunctionBuilder& _code;
        Locals _bound;
    };

    /// The value of a `match` while its arms are tried.
    struct Subject
    {
        Representation representation;
        std::optional<Temporary> value;

        void push(Lowering& lowering) const
        {
            if (value)
                lowering.code().emit(LocalGet, *value);
        }

        void end(Lowering& lowering) const
        {
            if (value)
                release(lowering, representation, *value);
        }
    };

    /// Writes what an arm does once it is chosen.
    using WriteArm = std::function<Lowered(Arm const&)>;

    Lowered lowerArm(
        Lowering& lowering, Subject const& subject, Arm const& arm, WriteArm const& write, Label done)
    {
        auto& code = lowering.code();
        return code.block({}, [&](Label next) {
            auto patterns = CountedPatterns { lowering };
            return patterns.match(
                               arm.pattern, [&] { subject.push(lowering); }, next)
                .and_then([&] {
                    // The arm is chosen, or its guard decides. What the names stand for gets another user,
                    // unless the arm would only release it.
                    auto const first = arm.guard.value_or(arm.body);
                    auto const* const released = find(usesOf(lowering).atStart, first);
                    auto passed = Locals {};
                    for (auto const local: patterns.bound())
                    {
                        if (released != nullptr && released->contains(local))
                        {
                            passed.insert(local);
                            continue;
                        }
                        changeUsers(lowering, local, [&](Representation const& representation, Local value) {
                            keep(lowering, representation, value);
                        });
                    }
                    lowering.passAtStart(std::move(passed));
                    if (!arm.guard)
                        return Lowered {};
                    return lowering.lower(*arm.guard).transform([&] {
                        code.emit(I32Eqz);
                        code.ifThen([&] {
                            releaseLocals(lowering, find(usesOf(lowering).whenRefused, *arm.guard));
                            code.branch(next);
                        });
                    });
                })
                .and_then([&] {
                    subject.end(lowering);
                    return write(arm);
                })
                .transform([&] { code.branch(done); });
        });
    }

    Lowered lowerArms(Lowering& lowering,
                      Subject const& subject,
                      std::span<Arm const> arms,
                      WriteArm const& write,
                      Label done)
    {
        for (auto const& arm: arms)
            if (auto lowered = lowerArm(lowering, subject, arm, write, done); !lowered)
                return lowered;
        // A valid tree has an arm for every value.
        lowering.code().emit(Unreachable);
        return {};
    }

    /// Refuses a node with a `yield` inside that cannot go on there yet.
    void requireNoPause(Lowering& lowering)
    {
        if (pausingIn(lowering, lowering.current()) != nullptr)
            throw NotCountedYet { "not supported yet: a yield in a try" };
    }

    Lowered lowerTryWith(Lowering& lowering, Expr const& expr, TryWithExpr const& handled)
    {
        requireNoPause(lowering);
        auto& code = lowering.code();
        auto const result = representationFor(lowering, expr.type);
        auto const catches = representationFor(lowering, handled.catches);
        auto const caught = KeptValue { code, catches };
        return code.block(shapeOf(result), [&](Label done) {
            return code
                .block({},
                       [&](Label handler) {
                           auto const body = [&] {
                               return lowering.lowerAs(expr.children.front(), result);
                           };
                           return lowering.exits()
                               .duringTry(handled.number, caught, handler, body)
                               .transform([&] { code.branch(done); });
                       })
                .and_then([&] {
                    auto subject = Subject { .representation = catches, .value = std::nullopt };
                    if (catches.layout != Layout::Nothing)
                    {
                        subject.value.emplace(code.temporary(catches.value));
                        caught.push();
                        code.emit(LocalSet, *subject.value);
                    }
                    auto const write = [&](Arm const& arm) {
                        return lowering.lowerAs(arm.body, result);
                    };
                    return lowerArms(lowering, subject, handled.arms, write, done);
                });
        });
    }

    /// Writes a `match` whose arms do something else than to compute a value.
    /// @param result What they leave on the stack.
    Lowered matchWith(Lowering& lowering,
                      Expr const& expr,
                      Representation const& result,
                      WriteArm const& write)
    {
        auto& code = lowering.code();
        auto const id = expr.children.front();
        auto subject =
            Subject { .representation = representationOfExpr(lowering, id), .value = std::nullopt };
        return lowering.lower(id).and_then([&] {
            if (subject.representation.layout != Layout::Nothing)
            {
                subject.value.emplace(code.temporary(subject.representation.value));
                code.emit(LocalSet, *subject.value);
            }
            return code.block(shapeOf(result), [&](Label done) {
                return lowerArms(lowering, subject, armsOf(expr), write, done);
            });
        });
    }

    /// Writes a `match` with a `yield`: first which arm it is, and then the arms, as going on needs no
    /// pattern.
    Lowered matchPausing(Lowering& lowering, Expr const& expr, SequenceCode& sequence)
    {
        auto& code = lowering.code();
        auto const chosen = code.temporary(wasm::I32);
        auto passed = std::vector<Locals> {};
        auto const choose = [&](std::size_t number) {
            code.constI32(static_cast<int32_t>(number));
            code.emit(LocalSet, chosen);
        };
        auto decided = sequence.whenRunning([&] {
            return matchWith(lowering, expr, Representation {}, [&](Arm const& /*arm*/) {
                choose(passed.size());
                passed.push_back(lowering.takePassed());
                return Lowered {};
            });
        });
        if (!decided)
            return decided;
        for (auto const& [number, arm]: std::views::enumerate(armsOf(expr)))
        {
            sequence.pushGoesOnIn(arm.body);
            code.ifThen([&] { choose(static_cast<std::size_t>(number)); });
        }
        for (auto const& [number, arm]: std::views::enumerate(armsOf(expr)))
        {
            code.emit(LocalGet, chosen);
            code.constI32(static_cast<int32_t>(number));
            code.emit(I32Eq);
            lowering.passAtStart(std::move(passed.at(static_cast<std::size_t>(number))));
            if (auto lowered = code.ifThen([&] { return lowering.lower(arm.body); }); !lowered)
                return lowered;
        }
        return {};
    }

    // How a buffer looks, see countedBuffers.wat.
    constexpr auto CountSlot = std::size_t { 0 };
    constexpr auto BlockSlot = std::size_t { 1 };
    constexpr auto RoomOffset = uint32_t { 28 };
    constexpr auto ShiftBits = int32_t { 0b0011 };
    constexpr auto LoadBits = int32_t { 0b0111 };

    /// How an element is read, by the lowest three bits of what the elements are.
    constexpr auto ElementLoads = std::array {
        I64Load8U, I64Load16U, I64Load32U, I64Load, I64Load8S, I64Load16S, I64Load32S, I64Load,
    };

    /// How an element is written, by the lowest two bits.
    constexpr auto ElementStores = std::array { I64Store8, I64Store16, I64Store32, I64Store };

    /// Pushes the address of an element.
    /// @param position A local with its index.
    void pushElementAddress(Lowering& lowering, LocalStorage const& buffer, Local position, int32_t elements)
    {
        auto& code = lowering.code();
        buffer.read(code);
        accessSlot(lowering, I32Load, BlockSlot);
        code.emit(LocalGet, position);
        code.constI32(elements & ShiftBits);
        code.emit(I32Shl);
        code.emit(I32Add);
    }

    /// A `match` that only asks whether a buffer has an element: `match Buffer.get b i with | Some x -> … |
    /// None -> …`, and the same with `Buffer.pop`. It needs no object for the `Some`.
    struct MatchedElement
    {
        LocalStorage buffer;         ///< Where the buffer is.
        std::optional<ExprId> index; ///< The index; nothing for `Buffer.pop`, which takes the last one out.
        int32_t elements = 0;        ///< What the elements are, see countedBuffers.wat.
        TypeId type {};              ///< The type of the element.
        Arm some;                    ///< The arm with an element, whose pattern is that of the element.
        Arm none;                    ///< The other one.
    };

    /// @return The arms of a `match`, if it is `Some` with a name or `_`, and then `None` or `_`.
    std::optional<std::pair<Arm, Arm>> someAndNone(Lowering& lowering, Expr const& expr)
    {
        auto const& tree = lowering.module().tree();
        auto const arms = armsOf(expr);
        if (arms.size() != 2 || arms[0].guard || arms[1].guard)
            return std::nullopt;
        auto const& some = tree.pattern(arms[0].pattern);
        auto const* const isSome = std::get_if<CasePattern>(&some.kind);
        if (isSome == nullptr || isSome->name != "Some" || some.children.size() != 1)
            return std::nullopt;
        auto const& inside = tree.pattern(some.children.front()).kind;
        auto const& none = tree.pattern(arms[1].pattern).kind;
        auto const* const isNone = std::get_if<CasePattern>(&none);
        if ((!std::holds_alternative<BindPattern>(inside) && !std::holds_alternative<WildcardPattern>(inside))
            || (!std::holds_alternative<WildcardPattern>(none)
                && (isNone == nullptr || isNone->name != "None")))
            return std::nullopt;
        auto element = arms[0];
        element.pattern = some.children.front();
        return std::pair { element, arms[1] };
    }

    std::optional<MatchedElement> matchedElement(Lowering& lowering, Expr const& expr)
    {
        auto const arms = someAndNone(lowering, expr);
        if (!arms)
            return std::nullopt;
        auto const id = expr.children.front();
        auto const& uses = usesOf(lowering);
        if (uses.atStart.contains(id) || uses.atEnd.contains(id))
            return std::nullopt;
        auto const changing = changingCall(lowering, id);
        auto const& subject = changing ? *changing->call : lowering.expr(id);
        auto const* const call = std::get_if<CallDirectExpr>(&subject.kind);
        auto const* const function = call != nullptr ? std::get_if<BuiltinRef>(&call->target) : nullptr;
        if (function == nullptr || function->name != (changing ? "Buffer.pop" : "Buffer.get"))
            return std::nullopt;
        auto const type = call->typeArguments.front();
        auto const elements = knownElements(lowering.module(), type);
        if (!elements)
            return std::nullopt;
        auto const found = [&](LocalStorage const& storage, std::optional<ExprId> index) {
            return MatchedElement { .buffer = storage,
                                    .index = index,
                                    .elements = *elements,
                                    .type = type,
                                    .some = arms->first,
                                    .none = arms->second };
        };
        if (changing)
            return changing->ended.empty()
                       ? std::optional { found(lowering.storageOf(changing->local), std::nullopt) }
                       : std::nullopt;
        auto const index = subject.children[1];
        return isPlain(lowering.module().tree(), index)
                   ? staysIn(lowering, subject.children[0]).transform([&](LocalStorage const& storage) {
                         return found(storage, index);
                     })
                   : std::nullopt;
    }

    Lowered matchElement(Lowering& lowering,
                         MatchedElement const& matched,
                         Representation const& result,
                         WriteArm const& write)
    {
        auto& code = lowering.code();
        auto const& storage = matched.buffer;
        auto const pushCount = [&] {
            storage.read(code);
            accessSlot(lowering, I32Load, CountSlot);
        };
        auto const representation = representationFor(lowering, matched.type);
        auto const position = code.temporary(wasm::I32);
        return code.block(shapeOf(result), [&](Label done) {
            return code
                .block({},
                       [&](Label none) -> Lowered {
                           if (matched.index)
                           {
                               auto const index = code.temporary(wasm::I64);
                               if (auto lowered = lowering.lower(*matched.index); !lowered)
                                   return lowered;
                               code.emit(LocalSet, index);
                               code.emit(LocalGet, index);
                               pushCount();
                               code.emit(I64ExtendI32U);
                               code.emit(I64GeU);
                               code.branchIf(none);
                               code.emit(LocalGet, index);
                               code.emit(I32WrapI64);
                               code.emit(LocalSet, position);
                           }
                           else
                           {
                               pushCount();
                               code.emit(I32Eqz);
                               code.branchIf(none);
                               pushCount();
                               code.constI32(1);
                               code.emit(I32Sub);
                               code.emit(LocalSet, position);
                               storage.read(code);
                               code.emit(LocalGet, position);
                               accessSlot(lowering, I32Store, CountSlot);
                           }
                           auto subject = Subject { .representation = representation, .value = std::nullopt };
                           pushElementAddress(lowering, storage, position, matched.elements);
                           code.emitAccess(
                               ElementLoads.at(static_cast<std::size_t>(matched.elements & LoadBits)), 0);
                           changeRepresentation(lowering.module(), code, SlotRepresentation, representation);
                           if (representation.layout != Layout::Nothing)
                           {
                               subject.value.emplace(code.temporary(representation.value));
                               code.emit(LocalSet, *subject.value);
                               // What `Buffer.pop` takes out has no other user.
                               if (matched.index)
                                   keep(lowering, representation, *subject.value);
                           }
                           return lowerArm(lowering, subject, matched.some, write, done).transform([&] {
                               code.emit(Unreachable);
                           });
                       })
                .and_then([&] { return write(matched.none); })
                .transform([&] {
                    code.branch(done);
                    code.emit(Unreachable);
                });
        });
    }

    Lowered lowerMatch(Lowering& lowering, Expr const& expr, MatchExpr const& /*kind*/)
    {
        if (auto* const sequence = pausingIn(lowering, lowering.current()))
            return matchPausing(lowering, expr, *sequence);
        auto const result = representationFor(lowering, expr.type);
        auto const write = [&](Arm const& arm) {
            return lowering.lowerAs(arm.body, result);
        };
        if (auto const element = matchedElement(lowering, expr))
            return matchElement(lowering, *element, result, write);
        return matchWith(lowering, expr, result, write);
    }

    Lowered lowerIf(Lowering& lowering, Expr const& expr)
    {
        auto* const sequence = pausingIn(lowering, lowering.current());
        if (sequence == nullptr)
            return collectedRule<IfExpr>(lowering, expr);
        auto& code = lowering.code();
        sequence->pushIsRunning();
        return code
            .ifElse(
                wasm::I32,
                [&] { return lowering.lower(expr.children[0]); },
                [&] {
                    sequence->pushGoesOnIn(expr.children[1]);
                    return Lowered {};
                })
            .and_then([&] {
                return code.ifElse(
                    {},
                    [&] { return lowering.lower(expr.children[1]); },
                    [&] { return lowering.lower(expr.children[2]); });
            });
    }

    std::optional<Lowered> lowerBufferChange(Lowering& lowering, ExprId id);

    Lowered lowerBlock(Lowering& lowering, Expr const& expr)
    {
        auto* const sequence = pausingIn(lowering, lowering.current());
        if (sequence == nullptr)
        {
            if (auto changed = lowerBufferChange(lowering, lowering.current()))
                return *std::move(changed);
            return collectedRule<BlockExpr>(lowering, expr);
        }
        if (!std::get<BlockExpr>(expr.kind).cleanup.empty())
            throw NotCountedYet { "not supported yet: a sequence that closes something" };
        for (auto const statement: expr.children)
        {
            sequence->pushIsRunning();
            if (sequence->canPauseIn(statement))
            {
                sequence->pushGoesOnIn(statement);
                lowering.code().emit(I32Or);
            }
            if (auto lowered = lowering.code().ifThen([&] { return lowering.lower(statement); }); !lowered)
                return lowered;
        }
        return {};
    }

    // ---- Paths

    Lowered lowerAnd(Lowering& lowering, Expr const& expr, AndExpr const& /*kind*/)
    {
        auto const id = lowering.current();
        return lowering.lower(expr.children[0]).and_then([&] {
            return lowering.code().ifElse(
                wasm::I32,
                [&] { return lowering.lower(expr.children[1]); },
                [&] {
                    releaseLocals(lowering, find(usesOf(lowering).whenSkipped, id));
                    lowering.code().constI32(0);
                });
        });
    }

    Lowered lowerOr(Lowering& lowering, Expr const& expr, OrExpr const& /*kind*/)
    {
        auto const id = lowering.current();
        return lowering.lower(expr.children[0]).and_then([&] {
            return lowering.code().ifElse(
                wasm::I32,
                [&] {
                    releaseLocals(lowering, find(usesOf(lowering).whenSkipped, id));
                    lowering.code().constI32(1);
                },
                [&] { return lowering.lower(expr.children[1]); });
        });
    }

    /// Whether a `break` leaves a loop with this body.
    bool canBreak(Tree const& tree, ExprId id)
    {
        auto const& expr = tree.expr(id);
        if (std::holds_alternative<BreakExpr>(expr.kind))
            return true;
        auto const isOther =
            std::holds_alternative<WhileExpr>(expr.kind) || std::holds_alternative<ForRangeExpr>(expr.kind);
        if (isOther || std::holds_alternative<LambdaExpr>(expr.kind))
            return false;
        auto const inArm = [&](Arm const& arm) {
            return canBreak(tree, arm.body) || (arm.guard && canBreak(tree, *arm.guard));
        };
        return std::ranges::any_of(expr.children, [&](ExprId child) { return canBreak(tree, child); })
               || std::ranges::any_of(armsOf(expr), inArm);
    }

    /// How a cell looks that a loop only looks at, while it keeps the list.
    constexpr auto LentAddress = NumberOfCode;

    /// Releases what a loop owned, whose local holds nothing afterwards.
    void end(Lowering& lowering, Local value)
    {
        release(lowering, value);
        lowering.code().constI32(0);
        lowering.code().emit(LocalSet, value);
    }

    /// Writes a loop as one of WebAssembly.
    /// @param enter Starts a round, or goes to the label it gets when there is none.
    /// @param body The body.
    Lowered writeLoop(Lowering& lowering, std::function<Lowered(Label finished)> const& enter, ExprId body)
    {
        auto const loop = lowering.current();
        auto const* const skipped = find(usesOf(lowering).whenSkipped, loop);
        auto& code = lowering.code();
        return lowering.countdown().duringLoop([&] {
            // A `break` has released what is not used behind the loop, so it goes past the release here.
            return code.block({}, [&](Label end) {
                return code
                    .block({},
                           [&](Label finished) {
                               return code.loop({}, [&](Label start) {
                                   return unlessGoingOn(lowering, loop, [&] { return enter(finished); })
                                       .and_then([&] {
                                           return lowering.lowerLoopBody({ .end = end, .next = start }, body);
                                       })
                                       .transform([&] { code.branch(start); });
                               });
                           })
                    .transform([&] { releaseLocals(lowering, skipped); });
            });
        });
    }

    Lowered lowerWhile(Lowering& lowering, Expr const& expr, WhileExpr const& /*kind*/)
    {
        auto const enter = [&](Label finished) {
            lowering.countdown().count();
            return lowering.lower(expr.children[0]).transform([&] {
                lowering.code().emit(I32Eqz);
                lowering.code().branchIf(finished);
            });
        };
        return writeLoop(lowering, enter, expr.children[1]);
    }

    Lowered lowerForList(Lowering& lowering, Expr const& expr, ForListExpr const& loop)
    {
        auto& code = lowering.code();
        auto const id = expr.children[0];
        auto const type =
            std::get<ListType>(lowering.module().tree().types()[lowering.expr(id).type]).element;
        auto const element = representationFor(lowering, type);
        auto state = LoopState { lowering, lowering.current() };
        auto const list = state.add(CountedRepresentation);
        auto const rest = state.add(LentAddress);
        auto const evaluate = [&] {
            return lowering.lower(id).transform([&] {
                // The loop keeps the whole list until its end, and only looks at the cells.
                code.emit(LocalTee, list);
                code.emit(LocalSet, rest);
            });
        };
        return unlessGoingOn(lowering, lowering.current(), evaluate).and_then([&] {
            auto const enter = [&](Label finished) {
                code.emit(LocalGet, rest);
                code.emit(I32Eqz);
                code.branchIf(finished);
                lowering.countdown().count();
                return lowering.declareLocal(loop.local, loop.name, element)
                    .write(code,
                           [&] {
                               if (element.layout == Layout::Nothing)
                                   return Lowered {};
                               code.emit(LocalGet, rest);
                               loadSlot(lowering, element, HeadSlot);
                               return Lowered {};
                           })
                    .transform([&] {
                        changeUsers(
                            lowering, loop.local, [&](Representation const& representation, Local value) {
                                keep(lowering, representation, value);
                            });
                        code.emit(LocalGet, rest);
                        accessSlot(lowering, I32Load, TailSlot);
                        code.emit(LocalSet, rest);
                    });
            };
            return writeLoop(lowering, enter, expr.children[1]).transform([&] { end(lowering, list); });
        });
    }

    Lowered lowerForSeq(Lowering& lowering, Expr const& expr, ForSeqExpr const& loop)
    {
        auto& code = lowering.code();
        auto const id = expr.children[0];
        auto const type = std::get<SeqType>(lowering.module().tree().types()[lowering.expr(id).type]).element;
        auto const element = representationFor(lowering, type);
        auto state = LoopState { lowering, lowering.current() };
        auto const frame = state.add(CountedRepresentation);
        // A way out of the loop releases the frame, which has taken over the sequence.
        auto const holdFrame = [&] {
            auto const* const held = lowering.held(id);
            if (held == nullptr)
                return;
            code.emit(LocalGet, frame);
            code.emit(LocalSet, held->second);
        };
        auto const evaluate = [&] {
            return lowering.lower(id).transform([&] {
                startSequence(lowering);
                code.emit(LocalSet, frame);
                holdFrame();
            });
        };
        return unlessGoingOn(lowering, lowering.current(), evaluate).and_then([&] {
            auto const enter = [&](Label finished) {
                advanceSequence(lowering, frame);
                holdFrame();
                code.emit(LocalGet, frame);
                code.emit(I32Eqz);
                code.branchIf(finished);
                lowering.countdown().count();
                return lowering.declareLocal(loop.local, loop.name, element).write(code, [&] {
                    takeElement(lowering, frame, element);
                    return Lowered {};
                });
            };
            return writeLoop(lowering, enter, expr.children[1]).transform([&] { end(lowering, frame); });
        });
    }

    /// Writes a loop over a range of its parts, for a sequence that pauses in it, or if a `break` must go
    /// past what the end of the loop releases.
    Lowered rangeOfParts(Lowering& lowering, Expr const& expr)
    {
        auto const id = lowering.current();
        auto const* const skipped = find(usesOf(lowering).whenSkipped, id);
        auto& code = lowering.code();
        auto const& rule = *loopRuleOf(expr);
        auto const representations = rule.state(lowering, expr);
        if (!representations)
            return std::unexpected { representations.error() };
        auto kept = LoopState { lowering, id };
        auto state = std::vector<LocalStorage> {};
        for (auto const& representation: *representations)
            state.emplace_back(kept.add(representation), representation);
        auto const loop = LoopParts { .lowering = lowering, .expr = expr, .state = state };
        auto const begin = [&](Label finished) {
            return unlessGoingOn(lowering, id, [&] {
                rule.begin(loop, finished);
                return Lowered {};
            });
        };
        auto const writeRound = [&](Label start, Label finished, Label end) {
            return unlessGoingOn(lowering, id, [&] { return rule.enter(loop, finished); })
                .and_then([&] {
                    return code.block({}, [&](Label next) {
                        return lowering.lowerLoopBody({ .end = end, .next = next }, expr.children.back());
                    });
                })
                .transform([&] { rule.advance(loop, start); });
        };
        auto const writeRounds = [&](Label finished, Label end) {
            return begin(finished).and_then([&] {
                return lowering.countdown().duringLoop([&] {
                    return code.loop({}, [&](Label start) { return writeRound(start, finished, end); });
                });
            });
        };
        return unlessGoingOn(lowering, id, [&] { return rule.evaluate(loop); }).and_then([&] {
            return code.block({}, [&](Label end) {
                return code.block({}, [&](Label finished) { return writeRounds(finished, end); })
                    .transform([&] { releaseLocals(lowering, skipped); });
            });
        });
    }

    // ---- Sequences

    Lowered lowerSeq(Lowering& lowering, Expr const& expr, SeqExpr const& seq)
    {
        auto const element = std::get<SeqType>(lowering.module().tree().types()[expr.type]).element;
        auto const body = expr.children.front();
        return pushBody(lowering,
                        lowering.current(),
                        { .name = "seq",
                          .range = expr.range,
                          .params = {},
                          .captures = seq.captures,
                          .body = body,
                          .itself = std::nullopt,
                          .write = [&](Lowering& start) {
                              return pushCountedFrame(start, seq.captures, body, element).transform([&] {
                                  changeRepresentation(start.module(),
                                                       start.code(),
                                                       CountedRepresentation,
                                                       SlotRepresentation);
                              });
                          } });
    }

    /// Gives the value on the stack as the next element.
    void give(SequenceCode& sequence, Lowering& lowering, ExprId id)
    {
        if (sequence.element().layout == Layout::Nothing)
        {
            sequence.pause(id, std::nullopt);
            return;
        }
        auto const value = lowering.code().temporary(sequence.element().value);
        lowering.code().emit(LocalSet, value);
        sequence.pause(id, value.local());
    }

    Lowered lowerYield(Lowering& lowering, Expr const& expr, YieldExpr const& /*kind*/)
    {
        auto const id = lowering.current();
        auto& sequence = *lowering.sequence();
        return sequence
            .whenRunning([&] {
                return lowering.lowerAs(expr.children.front(), sequence.element()).transform([&] {
                    give(sequence, lowering, id);
                });
            })
            .transform([&] { sequence.goOn(); });
    }

    /// Writes a loop that gives an element in each round.
    /// @param push Pushes the next element, or goes to the label it gets if there is none.
    void giveAll(Lowering& lowering, ExprId id, std::function<void(Label none)> const& push)
    {
        auto& code = lowering.code();
        auto& sequence = *lowering.sequence();
        code.block({}, [&](Label none) {
            code.loop({}, [&](Label start) {
                sequence.pushIsRunning();
                code.ifThen([&] {
                    push(none);
                    give(sequence, lowering, id);
                });
                sequence.goOn();
                code.branch(start);
            });
        });
    }

    Lowered lowerYieldAll(Lowering& lowering, Expr const& expr, YieldAllExpr const& /*kind*/)
    {
        auto const id = lowering.current();
        auto const child = expr.children.front();
        auto& code = lowering.code();
        auto& sequence = *lowering.sequence();
        auto const& element = sequence.element();
        auto state = LoopState { lowering, id };
        if (std::holds_alternative<ListType>(lowering.module().tree().types()[lowering.expr(child).type]))
        {
            auto const list = state.add(CountedRepresentation);
            auto const rest = state.add(LentAddress);
            auto const evaluate = [&] {
                return lowering.lower(child).transform([&] {
                    code.emit(LocalTee, list);
                    code.emit(LocalSet, rest);
                });
            };
            return sequence.whenRunning(evaluate).transform([&] {
                giveAll(lowering, id, [&](Label none) {
                    code.emit(LocalGet, rest);
                    code.emit(I32Eqz);
                    code.branchIf(none);
                    if (element.layout != Layout::Nothing)
                    {
                        auto const value = code.temporary(element.value);
                        code.emit(LocalGet, rest);
                        loadSlot(lowering, element, HeadSlot);
                        code.emit(LocalSet, value);
                        keep(lowering, element, value);
                        code.emit(LocalGet, value);
                    }
                    code.emit(LocalGet, rest);
                    accessSlot(lowering, I32Load, TailSlot);
                    code.emit(LocalSet, rest);
                });
                end(lowering, list);
            });
        }
        // Then sequences that go on with another one forever need no more memory.
        if (sequence.isLast(id))
            return sequence.whenRunning([&] {
                return lowering.lower(child).transform([&] {
                    startSequence(lowering);
                    sequence.handOver();
                });
            });
        auto const frame = state.add(CountedRepresentation);
        auto const evaluate = [&] {
            return lowering.lower(child).transform([&] {
                startSequence(lowering);
                code.emit(LocalSet, frame);
            });
        };
        return sequence.whenRunning(evaluate).transform([&] {
            giveAll(lowering, id, [&](Label none) {
                advanceSequence(lowering, frame);
                code.emit(LocalGet, frame);
                code.emit(I32Eqz);
                code.branchIf(none);
                takeElement(lowering, frame, element);
            });
        });
    }

    Lowered lowerForRange(Lowering& lowering, Expr const& expr)
    {
        auto const* const skipped = find(usesOf(lowering).whenSkipped, lowering.current());
        if (representationOfExpr(lowering, expr.children.front()).layout == Layout::Counted)
            throw NotCountedYet { "not supported yet: a loop over a range of bigints" };
        auto const mustTellWaysApart =
            skipped != nullptr && canBreak(lowering.module().tree(), expr.children.back());
        if (mustTellWaysApart || pausingIn(lowering, lowering.current()) != nullptr)
            return rangeOfParts(lowering, expr);
        return collectedRule<ForRangeExpr>(lowering, expr).transform([&] {
            releaseLocals(lowering, skipped);
        });
    }

    /// @return The number of the target of a way out.
    template <typename Exit>
    uint32_t targetOf(Lowering& lowering, Expr const& expr)
    {
        if constexpr (std::same_as<Exit, BreakExpr>)
            return lowering.innermostLoop().end.number;
        else if constexpr (std::same_as<Exit, ContinueExpr>)
            return lowering.innermostLoop().next.number;
        else
            return lowering.exits().targetOf(std::get<ExitWithExpr>(expr.kind).target);
    }

    template <typename Exit>
    Lowered lowerExit(Lowering& lowering, Expr const& expr)
    {
        for (auto const operand: usesOf(lowering).leftBehind.at(lowering.current()))
        {
            auto const representation = representationOfExpr(lowering, operand);
            if (!canHaveUsers(representation))
                continue;
            auto const* const held = lowering.held(operand);
            // An island has already copied and released it.
            if (held != nullptr)
                release(lowering, held->first, held->second);
        }
        releaseLocals(lowering, find(usesOf(lowering).atExit, lowering.current()));
        // What the `finally` parts on the way have kept ends behind each of them.
        for (auto const& [part, locals]: usesOf(lowering).afterExit.at(lowering.current()))
            lowering.noteBehind(part, targetOf<Exit>(lowering, expr), locals);
        return collectedRule<Exit>(lowering, expr);
    }

    Lowered lowerTryFinally(Lowering& lowering, Expr const& expr)
    {
        requireNoPause(lowering);
        auto const id = lowering.current();
        auto const result = representationFor(lowering, expr.type);
        return lowering.exits()
            .withCleanup(
                result,
                [&] { return lowering.lowerAs(expr.children[0], result); },
                { .run = [&] { return lowering.lower(expr.children[1]); },
                  .pushIsNeeded = {},
                  .otherwise = {},
                  .behind = [&](uint32_t target) { releaseLocals(lowering, lowering.behind(id, target)); } })
            .transform([&] { releaseLocals(lowering, find(usesOf(lowering).afterFinally, id)); });
    }

    // ---- Functions

    Lowered lowerCallIndirect(Lowering& lowering, Expr const& expr, CallIndirectExpr const& call)
    {
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const callee = expr.children.front();
        auto const arguments = std::span<ExprId const> { expr.children }.subspan(1);
        return lowering.lower(callee).and_then([&]() -> Lowered {
            auto const function = code.temporary(wasm::I32);
            code.emit(LocalSet, function);
            auto slots = std::vector<Temporary> {};
            for (auto const argument: arguments)
            {
                if (auto lowered = lowering.lowerAs(argument, SlotRepresentation); !lowered)
                    return lowered;
                auto const added = code.adding();
                slots.push_back(code.temporary(wasm::I64));
                code.emit(LocalSet, slots.back());
            }
            auto given = std::vector<SlotArgument> {};
            for (auto const& [argument, slot]: std::views::zip(arguments, slots))
                given.emplace_back(representationOfExpr(lowering, argument), slot.local());
            auto const isTail =
                call.position == CallPosition::Tail && lowering.result() == SlotRepresentation;
            if (isTail)
                releaseLocals(lowering, find(usesOf(lowering).atExit, lowering.current()));
            callFunctionValue(lowering, function, given, isTail ? CallPosition::Tail : CallPosition::Inner);
            if (!isTail)
                changeRepresentation(
                    module, code, SlotRepresentation, representationFor(lowering, expr.type));
            return {};
        });
    }

    /// Writes a call of a function of the file.
    Lowered lowerOwnCall(Lowering& lowering,
                         Expr const& expr,
                         CallDirectExpr const& call,
                         CallTarget const& target)
    {
        for (auto const& [argument, parameter]: std::views::zip(expr.children, target.parameters))
            if (auto lowered = lowering.lowerAs(argument, parameter); !lowered)
                return lowered;
        // A function that calls itself with a tail call has the same result, so the stack does not grow.
        if (call.position == CallPosition::Tail && target.result == lowering.result())
        {
            releaseLocals(lowering, find(usesOf(lowering).atExit, lowering.current()));
            callFunction(lowering, target, call.typeArguments, CallPosition::Tail);
            return {};
        }
        callFunction(lowering, target, call.typeArguments, CallPosition::Inner);
        changeRepresentation(
            lowering.module(), lowering.code(), target.result, representationFor(lowering, expr.type));
        return {};
    }

    // ---- Calls

    /// Lets the code of today do it, with collected values; see Crossing.hpp.
    template <typename Node>
    Lowered lowerIsland(Lowering& lowering, Expr const& expr)
    {
        return lowerAsIsland(lowering, expr, collectedRule<Node>);
    }

    Lowered lowerExitWith(Lowering& lowering, Expr const& expr)
    {
        // The runtime gets what the program ends with.
        if (lowering.kind() == BodyKind::Main && !std::get<ExitWithExpr>(expr.kind).target)
            return lowerIsland<ExitWithExpr>(lowering, expr);
        return lowerExit<ExitWithExpr>(lowering, expr);
    }

    /// A built-in that is no call: a value, such as `args`, or a function.
    Lowered lowerBuiltinValue(Lowering& lowering, Expr const& expr)
    {
        auto const& builtin = std::get<BuiltinExpr>(expr.kind);
        if (std::holds_alternative<FunctionType>(lowering.module().tree().types()[expr.type]))
            return pushPartial(lowering, builtin.target, builtin.typeArguments, expr);
        return lowerIsland<BuiltinExpr>(lowering, expr);
    }

    /// Computes with numbers. Only the runtime knows how to do that with bigints.
    template <typename Node>
    Lowered lowerNumbers(Lowering& lowering, Expr const& expr)
    {
        auto const isBigint = [&](TypeId type) {
            return representationFor(lowering, type).runtimeType == CountedBigint;
        };
        if (isBigint(expr.type) || std::ranges::any_of(expr.children, isBigint, [&](ExprId id) {
                return lowering.expr(id).type;
            }))
            return lowerIsland<Node>(lowering, expr);
        return collectedRule<Node>(lowering, expr);
    }

    /// The built-in that makes a text of any value.
    constexpr auto IntegerText = std::string_view { "toText" };

    bool isInteger(Lowering& lowering, TypeId type)
    {
        auto const representation = representationFor(lowering, type);
        return representation.runtimeType.starts_with("box_i")
               || representation.runtimeType.starts_with("box_u");
    }

    /// Writes the digits into a counted text at once, without the runtime of today.
    Lowered lowerIntegerText(Lowering& lowering, Expr const& expr)
    {
        auto const representation = representationOfExpr(lowering, expr.children.front());
        return lowering.lower(expr.children.front()).transform([&] {
            auto& code = lowering.code();
            auto const isSigned = representation.runtimeType.starts_with("box_i");
            if (representation.value.kind == wasm::ValueKind::I32)
                code.emit(isSigned ? I64ExtendI32S : I64ExtendI32U);
            code.constI32(isSigned ? 1 : 0);
            code.emit(
                Call,
                lowering.module().countedFunction(
                    "text_of_integer", { .params = { wasm::I64, wasm::I32 }, .results = { wasm::I32 } }));
        });
    }

    /// A built-in for a list that counted.wat has under the same name.
    struct ListFunction
    {
        std::string_view name;  ///< Its name.
        wasm::ValueType result; ///< What it returns.
    };

    constexpr auto ListFunctions = std::array {
        ListFunction { .name = "length", .result = wasm::I64 },
        ListFunction { .name = "turned", .result = wasm::I32 },
    };

    // ---- Buffers

    /// A function of countedBuffers.wat.
    struct BufferFunction
    {
        /// What it gives.
        enum class Gives : uint8_t
        {
            Nothing, ///< Nothing.
            Element, ///< An element, as a slot.
            Value,   ///< A value that looks as its type says.
        };

        std::string_view name;   ///< The built-in.
        std::string_view import; ///< Its name in the module.
        /// The arguments that are elements, which it takes over, the first one in the lowest bit. It only
        /// looks at all the others.
        uint8_t elements = 0;
        bool makesBuffer = false; ///< Whether it also gets how the elements are, as it makes a buffer.
        bool changes = false; ///< Whether the first argument comes with `mut`. The function gets its content.
        Gives gives = Gives::Nothing;
    };

    constexpr auto BufferFunctions = std::to_array<BufferFunction>({
        { .name = "Atomic.change",
          .import = "atomic_change",
          .elements = 0,
          .gives = BufferFunction::Gives::Element },
        { .name = "Atomic.exchange",
          .import = "atomic_exchange",
          .elements = 0b010,
          .gives = BufferFunction::Gives::Element },
        { .name = "Atomic.get",
          .import = "atomic_get",
          .elements = 0,
          .gives = BufferFunction::Gives::Element },
        { .name = "Atomic.make",
          .import = "atomic_make",
          .elements = 0b001,
          .gives = BufferFunction::Gives::Value },
        { .name = "Atomic.replace",
          .import = "atomic_replace",
          .elements = 0b110,
          .gives = BufferFunction::Gives::Value },
        { .name = "Atomic.set", .import = "atomic_set", .elements = 0b010 },
        { .name = "Buffer.address",
          .import = "address",
          .elements = 0,
          .gives = BufferFunction::Gives::Value },
        { .name = "Buffer.append", .import = "append", .elements = 0b010, .changes = true },
        { .name = "Buffer.extend", .import = "extend", .elements = 0, .changes = true },
        { .name = "Buffer.free", .import = "free", .elements = 0 },
        { .name = "Buffer.itemAt",
          .import = "item_at",
          .elements = 0,
          .gives = BufferFunction::Gives::Element },
        { .name = "Buffer.length", .import = "length", .elements = 0, .gives = BufferFunction::Gives::Value },
        { .name = "Buffer.make",
          .import = "make",
          .elements = 0b010,
          .makesBuffer = true,
          .gives = BufferFunction::Gives::Value },
        { .name = "Buffer.ofList",
          .import = "of_list",
          .elements = 0,
          .makesBuffer = true,
          .gives = BufferFunction::Gives::Value },
        { .name = "Buffer.putAt", .import = "put_at", .elements = 0b100, .changes = true },
        { .name = "Buffer.reserve",
          .import = "reserve",
          .elements = 0,
          .changes = true,
          .gives = BufferFunction::Gives::Value },
        // These two stand in Buffer.endo as well, for the proofs.
        { .name = "Buffer.set",
          .import = "set",
          .elements = 0b100,
          .changes = true,
          .gives = BufferFunction::Gives::Value },
        { .name = "Buffer.shorten", .import = "shorten", .elements = 0, .changes = true },
        { .name = "Buffer.swap",
          .import = "swap",
          .elements = 0,
          .changes = true,
          .gives = BufferFunction::Gives::Value },
        { .name = "Buffer.toList",
          .import = "to_list",
          .elements = 0,
          .gives = BufferFunction::Gives::Value },
    });

    /// @return The function that a call is for, or null if it is none for buffers.
    BufferFunction const* bufferFunctionOf(CallDirectExpr const& call)
    {
        auto const* const reference = std::get_if<BuiltinRef>(&call.target);
        auto const rows = std::span { BufferFunctions };
        auto const row = reference != nullptr
                             ? std::ranges::find(rows, reference->name, &BufferFunction::name)
                             : rows.end();
        return row != rows.end() ? &*row : nullptr;
    }

    /// Writes a call of a function of countedBuffers.wat.
    /// @param expr The call.
    /// @param function The function.
    /// @param changed The storage of what it changes, if that is no cell.
    Lowered lowerBufferCall(Lowering& lowering,
                            Expr const& expr,
                            BufferFunction const& function,
                            std::optional<LocalStorage> const& changed = std::nullopt)
    {
        auto const& call = std::get<CallDirectExpr>(expr.kind);
        auto const isElement = [&](std::size_t position) {
            return ((function.elements >> position) & 1) != 0;
        };
        // A buffer that stays in its local needs no other user for the time of the call.
        auto const arguments = std::span { expr.children };
        auto const canLook = !arguments.empty() && !isElement(0)
                             && std::ranges::all_of(arguments | std::views::drop(1), [&](ExprId each) {
                                    return isPlain(lowering.module().tree(), each);
                                });
        auto looked = changed;
        if (!looked && canLook)
            looked = staysIn(lowering, arguments.front());
        auto const first = std::size_t { looked ? 1U : 0U };
        return evaluate(lowering, arguments.subspan(first)).transform([&](Operands const& operands) {
            auto& code = lowering.code();
            auto& module = lowering.module();
            auto type = wasm::FuncType {};
            if (looked)
            {
                looked->read(code);
                if (function.changes && !changed)
                    accessSlot(lowering, I32Load, 0);
                type.params.push_back(looked->representation().value);
            }
            for (auto const& [index, value]: std::views::enumerate(operands.values))
            {
                auto const position = first + static_cast<std::size_t>(index);
                auto const& representation = operands.representations[static_cast<std::size_t>(index)];
                if (value)
                    code.emit(LocalGet, *value);
                if (isElement(position))
                    changeRepresentation(module, code, representation, SlotRepresentation);
                if (position == 0 && function.changes)
                    accessSlot(lowering, I32Load, 0);
                type.params.push_back(isElement(position) ? wasm::I64 : representation.value);
            }
            if (function.makesBuffer)
            {
                pushElements(lowering, call.typeArguments.front());
                type.params.push_back(wasm::I32);
            }
            auto const result = representationFor(lowering, expr.type);
            if (function.gives != BufferFunction::Gives::Nothing)
                type.results.push_back(function.gives == BufferFunction::Gives::Element ? wasm::I64
                                                                                        : result.value);
            auto const target = module.builder().importFunction(
                "counted_buffers", function.import, module.builder().internType(type));
            lowering.countdown().call([&] { code.emit(Call, target); });
            if (function.gives == BufferFunction::Gives::Element)
                changeRepresentation(module, code, SlotRepresentation, result);
            for (auto const& [index, value]: std::views::enumerate(operands.values))
                if (auto const position = static_cast<std::size_t>(index);
                    value && !isElement(first + position))
                    release(lowering, operands.representations[position], *value);
        });
    }

    /// Writes `Buffer.append` for a buffer in a local. While there is room, no function is called.
    /// @param elements What the elements are.
    Lowered lowerAppend(Lowering& lowering, Expr const& call, LocalStorage const& buffer, int32_t elements)
    {
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const representation = representationOfExpr(lowering, call.children[1]);
        return lowering.lower(call.children[1]).transform([&] {
            auto const value = code.temporary(wasm::I64);
            auto const count = code.temporary(wasm::I32);
            changeRepresentation(module, code, representation, SlotRepresentation);
            code.emit(LocalSet, value);
            buffer.read(code);
            accessSlot(lowering, I32Load, CountSlot);
            code.emit(LocalSet, count);
            code.emit(LocalGet, count);
            buffer.read(code);
            code.emitAccess(I32Load, RoomOffset);
            code.emit(I32LtU);
            code.ifElse(
                {},
                [&] {
                    pushElementAddress(lowering, buffer, count, elements);
                    code.emit(LocalGet, value);
                    code.emitAccess(ElementStores.at(static_cast<std::size_t>(elements & ShiftBits)), 0);
                    buffer.read(code);
                    code.emit(LocalGet, count);
                    code.constI32(1);
                    code.emit(I32Add);
                    accessSlot(lowering, I32Store, CountSlot);
                },
                [&] {
                    auto const type = wasm::FuncType { .params = { wasm::I32, wasm::I64 }, .results = {} };
                    auto const target = module.builder().importFunction(
                        "counted_buffers", "append", module.builder().internType(type));
                    buffer.read(code);
                    code.emit(LocalGet, value);
                    lowering.countdown().call([&] { code.emit(Call, target); });
                });
        });
    }

    /// Writes a block that is a call which changes a buffer in a local, without a cell for it.
    /// @return Nothing if it is something else.
    std::optional<Lowered> lowerBufferChange(Lowering& lowering, ExprId id)
    {
        auto const found = changingCall(lowering, id);
        if (!found)
            return std::nullopt;
        auto const* const function = bufferFunctionOf(std::get<CallDirectExpr>(found->call->kind));
        if (function == nullptr || !function->changes)
            return std::nullopt;
        auto const buffer = lowering.storageOf(found->local);
        auto const elements = knownElements(
            lowering.module(), std::get<CallDirectExpr>(found->call->kind).typeArguments.front());
        auto lowered = function->name == "Buffer.append" && elements
                           ? lowerAppend(lowering, *found->call, buffer, *elements)
                           : lowerBufferCall(lowering, *found->call, *function, buffer);
        return std::move(lowered).transform([&] { releaseLocals(lowering, &found->ended); });
    }

    Lowered lowerCallDirect(Lowering& lowering, Expr const& expr)
    {
        auto const& call = std::get<CallDirectExpr>(expr.kind);
        auto const& target = call.target;
        if (auto const* const function = bufferFunctionOf(call))
            return lowerBufferCall(lowering, expr, *function);
        if (auto const function = functionOf(lowering.module(), target))
            return lowerOwnCall(lowering, expr, call, *function);
        if (auto const* const reference = std::get_if<BuiltinRef>(&target))
        {
            if (reference->name == "concat")
                return lowerConcat(lowering, expr);
            if (reference->name == "force")
                return lowerForce(lowering, expr);
            if (reference->name == "byte_length")
                return lowerByteLength(lowering, expr);
            auto const rows = std::span { ListFunctions };
            if (auto const row = std::ranges::find(rows, reference->name, &ListFunction::name);
                row != rows.end())
                return lowering.lowerAll(expr.children).transform([&] {
                    lowering.code().emit(
                        Call,
                        lowering.module().countedFunction(
                            row->name, { .params = { wasm::I32 }, .results = { row->result } }));
                });
            if (auto lowered = lowerCountedThreads(lowering, expr))
                return *std::move(lowered);
            if (reference->name == IntegerText
                && isInteger(lowering, lowering.expr(expr.children.front()).type))
                return lowerIntegerText(lowering, expr);
        }
        return lowerIsland<CallDirectExpr>(lowering, expr);
    }

    /// What is not here yet is refused.
    template <typename Node>
    Lowered refuse(Lowering& /*lowering*/, Expr const& expr)
    {
        return notSupported(nodeInfo(expr.kind).name, expr.range);
    }

    /// A rule for a whole node, whatever its kind has.
    template <typename Node, LowerFunction Function>
    constexpr LoweringRule rowFor()
    {
        return { .kind = KindPosition<Node>, .lower = Function };
    }

    template <typename Node>
    constexpr LoweringRule refused()
    {
        return rowFor<Node, refuse<Node>>();
    }

    constexpr auto Rules = std::array {
        rule<LocalExpr, lowerLocal>(),
        rule<StringExpr, lowerString>(),
        rowFor<IntExpr, lowerNumbers<IntExpr>>(),
        rowFor<ArithExpr, lowerNumbers<ArithExpr>>(),
        rowFor<NegateExpr, lowerNumbers<NegateExpr>>(),
        rowFor<ConvertExpr, lowerNumbers<ConvertExpr>>(),
        rowFor<LetExpr, givesValue<collectedRule<LetExpr>>>(),
        rowFor<AssignExpr, lowerAssignTo>(),
        rule<TopLevelExpr, lowerTopLevel>(),
        rule<TupleExpr, lowerTuple>(),
        rule<CaseExpr, lowerCase>(),
        rule<ListExpr, lowerList>(),
        rule<RecordExpr, lowerRecord>(),
        rule<UpdateRecordExpr, lowerUpdateRecord>(),
        rule<FieldExpr, lowerField>(),
        rule<MatchExpr, lowerMatch>(),
        rule<AndExpr, lowerAnd>(),
        rule<OrExpr, lowerOr>(),
        rule<WhileExpr, lowerWhile>(),
        rule<ForListExpr, lowerForList>(),
        rowFor<ForRangeExpr, lowerForRange>(),
        rowFor<BreakExpr, lowerExit<BreakExpr>>(),
        rowFor<ContinueExpr, lowerExit<ContinueExpr>>(),
        rule<LambdaExpr, lowerLambda>(),
        rule<LazyExpr, lowerLazy>(),
        rule<NewRefExpr, lowerNewRef>(),
        rule<ReadRefExpr, lowerReadRef>(),
        rule<WriteRefExpr, lowerWriteRef>(),
        rule<LetRecExpr, lowerLetRec>(),
        rule<PartialExpr, lowerPartial>(),
        rule<CallIndirectExpr, lowerCallIndirect>(),
        rowFor<CallDirectExpr, lowerCallDirect>(),
        rowFor<CompareExpr, lowerCompare>(),
        rule<ImportExpr, lowerImport>(),
        rowFor<BuiltinExpr, lowerBuiltinValue>(),
        rowFor<IndexExpr, lowerIsland<IndexExpr>>(),
        rule<ForSeqExpr, lowerForSeq>(),
        rule<SeqExpr, lowerSeq>(),
        rule<YieldExpr, lowerYield>(),
        rule<YieldAllExpr, lowerYieldAll>(),
        rowFor<IfExpr, lowerIf>(),
        rowFor<BlockExpr, lowerBlock>(),
        rule<TryWithExpr, lowerTryWith>(),
        rowFor<TryFinallyExpr, lowerTryFinally>(),
        rowFor<ExitWithExpr, lowerExitWith>(),
        rowFor<CommandExpr, lowerIsland<CommandExpr>>(),
    };
} // namespace

std::span<LoweringRule const> countedRules() noexcept
{
    return Rules;
}

void releaseAtStart(Lowering& lowering, ExprId path)
{
    auto const passed = lowering.takePassed();
    auto const* const released = find(usesOf(lowering).atStart, path);
    if (released == nullptr)
        return;
    auto const written = unlessGoingOn(lowering, path, [&] {
        for (auto const local: *released)
            if (!passed.contains(local))
                releaseLocal(lowering, local);
        return Lowered {};
    });
    if (!written)
        throw BuilderMisuse { "a release failed to be written" };
}

void releaseAtEnd(Lowering& lowering, ExprId expr)
{
    releaseLocals(lowering, find(usesOf(lowering).atEnd, expr));
}

} // namespace endo::codegen
