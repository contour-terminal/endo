// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <codegen/Loops.hpp>
#include <codegen/Lowering.hpp>
#include <codegen/Objects.hpp>
#include <codegen/Sequences.hpp>

namespace endo::codegen
{

using namespace typedtree;
using enum wasm::Opcode;

namespace
{
    constexpr uint32_t indexOf(FrameField field)
    {
        return std::to_underlying(field);
    }

    /// Writes a piece of code.
    using WriteCode = std::function<Lowered()>;

    /// The number of a segment: a piece of the body where it can go on, from the start of a call or from
    /// another segment.
    using SegmentNumber = uint32_t;

    /// The segment after the last element. It stands outside all loops.
    constexpr auto EndSegment = SegmentNumber { 0 };

    /// Where `break` and `continue` go in a loop that is cut into segments.
    struct LoopSegments
    {
        SegmentNumber end = 0;  ///< Behind the loop.
        SegmentNumber next = 0; ///< Where the next iteration starts.
    };

    /// The innermost loop that is cut into segments, if there is one.
    using Surroundings = std::optional<LoopSegments>;

    /// Code that runs to a `yield` or the end of a segment. Control never gets behind it.
    struct Path
    {
        std::vector<WriteCode> pieces;       ///< Its pieces, the last one first.
        std::optional<SegmentNumber> target; ///< The segment, if it does nothing but go there.
    };

    using Planned = std::expected<Path, CompileError>;

    /// The body of a sequence, which becomes the function `$next` of its frames.
    ///
    /// A `yield` leaves the function, which later has to go on behind it. So everything that contains a
    /// `yield` is cut into segments, and a `br_table` within a loop goes to the segment whose number is in
    /// the frame; from one segment to another control goes the same way. The rest is written as in any
    /// function.
    ///
    /// The type of the frame has to be known before the first instruction, so the body is planned first:
    /// plan() lists the segments and what the frame has to hold, and leaves functions that write the code.
    class SequenceBody
    {
      public:
        /// @param module The module under construction.
        /// @param code The empty function `$next`.
        SequenceBody(ModuleContext& module, FunctionBuilder& code) noexcept:
            _module { module }, _code { code }, _lowering { module, code, Representation {} }
        {
        }

        /// Writes the function.
        /// @param start The function that starts a traversal, in which the captured locals are bound.
        /// @param captures The locals that the body uses.
        /// @param body The body.
        [[nodiscard]] Lowered write(Lowering const& start, std::span<LocalId const> captures, ExprId body)
        {
            for (auto const local: captures)
                keepLocal(local, start.storageOf(local).representation());
            _code.at(_lowering.expr(body).range);
            findYields(body);
            std::ignore = addSegment(Path { .pieces = { [this] { return leave(); } }, .target = {} }, {});
            return plan(body, goTo(EndSegment), {}).and_then([&](Path path) {
                _first = addSegment(std::move(path), {});
                return writeFunction();
            });
        }

        /// Pushes a frame for a new traversal.
        /// @param start The function that starts it.
        /// @param captures The locals that the body uses.
        void pushFrame(Lowering& start, std::span<LocalId const> captures) const
        {
            auto& code = start.code();
            code.emit(RefFunc, _code.ref());
            code.constI32(static_cast<int32_t>(_first));
            pushDefault(code, GenericValue);
            for (auto const local: captures)
                start.storageOf(local).read(code);
            for (auto const& slot: _slots | std::views::drop(captures.size()))
                if (slot.field)
                    pushDefault(code, LocalStorage::slotType(slot.representation));
            code.emit(StructNew, _type);
        }

      private:
        /// Something that the frame holds.
        struct Slot
        {
            Representation representation; ///< How it looks.
            std::optional<uint32_t> field; ///< Its field; nothing for a value that is none.
            std::optional<LocalId> local;  ///< The local of the source that it is.
        };

        /// A piece of the body where it can go on.
        struct Segment
        {
            Path path;                 ///< Its code.
            Surroundings surroundings; ///< The loop it is in.
        };

        // ---- The frame

