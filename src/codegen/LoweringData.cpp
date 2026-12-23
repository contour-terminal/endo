// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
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
    // ---- Lists

    /// Lends a local for a list.
    Temporary temporaryList(Lowering& lowering)
    {
        return lowering.code().temporary(refOrNullTo(lowering.module().runtimeType("cell")));
    }

    /// From how many elements on a list of nothing but literals of numbers is built from a data segment.
    /// Built one by one, some thousand are more than Isoline compiles in one function.
    constexpr auto LeastNumbersInData = std::size_t { 16 };

    /// The numbers of a list literal, one after the other as `array.new_data` reads them; nothing if there
    /// are other elements or only a few.
    std::optional<std::vector<std::byte>> numbersOf(Lowering& lowering, Expr const& expr)
    {
        if (expr.children.size() < LeastNumbersInData)
            return std::nullopt;
        auto const number = numberOf(lowering, lowering.expr(expr.children.front()).type);
        if (!number)
            return std::nullopt;
        auto const size = number->isWide() ? sizeof(uint64_t) : sizeof(uint32_t);
        auto bytes = std::vector<std::byte> {};
        for (auto const child: expr.children)
        {
            auto const bits = literalBits(*number, lowering.expr(child).kind);
            if (!bits)
                return std::nullopt;
            // The least significant byte first.
            for (auto const position: std::views::iota(std::size_t { 0 }, size))
                bytes.push_back(static_cast<std::byte>(*bits >> (8 * position)));
        }
        return bytes;
    }

    /// Pushes a list of the numbers @p bytes, made by numbersOf().
    Lowered buildFromData(Lowering& lowering, Expr const& expr, std::span<std::byte const> bytes)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const type = lowering.expr(expr.children.front()).type;
        return representationOf(module, type).and_then([&](Representation const& representation) {
            auto const array = module.builder().internType(wasm::SubType {
                .composite = wasm::ArrayType { .element = { .storage = { .value = representation.value },
                                                            .mutability = wasm::Mutability::Const } } });
            auto const cell = module.runtimeType("cell");
            auto const numbers = code.temporary(refTo(array));
            auto const index = code.temporary(wasm::I32);
            auto const list = temporaryList(lowering);
            code.constI32(0);
            code.constI32(static_cast<int32_t>(expr.children.size()));
            code.emit(LocalTee, index);
            code.emit(ArrayNewData, array, module.builder().addData(bytes));
            code.emit(LocalSet, numbers);
            code.emit(RefNull, refOrNullTo(cell));
            code.emit(LocalSet, list);
            // From the last number to the first, as a list grows at its front.
            return lowering.countdown()
                .duringLoop([&] {
                    code.loop({}, [&](Label next) {
                        lowering.countdown().count();
                        code.emit(LocalGet, numbers);
                        code.emit(LocalGet, index);
                        code.constI32(1);
                        code.emit(I32Sub);
                        code.emit(LocalTee, index);
                        code.emit(ArrayGet, array);
                        changeRepresentation(module, code, representation, Element);
                        code.emit(LocalGet, list);
                        code.emit(StructNew, cell);
                        code.emit(LocalSet, list);
                        code.emit(LocalGet, index);
                        code.branchIf(next);
                    });
                    return Lowered {};
                })
                .transform([&] { code.emit(LocalGet, list); });
        });
    }

    /// Pushes a new cell with the value of @p element and no tail.
    Lowered pushCell(Lowering& lowering, ExprId element)
    {
        return lowering.lowerAs(element, Element).transform([&] {
            auto const cell = lowering.module().runtimeType("cell");
            lowering.code().emit(RefNull, refOrNullTo(cell));
            lowering.code().emit(StructNew, cell);
        });
    }

    /// Appends @p elements to a list that nobody else has seen yet.
    /// @param lowering The function under construction.
    /// @param elements The elements.
    /// @param last Holds the last cell of the list, before and after.
    Lowered appendElements(Lowering& lowering, std::span<ExprId const> elements, Local last)
    {
        auto& code = lowering.code();
        auto const cell = lowering.module().runtimeType("cell");
        auto const next = code.temporary(refTo(cell));
        for (auto const element: elements)
        {
            if (auto lowered = pushCell(lowering, element); !lowered)
                return lowered;
            code.emit(LocalSet, next);
            code.emit(LocalGet, last);
            code.emit(LocalGet, next);
            code.emit(StructSet, cell, uint32_t { std::to_underlying(CellField::Tail) });
            code.emit(LocalGet, next);
            code.emit(LocalSet, last);
        }
        return {};
    }

    /// Up to how many literals of objects one function appends to a list. Isoline refuses a function with
    /// some thousand of them.
    constexpr auto MostObjectsInFunction = std::size_t { 64 };

    /// Whether all elements are literals of strings or of unlimited integers.
    bool areObjectLiterals(Lowering& lowering, std::span<ExprId const> elements)
    {
        return std::ranges::all_of(elements, [&](ExprId element) {
            auto const& expr = lowering.expr(element);
            return std::holds_alternative<StringExpr>(expr.kind)
                   || (std::holds_alternative<IntExpr>(expr.kind) && isBigint(lowering, expr.type));
        });
    }

    /// As appendElements(), for literals of objects, in functions of their own.
    Lowered appendInFunctions(Lowering& lowering, std::span<ExprId const> elements, Local last)
    {
        auto& module = lowering.module();
        auto const cell = refTo(module.runtimeType("cell"));
        auto const type =
            module.builder().internType(wasm::FuncType { .params = { cell }, .results = { cell } });
        while (!elements.empty())
        {
            auto const part = elements.first(std::min(elements.size(), MostObjectsInFunction));
            elements = elements.subspan(part.size());
            auto& code = module.builder().addFunction(type, "literal");
            code.at(lowering.expr(part.back()).range);
            auto inner =
                Lowering { module, code, { .layout = Layout::Object, .value = cell, .runtimeType = "cell" } };
            if (auto lowered = appendElements(inner, part, code.parameter(0)); !lowered)
                return lowered;
            code.emit(LocalGet, code.parameter(0));

            lowering.code().emit(LocalGet, last);
            lowering.call(code.ref());
            lowering.code().emit(LocalSet, last);
        }
        return {};
    }

    Lowered lowerList(Lowering& lowering, Expr const& expr, ListExpr const& /*kind*/)
    {
        auto& code = lowering.code();
        auto const cell = lowering.module().runtimeType("cell");
        if (expr.children.empty())
        {
            code.emit(RefNull, refOrNullTo(cell));
            return {};
        }
        if (auto const numbers = numbersOf(lowering, expr))
            return buildFromData(lowering, expr, *numbers);

        // From the front, so that only two cells are kept, however many elements there are.
        auto const elements = std::span<ExprId const> { expr.children };
        auto const first = code.temporary(refTo(cell));
        auto const last = code.temporary(refTo(cell));
        return pushCell(lowering, elements.front()).and_then([&]() -> Lowered {
            code.emit(LocalTee, first);
            code.emit(LocalSet, last);
            auto const others = elements.subspan(1);
            auto lowered = others.size() > MostObjectsInFunction && areObjectLiterals(lowering, others)
                               ? appendInFunctions(lowering, others, last)
                               : appendElements(lowering, others, last);
            return lowered.transform([&] { code.emit(LocalGet, first); });
        });
    }

    Lowered lowerIndex(Lowering& lowering, Expr const& expr, IndexExpr const& /*kind*/)
    {
        return representationOf(lowering.module(), expr.type).and_then([&](Representation const& wanted) {
            return lowering.lowerAll(expr.children).transform([&] {
                auto& code = lowering.code();
                auto const found = temporaryList(lowering);
                lowering.call(lowering.module().runtimeFunction("cell_at"));
                code.emit(LocalSet, found);
                lowering.failIf(expr, MarkKind::Index, [&] {
                    code.emit(LocalGet, found);
                    code.emit(RefIsNull);
                });
                code.emit(LocalGet, found);
                readCell(lowering.module(), code, CellField::Head);
                changeRepresentation(lowering.module(), code, Element, wanted);
            });
        });
    }

    Lowered lowerForList(Lowering& lowering, Expr const& expr, ForListExpr const& loop)
    {
        auto& module = lowering.module();
        auto& code = lowering.code();
        auto const list = expr.children[0];
        auto const element = std::get<ListType>(module.tree().types()[lowering.expr(list).type]).element;
        auto const representation = representationOf(module, element);
        if (!representation)
            return std::unexpected { representation.error() };
        auto const& local = lowering.declareLocal(loop.local, loop.name, *representation);
        return lowering.lower(list).and_then([&] {
            auto const rest = temporaryList(lowering);
            code.emit(LocalSet, rest);
            return lowering.countdown().duringLoop([&] {
                return code.block({}, [&](Label end) {
                    return code.loop({}, [&](Label next) {
                        code.emit(LocalGet, rest);
                        code.emit(RefIsNull);
                        code.branchIf(end);
                        lowering.countdown().count();
                        return local
                            .write(code,
                                   [&] {
                                       code.emit(LocalGet, rest);
                                       readCell(module, code, CellField::Head);
                                       changeRepresentation(module, code, Element, *representation);
                                       return Lowered {};
                                   })
                            .and_then([&] {
                                // Before the body, so that the loop does not keep what it is done with.
                                code.emit(LocalGet, rest);
                                readCell(module, code, CellField::Tail);
                                code.emit(LocalSet, rest);
                                return lowering.lowerLoopBody({ .end = end, .next = next }, expr.children[1]);
                            })
                            .transform([&] { code.branch(next); });
                    });
                });
            });
        });
    }

    /// Evaluates the parts of nested calls of `append`, from left to right, and adds them to @p parts.
    /// @param lowering The function under construction.
    /// @param id A call of `append` or one of its arguments.
    /// @param parts The parts so far.
    Lowered lowerParts(Lowering& lowering, ExprId id, std::vector<Temporary>& parts)
    {
        auto const& expr = lowering.expr(id);
        auto const* const call = std::get_if<CallDirectExpr>(&expr.kind);
        if (call != nullptr && call->target == Target { BuiltinRef { "append" } })
        {
            for (auto const child: expr.children)
                if (auto lowered = lowerParts(lowering, child, parts); !lowered)
                    return lowered;
            return {};
        }
        return lowering.lower(id).transform([&] {
            auto part = temporaryList(lowering);
            lowering.code().emit(LocalSet, part);
            parts.push_back(std::move(part));
        });
    }

    /// Lowers a call of `append` with all that are its arguments: put together from the right, every part but
    /// the last is copied once.
    Lowered lowerAppend(Lowering& lowering, Expr const& expr)
    {
        auto parts = std::vector<Temporary> {};
        for (auto const child: expr.children)
            if (auto lowered = lowerParts(lowering, child, parts); !lowered)
                return lowered;
        auto& code = lowering.code();
        for (auto const& part: parts)
            code.emit(LocalGet, part);
        for ([[maybe_unused]] auto const& part: parts | std::views::drop(1))
            lowering.call(lowering.module().runtimeFunction("append"));
        return {};
    }

    /// Lowers a call of `range`: first and last number, both included.
    Lowered lowerRange(Lowering& lowering, Expr const& expr)
    {
        auto& module = lowering.module();
        auto const type = std::get<ListType>(module.tree().types()[expr.type]).element;
        if (isBigint(lowering, type))
            return lowering.lowerAll(expr.children).transform([&] {
                lowering.call(module.runtimeFunction("range_bigint"));
            });
        return requireInteger(lowering, type).and_then([&](Number const& number) {
            return lowering.lowerAll(expr.children).and_then([&] {
                auto& code = lowering.code();
                auto const representation = representationOf(module, type).value();
                auto const first = code.temporary(number.info().value);
                auto const current = code.temporary(number.info().value);
                auto const list = temporaryList(lowering);
                auto const cell = module.runtimeType("cell");
                code.emit(LocalSet, current);
                code.emit(LocalSet, first);
                code.emit(RefNull, refOrNullTo(cell));
                code.emit(LocalSet, list);
                auto const compare = [&](CompareOp op) {
                    code.emit(LocalGet, first);
                    code.emit(LocalGet, current);
                    emitComparison(code, number, op);
                };
                compare(CompareOp::Le);
                // From the last number to the first, as a list grows at its front.
                return code
                    .ifThen([&] {
                        return lowering.countdown().duringLoop([&] {
                            code.loop({}, [&](Label next) {
                                lowering.countdown().count();
                                code.emit(LocalGet, current);
                                changeRepresentation(module, code, representation, Element);
                                code.emit(LocalGet, list);
                                code.emit(StructNew, cell);
                                code.emit(LocalSet, list);
                                // Compared before it is decreased, which could overflow after the first
                                // number.
                                compare(CompareOp::Ne);
                                code.ifThen([&] {
                                    code.emit(LocalGet, current);
                                    pushInteger(code, number, 1);
                                    code.emit(number.isSmall() ? I32Sub : I64Sub);
                                    code.emit(LocalSet, current);
                                    code.branch(next);
                                });
                            });
                            return Lowered {};
                        });
                    })
                    .transform([&] { code.emit(LocalGet, list); });
            });
        });
    }

    // ---- Objects

    /// Pushes all fields of an object in the order of declaration.
    /// @param lowering The function under construction.
    /// @param layout The struct of the object.
    /// @param values The values given, in the order in which they are evaluated.
    /// @param positions The field that each of them is for.
    /// @param pushOther Pushes the field with the position it gets, for which no value is given.
    template <std::invocable<uint32_t> PushOther>
    Lowered pushFields(Lowering& lowering,
                       ObjectLayout const& layout,
                       std::span<ExprId const> values,
                       std::span<uint32_t const> positions,
                       PushOther const& pushOther)
    {
        auto& code = lowering.code();
        auto const isInOrder = std::ranges::is_sorted(positions);
        auto evaluated = std::map<uint32_t, Temporary> {};
        if (!isInOrder)
            for (auto const& [value, position]: std::views::zip(values, positions))
            {
                auto const& field = layout.fields.at(position);
                if (auto lowered = lowering.lowerAs(value, field); !lowered)
                    return lowered;
                auto temporary = code.temporary(field.value);
                code.emit(LocalSet, temporary);
                evaluated.emplace(position, std::move(temporary));
            }

        auto next = std::size_t { 0 };
        for (auto const position:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(layout.fields.size())))
        {
            if (auto const known = evaluated.find(position); known != evaluated.end())
            {
                code.emit(LocalGet, known->second);
            }
            else if (isInOrder && next < positions.size() && positions[next] == position)
            {
                if (auto lowered = lowering.lowerAs(values[next], layout.fields[position]); !lowered)
                    return lowered;
                ++next;
            }
            else
            {
                pushOther(position);
            }
        }
        return {};
    }

    /// The positions of the fields @p names of @p form.
    std::vector<uint32_t> positionsOf(ObjectForm const& form, std::span<std::string const> names)
    {
        return names | std::views::transform([&](std::string const& name) { return form.positionOf(name); })
               | std::ranges::to<std::vector>();
    }

    /// Builds an object from the children of @p expr.
    /// @param lowering The function under construction.
    /// @param expr The expression.
    /// @param form What to build.
    /// @param positions The field that each child is for; every field has one.
    Lowered buildObject(Lowering& lowering,
                        Expr const& expr,
                        ObjectForm const& form,
                        std::span<uint32_t const> positions)
    {
        auto& code = lowering.code();
        auto& objects = lowering.module().objects();
        if (form.layout.fields.empty())
            return objects.constant(form).transform(
                [&](GlobalRef constant) { code.emit(GlobalGet, constant); });
        return objects.descriptor(form).and_then([&](GlobalRef descriptor) {
            code.emit(GlobalGet, descriptor);
            return pushFields(lowering,
                              form.layout,
                              expr.children,
                              positions,
                              [](uint32_t) { throw BuilderMisuse { "a field has no value" }; })
                .transform([&] { code.emit(StructNew, form.layout.type); });
        });
    }

    /// Builds an object whose children are its fields in the order of declaration.
    Lowered buildObject(Lowering& lowering, Expr const& expr, ObjectForm const& form)
    {
        auto const positions = std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(expr.children.size()))
                               | std::ranges::to<std::vector>();
        return buildObject(lowering, expr, form, positions);
    }

    Lowered lowerTuple(Lowering& lowering, Expr const& expr, TupleExpr const& /*kind*/)
    {
        return buildObject(lowering, expr, formsOf(lowering.module(), expr.type).front());
    }

    Lowered lowerRecord(Lowering& lowering, Expr const& expr, RecordExpr const& record)
    {
        auto const form = formsOf(lowering.module(), expr.type).front();
        return buildObject(lowering, expr, form, positionsOf(form, record.fields));
    }

    Lowered lowerUpdateRecord(Lowering& lowering, Expr const& expr, UpdateRecordExpr const& update)
    {
        auto& code = lowering.code();
        auto const form = formsOf(lowering.module(), expr.type).front();
        auto const type = form.layout.type;
        return lowering.lower(expr.children.front()).and_then([&] {
            auto const original = code.temporary(refTo(type));
            code.emit(LocalSet, original);
            auto const copy = [&](uint32_t index) {
                code.emit(LocalGet, original);
                code.emit(StructGet, type, index);
            };
            copy(0); // The descriptor.
            return pushFields(lowering,
                              form.layout,
                              std::span { expr.children }.subspan(1),
                              positionsOf(form, update.fields),
                              [&](uint32_t position) { copy(ObjectLayout::indexOf(position)); })
                .transform([&] { code.emit(StructNew, type); });
        });
    }

    Lowered lowerCase(Lowering& lowering, Expr const& expr, CaseExpr const& kind)
    {
        auto& module = lowering.module();
        if (std::holds_alternative<ListType>(module.tree().types()[expr.type]))
            return lowering.lowerAs(expr.children[0], Element)
                .and_then([&] { return lowering.lower(expr.children[1]); })
                .transform([&] { lowering.code().emit(StructNew, module.runtimeType("cell")); });
        auto const forms = formsOf(module, expr.type);
        auto const form = std::ranges::find(forms, kind.name, &ObjectForm::caseName);
        if (form == forms.end())
            throw BuilderMisuse { "a type lacks one of its cases" };
        return buildObject(lowering, expr, *form);
    }

    // ---- Fields

    /// Where some cases of a union have a field.
    struct FieldPlace
    {
        ObjectLayout layout;         ///< Their struct.
        uint32_t position = 0;       ///< The position of the field.
        std::vector<uint32_t> cases; ///< The numbers of the cases.
    };

    /// The different places of the field @p name in the forms of a type.
    std::vector<FieldPlace> placesOf(std::span<ObjectForm const> forms, std::string const& name)
    {
        auto places = std::vector<FieldPlace> {};
        for (auto const& form: forms)
        {
            auto const position = form.positionOf(name);
            auto place = std::ranges::find_if(places, [&](FieldPlace const& it) {
                return it.layout.type == form.layout.type && it.position == position;
            });
            if (place == places.end())
                place =
                    places.insert(places.end(), { .layout = form.layout, .position = position, .cases = {} });
            place->cases.push_back(form.caseNumber);
        }
        return places;
    }

    /// Replaces the union value on the stack with a field that all its cases have, but not all at one place.
    void readFieldOfCases(Lowering& lowering,
                          std::span<FieldPlace const> places,
                          Representation const& wanted)
    {
        auto& code = lowering.code();
        auto& module = lowering.module();
        auto const object = code.temporary(refTo(module.runtimeType("object")));
        auto const number = code.temporary(wasm::I32);
        code.emit(LocalTee, object);
        readCaseNumber(module, code);
        code.emit(LocalSet, number);
        auto const read = [&](FieldPlace const& place) {
            code.emit(LocalGet, object);
            code.emit(RefCast, refTo(place.layout.type));
            readField(module, code, place.layout, place.position, wanted);
        };
        code.block(shapeOf(wanted), [&](Label done) {
            for (auto const& place: places.first(places.size() - 1))
                code.block({}, [&](Label other) {
                    code.block({}, [&](Label found) {
                        for (auto const it: place.cases)
                        {
                            code.emit(LocalGet, number);
                            code.constI32(static_cast<int32_t>(it));
                            code.emit(I32Eq);
                            code.branchIf(found);
                        }
                        code.branch(other);
                    });
                    read(place);
                    code.branch(done);
                });
            read(places.back());
        });
    }

    Lowered lowerField(Lowering& lowering, Expr const& expr, FieldExpr const& field)
    {
        auto& module = lowering.module();
        auto const object = expr.children.front();
        auto const forms = formsOf(module, lowering.expr(object).type);
        auto const places = placesOf(forms, field.name);
        return representationOf(module, expr.type).and_then([&](Representation const& wanted) {
            return lowering.lower(object).transform([&] {
                if (places.size() > 1)
                {
                    readFieldOfCases(lowering, places, wanted);
                    return;
                }
                auto const& [layout, position, cases] = places.front();
                if (forms.front().kind == runtime::ObjectKind::Case)
                    lowering.code().emit(RefCast, refTo(layout.type));
                readField(module, lowering.code(), layout, position, wanted);
            });
        });
    }

    // ---- Refs

    Lowered lowerNewRef(Lowering& lowering, Expr const& expr, NewRefExpr const& /*kind*/)
    {
        return lowering.lowerAs(expr.children[0], GenericRepresentation).transform([&] {
            // It is not being printed.
            lowering.code().constI32(0);
            lowering.code().emit(StructNew, lowering.module().runtimeType("ref"));
        });
    }

    Lowered lowerReadRef(Lowering& lowering, Expr const& expr, ReadRefExpr const& /*kind*/)
    {
        auto& module = lowering.module();
        return representationOf(module, expr.type).and_then([&](Representation const& wanted) {
            return lowering.lower(expr.children[0]).transform([&] {
                lowering.code().emit(StructGet, module.runtimeType("ref"), 0);
                changeRepresentation(module, lowering.code(), GenericRepresentation, wanted);
            });
        });
    }

    Lowered lowerWriteRef(Lowering& lowering, Expr const& expr, WriteRefExpr const& /*kind*/)
    {
        return lowering.lower(expr.children[0])
            .and_then([&] { return lowering.lowerAs(expr.children[1], GenericRepresentation); })
            .transform([&] { lowering.code().emit(StructSet, lowering.module().runtimeType("ref"), 0); });
    }

    constexpr auto BuiltinRules = std::to_array<BuiltinRule>({
        { .name = "append", .lower = lowerAppend },
        { .name = "range", .lower = lowerRange },
    });

    constexpr auto Rules = std::array {
        rule<ListExpr, lowerList>(),         rule<IndexExpr, lowerIndex>(),
        rule<ForListExpr, lowerForList>(),   rule<TupleExpr, lowerTuple>(),
        rule<RecordExpr, lowerRecord>(),     rule<UpdateRecordExpr, lowerUpdateRecord>(),
        rule<CaseExpr, lowerCase>(),         rule<FieldExpr, lowerField>(),
        rule<NewRefExpr, lowerNewRef>(),     rule<ReadRefExpr, lowerReadRef>(),
        rule<WriteRefExpr, lowerWriteRef>(),
    };
} // namespace

std::span<LoweringRule const> dataRules() noexcept
{
    return Rules;
}

std::span<BuiltinRule const> dataBuiltins() noexcept
{
    return BuiltinRules;
}

} // namespace endo::codegen
