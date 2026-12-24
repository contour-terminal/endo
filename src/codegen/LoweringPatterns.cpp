// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Bigints.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Numbers.hpp>
#include <codegen/Objects.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    /// Pushes a value in the representation of its type. Called at most once for each value.
    using PushValue = std::function<void()>;

    /// Whether a pattern matches anything and binds nothing, so that its value need not be read.
    bool isWildcard(Pattern const& pattern)
    {
        return std::holds_alternative<WildcardPattern>(pattern.kind);
    }

    /// Writes the code of patterns. If a value does not match, the code goes to a label; what was bound until
    /// then does not matter, as nobody reads it.
    class PatternLowering
    {
      public:
        /// @param lowering The function under construction, which has to outlive this object.
        explicit PatternLowering(Lowering& lowering) noexcept:
            _lowering { lowering }, _module { lowering.module() }, _code { lowering.code() }
        {
        }

        /// Matches a value with a pattern and binds the pattern's locals.
        /// @param id The pattern.
        /// @param pushValue Pushes the value.
        /// @param fail Where to go if it does not match.
        /// @return Nothing, or why it cannot be compiled.
        [[nodiscard]] Lowered match(PatternId id, PushValue const& pushValue, Label fail)
        {
            auto const& pattern = _module.tree().pattern(id);
            auto const scope = _code.within(pattern.range, InstructionRole::Work);
            return std::visit([&](auto const& kind) { return matchKind(pattern, kind, pushValue, fail); },
                              pattern.kind)
                .transform_error([&](CompileError error) {
                    error.range = error.range.value_or(pattern.range);
                    return error;
                });
        }

      private:
        Lowered matchKind(Pattern const& /*pattern*/,
                          WildcardPattern const& /*kind*/,
                          PushValue const& /*pushValue*/,
                          Label /*fail*/)
        {
            return {};
        }

        Lowered matchKind(Pattern const& pattern,
                          BindPattern const& kind,
                          PushValue const& pushValue,
                          Label /*fail*/)
        {
            return bind(kind.local, kind.name, pattern.type, pushValue);
        }

        Lowered matchKind(Pattern const& pattern,
                          LiteralPattern const& kind,
                          PushValue const& pushValue,
                          Label fail)
        {
            if (std::holds_alternative<UnitExpr>(kind.value))
                return {};
            pushValue();
            auto const literal = Expr {
                .kind = std::visit([](auto const& value) { return ExprKind { value }; }, kind.value),
                .type = pattern.type,
                .range = pattern.range,
                .children = {},
                .marks = {},
            };
            return _lowering.lower(literal).transform([&] {
                if (std::holds_alternative<StringExpr>(kind.value))
                    emitStringComparison(_lowering, CompareOp::Eq);
                else if (isBigint(_lowering, pattern.type))
                    emitBigintComparison(_lowering, CompareOp::Eq);
                else
                    emitComparison(_code, numberOf(_lowering, pattern.type).value(), CompareOp::Eq);
                _code.emit(I32Eqz);
                _code.branchIf(fail);
            });
        }

        Lowered matchKind(Pattern const& pattern,
                          TuplePattern const& /*kind*/,
                          PushValue const& pushValue,
                          Label fail)
        {
            auto const form = formsOf(_module, pattern.type).front();
            return matchFields(pattern, form, allFields(pattern), pushValue, fail);
        }

        Lowered matchKind(Pattern const& pattern,
                          RecordPattern const& kind,
                          PushValue const& pushValue,
                          Label fail)
        {
            auto const form = formsOf(_module, pattern.type).front();
            auto const fields =
                kind.fields
                | std::views::transform([&](std::string const& name) { return form.positionOf(name); })
                | std::ranges::to<std::vector>();
            return matchFields(pattern, form, fields, pushValue, fail);
        }

        Lowered matchKind(Pattern const& pattern,
                          CasePattern const& kind,
                          PushValue const& pushValue,
                          Label fail)
        {
            auto const forms = formsOf(_module, pattern.type);
            auto const form = std::ranges::find(forms, kind.name, &ObjectForm::caseName);
            if (form == forms.end())
                throw BuilderMisuse { "a type lacks one of its cases" };
            auto const object = _code.temporary(refTo(_module.runtimeType("object")));
            pushValue();
            _code.emit(LocalSet, object);
            if (forms.size() > 1)
            {
                _code.emit(LocalGet, object);
                readCaseNumber(_module, _code);
                _code.constI32(static_cast<int32_t>(form->caseNumber));
                _code.emit(I32Ne);
                _code.branchIf(fail);
            }
            auto const pushCase = [&] {
                _code.emit(LocalGet, object);
                _code.emit(RefCast, refTo(form->layout.type));
            };
            return matchFields(pattern, *form, allFields(pattern), pushCase, fail);
        }

        Lowered matchKind(Pattern const& pattern,
                          ListPattern const& /*kind*/,
                          PushValue const& pushValue,
                          Label fail)
        {
            auto const rest = temporaryList();
            pushValue();
            _code.emit(LocalSet, rest);
            for (auto const child: pattern.children)
            {
                if (auto matched = matchHead(child, rest, fail); !matched)
                    return matched;
                pushTail(rest);
                _code.emit(LocalSet, rest);
            }
            _code.emit(LocalGet, rest);
            _code.emit(RefIsNull);
            _code.emit(I32Eqz);
            _code.branchIf(fail);
            return {};
        }

        Lowered matchKind(Pattern const& pattern,
                          ConsPattern const& /*kind*/,
                          PushValue const& pushValue,
                          Label fail)
        {
            auto const list = temporaryList();
            pushValue();
            _code.emit(LocalSet, list);
            return matchHead(pattern.children[0], list, fail).and_then([&] {
                return match(pattern.children[1], [&] { pushTail(list); }, fail);
            });
        }

        Lowered matchKind(Pattern const& pattern,
                          AsPattern const& kind,
                          PushValue const& pushValue,
                          Label fail)
        {
            return keep(pattern.type, pushValue, [&](PushValue const& pushKept) {
                return bind(kind.local, kind.name, pattern.type, pushKept).and_then([&] {
                    return match(pattern.children.front(), pushKept, fail);
                });
            });
        }

        Lowered matchKind(Pattern const& pattern,
                          OrPattern const& /*kind*/,
                          PushValue const& pushValue,
                          Label fail)
        {
            // Each alternative writes to locals that accept null, as WebAssembly forgets at the end of a
            // block that it has set one that does not.
            auto locals = std::map<LocalId, Bound> {};
            if (auto collected = collectLocals(pattern.children.front(), locals); !collected)
                return collected;
            auto outer = _alternatives;
            for (auto const& [local, bound]: locals)
                _alternatives.insert_or_assign(local, bound.storage());
            auto matched = keep(pattern.type, pushValue, [&](PushValue const& pushKept) {
                return _code.block({}, [&](Label found) { return matchAny(pattern, pushKept, found, fail); });
            });
            _alternatives = std::move(outer);
            for (auto const& [local, bound]: locals)
                if (matched)
                    matched = bind(local, bound.name, bound.type, [&] { bound.push(_code); });
            return matched;
        }

        /// A local that the alternatives of an `or` bind.
        struct Bound
        {
            std::string name;                 ///< Its name.
            TypeId type {};                   ///< Its type.
            Representation representation {}; ///< How its values look.
            std::optional<Temporary> local;   ///< Holds the value; none if there is nothing to hold.

            /// @return Where the alternatives write it.
            [[nodiscard]] LocalStorage storage() const
            {
                return { local ? LocalStorage::Place { local->local() } : LocalStorage::Place {},
                         representation };
            }

            /// Pushes the value.
            void push(FunctionBuilder& code) const
            {
                storage().read(code);
                if (local && LocalStorage::slotType(representation) != representation.value)
                    code.emit(RefAsNonNull);
            }
        };

        /// Finds the locals that a pattern binds. All alternatives of an `or` bind the same.
        Lowered collectLocals(PatternId id, std::map<LocalId, Bound>& locals)
        {
            auto const& pattern = _module.tree().pattern(id);
            auto const add = [&](LocalId local, std::string const& name) {
                return representationOf(_module, pattern.type)
                    .transform([&](Representation const& representation) {
                        auto bound = Bound { .name = name,
                                             .type = pattern.type,
                                             .representation = representation,
                                             .local = std::nullopt };
                        if (representation.layout != Layout::Nothing)
                            bound.local.emplace(_code.temporary(LocalStorage::slotType(representation)));
                        locals.emplace(local, std::move(bound));
                    });
            };
            if (auto const* const bound = std::get_if<BindPattern>(&pattern.kind))
                return add(bound->local, bound->name);
            if (auto const* const bound = std::get_if<AsPattern>(&pattern.kind))
                if (auto added = add(bound->local, bound->name); !added)
                    return added;
            auto const isOr = std::holds_alternative<OrPattern>(pattern.kind);
            for (auto const child: pattern.children | std::views::take(isOr ? 1 : pattern.children.size()))
                if (auto collected = collectLocals(child, locals); !collected)
                    return collected;
            return {};
        }

        /// Tries the alternatives of an `or` from left to right.
        Lowered matchAny(Pattern const& pattern, PushValue const& pushValue, Label found, Label fail)
        {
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
        }

        /// Matches some fields of an object with the children of @p pattern.
        Lowered matchFields(Pattern const& pattern,
                            ObjectForm const& form,
                            std::span<uint32_t const> fields,
                            PushValue const& pushObject,
                            Label fail)
        {
            auto const& tree = _module.tree();
            if (std::ranges::all_of(pattern.children,
                                    [&](PatternId child) { return isWildcard(tree.pattern(child)); }))
                return {};
            auto const object = _code.temporary(refTo(form.layout.type));
            pushObject();
            _code.emit(LocalSet, object);
            for (auto const& [child, field]: std::views::zip(pattern.children, fields))
            {
                auto matched = matchPart(
                    child,
                    [&](Representation const& wanted) {
                        _code.emit(LocalGet, object);
                        readField(_module, _code, form.layout, field, wanted);
                    },
                    fail);
                if (!matched)
                    return matched;
            }
            return {};
        }

        /// Matches the first element of the list in @p list, which must have one.
        Lowered matchHead(PatternId id, Local list, Label fail)
        {
            _code.emit(LocalGet, list);
            _code.emit(RefIsNull);
            _code.branchIf(fail);
            return matchPart(
                id,
                [&](Representation const& wanted) {
                    _code.emit(LocalGet, list);
                    readCell(_module, _code, CellField::Head);
                    changeRepresentation(_module, _code, Element, wanted);
                },
                fail);
        }

        /// Matches a part of a value.
        /// @param id The pattern.
        /// @param pushAs Pushes the part in the representation it gets.
        /// @param fail Where to go if it does not match.
        template <std::invocable<Representation const&> PushAs>
        Lowered matchPart(PatternId id, PushAs const& pushAs, Label fail)
        {
            auto const& pattern = _module.tree().pattern(id);
            // Its type need not be supported.
            if (isWildcard(pattern))
                return {};
            return representationOf(_module, pattern.type)
                .transform_error([&](CompileError error) {
                    error.range = pattern.range;
                    return error;
                })
                .and_then(
                    [&](Representation const& wanted) { return match(id, [&] { pushAs(wanted); }, fail); });
        }

        /// Reads a value once for something that needs it several times.
        /// @param type The type of the value.
        /// @param pushValue Pushes the value.
        /// @param use Gets what pushes the value as often as it likes.
        template <std::invocable<PushValue const&> Use>
        Lowered keep(TypeId type, PushValue const& pushValue, Use const& use)
        {
            return representationOf(_module, type).and_then([&](Representation const& representation) {
                if (representation.layout == Layout::Nothing)
                {
                    pushValue();
                    return use([] {});
                }
                auto const value = _code.temporary(representation.value);
                pushValue();
                _code.emit(LocalSet, value);
                return use([&] { _code.emit(LocalGet, value); });
            });
        }

        /// Binds a local to a value.
        Lowered bind(LocalId local, std::string_view name, TypeId type, PushValue const& pushValue)
        {
            return representationOf(_module, type).and_then([&](Representation const& representation) {
                auto const push = [&] {
                    pushValue();
                    return Lowered {};
                };
                auto const alternative = _alternatives.find(local);
                return alternative != _alternatives.end()
                           ? alternative->second.write(_code, push)
                           : _lowering.declareLocal(local, name, representation).write(_code, push);
            });
        }

        /// The positions of all fields of an object with as many as @p pattern has children.
        static std::vector<uint32_t> allFields(Pattern const& pattern)
        {
            return std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(pattern.children.size()))
                   | std::ranges::to<std::vector>();
        }

        [[nodiscard]] Temporary temporaryList()
        {
            return _code.temporary(refOrNullTo(_module.runtimeType("cell")));
        }

        void pushTail(Local list)
        {
            _code.emit(LocalGet, list);
            readCell(_module, _code, CellField::Tail);
        }

        Lowering& _lowering;
        ModuleContext& _module;
        FunctionBuilder& _code;
        /// Where the alternatives of the `or` patterns around the current one write the locals they bind.
        std::map<LocalId, LocalStorage> _alternatives;
    };

    // ---- Arms

    /// From how many cases on a `match` chooses the arm by the number of the case.
    constexpr auto LeastCasesInTable = std::size_t { 5 };

    /// The `match` being lowered.
    struct MatchState
    {
        Lowering& lowering;            ///< The function under construction.
        std::span<Arm const> arms;     ///< The arms.
        PushValue pushValue;           ///< Pushes the value matched; as often as needed.
        Representation result;         ///< How the values of the arms look.
        Label done;                    ///< Where an arm goes with its value.
        LowerBody writeBody = nullptr; ///< Writes the body of an arm; if empty, it stands in place.
    };

    /// Writes an arm.
    /// @param state The match.
    /// @param arm The arm.
    /// @param next Where to go if it does not match.
    Lowered lowerArm(MatchState const& state, Arm const& arm, Label next)
    {
        auto& lowering = state.lowering;
        auto& code = lowering.code();
        return PatternLowering { lowering }
            .match(arm.pattern, state.pushValue, next)
            .and_then([&]() -> Lowered {
                if (!arm.guard)
                    return {};
                return lowering.lower(*arm.guard).transform([&] {
                    code.emit(I32Eqz);
                    code.branchIf(next);
                });
            })
            .and_then([&] {
                return state.writeBody ? state.writeBody(arm.body) : lowering.lowerAs(arm.body, state.result);
            })
            .transform([&] { code.branch(state.done); });
    }

    /// Writes the arms one after the other.
    Lowered lowerArms(MatchState const& state)
    {
        for (auto const& arm: state.arms)
            if (auto lowered =
                    state.lowering.code().block({}, [&](Label next) { return lowerArm(state, arm, next); });
                !lowered)
                return lowered;
        return {};
    }

    /// Whether a pattern can match a value of the case @p name.
    bool canMatchCase(Tree const& tree, PatternId id, std::string const& name)
    {
        auto const& pattern = tree.pattern(id);
        auto const anyChild = [&] {
            return std::ranges::any_of(pattern.children,
                                       [&](PatternId child) { return canMatchCase(tree, child, name); });
        };
        return std::visit(core::Overloaded {
                              [&](CasePattern const& it) { return it.name == name; },
                              [&](OrPattern const&) { return anyChild(); },
                              [&](AsPattern const&) { return anyChild(); },
                              [](auto const&) { return true; },
                          },
                          pattern.kind);
    }

    /// Writes the first arms, with a jump in front of them that goes by the number of the case to the first
    /// arm that can match it. An arm that does not match goes to the next one, as in lowerArms().
    /// @param state The match.
    /// @param forms The cases of the type.
    /// @param count How many arms to write.
    /// @param starts The start of each arm behind these, and the end of the last one, in reverse order.
    Lowered lowerArmsBehindTable(MatchState const& state,
                                 std::span<ObjectForm const> forms,
                                 std::size_t count,
                                 std::vector<Label>& starts)
    {
        auto& code = state.lowering.code();
        return code.block({}, [&](Label start) -> Lowered {
            starts.push_back(start);
            if (count > 0)
                return lowerArmsBehindTable(state, forms, count - 1, starts).and_then([&] {
                    return lowerArm(state, state.arms[count - 1], start);
                });

            auto const& tree = state.lowering.module().tree();
            auto const targets = forms | std::views::transform([&](ObjectForm const& form) {
                                     auto const first = std::ranges::find_if(state.arms, [&](Arm const& arm) {
                                         return canMatchCase(tree, arm.pattern, form.caseName);
                                     });
                                     return starts.at(static_cast<std::size_t>(
                                         std::ranges::distance(first, state.arms.end())));
                                 })
                                 | std::ranges::to<std::vector>();
            state.pushValue();
            readCaseNumber(state.lowering.module(), code);
            code.branchTable(targets, starts.front());
            return {};
        });
    }

    Lowered lowerMatch(Lowering& lowering, Expr const& expr, MatchExpr const& /*kind*/)
    {
        return lowerMatchWith(lowering, expr, {});
    }

    constexpr auto Rules = std::array {
        rule<MatchExpr, lowerMatch>(),
    };
} // namespace