        /// Adds a field to the frame.
        /// @return The position of the slot.
        std::size_t keep(Representation const& representation, std::optional<LocalId> local = std::nullopt)
        {
            auto const hasField = representation.layout != Layout::Nothing;
            _slots.push_back({ .representation = representation,
                               .field = hasField ? std::optional { _fieldCount } : std::nullopt,
                               .local = local });
            _fieldCount += hasField ? 1 : 0;
            return _slots.size() - 1;
        }

        void keepLocal(LocalId local, Representation const& representation)
        {
            std::ignore = keep(representation, local);
        }

        /// Keeps a local whose values have the type @p type.
        Lowered keepLocal(LocalId local, TypeId type)
        {
            return representationOf(_module, type).transform([&](Representation const& representation) {
                keepLocal(local, representation);
            });
        }

        /// Keeps the locals that a pattern binds. All alternatives of an `or` bind the same.
        Lowered keepLocalsOf(PatternId id)
        {
            auto const& pattern = _module.tree().pattern(id);
            auto kept =
                std::visit(core::Overloaded {
                               [&](BindPattern const& it) { return keepLocal(it.local, pattern.type); },
                               [&](AsPattern const& it) { return keepLocal(it.local, pattern.type); },
                               [](auto const&) { return Lowered {}; },
                           },
                           pattern.kind);
            auto const isOr = std::holds_alternative<OrPattern>(pattern.kind);
            for (auto const child: pattern.children | std::views::take(isOr ? 1 : pattern.children.size()))
                kept = kept.and_then([&] { return keepLocalsOf(child); });
            return kept;
        }

        /// The type of the frame, once everything is planned.
        [[nodiscard]] TypeRef frameType() const
        {
            auto const field = [](wasm::ValueType const& type, wasm::Mutability mutability) {
                return wasm::FieldType { .storage = { .value = type }, .mutability = mutability };
            };
            // In the order of FrameField.
            auto structure = wasm::StructType { .fields = { field(refTo(_module.runtimeType("next")),
                                                                  wasm::Mutability::Const),
                                                            field(wasm::I32, wasm::Mutability::Var),
                                                            field(GenericValue, wasm::Mutability::Var) } };
            for (auto const& slot: _slots)
                if (slot.field)
                    structure.fields.push_back(
                        field(LocalStorage::slotType(slot.representation), wasm::Mutability::Var));
            return _module.builder().internType(wasm::SubType {
                .finality = wasm::Finality::Final,
                .supertype = std::to_underlying(_module.runtimeType("frame")),
                .composite = std::move(structure),
            });
        }

        /// A place in the frame. Only while the code is written.
        [[nodiscard]] LocalStorage storage(Representation const& representation,
                                           std::optional<uint32_t> field) const
        {
            auto place = LocalStorage::Place {};
            if (field)
                place = LocalStorage::FrameSlot { .frame = _frame.value(), .type = _type, .field = *field };
            return { place, representation };
        }

        /// Where the slot at @p position lives. Only while the code is written.
        [[nodiscard]] LocalStorage slot(std::size_t position) const
        {
            auto const& slot = _slots.at(position);
            return storage(slot.representation, slot.field);
        }

        // ---- Segments

        [[nodiscard]] SegmentNumber addSegment(Path path, Surroundings const& surroundings)
        {
            _segments.push_back({ .path = std::move(path), .surroundings = surroundings });
            return static_cast<SegmentNumber>(_segments.size() - 1);
        }

        /// The segment that does what @p path does.
        [[nodiscard]] SegmentNumber segmentOf(Path path, Surroundings const& surroundings)
        {
            return path.target ? *path.target : addSegment(std::move(path), surroundings);
        }

        /// Goes to a segment.
        [[nodiscard]] Path goTo(SegmentNumber segment)
        {
            return { .pieces = { [this, segment] {
                         jump(segment);
                         return Lowered {};
                     } },
                     .target = segment };
        }

        void jump(SegmentNumber segment)
        {
            _code.constI32(static_cast<int32_t>(segment));
            _code.emit(LocalSet, _segment.value());
            _code.branch(_again.value());
        }

        // ---- Planning

        /// Finds everything that contains a `yield` of this sequence.
        /// @return Whether @p id does.
        bool findYields(ExprId id)
        {
            auto const& expr = _lowering.expr(id);
            if (std::holds_alternative<SeqExpr>(expr.kind))
                return false;
            auto found = std::holds_alternative<YieldExpr>(expr.kind)
                         || std::holds_alternative<YieldAllExpr>(expr.kind);
            for (auto const child: expr.children)
                found = findYields(child) || found;
            for (auto const& arm: armsOf(expr))
                found = findYields(arm.body) || found;
            if (found)
                _yielding.insert(id);
            return found;
        }

