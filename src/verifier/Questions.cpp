// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <variant>

#include <verifier/Lists.hpp>
#include <verifier/Questions.hpp>

namespace endo::verifier
{

namespace
{
    using namespace typedtree;

    /// The limits of a number type.
    struct Limits
    {
        Primitive type {};
        std::string_view least;
        std::string_view most;
    };

    constexpr auto AllLimits = std::to_array<Limits>({
        { .type = Primitive::I8, .least = "-128", .most = "127" },
        { .type = Primitive::I16, .least = "-32768", .most = "32767" },
        { .type = Primitive::I32, .least = "-2147483648", .most = "2147483647" },
        { .type = Primitive::I64, .least = "-9223372036854775808", .most = "9223372036854775807" },
        { .type = Primitive::U8, .least = "0", .most = "255" },
        { .type = Primitive::U16, .least = "0", .most = "65535" },
        { .type = Primitive::U32, .least = "0", .most = "4294967295" },
        { .type = Primitive::U64, .least = "0", .most = "18446744073709551615" },
    });

    // The names of the terms for the lengths of a text.
    constexpr char BytesOfText[] = "length.bytes";
    constexpr char CodepointsOfText[] = "length.codepoints";
    constexpr char GraphemesOfText[] = "length.graphemes";
    constexpr char LengthOfBuffer[] = "length.buffer";

    /// No list and no text is longer: each element takes a byte or more, and no process on a machine that
    /// endo runs on has so much memory.
    constexpr auto MaxLength = std::int64_t { 1 } << 48;

    /// A function that calls one of its arguments for elements of another one, and for nothing else.
    struct ElementCall
    {
        std::string_view name;
        std::size_t function = 0;  ///< Which argument it calls.
        std::size_t list = 1;      ///< Which one has the elements.
        std::size_t parameter = 0; ///< Which parameter of the function gets them.
    };

    constexpr auto ElementCalls = std::to_array<ElementCall>({
        { .name = "each" },
        { .name = "exists" },
        { .name = "filter" },
        { .name = "find" },
        { .name = "fold", .function = 1, .list = 2, .parameter = 1 },
        { .name = "forall" },
        { .name = "groupBy" },
        { .name = "map" },
        { .name = "reduce", .parameter = 1 },
        { .name = "sortBy" },
        { .name = "Thread.each" },
        { .name = "Thread.map" },
    });

    /// The variables of the top level stand among the locals of a State, with numbers from here on. No
    /// function has so many locals.
    constexpr auto FirstVariable = std::uint32_t { 1 } << 31U;

    /// What is known at a place of the program.
    struct State
    {
        TermId path {};                   ///< False if the program never gets there.
        std::map<LocalId, TermId> locals; ///< The values of the locals so far.
    };

    /// What a function says about itself.
    struct Contract
    {
        /// The parameters that are taken apart, each with its pattern.
        std::vector<std::pair<LocalId, PatternId>> parts;
        std::vector<Expr const*> needs;    ///< The checks of its `requires`.
        std::vector<Expr const*> measures; ///< Those of its `decreases`.
        std::vector<Expr const*> promises; ///< The checks of its `ensures`.
        std::optional<LocalId> result;     ///< What these call the result.
        /// What gives names to things in front of all that: the parameters with `mut`, and what `old` stands
        /// for.
        std::vector<Expr const*> before;
    };

    /// A body in what the front end puts around it.
    struct Wrapped
    {
        std::vector<Expr const*> before; ///< The definitions in front of it.
        Expr const* body = nullptr;      ///< The body.
    };

    /// @return Whether an expression is what a parameter stands for, or what is in the `ref` that it is.
    [[nodiscard]] bool isOfParameter(Tree const& tree, std::span<Param const> params, Expr const& expr)
    {
        auto const* const inner =
            std::holds_alternative<ReadRefExpr>(expr.kind) ? &tree.expr(expr.children.front()) : &expr;
        auto const* const local = std::get_if<LocalExpr>(&inner->kind);
        return local != nullptr && std::ranges::contains(params, local->local, &Param::local);
    }

    /// Takes a body out of what the front end puts around it for parameters with `mut` and `own`, see
    /// Lowerer::givingBack() and Lowerer::finishing(). A program that looks the same by chance has no clauses
    /// there.
    [[nodiscard]] std::optional<Wrapped> unwrapped(Tree const& tree,
                                                   std::span<Param const> params,
                                                   Expr const& expr)
    {
        if (!std::holds_alternative<BlockExpr>(expr.kind))
            return std::nullopt;
        auto parts = expr.children | std::views::transform([&](ExprId id) { return &tree.expr(id); })
                     | std::ranges::to<std::vector>();
        auto const isLet = [](Expr const* part) {
            return std::holds_alternative<LetExpr>(part->kind);
        };
        auto const valueOf = [&](Expr const* let) {
            return &tree.expr(let->children.front());
        };
        auto const isCell = [&](Expr const* part) {
            return isLet(part) && std::holds_alternative<ReadRefExpr>(valueOf(part)->kind)
                   && isOfParameter(tree, params, *valueOf(part));
        };
        auto const take = [&](std::size_t count, Expr const* body) -> std::optional<Wrapped> {
            parts.resize(count);
            if (!std::ranges::all_of(parts, isLet))
                return std::nullopt;
            return Wrapped { .before = std::move(parts), .body = body };
        };
        auto const cells = static_cast<std::size_t>(std::ranges::count_if(parts, isCell));
        if (cells == 0)
        {
            // Another name for a parameter that is closed at the end
            auto const isRenamed = parts.size() > 1 && std::ranges::any_of(parts, [&](Expr const* part) {
                                       return isLet(part) && isOfParameter(tree, params, *valueOf(part));
                                   });
            return isRenamed ? take(parts.size() - 1, parts.back()) : std::nullopt;
        }
        if (std::holds_alternative<TryFinallyExpr>(parts.back()->kind))
            return take(parts.size() - 1, &tree.expr(parts.back()->children.front()));
        // The body with a name, one new value for each, and the name
        if (parts.size() < (2 * cells) + 2)
            return std::nullopt;
        auto const place = parts.size() - 2 - cells;
        auto const* const body = parts[place];
        return isLet(body) ? take(place, valueOf(body)) : std::nullopt;
    }

    /// A function that is called.
    struct Callee
    {
        Tree const* tree = nullptr;    ///< Where it is defined.
        std::span<Param const> params; ///< Its parameters.
        ExprId body {};                ///< Its body.
        /// Whether what it computes is known where it is called: it is the condition of a type.
        bool isTransparent = false;
        std::optional<BindingId> group; ///< For a top-level function of this file, what stands for its group.
        std::optional<LocalId> local;   ///< For a local function, its name.
    };

    /// A function whose body is being looked at.
    struct Running
    {
        std::optional<BindingId> group; ///< See Callee::group.
        std::set<LocalId> locals;       ///< For local functions that can call each other, their names.
        std::vector<TermId> measure;    ///< What its `decreases` is, once its clauses have been looked at.
        std::optional<MarkId> mark;     ///< The first mark of that.
        /// Where a clause in front of the `decreases` uses the function itself, which nothing can prove to
        /// end.
        std::optional<SourceRange> usedBefore;
        std::vector<TermId> guesses;           ///< What the guesses in `repetition` are at the start.
        std::optional<std::size_t> repetition; ///< Where it is among Questions::repetitions.

        [[nodiscard]] bool isGroupOf(Callee const& callee) const
        {
            return (group && group == callee.group) || (callee.local && locals.contains(*callee.local));
        }
    };

    /// @return The mark of the check of a clause; nothing if an expression is something else.
    [[nodiscard]] std::optional<MarkId> clauseOf(Tree const& tree, Expr const& expr)
    {
        if (!std::holds_alternative<IfExpr>(expr.kind))
            return std::nullopt;
        auto const& otherwise = tree.expr(expr.children.at(2));
        if (!std::holds_alternative<UnreachableExpr>(otherwise.kind)
            || !isOfClause(tree.mark(otherwise.marks.front()).kind))
            return std::nullopt;
        return otherwise.marks.front();
    }

    /// @return The checks of a kind that stand at the start of a block; none if it is no block.
    [[nodiscard]] std::vector<Expr const*> checksIn(Tree const& tree, Expr const& expr, MarkKind kind)
    {
        auto checks = std::vector<Expr const*> {};
        if (!std::holds_alternative<BlockExpr>(expr.kind))
            return checks;
        for (auto const child: expr.children)
        {
            auto const& part = tree.expr(child);
            auto const mark = clauseOf(tree, part);
            if (!mark)
                break;
            auto const known = tree.mark(*mark).kind;
            if (known == kind)
                checks.push_back(&part);
            else if (known != MarkKind::Known && known != MarkKind::Requires && known != MarkKind::Invariant
                     && known != MarkKind::Decreases)
                break;
        }
        return checks;
    }

    [[nodiscard]] Contract contractOf(Callee const& callee)
    {
        auto const& tree = *callee.tree;
        auto contract = Contract {};
        auto const* body = &tree.expr(callee.body);
        // This is how the front end takes parameters apart.
        while (auto const* const match = std::get_if<MatchExpr>(&body->kind))
        {
            auto const* const value = std::get_if<LocalExpr>(&tree.expr(body->children.front()).kind);
            if (value == nullptr || match->arms.size() != 1 || match->arms.front().guard
                || !std::ranges::contains(callee.params, value->local, &Param::local))
                break;
            contract.parts.emplace_back(value->local, match->arms.front().pattern);
            body = &tree.expr(match->arms.front().body);
        }
        while (auto inner = unwrapped(tree, callee.params, *body))
        {
            std::ranges::copy(inner->before, std::back_inserter(contract.before));
            body = inner->body;
        }
        contract.needs = checksIn(tree, *body, MarkKind::Requires);
        contract.measures = checksIn(tree, *body, MarkKind::Decreases);
        if (!std::holds_alternative<BlockExpr>(body->kind))
            return contract;
        auto const isPromise = [&](ExprId child) {
            auto const mark = clauseOf(tree, tree.expr(child));
            return mark
                   && (tree.mark(*mark).kind == MarkKind::Ensures
                       || tree.mark(*mark).kind == MarkKind::Known);
        };
        for (auto const child: body->children)
        {
            auto const& part = tree.expr(child);
            if (isPromise(child))
                contract.promises.push_back(&part);
            else if (auto const* const let = std::get_if<LetExpr>(&part.kind);
                     let != nullptr && !contract.result)
                contract.result = let->local;
        }
        return contract;
    }

    /// Follows the code of a tree.
    class Walk
    {
      public:
        Walk(Tree const& tree, Modules const& modules): _tree { &tree }, _modules { modules } {}

        [[nodiscard]] Questions run() &&
        {
            findOwnVariables();
            for (auto const& binding: tree().bindings())
                _globals.push_back(unknown(binding.type, binding.name));
            // The top-level code comes first: a function can use a value only behind its definition, so it is
            // called only once that is there.
            _state = { .path = terms().truth(true), .locals = {} };
            for (auto const statement: tree().main().statements)
                evaluate(statement);

            for (auto const& [index, binding]: std::views::enumerate(tree().bindings()))
                if (auto const* const function = std::get_if<Function>(&binding.definition))
                {
                    _running = { { .group = function->group.value_or(
                                       BindingId { static_cast<std::uint32_t>(index) }),
                                   .locals = {},
                                   .measure = {},
                                   .mark = {},
                                   .usedBefore = {} } };
                    _current = index;
                    _state = { .path = terms().truth(true), .locals = {} };
                    _functions.clear();
                    _cells.clear();
                    _before.clear();
                    bind(function->params);
                    guessMeasure(_running.back(), binding.name, function->params, function->body);
                    evaluate(function->body);
                }

            _result.questions = std::move(_questions[std::nullopt]);
            std::ranges::copy(_contradictions, std::back_inserter(_result.questions));
            for (auto const index:
                 std::views::iota(std::uint32_t { 0 }, static_cast<std::uint32_t>(tree().marks().size())))
            {
                auto const mark = MarkId { index };
                if (auto const found = _questions.find(mark); found != _questions.end())
                    std::ranges::copy(found->second, std::back_inserter(_result.questions));
                else if (!_neededMarks.contains(mark)) // Nothing has looked at it, so it stays open.
                    _result.questions.push_back(
                        { .mark = mark, .path = terms().truth(true), .claim = {}, .place = {} });
            }
            return std::move(_result);
        }

      private:
        /// @return The tree of the code that is being evaluated.
        [[nodiscard]] Tree const& tree() const noexcept { return *_tree; }

        [[nodiscard]] Terms& terms() noexcept { return _result.terms; }

        // {{{ Types

        [[nodiscard]] PrimitiveInfo const* primitiveOf(TypeId type) const
        {
            auto const* const primitive = std::get_if<PrimitiveType>(&tree().types()[type]);
            return primitive == nullptr ? nullptr : &primitiveInfo(primitive->primitive);
        }

        [[nodiscard]] bool isWhole(TypeId type) const
        {
            auto const* const info = primitiveOf(type);
            return info != nullptr
                   && (info->numberClass == NumberClass::Signed || info->numberClass == NumberClass::Unsigned
                       || info->numberClass == NumberClass::BigInt);
        }

        [[nodiscard]] Limits const* limitsOf(TypeId type) const
        {
            auto const* const info = primitiveOf(type);
            if (info == nullptr)
                return nullptr;
            auto const all = std::span { AllLimits };
            auto const limits = std::ranges::find(all, info->primitive, &Limits::type);
            return limits == all.end() ? nullptr : &*limits;
        }