Lowered lowerMatchWith(Lowering& lowering, Expr const& expr, LowerBody const& writeBody)
{
    auto const arms = armsOf(expr);
    auto& module = lowering.module();
    auto& code = lowering.code();
    auto const subject = expr.children.front();
    auto const type = lowering.expr(subject).type;
    auto const result = representationOf(module, expr.type);
    if (!result)
        return std::unexpected { result.error() };
    return lowering.lower(subject)
        .and_then([&] { return representationOf(module, type); })
        .and_then([&](Representation const& representation) {
            auto value = std::optional<Temporary> {};
            if (representation.layout != Layout::Nothing)
            {
                value.emplace(code.temporary(representation.value));
                code.emit(LocalSet, *value);
            }
            auto const pushValue = [&] {
                if (value)
                    code.emit(LocalGet, *value);
            };
            auto const isUnion = representation.runtimeType == "object";
            auto const forms = isUnion ? formsOf(module, type) : std::vector<ObjectForm> {};
            return code.block(shapeOf(*result), [&](Label done) {
                auto const state = MatchState { .lowering = lowering,
                                                .arms = arms,
                                                .pushValue = pushValue,
                                                .result = *result,
                                                .done = done,
                                                .writeBody = writeBody };
                auto starts = std::vector<Label> {};
                auto lowered = forms.size() >= LeastCasesInTable
                                   ? lowerArmsBehindTable(state, forms, arms.size(), starts)
                                   : lowerArms(state);
                // A valid tree has an arm for every value.
                return lowered.transform([&] { code.emit(Unreachable); });
            });
        });
}

Lowered lowerHandlers(Lowering& lowering,
                      std::span<Arm const> arms,
                      std::function<void()> const& pushValue,
                      Representation const& result,
                      Label done)
{
    // A valid tree has an arm for every value that can arrive.
    return lowerArms(
               { .lowering = lowering, .arms = arms, .pushValue = pushValue, .result = result, .done = done })
        .transform([&] { lowering.code().emit(Unreachable); });
}

std::span<LoweringRule const> patternRules() noexcept
{
    return Rules;
}

} // namespace endo::codegen