        /// Plans a statement.
        /// @param id The statement.
        /// @param after What follows it.
        /// @param surroundings The loop it is in.
        /// @return The statement and what follows it.
        Planned plan(ExprId id, Path after, Surroundings const& surroundings)
        {
            auto const& expr = _lowering.expr(id);
            if (!_yielding.contains(id))
                return startingWith(expr, [this, &expr] { return _lowering.lower(expr); }, std::move(after));

            auto planned = std::visit(
                core::Overloaded {
                    [&](BlockExpr const&) { return planBlock(expr, std::move(after), surroundings); },
                    [&](IfExpr const&) { return planIf(expr, std::move(after), surroundings); },
                    [&](MatchExpr const&) { return planMatch(expr, std::move(after), surroundings); },
                    [&](YieldExpr const&) { return planYield(expr, std::move(after), surroundings); },
                    [&](YieldAllExpr const&) { return planYieldAll(expr, std::move(after), surroundings); },
                    [&](auto const&) { return planLoop(expr, std::move(after), surroundings); },
                },
                expr.kind);
            return std::move(planned).transform_error([&](CompileError error) {
                error.range = error.range.value_or(expr.range);
                return error;
            });
        }

        Planned planBlock(Expr const& expr, Path after, Surroundings const& surroundings)
        {
            for (auto const child: expr.children)
                if (auto kept = keepLocalsBoundBy(_lowering.expr(child)); !kept)
                    return std::unexpected { std::move(kept).error() };
            auto planned = Planned { std::move(after) };
            for (auto const child: expr.children | std::views::reverse)
                planned = std::move(planned).and_then(
                    [&](Path rest) { return plan(child, std::move(rest), surroundings); });
            return planned;
        }

        /// Keeps the locals that a statement binds for the rest of its block.
        Lowered keepLocalsBoundBy(Expr const& statement)
        {
            if (auto const* const let = std::get_if<LetExpr>(&statement.kind))
                return keepLocal(let->local, _lowering.expr(statement.children.front()).type);
            auto kept = Lowered {};
            if (auto const* const group = std::get_if<LetRecExpr>(&statement.kind))
                for (auto const& [name, child]: std::views::zip(group->names, statement.children))
                    kept = kept.and_then([&] { return keepLocal(name.local, _lowering.expr(child).type); });
            return kept;
        }

        Planned planIf(Expr const& expr, Path after, Surroundings const& surroundings)
        {
            auto const end = segmentOf(std::move(after), surroundings);
            auto then = plan(expr.children[1], goTo(end), surroundings);
            if (!then)
                return then;
            auto otherwise = plan(expr.children[2], goTo(end), surroundings);
            if (!otherwise)
                return otherwise;
            return ending(expr, [this, &expr, first = *std::move(then), second = *std::move(otherwise)] {
                return _lowering.lower(expr.children[0]).and_then([&] {
                    return _code.ifElse(
                        {}, [&] { return writePath(first); }, [&] { return writePath(second); });
                });
            });
        }

        Planned planMatch(Expr const& expr, Path after, Surroundings const& surroundings)
        {
            auto const end = segmentOf(std::move(after), surroundings);
            auto bodies = std::map<ExprId, Path> {};
            for (auto const& arm: armsOf(expr))
            {
                auto body = keepLocalsOf(arm.pattern).and_then([&] {
                    return plan(arm.body, goTo(end), surroundings);
                });
                if (!body)
                    return body;
                bodies.emplace(arm.body, *std::move(body));
            }
            return ending(expr, [this, &expr, paths = std::move(bodies)] {
                return lowerMatchWith(
                    _lowering, expr, [&](ExprId body) { return writePath(paths.at(body)); });
            });
        }

        Planned planYield(Expr const& expr, Path after, Surroundings const& surroundings)
        {
            auto const next = segmentOf(std::move(after), surroundings);
            return ending(expr, [this, &expr, next] {
                return element()
                    .write(_code,
                           [&] { return _lowering.lowerAs(expr.children.front(), GenericRepresentation); })
                    .transform([&] { give(next); });
            });
        }