        [[nodiscard]] Sort sortOf(TypeId type) const
        {
            if (isWhole(type))
                return Sort::Integer;
            auto const* const info = primitiveOf(type);
            if (info != nullptr && info->numberClass == NumberClass::Float)
                return info->primitive == Primitive::F32 ? Sort::Float32 : Sort::Float64;
            return info != nullptr && info->primitive == Primitive::Bool ? Sort::Truth : Sort::Value;
        }

        // }}}
        // {{{ Floats
        //
        // A program never has one that is not-a-number: an operation that would give it stops. So each
        // unknown one is a number, and whether a result is one is asked from the operands, which is much
        // easier for a solver than to compute the result.

        [[nodiscard]] bool isFloat(TypeId type) const
        {
            auto const* const info = primitiveOf(type);
            return info != nullptr && info->numberClass == NumberClass::Float;
        }

        /// @return What a test of the theory of floats, such as `fp.isZero`, says.
        [[nodiscard]] TermId test(std::string_view name, std::vector<TermId> values)
        {
            return terms().theory(std::string { name }, Sort::Truth, std::move(values));
        }

        [[nodiscard]] TermId isNumber(TermId value) { return terms().negation(test("fp.isNaN", { value })); }

        [[nodiscard]] TermId isZero(TermId value) { return test("fp.isZero", { value }); }

        [[nodiscard]] TermId isInfinite(TermId value) { return test("fp.isInfinite", { value }); }

        [[nodiscard]] TermId floating(TypeId type, double value)
        {
            return terms().floating(sortOf(type), value);
        }

        /// @return Whether computing with two numbers gives one.
        [[nodiscard]] TermId givesNumber(ArithOp op, TypeId type, TermId left, TermId right)
        {
            auto& all = terms();
            auto const never = [&](TermId one, TermId other) {
                return all.negation(all.both(one, other));
            };
            auto const haveSameSign =
                all.equal(test("fp.isNegative", { left }), test("fp.isNegative", { right }));
            auto const areInfinite = all.both(isInfinite(left), isInfinite(right));
            switch (op)
            {
                case ArithOp::Add: return never(areInfinite, all.negation(haveSameSign));
                case ArithOp::Sub: return never(areInfinite, haveSameSign);
                case ArithOp::Mul:
                    return all.both(never(isZero(left), isInfinite(right)),
                                    never(isInfinite(left), isZero(right)));
                case ArithOp::Div:
                    return all.both(never(isZero(left), isZero(right)), all.negation(areInfinite));
                case ArithOp::Mod:
                    return all.both(all.negation(isInfinite(left)), all.negation(isZero(right)));
                case ArithOp::Pow: break;
            }
            // Only a negative number can lack a power. For which exponents it has one is not told.
            return test("fp.leq", { floating(type, 0.0), left });
        }

        /// @return The result as IEEE 754 defines it; that of `%` and `**` is unknown.
        [[nodiscard]] TermId computed(ArithOp op, TypeId type, TermId left, TermId right)
        {
            constexpr auto Names = std::to_array<std::pair<ArithOp, std::string_view>>({
                { ArithOp::Add, "fp.add RNE" },
                { ArithOp::Sub, "fp.sub RNE" },
                { ArithOp::Mul, "fp.mul RNE" },
                { ArithOp::Div, "fp.div RNE" },
            });
            for (auto const& [known, name]: Names)
                if (known == op)
                    return terms().theory(std::string { name }, sortOf(type), { left, right });
            return unknown(type);
        }

        /// @param value A float.
        /// @param from Its type.
        /// @param limits Those of a whole number type.
        /// @return Whether it fits once its fraction is dropped.
        [[nodiscard]] TermId fits(TermId value, TypeId from, Limits const& limits)
        {
            auto const isSingle = sortOf(from) == Sort::Float32;
            auto const& info = primitiveInfo(limits.type);
            auto const isSigned = info.numberClass == NumberClass::Signed;
            // One more than the largest is a power of two.
            auto const end = std::exp2(info.bits - (isSigned ? 1 : 0));
            auto const least = isSigned ? -end : 0.0;
            // One less than the smallest is a float if it is small enough. If not, nothing is between them.
            auto const before = least - 1;
            auto const isExact =
                isSingle ? static_cast<double>(static_cast<float>(before)) == before && before != least
                         : before != least;
            auto const isAbove = isExact ? test("fp.lt", { floating(from, before), value })
                                         : test("fp.leq", { floating(from, least), value });
            return terms().both(isAbove, test("fp.lt", { value, floating(from, end) }));
        }

        /// @param value A whole number.
        /// @return It as a float. Of a rounded one, only its sign and that it is finite are known.
        [[nodiscard]] TermId toFloat(TermId value, TypeId from, TypeId type)
        {
            auto const sort = sortOf(type);
            auto const result = withLimits(
                type, terms().apply(std::format("float:{}", std::to_underlying(sort)), sort, { value }));
            auto& all = terms();
            auto const zero = all.number(0);
            auto const least = floating(type, 0.0);
            all.always(result, all.either(all.less(value, zero), test("fp.leq", { least, result })));
            all.always(result, all.either(all.less(zero, value), test("fp.leq", { result, least })));
            all.always(result, all.either(all.equal(value, zero), all.negation(isZero(result))));
            // A `bigint` can be larger than any float.
            if (limitsOf(from) != nullptr)
                all.always(result, all.negation(isInfinite(result)));
            return result;
        }

        // }}}
        // {{{ Values

        /// @return Whether two values of a type are equal exactly if they are the same value. Not so for
        /// floats,
        ///         and for named types, which can compare only a part.
        [[nodiscard]] bool isEqualIfSame(TypeId type) const
        {
            auto const& kind = tree().types()[type];
            if (auto const* const info = primitiveOf(type))
                return info->numberClass != NumberClass::Float;
            auto const isPlain =
                std::holds_alternative<ListType>(kind) || std::holds_alternative<OptionType>(kind)
                || std::holds_alternative<ResultType>(kind) || std::holds_alternative<TupleType>(kind);
            return isPlain
                   && std::ranges::all_of(partsOf(kind), [&](TypeId part) { return isEqualIfSame(part); });
        }

        [[nodiscard]] TermId isWithin(Limits const& limits, TermId value)
        {
            return terms().both(terms().atMost(terms().number(std::string { limits.least }), value),
                                terms().atMost(value, terms().number(std::string { limits.most })));
        }

        TermId withLimits(TypeId type, TermId value)
        {
            if (auto const* const limits = limitsOf(type))
                terms().always(value, isWithin(*limits, value));
            if (isFloat(type))
                terms().always(value, isNumber(value));
            return value;
        }

        [[nodiscard]] TermId unknown(TypeId type, std::string_view name = {})
        {
            return withLimits(type, terms().unknown(sortOf(type), name));
        }

        /// @return A part of a value that cannot change, so that the same part is the same term.
        [[nodiscard]] TermId partOf(TermId value,
                                    std::string_view name,
                                    TypeId type,
                                    std::vector<TermId> more = {})
        {
            more.insert(more.begin(), value);
            // A generic function has another type for the same part. One name always has one sort.
            auto const sort = sortOf(type);
            return withLimits(
                type, terms().apply(std::format("{}:{}", name, std::to_underlying(sort)), sort, more));
        }

        // }}}
        // {{{ Lists and cases

        [[nodiscard]] TermId lengthOf(TermId list) { return _lists.length(list); }

        [[nodiscard]] TermId elementOf(TermId list, TermId index, TypeId type)
        {
            auto const element = withLimits(type, _lists.element(list, index, sortOf(type)));
            if (auto const origin = _origins.find(list);
                origin != _origins.end() && _known.insert(element).second)
                noteOrigin(origin->second, list, index, element, type);
            return element;
        }

        /// Where the elements of a list come from, if that is known.
        struct Origin
        {
            /// How.
            enum class Kind : uint8_t
            {
                Range,  ///< They are the whole numbers from `first` to `last`.
                Same,   ///< Each one is an element of `source`.
                Mapped, ///< Each one is what `code` makes of the element of `source` at the same place.
            };

            Kind kind {};
            TermId source {};
            TermId first {};
            TermId last {};
            /// For a filter, what holds for each element; for Mapped, what computes it.
            Expr const* code = nullptr;
            Tree const* tree = nullptr;       ///< That of `code`.
            std::map<LocalId, TermId> locals; ///< What the names in `code` stand for.
            TypeId sourceType {};             ///< The type of an element of `source`.
        };

        /// Says about an element what follows from where its list comes from.
        void noteOrigin(Origin const& origin, TermId list, TermId index, TermId element, TypeId type)
        {
            // Behind the end of the list, nothing is known.
            auto const isOutside = terms().negation(isIndexOf(index, list));
            auto const note = [&](TermId fact) {
                terms().always(element, terms().either(isOutside, fact));
            };
            if (origin.kind == Origin::Kind::Range)
            {
                note(terms().both(terms().atMost(origin.first, element),
                                  terms().atMost(element, origin.last)));
                return;
            }
            if (origin.kind == Origin::Kind::Same)
            {
                auto const place = terms().apply("place", Sort::Integer, { list, index });
                note(isIndexOf(place, origin.source));
                note(terms().equal(element, elementOf(origin.source, place, type)));
                if (origin.code != nullptr)
                    note(computedBy(origin, element));
                return;
            }
            auto const value = computedBy(origin, elementOf(origin.source, index, origin.sourceType));
            // One that does not fit is never an element, as the program has stopped before.
            if (terms()[value].sort == terms()[element].sort)
                note(
                    terms().either(terms().negation(isPossible(type, value)), terms().equal(element, value)));
        }

        /// @return What the function of an origin gives for a value.
        [[nodiscard]] TermId computedBy(Origin const& origin, TermId value)
        {
            auto const before = _state;
            auto const* const around = std::exchange(_tree, origin.tree);
            _state = { .path = terms().truth(true), .locals = origin.locals };
            auto const& lambda = std::get<LambdaExpr>(origin.code->kind);
            _state.locals.insert_or_assign(lambda.params.front().local, value);
            auto const result = recall(origin.code->children.front());
            _tree = around;
            _state = before;
            return result;
        }

        /// Notes that a list has as many elements as another one, or at most as many.
        TermId listFrom(Expr const& expr, Origin origin, bool isWhole)
        {
            auto const source = origin.source;
            auto const list = made(expr.type, [&](TermId value) {
                auto const length = lengthOf(value);
                return isWhole ? terms().equal(length, lengthOf(source))
                               : terms().atMost(length, lengthOf(source));
            });
            _origins.emplace(list, std::move(origin));
            return list;
        }

        /// @return The `fun` with one parameter that an argument is, if it only computes something.
        [[nodiscard]] Expr const* plainFunction(ExprId id) const
        {
            auto const& expr = tree().expr(id);
            auto const* const lambda = std::get_if<LambdaExpr>(&expr.kind);
            return lambda != nullptr && lambda->params.size() == 1 && isPlain(tree(), expr.children.front())
                       ? &expr
                       : nullptr;
        }

        std::optional<TermId> callRange(Expr const& expr, std::span<TermId const> arguments)
        {
            auto const first = arguments[0];
            auto const last = arguments[1];
            auto const list = made(expr.type, [&](TermId value) {
                return terms().equal(terms().less(last, first),
                                     terms().equal(lengthOf(value), terms().number(0)));
            });
            _origins.emplace(list, Origin { .kind = Origin::Kind::Range, .first = first, .last = last });
            return list;
        }

        std::optional<TermId> callMap(Expr const& expr, std::span<TermId const> arguments)
        {
            auto const source = arguments[1];
            auto const* const code = plainFunction(expr.children.front());
            if (code == nullptr)
                return made(expr.type,
                            [&](TermId list) { return terms().equal(lengthOf(list), lengthOf(source)); });
            return listFrom(expr,
                            { .kind = Origin::Kind::Mapped,
                              .source = source,
                              .code = code,
                              .tree = _tree,
                              .locals = _state.locals,
                              .sourceType = elementTypeOf(tree().expr(expr.children.at(1)).type) },
                            true);
        }

        std::optional<TermId> callFilter(Expr const& expr, std::span<TermId const> arguments)
        {
            return listFrom(expr,
                            { .kind = Origin::Kind::Same,
                              .source = arguments[1],
                              .code = plainFunction(expr.children.front()),
                              .tree = _tree,
                              .locals = _state.locals },
                            false);
        }

        /// The same elements in another order.
        std::optional<TermId> callReordered(Expr const& expr, std::span<TermId const> arguments)
        {
            return listFrom(expr, { .kind = Origin::Kind::Same, .source = arguments.back() }, true);
        }

        /// Some of the elements.
        std::optional<TermId> callPart(Expr const& expr, std::span<TermId const> arguments)
        {
            return listFrom(expr, { .kind = Origin::Kind::Same, .source = arguments.back() }, false);
        }

        /// A size or time from a number of units.
        template <std::int64_t Unit>
        std::optional<TermId> callUnits(Expr const& expr, std::span<TermId const> arguments)
        {
            auto const* const fields = fieldsOf(expr.type);
            if (fields == nullptr || fields->fields.size() != 1)
                return std::nullopt;
            auto const& field = fields->fields.front();
            auto const amount = terms().multiply(arguments[0], terms().number(Unit));
            auto const fits = isPossible(field.type, amount);
            ask(expr, MarkKind::Overflow, fits);
            return made(expr.type, [&](TermId value) {
                return terms().either(
                    terms().negation(fits),
                    terms().equal(partOf(value, "field." + field.name, field.type), amount));
            });
        }

        /// @return Whether an index is one of a list.
        [[nodiscard]] TermId isIndexOf(TermId index, TermId list)
        {
            return terms().both(terms().atMost(terms().number(0), index),
                                terms().less(index, lengthOf(list)));
        }

        [[nodiscard]] TermId isCase(TermId value, std::string const& name)
        {
            auto const number =
                _cases.try_emplace(name, static_cast<std::int64_t>(_cases.size())).first->second;
            return terms().equal(terms().apply("case", Sort::Integer, { value }), terms().number(number));
        }

        /// @return Whether a number fits its type, and is one.
        [[nodiscard]] TermId isPossible(TypeId type, TermId value)
        {
            if (auto const* const limits = limitsOf(type))
                return isWithin(*limits, value);
            return isFloat(type) ? isNumber(value) : terms().truth(true);
        }

        /// @param parts The expressions for the parts of a value.
        /// @param values What these compute.
        /// @return Whether each number fits its type. One that does not is never a part, as the program has
        ///         stopped before.
        [[nodiscard]] TermId arePossible(std::span<ExprId const> parts, std::span<TermId const> values)
        {
            auto result = terms().truth(true);
            for (auto const& [part, value]: std::views::zip(parts, values))
                result = terms().both(result, isPossible(tree().expr(part).type, value));
            return result;
        }

        /// @param parts The expressions for its parts.
        /// @param values What these compute.
        /// @return A new value that is made of parts, as made(), if they are possible. Without that, "the
        /// field is this number" and "the field
        ///         fits its type" would contradict each other wherever the value is looked at, and prove
        ///         everything.
        [[nodiscard]] TermId madeOf(TypeId type,
                                    std::span<ExprId const> parts,
                                    std::span<TermId const> values,
                                    std::function<TermId(TermId)> const& fact)
        {
            auto const isPossible = arePossible(parts, values);
            return made(type, [&](TermId value) {
                return terms().either(terms().negation(isPossible), fact(value));
            });
        }

        /// @return A new value of which something is known.
        [[nodiscard]] TermId made(TypeId type, std::function<TermId(TermId)> const& fact)
        {
            auto const value = unknown(type);
            terms().always(value, fact(value));
            return value;
        }

        // }}}
        // {{{ States

        void assume(TermId fact) { _state.path = terms().both(_state.path, fact); }

        /// The program does not go on here.
        void leave() { _state.path = terms().truth(false); }

        /// Asks whether the check of a mark can fail. Behind it, it has not.
        /// @param claim Nothing if that is not known.
        void ask(Expr const& expr, MarkKind kind, std::optional<TermId> claim)
        {
            auto const mark =
                std::ranges::find(expr.marks, kind, [&](MarkId id) { return tree().mark(id).kind; });
            if (mark == expr.marks.end())
                return;
            askAbout(*mark, claim, std::nullopt);
        }

        void askAbout(MarkId mark, std::optional<TermId> claim, std::optional<SourceRange> place)
        {
            if (_mode == Mode::Recall)
                return;
            _questions[mark].push_back({ .mark = mark, .path = _state.path, .claim = claim, .place = place });
            if (claim)
                assume(*claim);
        }

        // }}}
        // {{{ Conditions

        /// Evaluates something again that has been computed already, or is elsewhere. Its own checks belong
        /// to the place where that happens, and nothing in it changes what is known here.
        TermId recall(ExprId id)
        {
            auto const before = _state;
            auto const mode = std::exchange(_mode, Mode::Recall);
            auto const value = evaluate(id);
            _mode = mode;
            _state = before;
            return value;
        }

        /// The condition of a check holds here, which something else makes sure of.
        void trust(std::span<Expr const* const> checks)
        {
            for (auto const* const check: checks)
                assume(recall(check->children.front()));
        }

        /// Asks for each check whether its condition holds here.
        void demand(std::span<Expr const* const> checks)
        {
            for (auto const* const check: checks)
                evaluate(IfExpr {}, *check);
        }

        /// @return The function that a target is, if its definition is known.
        [[nodiscard]] std::optional<Callee> calleeOf(Target const& target) const
        {
            auto const in = [](Tree const& home, Binding const& binding) -> std::optional<Callee> {
                auto const* const function = std::get_if<Function>(&binding.definition);
                if (function == nullptr)
                    return std::nullopt;
                return Callee { .tree = &home,
                                .params = function->params,
                                .body = function->body,
                                .isTransparent = isConditionName(binding.name),
                                .group = {},
                                .local = {} };
            };
            if (auto const* const own = std::get_if<TopLevelRef>(&target))
            {
                auto callee = in(tree(), tree().binding(own->binding));
                if (callee && _tree == _own)
                    callee->group = std::get<Function>(tree().binding(own->binding).definition)
                                        .group.value_or(own->binding);
                return callee;
            }
            auto const* const import = std::get_if<ImportRef>(&target);
            auto const module = import == nullptr ? _modules.end() : _modules.find(import->module);
            if (module == _modules.end() || module->second == nullptr)
                return std::nullopt;
            auto const bindings = module->second->bindings();
            auto const binding = std::ranges::find(bindings, import->name, &Binding::name);
            return binding == bindings.end() ? std::nullopt : in(*module->second, *binding);
        }

        /// @return The function that a local is.
        [[nodiscard]] std::optional<Callee> calleeOf(LocalId local) const
        {
            // The locals of another function have the same numbers.
            if (_mode == Mode::Recall)
                return std::nullopt;
            auto const known = _functions.find(local);
            return known == _functions.end() ? std::nullopt : std::optional { known->second };
        }

        /// Notes that a local is always the same function.
        void defineFunction(LocalId local, ExprId value)
        {
            auto const& expr = tree().expr(value);
            if (auto const* const lambda = std::get_if<LambdaExpr>(&expr.kind))
                _functions.insert_or_assign(local,
                                            Callee { .tree = _tree,
                                                     .params = lambda->params,
                                                     .body = expr.children.front(),
                                                     .isTransparent = false,
                                                     .group = {},
                                                     .local = local });
        }

        /// Asks whether the `requires` of a function without a name holds where it is used.
        /// @param given What its first parameter gets, and nothing else; none if nobody knows that.
        void useWithoutName(LambdaExpr const& lambda, Expr const& expr, std::optional<TermId> given)
        {
            if (_named.contains(&expr))
                return;
            auto const callee = Callee { .tree = _tree,
                                         .params = lambda.params,
                                         .body = expr.children.front(),
                                         .isTransparent = false,
                                         .group = {},
                                         .local = {} };
            // Of the other parameters, such as the sum in a `fold`, nothing is known.
            if (!given || lambda.params.size() != 1
                || terms()[*given].sort != sortOf(lambda.params.front().type))
            {
                useAsValue(callee, expr.range);
                return;
            }
            auto const contract = contractOf(callee);
            auto needed = std::vector<TermId> {};
            _contents.assign(1, std::nullopt);
            inside(callee, contract, { &*given, 1 }, [&] {
                for (auto const* const need: contract.needs)
                    needed.push_back(recall(need->children.front()));
            });
            for (auto const& [need, condition]: std::views::zip(contract.needs, needed))
                askCaller(callee, *need, condition, expr.range);
        }

        /// Runs something as if it stood in a function, behind its parameters.
        void inside(Callee const& callee,
                    Contract const& contract,
                    std::span<TermId const> arguments,
                    std::function<void()> const& code)
        {
            auto const* const around = std::exchange(_tree, callee.tree);
            auto const locals = _state.locals;
            // Its names can have the same numbers.
            auto const cells = std::exchange(_cells, {});
            for (auto const& [param, argument]: std::views::zip(callee.params, arguments))
                _state.locals.insert_or_assign(param.local, argument);
            auto const mode = std::exchange(_mode, Mode::Recall);
            for (auto const& [local, pattern]: contract.parts)
                std::ignore = matches(pattern, _state.locals.at(local));
            // In a parameter with `mut` is what the caller puts there.
            for (auto const* const let: contract.before)
            {
                auto const& value = tree().expr(let->children.front());
                auto const isCell = std::holds_alternative<ReadRefExpr>(value.kind);
                auto const place = isCell ? parameterIn(callee, value) : std::nullopt;
                auto const known = place && *place < _contents.size() ? _contents[*place] : std::nullopt;
                _state.locals.insert_or_assign(std::get<LetExpr>(let->kind).local,
                                               known ? *known : recall(let->children.front()));
            }
            _mode = mode;
            code();
            _state.locals = locals;
            _cells = cells;
            _tree = around;
        }

        /// @param value What reads a parameter that is a `ref`.
        /// @return The number of the parameter.
        [[nodiscard]] std::optional<std::size_t> parameterIn(Callee const& callee, Expr const& value) const
        {
            auto const* const local = std::get_if<LocalExpr>(&callee.tree->expr(value.children.front()).kind);
            if (local == nullptr)
                return std::nullopt;
            auto const param = std::ranges::find(callee.params, local->local, &Param::local);
            return param == callee.params.end()
                       ? std::nullopt
                       : std::optional { static_cast<std::size_t>(param - callee.params.begin()) };
        }

        /// Notes what the arguments with `mut` have in front of a call.
        /// @return Their cells, by the number of the argument.
        [[nodiscard]] std::map<std::size_t, LocalId> cellsIn(Expr const& call, std::size_t arguments)
        {
            auto cells = std::map<std::size_t, LocalId> {};
            _contents.assign(arguments, std::nullopt);
            if (_tree != _own || call.children.size() < arguments)
                return cells;
            auto const given = std::span { call.children }.last(arguments);
            for (auto const& [index, child]: std::views::zip(std::views::iota(std::size_t { 0 }), given))
                if (auto const* const local = std::get_if<LocalExpr>(&tree().expr(child).kind);
                    local != nullptr && _cells.contains(local->local))
                {
                    cells.emplace(index, local->local);
                    _contents[index] = _before.at(local->local);
                }
            return cells;
        }

        /// Calls a function with all of its arguments.
        /// @param place Where that is.
        TermId call(Callee const& callee, std::span<TermId const> arguments, Expr const& place)
        {
            // In a condition, a function that only computes something stands for what it computes.
            auto const isKnown =
                callee.isTransparent
                || ((_mode == Mode::Recall || _isInCondition) && isPlain(*callee.tree, callee.body));
            auto const result = isKnown && arguments.size() == callee.params.size() && _depth < MaxDepth
                                    ? insideOf(callee, arguments, place.type)
                                    : unknown(place.type);
            // An `ensures` can call its own function.
            if (_mode == Mode::Recall)
                return result;
            auto const contract = contractOf(callee);
            auto const cells = cellsIn(place, arguments.size());
            if (arguments.size() != callee.params.size())
            {
                useAsValue(callee, place.range);
                return result;
            }
            askWhetherItEnds(callee, contract, arguments, place.range);
            if (contract.needs.empty() && contract.promises.empty())
                return result;
            auto needed = std::vector<TermId> {};
            auto promised = terms().truth(true);
            auto after = std::map<std::size_t, TermId> {};
            for (auto const& [index, cell]: cells)
                after.emplace(index, _state.locals.at(cell));
            inside(callee, contract, arguments, [&] {
                for (auto const* const need: contract.needs)
                    needed.push_back(recall(need->children.front()));
                if (contract.result)
                    _state.locals.insert_or_assign(*contract.result, result);
                // Its promises are about what is there when it returns.
                for (auto const* const let: contract.before)
                {
                    auto const& value = tree().expr(let->children.front());
                    if (!std::holds_alternative<ReadRefExpr>(value.kind))
                        continue;
                    auto const index = parameterIn(callee, value);
                    auto const cell = index ? cells.find(*index) : cells.end();
                    _state.locals.insert_or_assign(std::get<LetExpr>(let->kind).local,
                                                   cell == cells.end() ? unknown(value.type)
                                                                       : after.at(cell->first));
                }
                for (auto const* const promise: contract.promises)
                    promised = terms().both(promised, recall(promise->children.front()));
            });
            for (auto const& [need, condition]: std::views::zip(contract.needs, needed))
                askCaller(callee, *need, condition, place.range);
            assume(promised);
            return result;
        }

        /// @return What the parts of a measure are here.
        [[nodiscard]] std::vector<TermId> measured(std::span<Expr const* const> measures)
        {
            auto values = std::vector<TermId> {};
            for (auto const* const measure: measures)
                values.push_back(recall(tree().expr(measure->children.front()).children.front()));
            return values;
        }

        /// @return Whether a measure is smaller than another one, which is at least 0. The first part that
        /// differs
        ///         counts.
        [[nodiscard]] TermId isSmaller(std::span<TermId const> next, std::span<TermId const> now)
        {
            if (now.empty() || next.size() != now.size())
                return terms().truth(false);
            auto const isLess = terms().both(terms().less(next.front(), now.front()),
                                             terms().atMost(terms().number(0), now.front()));
            if (now.size() == 1)
                return isLess;
            return terms().either(isLess,
                                  terms().both(terms().equal(next.front(), now.front()),
                                               isSmaller(next.subspan(1), now.subspan(1))));
        }

        /// Asks whether something gets smaller. No running program looks at that, so nothing is known behind
        /// it.
        void askMeasure(MarkId mark, std::optional<TermId> claim, std::optional<SourceRange> place)
        {
            _questions[mark].push_back({ .mark = mark, .path = _state.path, .claim = claim, .place = place });
        }

        /// Asks for a call from inside of the same function, or of its group, whether the measure gets
        /// smaller.
        void askWhetherItEnds(Callee const& callee,
                              Contract const& contract,
                              std::span<TermId const> arguments,
                              SourceRange const& place)
        {
            auto* const running = runningGroupOf(callee);
            if (running == nullptr)
                return;
            if (!running->mark)
            {
                running->usedBefore = place;
                if (running->repetition)
                    askGuesses(*running->repetition, running->guesses, guessesFor(callee.params, arguments));
                return;
            }
            auto next = std::vector<TermId> {};
            inside(callee, contract, arguments, [&] { next = measured(contract.measures); });
            // Without a measure of the other one, nobody knows.
            auto const isKnown = next.size() == running->measure.size();
            askMeasure(*running->mark,
                       isKnown ? std::optional { isSmaller(next, running->measure) } : std::nullopt,
                       place);
        }