        Planned planYieldAll(Expr const& expr, Path after, Surroundings const& surroundings)
        {
            auto const child = expr.children.front();
            auto const& type = _module.tree().types()[_lowering.expr(child).type];
            if (std::holds_alternative<ListType>(type))
                return planYieldAllOfList(expr, std::move(after), surroundings);
            if (after.target == EndSegment)
                return ending(expr, [this, child] { return handOver(child); });

            auto const end = segmentOf(std::move(after), surroundings);
            auto const position = keep(frameRepresentation(_module));
            auto const next = addSegment({}, surroundings);
            _segments[next].path = ending(expr, [this, position, next, end] {
                auto const inner = slot(position);
                advanceTraversal(_lowering, inner);
                inner.read(_code);
                _code.emit(RefIsNull);
                _code.ifThen([&] { jump(end); });
                return element()
                    .write(_code,
                           [&] {
                               pushElement(_lowering, inner);
                               return Lowered {};
                           })
                    .transform([&] { give(next); });
            });
            return startingWith(
                expr,
                [this, position, child] {
                    return slot(position).write(_code, [&] {
                        return _lowering.lower(child).transform([&] { startTraversal(_lowering); });
                    });
                },
                goTo(next));
        }

        Planned planYieldAllOfList(Expr const& expr, Path after, Surroundings const& surroundings)
        {
            auto const child = expr.children.front();
            auto const end = segmentOf(std::move(after), surroundings);
            return representationOf(_module, _lowering.expr(child).type)
                .transform([&](Representation const& list) {
                    auto const position = keep(list);
                    auto const next = addSegment({}, surroundings);
                    _segments[next].path = ending(expr, [this, position, next, end] {
                        auto const rest = slot(position);
                        auto const pushPart = [&](CellField field) {
                            return [&, field] {
                                rest.read(_code);
                                readCell(_module, _code, field);
                                return Lowered {};
                            };
                        };
                        rest.read(_code);
                        _code.emit(RefIsNull);
                        _code.ifThen([&] { jump(end); });
                        return element()
                            .write(_code, pushPart(CellField::Head))
                            .and_then([&] { return rest.write(_code, pushPart(CellField::Tail)); })
                            .transform([&] { give(next); });
                    });
                    return startingWith(
                        expr,
                        [this, position, child] {
                            return slot(position).write(_code, [&] { return _lowering.lower(child); });
                        },
                        goTo(next));
                });
        }

        /// Plans a loop: a segment for the start of each iteration, and one for what follows the body.
        Planned planLoop(Expr const& expr, Path after, Surroundings const& surroundings)
        {
            auto const* const rule = loopRuleOf(expr);
            if (rule == nullptr)
                throw BuilderMisuse { "a yield stands where it may not" };
            auto const representations = rule->state(_lowering, expr);
            if (!representations)
                return std::unexpected { representations.error() };
            auto state = std::vector<std::size_t> {};
            for (auto const& representation: *representations)
                state.push_back(keep(representation));
            if (auto kept = keepLocalOfLoop(expr); !kept)
                return std::unexpected { std::move(kept).error() };

            auto const end = segmentOf(std::move(after), surroundings);
            auto const start = addSegment({}, surroundings);
            auto const next = rule->advance != nullptr ? addSegment({}, surroundings) : start;
            auto const inside = LoopSegments { .end = end, .next = next };
            auto body = plan(expr.children.back(), goTo(next), inside);
            if (!body)
                return body;

            // Calls its argument with the loop, whose state is in the frame.
            auto const withLoop = [this, &expr, state](auto const& write) {
                auto const places = state | std::views::transform([&](std::size_t it) { return slot(it); })
                                    | std::ranges::to<std::vector>();
                return write(LoopParts { .lowering = _lowering, .expr = expr, .state = places });
            };
            _segments[start].path =
                ending(expr, [this, rule, withLoop, end, inside, path = *std::move(body)] {
                    return withLoop([&](LoopParts const& loop) {
                        return _code
                            .block({},
                                   [&](Label none) {
                                       return rule->enter(loop, none).and_then([&] {
                                           return writeWithin(inside, path);
                                       });
                                   })
                            .transform([&] { jump(end); });
                    });
                });
            if (rule->advance != nullptr)
                _segments[next].path = ending(expr, [this, rule, withLoop, start, end] {
                    return withLoop([&](LoopParts const& loop) {
                        _code.block({}, [&](Label another) {
                            rule->advance(loop, another);
                            jump(end);
                        });
                        jump(start);
                        return Lowered {};
                    });
                });
            return ending(expr, [this, rule, withLoop, start, end] {
                return withLoop([&](LoopParts const& loop) {
                    auto const evaluated = rule->evaluate != nullptr ? rule->evaluate(loop) : Lowered {};
                    return evaluated.transform([&] {
                        _code.block({}, [&](Label none) {
                            if (rule->begin != nullptr)
                                rule->begin(loop, none);
                            jump(start);
                        });
                        jump(end);
                    });
                });
            });
        }