        /// @param values What the parameters stand for.
        /// @return What could be the measure of a function, always in the same order.
        [[nodiscard]] std::vector<TermId> guessesFor(std::span<Param const> params,
                                                     std::span<TermId const> values)
        {
            constexpr auto MostNumbers = std::size_t { 4 }; // Each two have a distance.
            auto numbers = std::vector<TermId> {};
            auto guesses = std::vector<TermId> {};
            for (auto const& [param, value]: std::views::zip(params, values))
            {
                if (isWhole(param.type) && numbers.size() < MostNumbers)
                    numbers.push_back(value);
                if (std::holds_alternative<ListType>(tree().types()[param.type]))
                    guesses.push_back(lengthOf(value));
            }
            guesses.append_range(numbers);
            for (auto const& one: numbers)
                for (auto const& other: numbers)
                    if (&one != &other)
                        guesses.push_back(terms().subtract(one, other));
            return guesses;
        }

        /// Notes a function that may call itself, for which guesses may be needed.
        void guessMeasure(Running& running,
                          std::string const& name,
                          std::span<Param const> params,
                          ExprId body)
        {
            auto values = std::vector<TermId> {};
            for (auto const& param: params)
                values.push_back(_state.locals.at(param.local));
            running.guesses = guessesFor(params, values);
            // Functions that call each other end together.
            // The locals of another function have the same numbers.
            auto const key =
                std::pair { running.group.value_or(BindingId { static_cast<std::uint32_t>(_current) }),
                            running.locals };
            auto const known = _guessed.find(key);
            if (known == _guessed.end())
            {
                running.repetition = _result.repetitions.size();
                _guessed.emplace(key, *running.repetition);
                _result.repetitions.push_back(
                    { .functions = {},
                      .loop = {},
                      .guesses = std::vector<std::vector<Question>>(running.guesses.size()) });
            }
            else
            {
                running.repetition = known->second;
            }
            _result.repetitions[*running.repetition].functions.push_back(
                { .name = name, .body = tree().expr(body).range });
        }

        /// Asks for each guess whether it gets smaller here.
        void askGuesses(std::size_t repetition, std::span<TermId const> now, std::span<TermId const> next)
        {
            auto& about = _result.repetitions[repetition];
            if (now.size() != next.size() || now.size() != about.guesses.size())
            {
                about.isOpen = true;
                return;
            }
            for (auto const& [questions, before, after]: std::views::zip(about.guesses, now, next))
                questions.push_back({ .mark = {},
                                      .path = _state.path,
                                      .claim = isSmaller(std::span { &after, 1 }, std::span { &before, 1 }),
                                      .place = {} });
        }

        /// @return For each comparison that has to hold in a condition, the distance of its sides.
        [[nodiscard]] std::vector<TermId> distancesIn(ExprId condition)
        {
            auto const& expr = tree().expr(condition);
            if (std::holds_alternative<AndExpr>(expr.kind))
            {
                auto distances = distancesIn(expr.children.at(0));
                distances.append_range(distancesIn(expr.children.at(1)));
                return distances;
            }
            auto const* const compare = std::get_if<CompareExpr>(&expr.kind);
            if (compare == nullptr || compare->op == CompareOp::Eq
                || !isWhole(tree().expr(expr.children.front()).type))
                return {};
            auto const left = recall(expr.children.at(0));
            auto const right = recall(expr.children.at(1));
            // The side that has to be larger comes first.
            if (compare->op == CompareOp::Ne)
                return { terms().subtract(left, right), terms().subtract(right, left) };
            auto const isLess = compare->op == CompareOp::Lt || compare->op == CompareOp::Le;
            return { isLess ? terms().subtract(right, left) : terms().subtract(left, right) };
        }

        /// @return The innermost function around this place that belongs to the group of another one; null if
        /// there
        ///         is none.
        [[nodiscard]] Running* runningGroupOf(Callee const& callee)
        {
            auto const found = std::ranges::find_if(
                _running | std::views::reverse, [&](Running const& each) { return each.isGroupOf(callee); });
            return found == std::ranges::rend(_running) ? nullptr : &*found;
        }

        /// @return What a function computes, by its body.
        TermId insideOf(Callee const& callee, std::span<TermId const> arguments, TypeId type)
        {
            auto value = std::optional<TermId> {};
            ++_depth;
            inside(callee, {}, arguments, [&] { value = recall(callee.body); });
            --_depth;
            return value && terms()[*value].sort == sortOf(type) ? *value : unknown(type);
        }

        /// @return Whether a part of a function only computes something, so that its value is that of its
        /// term. What
        ///         can leave the function early, or repeats, is not.
        [[nodiscard]] static bool isPlain(Tree const& tree, ExprId id)
        {
            auto const& expr = tree.expr(id);
            auto const isPart = [&](ExprId part) {
                return isPlain(tree, part);
            };
            auto const isPlainKind = std::visit(
                []<typename Kind>(Kind const&) {
                    return std::same_as<Kind, IntExpr> || std::same_as<Kind, StringExpr>
                           || std::same_as<Kind, BoolExpr> || std::same_as<Kind, UnitExpr>
                           || std::same_as<Kind, LocalExpr> || std::same_as<Kind, TopLevelExpr>
                           || std::same_as<Kind, CallDirectExpr> || std::same_as<Kind, ArithExpr>
                           || std::same_as<Kind, NegateExpr> || std::same_as<Kind, CompareExpr>
                           || std::same_as<Kind, AndExpr> || std::same_as<Kind, OrExpr>
                           || std::same_as<Kind, NotExpr> || std::same_as<Kind, ConvertExpr>
                           || std::same_as<Kind, IndexExpr> || std::same_as<Kind, IfExpr>
                           || std::same_as<Kind, MatchExpr> || std::same_as<Kind, LetExpr>
                           || std::same_as<Kind, BlockExpr> || std::same_as<Kind, FieldExpr>
                           || std::same_as<Kind, TupleExpr> || std::same_as<Kind, RecordExpr>
                           || std::same_as<Kind, ListExpr> || std::same_as<Kind, CaseExpr>
                           || std::same_as<Kind, UnreachableExpr> || std::same_as<Kind, LambdaExpr>;
                },
                expr.kind);
            return isPlainKind && std::ranges::all_of(expr.children, isPart)
                   && std::ranges::all_of(armsOf(expr), [&](Arm const& arm) {
                          return isPart(arm.body) && (!arm.guard || isPart(*arm.guard));
                      });
        }

        /// Asks whether a `requires` holds where the function is used.
        void askCaller(Callee const& callee,
                       Expr const& check,
                       std::optional<TermId> condition,
                       SourceRange const& place)
        {
            if (_mode == Mode::Recall)
                return;
            auto const mark = callee.tree == _own ? clauseOf(*callee.tree, check) : std::nullopt;
            _questions[mark].push_back(
                { .mark = mark, .path = _state.path, .claim = condition, .place = place });
            if (condition)
                assume(*condition);
        }

        /// Nobody knows what a function of a module needs whose tree is not there.
        void askAboutModule(Target const& target, SourceRange const& place)
        {
            auto const* const import = std::get_if<ImportRef>(&target);
            if (import == nullptr || _mode == Mode::Recall)
                return;
            auto const module = _modules.find(import->module);
            if (module == _modules.end() || module->second == nullptr)
                _questions[std::nullopt].push_back(
                    { .mark = {}, .path = _state.path, .claim = {}, .place = place });
        }

        /// A function is used in another way than to call it, so nobody knows with which arguments that will
        /// happen.
        void useAsValue(std::optional<Callee> const& callee, SourceRange const& place)
        {
            if (!callee || _mode == Mode::Recall)
                return;
            for (auto const* const need: contractOf(*callee).needs)
                askCaller(*callee, *need, std::nullopt, place);
            if (auto* const running = runningGroupOf(*callee); running != nullptr && running->mark)
            {
                askMeasure(*running->mark, std::nullopt, place);
            }
            else if (running != nullptr)
            {
                running->usedBefore = place;
                if (running->repetition)
                    _result.repetitions[*running->repetition].isOpen = true;
            }
        }

        /// Evaluates one of two parts of the program.
        TermId choose(TermId condition,
                      std::function<TermId()> const& then,
                      std::function<TermId()> const& otherwise)
        {
            auto const before = _state;
            assume(condition);
            auto const thenPath = _state.path;
            auto const first = then();
            auto const afterThen = std::exchange(_state, before);
            assume(terms().negation(condition));
            auto const elsePath = _state.path;
            auto const second = otherwise();
            if (terms().isFalse(_state.path))
            {
                _state = afterThen;
                return first;
            }
            if (terms().isFalse(afterThen.path))
                return second;
            auto const isUnchanged = afterThen.path == thenPath && _state.path == elsePath;
            _state.path = isUnchanged ? before.path : terms().either(afterThen.path, _state.path);
            for (auto& [local, value]: _state.locals)
                if (auto const other = afterThen.locals.find(local); other != afterThen.locals.end())
                    value = terms().choose(condition, other->second, value);
            return terms()[first].sort == terms()[second].sort ? terms().choose(condition, first, second)
                                                               : second;
        }

        /// What a part of the program can assign to is not known any more.
        void forgetAssignedIn(std::span<ExprId const> parts)
        {
            for (auto const part: parts)
                visitBelow(part, [&](Expr const& expr) {
                    // A call can write to the cell of an argument with `mut`.
                    auto const* const cell = std::get_if<LocalExpr>(&expr.kind);
                    if (cell != nullptr && _tree == _own && _cells.contains(cell->local))
                        if (auto const content = _state.locals.find(cell->local);
                            content != _state.locals.end())
                            content->second = unknown(std::get<RefType>(tree().types()[expr.type]).value);
                    auto const* const assignment = std::get_if<AssignExpr>(&expr.kind);
                    auto const local =
                        assignment == nullptr ? std::optional<LocalId> {} : assignedBy(*assignment);
                    if (local && _state.locals.contains(*local))
                        _state.locals[*local] =
                            unknown(tree().expr(expr.children.front()).type, _names[*local]);
                });
        }

        /// @return What stands for a variable of the top level among the locals of the state.
        [[nodiscard]] static LocalId variableOf(BindingId binding) noexcept
        {
            return LocalId { FirstVariable + std::to_underlying(binding) };
        }

        /// @return The local, or the variable of the top level, that an assignment changes; nothing if nobody
        ///         keeps track of it.
        [[nodiscard]] std::optional<LocalId> assignedBy(AssignExpr const& assignment) const
        {
            if (auto const* const local = std::get_if<LocalRef>(&assignment.target))
                return local->local;
            auto const* const top = std::get_if<TopLevelRef>(&assignment.target);
            return top != nullptr && _tree == _own && _ownVariables.contains(top->binding)
                       ? std::optional { variableOf(top->binding) }
                       : std::nullopt;
        }

        /// Finds the variables of the top level that only the statements of the file change, one after the
        /// other: no function does, and no later command can.
        void findOwnVariables()
        {
            if (tree().kind() == FileKind::Session)
                return;
            for (auto const& [index, binding]: std::views::enumerate(tree().bindings()))
                if (binding.isMutable)
                    _ownVariables.insert(BindingId { static_cast<std::uint32_t>(index) });
            auto const forget = [&](ExprId code) {
                visitBelow(code, [&](Expr const& expr) {
                    if (auto const* const assignment = std::get_if<AssignExpr>(&expr.kind))
                        if (auto const* const top = std::get_if<TopLevelRef>(&assignment->target))
                            _ownVariables.erase(top->binding);
                });
            };
            for (auto const& binding: tree().bindings())
                if (auto const* const function = std::get_if<Function>(&binding.definition))
                    forget(function->body);
            for (auto const statement: tree().main().statements)
                visitBelow(statement, [&](Expr const& expr) {
                    if (std::holds_alternative<LambdaExpr>(expr.kind)
                        || std::holds_alternative<LazyExpr>(expr.kind)
                        || std::holds_alternative<SeqExpr>(expr.kind))
                        for (auto const child: expr.children)
                            forget(child);
                });
        }

        /// What runs later does not know what a variable of the top level is then.
        void forgetVariables()
        {
            std::erase_if(_state.locals,
                          [](auto const& each) { return std::to_underlying(each.first) >= FirstVariable; });
        }

        void visitBelow(ExprId id, std::function<void(Expr const&)> const& visit)
        {
            auto const& expr = tree().expr(id);
            visit(expr);
            for (auto const child: expr.children)
                visitBelow(child, visit);
            for (auto const& arm: armsOf(expr))
            {
                if (arm.guard)
                    visitBelow(*arm.guard, visit);
                visitBelow(arm.body, visit);
            }
            if (auto const* const command = std::get_if<CommandExpr>(&expr.kind))
                for (auto const operand: operandsOf(*command))
                    visitBelow(operand, visit);
        }

        [[nodiscard]] bool hasBreak(ExprId id)
        {
            auto found = false;
            visitBelow(
                id, [&](Expr const& expr) { found = found || std::holds_alternative<BreakExpr>(expr.kind); });
            return found;
        }

        /// Evaluates code that runs later, or never: it leaves nothing behind here.
        void aside(std::function<void()> const& code)
        {
            auto const before = _state;
            code();
            _state = before;
        }

        void define(LocalId local, std::string_view name, TermId value)
        {
            if (_mode == Mode::Follow)
                _names.insert_or_assign(local, name);
            _state.locals.insert_or_assign(local, value);
        }

        void bind(std::span<Param const> params)
        {
            for (auto const& param: params)
            {
                auto const value = unknown(param.type, param.name);
                // Somebody has made it, so it was in memory.
                if (std::holds_alternative<ListType>(tree().types()[param.type]))
                    terms().always(value, terms().atMost(lengthOf(value), terms().number(MaxLength)));
                define(param.local, param.name, value);
            }
        }

        // }}}
        // {{{ Patterns

        /// Binds the names of a pattern.
        /// @return Whether it matches a value.
        [[nodiscard]] TermId matches(PatternId id, TermId value)
        {
            auto const& pattern = tree().pattern(id);
            return std::visit([&](auto const& kind) { return matches(kind, pattern, value); }, pattern.kind);
        }

        [[nodiscard]] TermId matches(WildcardPattern const&, Pattern const&, TermId)
        {
            return terms().truth(true);
        }

        [[nodiscard]] TermId matches(BindPattern const& kind, Pattern const&, TermId value)
        {
            define(kind.local, kind.name, value);
            return terms().truth(true);
        }

        [[nodiscard]] TermId matches(AsPattern const& kind, Pattern const& pattern, TermId value)
        {
            define(kind.local, kind.name, value);
            return matches(pattern.children.front(), value);
        }

        [[nodiscard]] TermId matches(LiteralPattern const& kind, Pattern const& pattern, TermId value)
        {
            if (auto const* const number = std::get_if<IntExpr>(&kind.value);
                number != nullptr && isWhole(pattern.type))
                return terms().equal(value, terms().number(number->value));
            if (auto const* const truth = std::get_if<BoolExpr>(&kind.value))
                return terms().equal(value, terms().truth(truth->value));
            if (auto const* const text = std::get_if<StringExpr>(&kind.value))
                return terms().equal(value, textOf(text->value));
            if (std::holds_alternative<UnitExpr>(kind.value))
                return terms().truth(true);
            return terms().unknown(Sort::Truth);
        }

        [[nodiscard]] TermId matchesParts(Pattern const& pattern,
                                          TermId condition,
                                          std::function<TermId(std::size_t, TypeId)> const& part)
        {
            for (auto const& [index, child]: std::views::enumerate(pattern.children))
                condition = terms().both(
                    condition,
                    matches(child, part(static_cast<std::size_t>(index), tree().pattern(child).type)));
            return condition;
        }

        [[nodiscard]] TermId matches(TuplePattern const&, Pattern const& pattern, TermId value)
        {
            return matchesParts(pattern, terms().truth(true), [&](std::size_t index, TypeId type) {
                return partOf(value, std::format("part.{}", index), type);
            });
        }

        [[nodiscard]] TermId matches(ListPattern const&, Pattern const& pattern, TermId value)
        {
            auto const length = terms().number(static_cast<std::int64_t>(pattern.children.size()));
            return matchesParts(
                pattern, terms().equal(lengthOf(value), length), [&](std::size_t index, TypeId type) {
                    return elementOf(value, terms().number(static_cast<std::int64_t>(index)), type);
                });
        }

        [[nodiscard]] TermId matches(ConsPattern const&, Pattern const& pattern, TermId value)
        {
            auto const isLong = terms().less(terms().number(0), lengthOf(value));
            return matchesParts(pattern, isLong, [&](std::size_t index, TypeId type) {
                return index == 0 ? elementOf(value, terms().number(0), type) : _lists.tail(value);
            });
        }

        [[nodiscard]] TermId matches(RecordPattern const& kind, Pattern const& pattern, TermId value)
        {
            assume(known(pattern.type, "", value));
            return matchesParts(pattern, terms().truth(true), [&](std::size_t index, TypeId type) {
                auto const part = partOf(value, "field." + kind.fields.at(index), type);
                assume(known(pattern.type, "." + kind.fields.at(index), part));
                return part;
            });
        }

        [[nodiscard]] TermId matches(CasePattern const& kind, Pattern const& pattern, TermId value)
        {
            auto const isIt = isCase(value, kind.name);
            return matchesParts(pattern, isIt, [&](std::size_t index, TypeId type) {
                auto const part = partOf(value, std::format("case.{}.{}", kind.name, index), type);
                // Of a value of another case, that part says nothing.
                assume(terms().either(terms().negation(isIt),
                                      known(pattern.type, std::format(".{}.{}", kind.name, index), part)));
                return part;
            });
        }

        [[nodiscard]] TermId matches(OrPattern const&, Pattern const& pattern, TermId value)
        {
            // Each alternative binds the same names, and the first one that matches counts.
            auto condition = matches(pattern.children.front(), value);
            for (auto const child: pattern.children | std::views::drop(1))
            {
                auto const before = _state.locals;
                auto const next = matches(child, value);
                for (auto& [local, bound]: _state.locals)
                    if (auto const earlier = before.find(local); earlier != before.end())
                        bound = terms().choose(condition, earlier->second, bound);
                condition = terms().either(condition, next);
            }
            return condition;
        }

        /// Evaluates the first arm that matches. That there is one has been checked.
        TermId evaluateArms(std::span<Arm const> arms, TermId value, TypeId type)
        {
            auto const& arm = arms.front();
            auto condition = matches(arm.pattern, value);
            if (arm.guard)
            {
                auto const before = _state.path;
                assume(condition);
                condition = terms().both(condition, evaluate(*arm.guard));
                // A guard has no part in which the program could end, but its checks have passed.
                _state.path = before;
            }
            if (arms.size() == 1)
            {
                assume(condition);
                return evaluate(arm.body);
            }
            return choose(
                condition,
                [&] { return evaluate(arm.body); },
                [&] { return evaluateArms(arms.subspan(1), value, type); });
        }

        // }}}
        // {{{ Expressions

        TermId evaluate(ExprId id)
        {
            auto const& expr = tree().expr(id);
            return std::visit([&](auto const& kind) { return evaluate(kind, expr); }, expr.kind);
        }

        std::vector<TermId> evaluateChildren(Expr const& expr)
        {
            auto values = std::vector<TermId> {};
            for (auto const child: expr.children)
                values.push_back(evaluate(child));
            return values;
        }

        /// Of any other expression, only that it evaluates its children is known.
        TermId evaluate(auto const&, Expr const& expr)
        {
            evaluateChildren(expr);
            return unknown(expr.type);
        }

        TermId evaluate(IntExpr const& kind, Expr const& expr)
        {
            return isWhole(expr.type) ? terms().number(kind.value) : unknown(expr.type);
        }

        TermId evaluate(FloatExpr const& kind, Expr const& expr) { return floating(expr.type, kind.value); }

        TermId evaluate(BoolExpr const& kind, Expr const&) { return terms().truth(kind.value); }

        [[nodiscard]] TermId textOf(std::string const& text)
        {
            auto const number = _texts.try_emplace(text, _texts.size()).first->second;
            return terms().apply(std::format("text.{}", number), Sort::Value, {});
        }

        TermId evaluate(StringExpr const& kind, Expr const&) { return textOf(kind.value); }

        TermId evaluate(LocalExpr const& kind, Expr const& expr)
        {
            useAsValue(calleeOf(kind.local), expr.range);
            auto const local = _state.locals.find(kind.local);
            if (_tree == _own && _cells.contains(kind.local) && local != _state.locals.end())
            {
                // A call gets it, and can put anything into it.
                _before.insert_or_assign(kind.local, local->second);
                local->second = unknown(std::get<RefType>(tree().types()[expr.type]).value);
                return unknown(expr.type);
            }
            return local == _state.locals.end() ? unknown(expr.type) : local->second;
        }

        TermId evaluate(PartialExpr const& kind, Expr const& expr)
        {
            evaluateChildren(expr);
            askAboutModule(kind.target, expr.range);
            useAsValue(calleeOf(kind.target), expr.range);
            return unknown(expr.type);
        }

        TermId evaluate(ImportExpr const& kind, Expr const& expr)
        {
            askAboutModule(kind.target, expr.range);
            useAsValue(calleeOf(kind.target), expr.range);
            return unknown(expr.type);
        }

        /// @return Whether a `fun` can be evaluated where it is called: it has no conditions of its own, and
        ///         nothing in it leaves it early.
        [[nodiscard]] bool isPlainCode(LambdaExpr const& lambda, Expr const& expr)
        {
            auto const contract = contractOf({ .tree = _tree,
                                               .params = lambda.params,
                                               .body = expr.children.front(),
                                               .isTransparent = false,
                                               .group = {},
                                               .local = {} });
            if (!contract.needs.empty() || !contract.promises.empty() || !contract.measures.empty())
                return false;
            auto isPlain = true;
            visitBelow(expr.children.front(), [&](Expr const& each) {
                isPlain = isPlain && !std::holds_alternative<ExitWithExpr>(each.kind);
            });
            return isPlain;
        }

        TermId evaluate(CallIndirectExpr const&, Expr const& expr)
        {
            auto const& function = tree().expr(expr.children.front());
            // `5 |> (_ + 1)` runs the `fun` here and now, with these arguments.
            if (auto const* const lambda = std::get_if<LambdaExpr>(&function.kind);
                lambda != nullptr && lambda->params.size() == expr.children.size() - 1
                && isPlainCode(*lambda, function))
            {
                auto given = std::vector<TermId> {};
                for (auto const child: expr.children | std::views::drop(1))
                    given.push_back(evaluate(child));
                for (auto const& [param, value]: std::views::zip(lambda->params, given))
                    define(param.local, param.name, value);
                return evaluate(function.children.front());
            }
            auto const* const local = std::get_if<LocalExpr>(&function.kind);
            auto const callee = local == nullptr ? std::nullopt : calleeOf(local->local);
            if (!callee)
            {
                evaluateChildren(expr);
                return unknown(expr.type);
            }
            auto arguments = std::vector<TermId> {};
            for (auto const child: expr.children | std::views::drop(1))
                arguments.push_back(evaluate(child));
            return call(*callee, arguments, expr);
        }

        TermId evaluate(TopLevelExpr const& kind, Expr const& expr)
        {
            useAsValue(calleeOf(kind.target), expr.range);
            // What another file calls so is something else.
            if (_tree != _own)
                return unknown(expr.type);
            if (tree().binding(kind.target.binding).isMutable)
            {
                // Anything that is called can change these, unless only the statements of the file do.
                auto const known = _state.locals.find(variableOf(kind.target.binding));
                return known == _state.locals.end() ? unknown(expr.type) : known->second;
            }
            if (auto const value = _values.find(kind.target.binding); value != _values.end())
                return value->second;
            return _globals.at(std::to_underlying(kind.target.binding));
        }

        TermId evaluate(InitTopLevelExpr const& kind, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            _values.insert_or_assign(kind.binding, value);
            if (_ownVariables.contains(kind.binding))
            {
                auto const variable = variableOf(kind.binding);
                _names[variable] = tree().binding(kind.binding).name;
                _state.locals.insert_or_assign(variable, value);
            }
            return unknown(expr.type);
        }

        TermId evaluate(LetExpr const& kind, Expr const& expr)
        {
            if (!kind.isMutable)
                _named.insert(&tree().expr(expr.children.front()));
            // For an argument with `mut`, the name stands for what is in its cell.
            auto const isCell = _tree == _own && _cells.contains(kind.local);
            auto const value = evaluate(isCell ? tree().expr(expr.children.front()).children.front()
                                               : expr.children.front());
            define(kind.local, kind.name, value);
            if (!kind.isMutable && _mode == Mode::Follow)
                defineFunction(kind.local, expr.children.front());
            return unknown(expr.type);
        }

        TermId evaluate(AssignExpr const& kind, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            if (auto const local = assignedBy(kind))
                _state.locals.insert_or_assign(*local, value);
            return unknown(expr.type);
        }

        TermId evaluate(ReadRefExpr const&, Expr const& expr)
        {
            auto const* const local = std::get_if<LocalExpr>(&tree().expr(expr.children.front()).kind);
            if (local != nullptr && _tree == _own && _cells.contains(local->local))
                if (auto const content = _state.locals.find(local->local); content != _state.locals.end())
                    return content->second;
            evaluateChildren(expr);
            return unknown(expr.type);
        }

        /// Finds the cells of arguments with `mut` that a block makes. Only calls may get them, and nothing
        /// keeps one: then what is in them changes only there.
        void findCells(Expr const& block)
        {
            for (auto const& [index, child]: std::views::enumerate(block.children))
            {
                auto const& part = tree().expr(child);
                auto const* const let = std::get_if<LetExpr>(&part.kind);
                if (let == nullptr || !let->name.empty()
                    || !std::holds_alternative<NewRefExpr>(tree().expr(part.children.front()).kind))
                    continue;
                auto uses = 0;
                auto allowed = 0;
                auto const isIt = [&](ExprId id) {
                    auto const* const local = std::get_if<LocalExpr>(&tree().expr(id).kind);
                    return local != nullptr && local->local == let->local;
                };
                for (auto const later: block.children | std::views::drop(index + 1))
                    visitBelow(later, [&](Expr const& expr) {
                        auto const isRead = std::holds_alternative<ReadRefExpr>(expr.kind);
                        auto const isCall = std::holds_alternative<CallDirectExpr>(expr.kind)
                                            || std::holds_alternative<CallIndirectExpr>(expr.kind);
                        auto const count = static_cast<int>(std::ranges::count_if(expr.children, isIt));
                        uses += count;
                        allowed += isRead || isCall ? count : 0;
                    });
                if (uses == allowed)
                    _cells.insert(let->local);
            }
        }