        /// Keeps the local that a loop binds, if it binds one.
        Lowered keepLocalOfLoop(Expr const& expr)
        {
            auto const& types = _module.tree().types();
            auto const type = _lowering.expr(expr.children.front()).type;
            return std::visit(core::Overloaded {
                                  [&](ForRangeExpr const& it) { return keepLocal(it.local, type); },
                                  [&](ForListExpr const& it) {
                                      return keepLocal(it.local, std::get<ListType>(types[type]).element);
                                  },
                                  [&](ForSeqExpr const& it) {
                                      return keepLocal(it.local, std::get<SeqType>(types[type]).element);
                                  },
                                  [](auto const&) { return Lowered {}; },
                              },
                              expr.kind);
        }

        /// Puts @p piece, which has the source range of @p expr, in front of @p path.
        Path startingWith(Expr const& expr, WriteCode piece, Path path)
        {
            path.pieces.emplace_back([this, &expr, write = std::move(piece)] {
                auto const scope = _code.within(expr.range, roleOf(expr.kind));
                return write();
            });
            path.target = std::nullopt;
            return path;
        }

        /// A path of one piece.
        Path ending(Expr const& expr, WriteCode piece) { return startingWith(expr, std::move(piece), {}); }

        // ---- Writing

        /// Where the next element goes.
        [[nodiscard]] LocalStorage element() const
        {
            return storage(GenericRepresentation, indexOf(FrameField::Element));
        }

        /// Returns the frame with its element; the next call goes on at @p next.
        void give(SegmentNumber next)
        {
            _code.emit(LocalGet, _frame.value());
            _code.constI32(static_cast<int32_t>(next));
            _code.emit(StructSet, _type, indexOf(FrameField::Segment));
            _code.emit(LocalGet, _frame.value());
            _lowering.countdown().leave([&] { _code.emit(Return); });
        }

        /// Returns that there is no other element.
        Lowered leave()
        {
            _code.emit(RefNull, frameRepresentation(_module).value);
            _lowering.countdown().leave([&] { _code.emit(Return); });
            return {};
        }

        /// Lets the sequence @p id take the place of this one, which has nothing left to do.
        Lowered handOver(ExprId id)
        {
            return _lowering.lower(id).transform([&] {
                auto const type = _module.runtimeType("frame");
                auto const other = _code.temporary(refTo(type));
                startTraversal(_lowering);
                _code.emit(LocalTee, other);
                _code.emit(LocalGet, other);
                _code.emit(StructGet, type, indexOf(FrameField::Next));
                _lowering.countdown().leave([&] { _code.emit(ReturnCallRef, _module.runtimeType("next")); });
            });
        }

        [[nodiscard]] static Lowered writePath(Path const& path)
        {
            for (auto const& piece: path.pieces | std::views::reverse)
                if (auto written = piece(); !written)
                    return written;
            return {};
        }

        /// Writes a path in a loop that is cut into segments, so that `break` and `continue` in it, which
        /// need labels, go to the right ones.
        [[nodiscard]] Lowered writeWithin(Surroundings const& surroundings, Path const& path)
        {
            if (!surroundings)
                return writePath(path);
            return _code
                .block({},
                       [&](Label end) {
                           return _code
                               .block({},
                                      [&](Label next) {
                                          return _lowering.lowerLoopBody({ .end = end, .next = next },
                                                                         [&] { return writePath(path); });
                                      })
                               .transform([&] { jump(surroundings->next); });
                       })
                .transform([&] { jump(surroundings->end); });
        }