        TermId evaluate(BlockExpr const&, Expr const& expr)
        {
            if (_tree == _own)
                findCells(expr);
            auto value = std::optional<TermId> {};
            auto const outside = std::exchange(_lastNeed, std::nullopt);
            for (auto const& [index, child]: std::views::enumerate(expr.children))
            {
                auto const& part = tree().expr(child);
                if (std::ranges::contains(_provenByLoop, &part))
                    continue;
                if (isFor(part))
                    findChecksBehind(expr, static_cast<std::size_t>(index));
                // Only behind the last one, all of them are known.
                if (auto const mark = clauseOf(tree(), part);
                    _lastNeed && (!mark || tree().mark(*mark).kind != MarkKind::Requires))
                    _contradictions.push_back(*std::exchange(_lastNeed, std::nullopt));
                value = evaluate(child);
            }
            _lastNeed = outside;
            return value.value_or(terms().unknown(sortOf(expr.type)));
        }

        [[nodiscard]] static bool isFor(Expr const& expr)
        {
            return std::holds_alternative<ForRangeExpr>(expr.kind)
                   || std::holds_alternative<ForListExpr>(expr.kind)
                   || std::holds_alternative<ForSeqExpr>(expr.kind);
        }

        /// Finds the checks of each `invariant` that also has to hold behind a `for`.
        /// @param index The place of the loop in the block.
        void findChecksBehind(Expr const& block, std::size_t index)
        {
            auto& checks = _checksBehind[&tree().expr(block.children.at(index))];
            checks.clear();
            for (auto const child: block.children | std::views::drop(index + 1))
            {
                auto const& part = tree().expr(child);
                auto const mark = clauseOf(tree(), part);
                if (!mark || tree().mark(*mark).kind != MarkKind::Invariant)
                    break;
                checks.push_back(&part);
                _provenByLoop.insert(&part);
            }
        }

        TermId evaluate(ArithExpr const& kind, Expr const& expr)
        {
            auto const left = evaluate(expr.children.at(0));
            auto const right = evaluate(expr.children.at(1));
            if (isFloat(expr.type))
            {
                ask(expr, MarkKind::NotANumber, givesNumber(kind.op, expr.type, left, right));
                return computed(kind.op, expr.type, left, right);
            }
            if (!isWhole(expr.type))
            {
                for (auto const mark:
                     { MarkKind::DivisionByZero, MarkKind::NegativeExponent, MarkKind::Overflow })
                    ask(expr, mark, std::nullopt);
                return unknown(expr.type);
            }
            auto const zero = terms().number(0);
            auto const fits = [&](TermId value) {
                if (auto const* const limits = limitsOf(expr.type))
                    ask(expr, MarkKind::Overflow, isWithin(*limits, value));
                return value;
            };
            switch (kind.op)
            {
                case ArithOp::Add: return fits(terms().add(left, right));
                case ArithOp::Sub: return fits(terms().subtract(left, right));
                case ArithOp::Mul: return fits(terms().multiply(left, right));
                case ArithOp::Div:
                    ask(expr, MarkKind::DivisionByZero, terms().negation(terms().equal(right, zero)));
                    return fits(terms().quotient(left, right));
                case ArithOp::Mod:
                    ask(expr, MarkKind::DivisionByZero, terms().negation(terms().equal(right, zero)));
                    return terms().remainder(left, right);
                case ArithOp::Pow: break;
            }
            ask(expr, MarkKind::NegativeExponent, terms().atMost(zero, right));
            auto const& exponent = terms()[right];
            // For the solver, a high power of an unknown number is too hard anyway.
            auto const most = terms()[left].operation == Operation::Number ? 64 : 9;
            auto steps = 0;
            auto const* const end = exponent.text.data() + exponent.text.size();
            auto const [rest, error] = std::from_chars(exponent.text.data(), end, steps);
            auto const isKnown =
                exponent.operation == Operation::Number && rest == end && error == std::errc {};
            if (isKnown && steps >= 0 && steps <= most)
            {
                auto power = terms().number(1);
                for ([[maybe_unused]] auto const step: std::views::iota(0, steps))
                    power = terms().multiply(power, left);
                return fits(power);
            }
            ask(expr, MarkKind::Overflow, std::nullopt);
            return unknown(expr.type);
        }

        TermId evaluate(NegateExpr const&, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            if (isFloat(expr.type))
                return terms().theory("fp.neg", sortOf(expr.type), { value });
            if (!isWhole(expr.type))
                return unknown(expr.type);
            auto const negated = terms().subtract(terms().number(0), value);
            if (auto const* const limits = limitsOf(expr.type))
                ask(expr, MarkKind::Overflow, isWithin(*limits, negated));
            return negated;
        }

        /// @return Whether an expression is written `[]`.
        [[nodiscard]] bool isEmptyList(ExprId id) const
        {
            auto const& expr = tree().expr(id);
            return std::holds_alternative<ListExpr>(expr.kind) && expr.children.empty();
        }

        TermId evaluate(CompareExpr const& kind, Expr const& expr)
        {
            auto const left = evaluate(expr.children.at(0));
            auto const right = evaluate(expr.children.at(1));
            auto const type = tree().expr(expr.children.at(0)).type;
            if (kind.op == CompareOp::Eq || kind.op == CompareOp::Ne)
            {
                auto const areEqual = [&] {
                    if (isEmptyList(expr.children.at(1)))
                        return terms().equal(lengthOf(left), terms().number(0));
                    if (isEmptyList(expr.children.at(0)))
                        return terms().equal(lengthOf(right), terms().number(0));
                    // 0.0 and -0.0 are two values, but equal.
                    if (isFloat(type))
                        return test("fp.eq", { left, right });
                    return isEqualIfSame(type) ? terms().equal(left, right) : terms().unknown(Sort::Truth);
                }();
                return kind.op == CompareOp::Eq ? areEqual : terms().negation(areEqual);
            }
            if (isFloat(type))
            {
                auto const isTurned = kind.op == CompareOp::Gt || kind.op == CompareOp::Ge;
                auto const isStrict = kind.op == CompareOp::Lt || kind.op == CompareOp::Gt;
                return test(isStrict ? "fp.lt" : "fp.leq",
                            isTurned ? std::vector { right, left } : std::vector { left, right });
            }
            if (!isWhole(type))
                return terms().unknown(Sort::Truth);
            switch (kind.op)
            {
                case CompareOp::Lt: return terms().less(left, right);
                case CompareOp::Le: return terms().atMost(left, right);
                case CompareOp::Gt: return terms().less(right, left);
                default: return terms().atMost(right, left);
            }
        }

        TermId evaluate(AndExpr const&, Expr const& expr)
        {
            return choose(
                evaluate(expr.children.at(0)),
                [&] { return evaluate(expr.children.at(1)); },
                [&] { return terms().truth(false); });
        }

        TermId evaluate(OrExpr const&, Expr const& expr)
        {
            return choose(
                evaluate(expr.children.at(0)),
                [&] { return terms().truth(true); },
                [&] { return evaluate(expr.children.at(1)); });
        }

        TermId evaluate(NotExpr const&, Expr const& expr)
        {
            return terms().negation(evaluate(expr.children.front()));
        }

        TermId evaluate(ConvertExpr const&, Expr const& expr)
        {
            auto const value = evaluate(expr.children.front());
            auto const from = tree().expr(expr.children.front()).type;
            if (isFloat(from) && isWhole(expr.type))
            {
                auto const* const limits = limitsOf(expr.type);
                ask(expr,
                    MarkKind::Narrowing,
                    limits == nullptr ? terms().negation(isInfinite(value)) : fits(value, from, *limits));
                return unknown(expr.type);
            }
            if (isWhole(from) && isFloat(expr.type))
                return toFloat(value, from, expr.type);
            if (isFloat(from) && isFloat(expr.type))
                return sortOf(from) == sortOf(expr.type)
                           ? value
                           : terms().theory(sortOf(expr.type) == Sort::Float32 ? "(_ to_fp 8 24) RNE"
                                                                               : "(_ to_fp 11 53) RNE",
                                            sortOf(expr.type),
                                            { value });
            if (!isWhole(expr.type) || !isWhole(from))
            {
                ask(expr, MarkKind::Narrowing, std::nullopt);
                return unknown(expr.type);
            }
            if (auto const* const limits = limitsOf(expr.type))
                ask(expr, MarkKind::Narrowing, isWithin(*limits, value));
            return value;
        }

        TermId evaluate(IndexExpr const&, Expr const& expr)
        {
            auto const list = evaluate(expr.children.at(0));
            auto const index = evaluate(expr.children.at(1));
            ask(expr, MarkKind::Index, isIndexOf(index, list));
            return elementOf(list, index, expr.type);
        }

        TermId evaluate(IfExpr const&, Expr const& expr)
        {
            if (auto const mark = clauseOf(tree(), expr))
                return evaluateClause(*mark, expr);
            return choose(
                evaluate(expr.children.at(0)),
                [&] { return evaluate(expr.children.at(1)); },
                [&] { return evaluate(expr.children.at(2)); });
        }

        /// Evaluates the check of a clause.
        TermId evaluateClause(MarkId mark, Expr const& expr)
        {
            auto const isOutside = !std::exchange(_isInCondition, true);
            auto const condition = evaluate(expr.children.front());
            if (isOutside)
                _isInCondition = false;
            auto const kind = tree().mark(mark).kind;
            if (kind == MarkKind::Decreases)
            {
                // The questions about it stand where it has to be smaller.
                _neededMarks.insert(mark);
                if (_loopMeasures.contains(mark) || _running.empty())
                    return unknown(expr.type);
                auto& running = _running.back();
                running.measure.push_back(recall(tree().expr(expr.children.front()).children.front()));
                running.mark = running.mark.value_or(mark);
                if (running.usedBefore)
                    askMeasure(mark, std::nullopt, std::exchange(running.usedBefore, std::nullopt));
                return unknown(expr.type);
            }
            if (kind == MarkKind::Requires || kind == MarkKind::Known)
            {
                // Who uses the function has to make sure of a `requires`, see askCaller().
                _neededMarks.insert(mark);
                assume(condition);
                // Inside of what a condition calls, the way there may be one that no program takes.
                if (kind == MarkKind::Requires && _mode == Mode::Follow && _depth == 0)
                    _lastNeed = Question { .kind = QuestionKind::Contradiction,
                                           .mark = mark,
                                           .path = _state.path,
                                           .claim = terms().truth(false),
                                           .place = {} };
            }
            else
            {
                askAbout(mark, condition, std::nullopt);
            }
            return unknown(expr.type);
        }

        TermId evaluate(MatchExpr const& kind, Expr const& expr)
        {
            return evaluateArms(kind.arms, evaluate(expr.children.front()), expr.type);
        }

        TermId evaluate(WhileExpr const&, Expr const& expr)
        {
            auto const& condition = tree().expr(expr.children.at(0));
            auto const invariants = checksIn(tree(), condition, MarkKind::Invariant);
            auto const measures = checksIn(tree(), condition, MarkKind::Decreases);
            for (auto const* const measure: measures)
                _loopMeasures.insert(*clauseOf(tree(), *measure));
            demand(invariants);
            // From here on, the names stand for the values in any round.
            forgetAssignedIn(expr.children);
            auto const start = _state;
            trust(invariants);
            auto goesOn = terms().truth(true);
            if (invariants.empty() && measures.empty())
                goesOn = evaluate(expr.children.at(0));
            else
                for (auto const child: condition.children | std::views::drop(invariants.size()))
                    goesOn = evaluate(child);
            auto const atEnd = _state;
            assume(goesOn);
            auto const measure = measured(measures);
            // The condition itself is behind the checks of its clauses.
            auto const test = invariants.empty() ? expr.children.at(0) : condition.children.back();
            auto const isGuessed = measures.empty() && _mode == Mode::Follow;
            auto const distances = isGuessed ? distancesIn(test) : std::vector<TermId> {};
            auto const repetition = _result.repetitions.size();
            if (isGuessed)
                _result.repetitions.push_back(
                    { .functions = {},
                      .loop = expr.range,
                      .guesses = std::vector<std::vector<Question>>(distances.size()) });
            evaluateRound(expr.children.at(1), [&] {
                if (isGuessed)
                    askGuesses(repetition, distances, distancesIn(test));
                if (!measures.empty())
                    askMeasure(*clauseOf(tree(), *measures.front()),
                               isSmaller(measured(measures), measure),
                               std::nullopt);
                demand(invariants);
            });
            _state = atEnd;
            assume(terms().negation(goesOn));
            if (hasBreak(expr.children.at(1)))
            {
                _state = start;
                forgetAssignedIn(expr.children);
            }
            return unknown(expr.type);
        }

        /// Evaluates the body of a loop.
        /// @param next Looks at what has to hold in front of the next round.
        void evaluateRound(ExprId body, std::function<void()> const& next)
        {
            _loops.push_back(next);
            evaluate(body);
            next();
            _loops.pop_back();
        }

        /// The element or number of a round, and whether there is such a round.
        struct Round
        {
            TermId value {};
            TermId isThere {};
        };

        /// Evaluates the body of a `for`.
        /// @param first The first round.
        /// @param next The round behind one with a value.
        /// @param any Any round.
        TermId evaluateRounds(LocalId local,
                              std::string const& name,
                              ExprId body,
                              Expr const& expr,
                              Round const& first,
                              std::function<Round(TermId)> const& next,
                              std::function<Round()> const& any)
        {
            auto const invariants = checksIn(tree(), tree().expr(body), MarkKind::Invariant);
            auto const demandFor = [&](Round const& round) {
                if (invariants.empty())
                    return;
                auto const before = _state;
                define(local, name, round.value);
                assume(round.isThere);
                demand(invariants);
                _state = before;
            };
            // What also has to hold behind the last round has to hold behind each one, and if there is none.
            auto const behind = _checksBehind[&expr];
            // The program looks at that only behind the loop, so it is not known in the first round.
            auto const inFront = _state;
            demand(behind);
            _state = inFront;
            demandFor(first);
            forgetAssignedIn({ &body, 1 });
            auto const start = _state;
            auto const round = any();
            define(local, name, round.value);
            assume(round.isThere);
            trust(invariants);
            evaluateRound(body, [&] {
                auto const atEnd = _state;
                demand(behind);
                _state = atEnd;
                demandFor(next(round.value));
            });
            _state = start;
            forgetAssignedIn({ &body, 1 });
            trust(behind);
            return unknown(expr.type);
        }

        TermId evaluate(ForRangeExpr const& kind, Expr const& expr)
        {
            auto const first = evaluate(expr.children.at(0));
            auto const step = evaluate(expr.children.at(1));
            auto const last = evaluate(expr.children.at(2));
            auto const zero = terms().number(0);
            auto const type = tree().expr(expr.children.at(0)).type;
            auto const isInRange = [&](TermId value) {
                auto const isBehind = [&](TermId bound) {
                    return terms().atMost(bound, value);
                };
                auto const isInFrontOf = [&](TermId bound) {
                    return terms().atMost(value, bound);
                };
                auto const isUpward = terms().both(isBehind(first), isInFrontOf(last));
                auto const isDownward = terms().both(isBehind(last), isInFrontOf(first));
                return terms().either(terms().both(terms().less(zero, step), isUpward),
                                      terms().both(terms().less(step, zero), isDownward));
            };
            auto const next = [&](TermId value) {
                auto const following = terms().add(value, step);
                return Round { .value = following, .isThere = isInRange(following) };
            };
            auto const any = [&] {
                auto const value = unknown(type, kind.name);
                return Round { .value = value, .isThere = isInRange(value) };
            };
            return evaluateRounds(kind.local,
                                  kind.name,
                                  expr.children.at(3),
                                  expr,
                                  { .value = first, .isThere = isInRange(first) },
                                  next,
                                  any);
        }

        [[nodiscard]] TypeId elementTypeOf(TypeId type) const
        {
            auto const& kind = tree().types()[type];
            if (auto const* const list = std::get_if<ListType>(&kind))
                return list->element;
            auto const* const sequence = std::get_if<SeqType>(&kind);
            return sequence == nullptr ? type : sequence->element;
        }

        TermId evaluate(ForListExpr const& kind, Expr const& expr)
        {
            auto const list = evaluate(expr.children.at(0));
            auto const type = elementTypeOf(tree().expr(expr.children.at(0)).type);
            // Each round has the element at some index.
            auto const anyRound = [&] {
                auto const index = terms().unknown(Sort::Integer);
                auto const value = elementOf(list, index, type);
                terms().call(value, kind.name);
                return Round { .value = value, .isThere = isIndexOf(index, list) };
            };
            return evaluateRounds(
                kind.local,
                kind.name,
                expr.children.at(1),
                expr,
                anyRound(),
                [&](TermId) { return anyRound(); },
                anyRound);
        }

        TermId evaluate(ForSeqExpr const& kind, Expr const& expr)
        {
            evaluate(expr.children.at(0));
            auto const type = elementTypeOf(tree().expr(expr.children.at(0)).type);
            auto const always = terms().truth(true);
            auto const anyRound = [&] {
                return Round { .value = unknown(type, kind.name), .isThere = always };
            };
            return evaluateRounds(
                kind.local,
                kind.name,
                expr.children.at(1),
                expr,
                anyRound(),
                [&](TermId) { return anyRound(); },
                anyRound);
        }