        /// Writes the first @p count segments, with a jump in front of them that goes to the one whose number
        /// is in the local.
        /// @param count How many.
        /// @param ends The ends of the blocks around them, outermost first: the one before a segment is where
        ///             it starts.
        [[nodiscard]] Lowered writeSegments(std::size_t count, std::vector<Label>& ends)
        {
            return _code.block({}, [&](Label end) -> Lowered {
                ends.push_back(end);
                if (count > 0)
                    return writeSegments(count - 1, ends).and_then([&] {
                        auto const& segment = _segments[count - 1];
                        return writeWithin(segment.surroundings, segment.path);
                    });
                auto const starts = ends | std::views::reverse | std::views::take(_segments.size())
                                    | std::ranges::to<std::vector>();
                _code.emit(LocalGet, _segment.value());
                // There is no other number.
                _code.branchTable(starts, ends.front());
                return {};
            });
        }

        [[nodiscard]] Lowered writeFunction()
        {
            _type = frameType();
            _frame = _code.local(refTo(_type));
            _segment = _code.local(wasm::I32);
            for (auto const& slot: _slots)
                if (slot.local)
                    _lowering.bind(*slot.local, storage(slot.representation, slot.field));

            _code.emit(LocalGet, _code.parameter(0));
            _code.emit(RefCast, refTo(_type));
            _code.emit(LocalTee, *_frame);
            _code.emit(StructGet, _type, indexOf(FrameField::Segment));
            _code.emit(LocalSet, *_segment);
            return _lowering.countdown()
                .duringLoop([&] {
                    return _code.loop({}, [&](Label again) {
                        _again = again;
                        auto ends = std::vector<Label> {};
                        return writeSegments(_segments.size(), ends);
                    });
                })
                .transform([&] { _code.emit(Unreachable); });
        }

        ModuleContext& _module;
        FunctionBuilder& _code;
        Lowering _lowering;
        std::set<ExprId> _yielding; ///< Everything that contains a `yield`.
        std::vector<Slot> _slots;   ///< What the frame holds, the captured locals first.
        uint32_t _fieldCount = indexOf(FrameField::FirstSlot); ///< How many fields the frame has so far.
        std::vector<Segment> _segments;                        ///< The segments by number.
        SegmentNumber _first = EndSegment;                     ///< Where a traversal starts.
        TypeRef _type {};                                      ///< The type of the frame.
        std::optional<Local> _frame;                           ///< Holds the frame, in its own type.
        std::optional<Local> _segment;                         ///< The number of the segment to go to.
        std::optional<Label> _again;                           ///< Where control goes to change the segment.
    };
} // namespace

Lowered pushNewFrame(Lowering& start, std::span<LocalId const> captures, ExprId body)
{
    auto& module = start.module();
    auto& code =
        module.builder().addFunction(module.runtimeType("next"), std::format("{}#next", start.code().name()));
    auto sequence = SequenceBody { module, code };
    return sequence.write(start, captures, body).transform([&] { sequence.pushFrame(start, captures); });
}

void startTraversal(Lowering& lowering)
{
    lowering.call(lowering.module().runtimeFunction("start"));
}

void advanceTraversal(Lowering& lowering, LocalStorage const& frame)
{
    auto& code = lowering.code();
    auto& module = lowering.module();
    auto const written = frame.write(code, [&] {
        frame.read(code);
        code.emit(RefAsNonNull);
        frame.read(code);
        code.emit(StructGet, module.runtimeType("frame"), indexOf(FrameField::Next));
        lowering.countdown().call([&] { code.emit(CallRef, module.runtimeType("next")); });
        return Lowered {};
    });
    if (!written)
        throw BuilderMisuse { "going on in a sequence failed to be written" };
}

void pushElement(Lowering& lowering, LocalStorage const& frame)
{
    frame.read(lowering.code());
    lowering.code().emit(StructGet, lowering.module().runtimeType("frame"), indexOf(FrameField::Element));
}

Representation frameRepresentation(ModuleContext& module)
{
    return { .layout = Layout::Object,
             .value = refOrNullTo(module.runtimeType("frame")),
             .runtimeType = "frame" };
}

} // namespace endo::codegen