        TermId evaluate(BreakExpr const&, Expr const& expr)
        {
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(ContinueExpr const&, Expr const& expr)
        {
            if (!_loops.empty())
                _loops.back()();
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(ExitWithExpr const&, Expr const& expr)
        {
            evaluateChildren(expr);
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(UnreachableExpr const&, Expr const& expr)
        {
            ask(expr, tree().mark(expr.marks.front()).kind, terms().truth(false));
            leave();
            return unknown(expr.type);
        }

        TermId evaluate(TryWithExpr const& kind, Expr const& expr)
        {
            auto const start = _state;
            evaluate(expr.children.front());
            // The body can have been left at any place.
            _state = start;
            forgetAssignedIn(expr.children);
            auto const before = _state;
            evaluateArms(kind.arms, unknown(kind.catches), expr.type);
            _state = before;
            for (auto const& arm: kind.arms)
                forgetAssignedIn({ &arm.body, 1 });
            return unknown(expr.type);
        }

        TermId evaluate(TryFinallyExpr const&, Expr const& expr)
        {
            auto const start = _state;
            auto const value = evaluate(expr.children.at(0));
            auto const afterBody = std::exchange(_state, start);
            // It also runs if a check in the body has failed, or after Ctrl-C at any place there.
            forgetAssignedIn({ &expr.children.at(0), 1 });
            evaluate(expr.children.at(1));
            _state = afterBody;
            forgetAssignedIn({ &expr.children.at(1), 1 });
            return value;
        }

        TermId evaluate(LambdaExpr const& kind, Expr const& expr)
        {
            auto const given = std::exchange(_given, std::nullopt);
            // Only a call looks into it, see callForall().
            if (_mode == Mode::Recall)
                return unknown(expr.type);
            useWithoutName(
                kind, expr, given && given->parameter == 0 ? std::optional { given->value } : std::nullopt);
            _running.push_back({ .group = {},
                                 .locals = std::exchange(_namesOfNext, {}),
                                 .measure = {},
                                 .mark = {},
                                 .usedBefore = {} });
            aside([&] {
                forgetVariables();
                bind(kind.params);
                if (given && given->parameter < kind.params.size()
                    && terms()[given->value].sort == sortOf(kind.params[given->parameter].type))
                {
                    auto const& param = kind.params[given->parameter];
                    terms().call(given->value, param.name);
                    _state.locals.insert_or_assign(param.local, given->value);
                }
                if (!_running.back().locals.empty())
                    guessMeasure(
                        _running.back(), std::exchange(_nameOfNext, {}), kind.params, expr.children.front());
                evaluate(expr.children.front());
            });
            _running.pop_back();
            return unknown(expr.type);
        }

        TermId evaluate(LetRecExpr const& kind, Expr const& expr)
        {
            for (auto const child: expr.children)
                _named.insert(&tree().expr(child));
            for (auto const& [name, child]: std::views::zip(kind.names, expr.children))
                if (_mode == Mode::Follow)
                    defineFunction(name.local, child);
            for (auto const& [index, name]: std::views::enumerate(kind.names))
                define(
                    name.local,
                    name.name,
                    unknown(tree().expr(expr.children.at(static_cast<std::size_t>(index))).type, name.name));
            auto locals = std::set<LocalId> {};
            for (auto const& name: kind.names)
                locals.insert(name.local);
            for (auto const& [name, child]: std::views::zip(kind.names, expr.children))
            {
                if (_mode == Mode::Follow)
                {
                    _namesOfNext = locals;
                    _nameOfNext = name.name;
                }
                evaluate(child);
            }
            return unknown(expr.type);
        }

        TermId evaluate(LazyExpr const&, Expr const& expr)
        {
            aside([&] {
                forgetVariables();
                evaluate(expr.children.front());
            });
            return unknown(expr.type);
        }

        TermId evaluate(SeqExpr const&, Expr const& expr)
        {
            aside([&] {
                forgetVariables();
                evaluate(expr.children.front());
            });
            return unknown(expr.type);
        }

        TermId evaluate(CommandExpr const& kind, Expr const& expr)
        {
            for (auto const operand: operandsOf(kind))
                evaluate(operand);
            return unknown(expr.type);
        }

        /// @return A value whose parts are the children.
        TermId madeOfParts(Expr const& expr, std::function<std::string(std::size_t)> const& nameOf)
        {
            auto const parts = evaluateChildren(expr);
            return madeOf(expr.type, expr.children, parts, [&](TermId value) {
                auto fact = terms().truth(true);
                for (auto const& [index, part]: std::views::enumerate(parts))
                {
                    auto const at = static_cast<std::size_t>(index);
                    auto const type = tree().expr(expr.children.at(at)).type;
                    fact = terms().both(fact, terms().equal(partOf(value, nameOf(at), type), part));
                }
                return fact;
            });
        }

        TermId evaluate(TupleExpr const&, Expr const& expr)
        {
            return madeOfParts(expr, [](std::size_t index) { return std::format("part.{}", index); });
        }

        TermId evaluate(RecordExpr const& kind, Expr const& expr)
        {
            return madeOfParts(expr, [&](std::size_t index) { return "field." + kind.fields.at(index); });
        }

        /// @return The fields of a record type without parameters; nothing for others.
        [[nodiscard]] RecordDecl const* fieldsOf(TypeId type) const
        {
            auto const* const named = std::get_if<NamedType>(&tree().types()[type]);
            if (named == nullptr || !named->arguments.empty())
                return nullptr;
            for (auto const declarations: { tree().typeDecls(), tree().usedTypes() })
                for (auto const& declaration: declarations)
                    if (declaration.module == named->module && declaration.name == named->name)
                        return std::get_if<RecordDecl>(&declaration.definition);
            return nullptr;
        }

        TermId evaluate(UpdateRecordExpr const& kind, Expr const& expr)
        {
            auto const parts = evaluateChildren(expr);
            auto const* const record = fieldsOf(expr.type);
            return madeOf(expr.type, expr.children, parts, [&](TermId value) {
                auto fact = terms().truth(true);
                for (auto const& [index, name]: std::views::enumerate(kind.fields))
                {
                    auto const part = static_cast<std::size_t>(index) + 1;
                    auto const type = tree().expr(expr.children.at(part)).type;
                    fact = terms().both(fact,
                                        terms().equal(partOf(value, "field." + name, type), parts.at(part)));
                }
                if (record != nullptr)
                    for (auto const& field: record->fields)
                        if (!std::ranges::contains(kind.fields, field.name))
                            fact = terms().both(
                                fact,
                                terms().equal(partOf(value, "field." + field.name, field.type),
                                              partOf(parts.front(), "field." + field.name, field.type)));
                return fact;
            });
        }

        TermId evaluate(FieldExpr const& kind, Expr const& expr)
        {
            auto const whole = evaluate(expr.children.front());
            auto const part = partOf(whole, "field." + kind.name, expr.type);
            auto const type = tree().expr(expr.children.front()).type;
            assume(known(type, "", whole));
            assume(known(type, "." + kind.name, part));
            return part;
        }

        /// @param part What the condition is about: empty for a whole value of the type, else a field or the
        /// part of a
        ///             case, with a dot in front.
        /// @return What the condition in the type of a value says about it. Whoever has made the value has
        /// checked that.
        [[nodiscard]] TermId known(TypeId type, std::string_view part, TermId value)
        {
            auto const* const named = std::get_if<NamedType>(&tree().types()[type]);
            // What is looked at again belongs to a condition, which must not count on itself.
            // The condition of a whole generic value is generic, too; that of a part never is.
            auto const isGeneric = named != nullptr && part.empty() && !named->arguments.empty();
            if (named == nullptr || isGeneric || _mode == Mode::Recall || _tree != _own)
                return terms().truth(true);
            auto const module = _modules.find(named->module);
            auto const isOther =
                module != _modules.end() && module->second != nullptr && module->second != _own;
            auto const* const home = isOther ? module->second : _own;
            auto const name = conditionName(named->name + std::string { part });
            auto const bindings = home->bindings();
            auto const binding = std::ranges::find(bindings, name, &Binding::name);
            if (binding == bindings.end())
                return terms().truth(true);
            // What stands in front of a type can be called by its condition, with a value that does not
            // fulfil it.
            if (!isOther && std::cmp_greater_equal(binding - bindings.begin(), _current))
                return terms().truth(true);
            auto const* const function = std::get_if<Function>(&binding->definition);
            // One that depends on values says nothing here, where nobody knows them.
            if (function == nullptr || function->params.size() != 1 || _depth >= MaxDepth)
                return terms().truth(true);
            auto const callee = Callee { .tree = home,
                                         .params = function->params,
                                         .body = function->body,
                                         .isTransparent = true,
                                         .group = {},
                                         .local = {} };
            auto const fact = insideOf(callee, { &value, 1 }, home->expr(function->body).type);
            return terms()[fact].sort == Sort::Truth ? fact : terms().truth(true);
        }

        TermId evaluate(ListExpr const&, Expr const& expr)
        {
            auto const elements = evaluateChildren(expr);
            auto const result = madeOf(expr.type, expr.children, elements, [&](TermId list) {
                auto fact =
                    terms().equal(lengthOf(list), terms().number(static_cast<std::int64_t>(elements.size())));
                for (auto const& [index, element]: std::views::enumerate(elements))
                    fact = terms().both(
                        fact,
                        terms().equal(elementOf(list, terms().number(index), elementTypeOf(expr.type)),
                                      element));
                return fact;
            });
            _lists.noteLiteral(result, elements, arePossible(expr.children, elements));
            return result;
        }

        TermId evaluate(CaseExpr const& kind, Expr const& expr)
        {
            if (kind.name == "::")
            {
                auto const parts = evaluateChildren(expr);
                auto const result = madeOf(expr.type, expr.children, parts, [&](TermId list) {
                    auto const head = elementOf(list, terms().number(0), elementTypeOf(expr.type));
                    auto const length = terms().add(lengthOf(parts.at(1)), terms().number(1));
                    return terms().both(terms().equal(lengthOf(list), length),
                                        terms().both(terms().equal(head, parts.at(0)),
                                                     terms().equal(_lists.tail(list), parts.at(1))));
                });
                _lists.noteCons(result, parts.at(0), parts.at(1), arePossible(expr.children, parts));
                return result;
            }
            auto const value = madeOfParts(
                expr, [&](std::size_t index) { return std::format("case.{}.{}", kind.name, index); });
            terms().always(value, isCase(value, kind.name));
            return value;
        }

        TermId evaluate(CallDirectExpr const& kind, Expr const& expr)
        {
            auto const* const builtin = std::get_if<BuiltinRef>(&kind.target);
            auto const arguments =
                builtin == nullptr ? evaluateChildren(expr) : argumentsOf(expr, builtin->name);
            if (builtin == nullptr)
            {
                askAboutModule(kind.target, expr.range);
                auto const callee = calleeOf(kind.target);
                return callee ? call(*callee, arguments, expr) : unknown(expr.type);
            }
            if (auto const meaning = meaningOf(builtin->name); meaning != nullptr)
                if (auto const value = (this->*meaning)(expr, arguments))
                    return *value;
            for (auto const mark: expr.marks)
            {
                auto const asked = tree().mark(mark).kind;
                // A function for all kinds of numbers has the marks of all. A whole number always is one, and
                // a float that is too large becomes infinite.
                auto const isSure = (asked == MarkKind::NotANumber && isWhole(expr.type))
                                    || (asked == MarkKind::Overflow && isFloat(expr.type));
                ask(expr, asked, isSure ? std::optional { terms().truth(true) } : std::nullopt);
            }
            return unknown(expr.type);
        }

        // }}}
        // {{{ Built-in functions

        /// Evaluates the arguments of a built-in function. A `fun` among them knows which values it gets.
        [[nodiscard]] std::vector<TermId> argumentsOf(Expr const& expr, std::string_view name)
        {
            auto const calls = std::span { ElementCalls };
            auto const row = std::ranges::find(calls, name, &ElementCall::name);
            if (row == calls.end() || expr.children.size() <= std::max(row->function, row->list)
                || !std::holds_alternative<LambdaExpr>(tree().expr(expr.children[row->function]).kind))
                return evaluateChildren(expr);
            // The function is called when all others are there. To evaluate it changes nothing.
            auto values = std::vector<TermId>(expr.children.size());
            for (auto const& [index, child]: std::views::enumerate(expr.children))
                if (std::cmp_not_equal(index, row->function))
                    values[static_cast<std::size_t>(index)] = evaluate(child);
            auto const list = values[row->list];
            auto const index = terms().unknown(Sort::Integer);
            auto const type = elementTypeOf(tree().expr(expr.children[row->list]).type);
            aside([&] {
                assume(isIndexOf(index, list));
                _given = Given { .parameter = row->parameter, .value = elementOf(list, index, type) };
                values[row->function] = evaluate(expr.children[row->function]);
            });
            return values;
        }

        /// Says what a call gives; nothing if that is not known for these arguments.
        using Meaning = std::optional<TermId> (Walk::*)(Expr const&, std::span<TermId const>);

        std::optional<TermId> callExit(Expr const& expr, std::span<TermId const>)
        {
            leave();
            return unknown(expr.type);
        }

        std::optional<TermId> callNot(Expr const&, std::span<TermId const> arguments)
        {
            return terms().negation(arguments[0]);
        }

        std::optional<TermId> callLength(Expr const& expr, std::span<TermId const> arguments)
        {
            // The function gives it, so it fits in the type.
            return ofMemory(withLimits(expr.type, lengthOf(arguments[0])));
        }

        /// The length of a text, in bytes or larger units, or of a buffer.
        template <auto& Name>
        std::optional<TermId> callTextLength(Expr const& expr, std::span<TermId const> arguments)
        {
            auto const length = partOf(arguments[0], Name, expr.type);
            terms().always(length, terms().atMost(terms().number(0), length));
            return ofMemory(length);
        }

        /// @param length How long something is that the program has at this place.
        /// @return The same. It has a limit, unless a condition only speaks of it, which may never be
        /// computed.
        TermId ofMemory(TermId length)
        {
            if (_mode == Mode::Follow && !_isInCondition)
                assume(terms().atMost(length, terms().number(MaxLength)));
            return length;
        }

        std::optional<TermId> callIsEmpty(Expr const&, std::span<TermId const> arguments)
        {
            return terms().equal(lengthOf(arguments[0]), terms().number(0));
        }

        std::optional<TermId> callAppend(Expr const& expr, std::span<TermId const> arguments)
        {
            auto const result = made(expr.type, [&](TermId list) {
                return terms().equal(lengthOf(list),
                                     terms().add(lengthOf(arguments[0]), lengthOf(arguments[1])));
            });
            _lists.noteAppend(result, arguments[0], arguments[1]);
            return result;
        }

        std::optional<TermId> callForall(Expr const& expr, std::span<TermId const> arguments)
        {
            auto const& function = tree().expr(expr.children.front());
            auto const* const lambda = std::get_if<LambdaExpr>(&function.kind);
            if (lambda == nullptr || lambda->params.size() != 1 || arguments.size() != 2
                || !isPlain(tree(), function.children.front()))
                return std::nullopt;
            auto const& param = lambda->params.front();
            auto const before = _state;
            _state.path = terms().truth(true);
            auto const condition = _lists.condition(sortOf(param.type), [&](TermId element) {
                _state.locals.insert_or_assign(param.local, element);
                return recall(function.children.front());
            });
            _state = before;
            if (!condition)
                return std::nullopt;
            return _lists.all(*condition, arguments[1]);
        }

        std::optional<TermId> callMin(Expr const& expr, std::span<TermId const> arguments)
        {
            if (!isWhole(expr.type))
                return std::nullopt;
            return terms().choose(terms().less(arguments[1], arguments[0]), arguments[1], arguments[0]);
        }

        std::optional<TermId> callMax(Expr const& expr, std::span<TermId const> arguments)
        {
            if (!isWhole(expr.type))
                return std::nullopt;
            return terms().choose(terms().less(arguments[0], arguments[1]), arguments[1], arguments[0]);
        }

        std::optional<TermId> callAbs(Expr const& expr, std::span<TermId const> arguments)
        {
            if (!isWhole(expr.type))
            {
                if (!isFloat(expr.type))
                    return std::nullopt;
                // A float has no limits that it can break.
                ask(expr, MarkKind::Overflow, terms().truth(true));
                return terms().theory("fp.abs", sortOf(expr.type), { arguments[0] });
            }
            auto const zero = terms().number(0);
            auto const value = terms().choose(
                terms().less(arguments[0], zero), terms().subtract(zero, arguments[0]), arguments[0]);
            if (auto const* const limits = limitsOf(expr.type))
                ask(expr, MarkKind::Overflow, isWithin(*limits, value));
            return value;
        }

        /// @return What says it for a function of the library; null if nobody knows that one.
        [[nodiscard]] static Meaning meaningOf(std::string_view name)
        {
            struct Row
            {
                std::string_view name;
                Meaning meaning;
            };

            static constexpr auto Rows = std::to_array<Row>({
                { .name = "abs", .meaning = &Walk::callAbs },
                { .name = "append", .meaning = &Walk::callAppend },
                { .name = "distinct", .meaning = &Walk::callPart },
                { .name = "drop", .meaning = &Walk::callPart },
                { .name = "exit", .meaning = &Walk::callExit },
                { .name = "filter", .meaning = &Walk::callFilter },
                { .name = "forall", .meaning = &Walk::callForall },
                { .name = "isEmpty", .meaning = &Walk::callIsEmpty },
                { .name = "length", .meaning = &Walk::callLength },
                // A change gives the variable a new value, whose length is another one.
                { .name = "Buffer.length", .meaning = &Walk::callTextLength<LengthOfBuffer> },
                { .name = "byte_length", .meaning = &Walk::callTextLength<BytesOfText> },
                { .name = "codepoint_length", .meaning = &Walk::callTextLength<CodepointsOfText> },
                { .name = "grapheme_length", .meaning = &Walk::callTextLength<GraphemesOfText> },
                { .name = "map", .meaning = &Walk::callMap },
                { .name = "Thread.map", .meaning = &Walk::callMap },
                { .name = "max", .meaning = &Walk::callMax },
                { .name = "min", .meaning = &Walk::callMin },
                { .name = "not", .meaning = &Walk::callNot },
                { .name = "range", .meaning = &Walk::callRange },
                { .name = "reverse", .meaning = &Walk::callReordered },
                { .name = "sort", .meaning = &Walk::callReordered },
                { .name = "sortBy", .meaning = &Walk::callReordered },
                { .name = "take", .meaning = &Walk::callPart },
                { .name = "turned", .meaning = &Walk::callReordered },
                { .name = "Size.fromBytes", .meaning = &Walk::callUnits<1> },
                { .name = "Size.fromKB", .meaning = &Walk::callUnits<1024> },
                { .name = "Size.fromMB", .meaning = &Walk::callUnits<1024 * 1024> },
                { .name = "Size.fromGB", .meaning = &Walk::callUnits<1024 * 1024 * 1024> },
                { .name = "Size.fromTB", .meaning = &Walk::callUnits<1024LL * 1024 * 1024 * 1024> },
                { .name = "TimeSpan.fromMilliseconds", .meaning = &Walk::callUnits<1> },
                { .name = "TimeSpan.fromSeconds", .meaning = &Walk::callUnits<1000> },
                { .name = "TimeSpan.fromMinutes", .meaning = &Walk::callUnits<60 * 1000> },
                { .name = "TimeSpan.fromHours", .meaning = &Walk::callUnits<60 * 60 * 1000> },
                { .name = "TimeSpan.fromDays", .meaning = &Walk::callUnits<24 * 60 * 60 * 1000> },
            });
            auto const rows = std::span { Rows };
            auto const row = std::ranges::find(rows, name, &Row::name);
            return row == rows.end() ? nullptr : row->meaning;
        }

        // }}}

        /// What evaluating something is for.
        enum class Mode : uint8_t
        {
            Follow, ///< The program does it here.
            Recall, ///< See recall().
        };

        Tree const* _tree;                  ///< See tree().
        Tree const* _own = _tree;           ///< The one that all questions are about.
        Modules const& _modules;            ///< The others.
        Mode _mode = Mode::Follow;          ///< What is being done.
        static constexpr auto MaxDepth = 8; ///< How many functions insideOf() looks into, one in another.
        bool _isInCondition = false;        ///< Whether the condition of a clause is being evaluated.
        int _depth = 0;                     ///< In how many it is.
        Questions _result;                  ///< What is given back in the end.
        Lists _lists { _result.terms };     ///< The lists among the values.
        std::map<TermId, Origin> _origins;  ///< Where the elements of some lists come from.
        std::set<TermId> _known;            ///< The elements of these of which that has been said.

        /// A value that the next `fun` gets.
        struct Given
        {
            std::size_t parameter = 0; ///< As which parameter.
            TermId value {};
        };

        std::optional<Given> _given;
        std::set<BindingId> _ownVariables; ///< See findOwnVariables().
        /// Those found so far. Those without a mark are about conditions in other files.
        std::map<std::optional<MarkId>, std::vector<Question>> _questions;
        std::set<MarkId> _neededMarks;         ///< Those of each `requires`.
        std::optional<Question> _lastNeed;     ///< About the last `requires` so far, if it can be asked for.
        std::vector<Question> _contradictions; ///< See QuestionKind::Contradiction.
        /// The place of the function that is being looked at among all bindings. The top-level code can only
        /// be reached by itself.
        std::ptrdiff_t _current = std::numeric_limits<std::ptrdiff_t>::max();
        std::vector<Running> _running;  ///< The functions around this place, the outermost first.
        std::set<LocalId> _namesOfNext; ///< Running::locals for the lambda that comes next.
        std::string _nameOfNext;        ///< The name of that one.
        /// The functions that are noted in Questions::repetitions, by the group, or for local ones by
        /// the function around them and their names.
        std::map<std::pair<BindingId, std::set<LocalId>>, std::size_t> _guessed;
        std::set<MarkId> _loopMeasures;       ///< The marks of each `decreases` of a loop.
        std::map<LocalId, Callee> _functions; ///< The locals that are a `fun`.
        std::set<Expr const*> _named;         ///< Each `fun` that is the value of such a local.
        /// For a `for`, the checks behind it.
        std::map<Expr const*, std::vector<Expr const*>> _checksBehind;
        std::set<Expr const*> _provenByLoop;       ///< All of these.
        std::vector<std::function<void()>> _loops; ///< For the loops around, what evaluateRound() was given.
        State _state;
        std::set<LocalId> _cells; ///< The cells of arguments with `mut`; State::locals has what is in them.
        std::map<LocalId, TermId> _before; ///< What was in each in front of its call.
        std::vector<std::optional<TermId>>
            _contents;                         ///< For the call at hand, what is in each argument with `mut`.
        std::vector<TermId> _globals;          ///< The top-level values, as functions see them.
        std::map<BindingId, TermId> _values;   ///< The same for the top-level code, once they are there.
        std::map<LocalId, std::string> _names; ///< What the program calls its locals.
        std::map<std::string, std::int64_t> _cases; ///< A number for each case of a union.
        std::map<std::string, std::size_t> _texts;  ///< A number for each text in the program.
    };
} // namespace

Questions questionsAbout(Tree const& tree, Modules const& modules)
{
    return Walk { tree, modules }.run();
}

} // namespace endo::verifier
