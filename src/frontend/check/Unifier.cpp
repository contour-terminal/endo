// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/Unifier.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::Primitive;
    using typedtree::TypeId;

    /// So many pairs are made equal before it is remembered which of them are done.
    constexpr auto PairsWithoutMemory = std::size_t { 64 };

    /// The most parts and levels of a type that a program can use.
    constexpr auto MaxTypeSize = TermSize { .parts = 10'000, .depth = 256 };

    constexpr auto NumberLimits = std::to_array<std::pair<TypeLimit, NumberMask>>({
        { TypeLimit::Integer, FixedIntegers },
        { TypeLimit::Number, AllNumbers },
    });

    [[nodiscard]] NumberMask maskOf(Primitive primitive)
    {
        auto const numberClass = primitiveInfo(primitive).numberClass;
        return numberClass == typedtree::NumberClass::None ? NumberMask {}
                                                           : static_cast<NumberMask>(numberClass);
    }

    [[nodiscard]] uint32_t addUpToMax(uint32_t left, uint32_t right) noexcept
    {
        return right > std::numeric_limits<uint32_t>::max() - left ? std::numeric_limits<uint32_t>::max()
                                                                   : left + right;
    }

    [[nodiscard]] uint64_t pairKey(TermId left, TermId right) noexcept
    {
        constexpr auto Half = 32U;
        return (uint64_t { std::to_underlying(left) } << Half) | std::to_underlying(right);
    }

    [[nodiscard]] std::unexpected<UnifyError> failed(UnifyError::Kind kind, TermId culprit = {})
    {
        return std::unexpected { UnifyError { .kind = kind, .limit = {}, .culprit = culprit } };
    }

    /// Gives the kind of term that a type of the typed tree becomes.
    struct KindOf
    {
        TermKind operator()(typedtree::PrimitiveType const& /*type*/) const { return TermKind::Primitive; }

        TermKind operator()(typedtree::TypeVariable const& /*type*/) const { return TermKind::Variable; }

        TermKind operator()(typedtree::FunctionType const& /*type*/) const { return TermKind::Function; }

        TermKind operator()(typedtree::ListType const& /*type*/) const { return TermKind::List; }

        TermKind operator()(typedtree::OptionType const& /*type*/) const { return TermKind::Option; }

        TermKind operator()(typedtree::ResultType const& /*type*/) const { return TermKind::Result; }

        TermKind operator()(typedtree::TupleType const& /*type*/) const { return TermKind::Tuple; }

        TermKind operator()(typedtree::RefType const& /*type*/) const { return TermKind::Ref; }

        TermKind operator()(typedtree::LazyType const& /*type*/) const { return TermKind::Lazy; }

        TermKind operator()(typedtree::SeqType const& /*type*/) const { return TermKind::Seq; }

        TermKind operator()(typedtree::NamedType const& /*type*/) const { return TermKind::Named; }
    };
} // namespace

Unifier::Unifier(NamedTypeRule rule, TypeNaming naming):
    _rule { std::move(rule) }, _naming { std::move(naming) }
{
    for (auto const value: std::views::iota(0, std::to_underlying(Primitive::Unit) + 1))
        _primitives.push_back(
            add({ .kind = TermKind::Primitive, .primitive = static_cast<Primitive>(value), .parts = {} }));
    _any = add({ .kind = TermKind::Any, .parts = {} });
}

// {{{ Making types

TermId Unifier::add(Term term)
{
    constexpr auto OpenKinds =
        std::to_array<TermKind>({ TermKind::Variable, TermKind::Rigid, TermKind::Any });
    term.isClosed =
        !std::ranges::contains(OpenKinds, term.kind) && std::ranges::all_of(term.parts, [&](TermId part) {
            return _terms[index(resolve(part))].isClosed;
        });
    if (term.isClosed)
        term.size = sizeFrom(term, {});
    _terms.push_back(std::move(term));
    return TermId { static_cast<uint32_t>(_terms.size() - 1) };
}

TermId Unifier::variable(uint32_t level, NumberMask numbers, LimitSet limits)
{
    _variables.push_back({ .bound = {}, .level = level, .numbers = numbers, .limits = limits, .name = {} });
    auto const id = add(
        { .kind = TermKind::Variable, .detail = static_cast<uint32_t>(_variables.size() - 1), .parts = {} });
    if (numbers != 0 && level != GenericLevel)
        _numbers.push_back(id);
    return id;
}

TermId Unifier::rigid(uint32_t level, std::string name)
{
    _variables.push_back({ .bound = {}, .level = level, .numbers = 0, .limits = {}, .name = name });
    _rigidNames.insert(std::move(name));
    return add(
        { .kind = TermKind::Rigid, .detail = static_cast<uint32_t>(_variables.size() - 1), .parts = {} });
}

TermId Unifier::primitive(Primitive primitive) const
{
    return _primitives[std::to_underlying(primitive)];
}

TermId Unifier::make(TermKind kind, std::vector<TermId> parts)
{
    return add({ .kind = kind, .parts = std::move(parts) });
}

TermId Unifier::function(TermId parameter, TermId result, typedtree::Passing passing)
{
    return add({ .kind = TermKind::Function,
                 .detail = std::to_underlying(passing),
                 .parts = { parameter, result } });
}

typedtree::Passing Unifier::passingOf(TermId id) const
{
    return static_cast<typedtree::Passing>(_terms[index(resolve(id))].detail);
}

TermId Unifier::named(TypeName const& name, std::vector<TermId> arguments)
{
    auto const [entry, isNew] = _nameIndices.try_emplace(name, static_cast<uint32_t>(_names.size()));
    if (isNew)
        _names.push_back(name);
    return add({ .kind = TermKind::Named, .detail = entry->second, .parts = std::move(arguments) });
}

InferredScheme Unifier::import(Scheme const& scheme)
{
    auto result = InferredScheme {};
    for (auto const& limits: scheme.variables)
    {
        auto numbers = NumberMask { 0 };
        auto others = LimitSet {};
        for (auto const limit: limits)
        {
            auto const rows = std::span { NumberLimits };
            auto const row = std::ranges::find(rows, limit, &std::pair<TypeLimit, NumberMask>::first);
            if (row == rows.end())
                others = others | LimitSet { limit };
            else
                numbers = numbers == 0 ? row->second : static_cast<NumberMask>(numbers & row->second);
        }
        result.variables.push_back(variable(GenericLevel, numbers, others));
    }

    // The parts of a type have smaller ids than the type.
    auto copies = std::vector<TermId> {};
    for (auto const id: std::views::iota(std::size_t { 0 }, scheme.types.size()))
    {
        auto const& type = scheme.types[TypeId { static_cast<uint32_t>(id) }];
        auto parts = partsOf(type)
                     | std::views::transform([&](TypeId part) { return copies[std::to_underlying(part)]; })
                     | std::ranges::to<std::vector>();
        if (auto const* const primitiveType = std::get_if<typedtree::PrimitiveType>(&type))
            copies.push_back(primitive(primitiveType->primitive));
        else if (auto const* const variableType = std::get_if<typedtree::TypeVariable>(&type))
            copies.push_back(result.variables.at(variableType->index));
        else if (auto const* const namedType = std::get_if<typedtree::NamedType>(&type))
            copies.push_back(
                named({ .module = namedType->module, .name = namedType->name }, std::move(parts)));
        else if (auto const* const functionType = std::get_if<typedtree::FunctionType>(&type))
            copies.push_back(function(parts[0], parts[1], functionType->passing));
        else
            copies.push_back(make(std::visit(KindOf {}, type), std::move(parts)));
    }
    result.type = copies.at(std::to_underlying(scheme.type));
    return result;
}

// }}}
// {{{ Looking at types

TermId Unifier::resolve(TermId id) const
{
    while (_terms[index(id)].kind == TermKind::Variable)
    {
        auto const& bound = _variables[_terms[index(id)].detail].bound;
        if (!bound)
            break;
        id = *bound;
    }
    return id;
}

Primitive Unifier::primitiveOf(TermId id) const
{
    return _terms[index(resolve(id))].primitive;
}

bool Unifier::is(TermId id, Primitive primitive) const
{
    return resolve(id) == _primitives[std::to_underlying(primitive)];
}

bool Unifier::isNumber(TermId id) const
{
    auto const& term = _terms[index(resolve(id))];
    if (term.kind == TermKind::Variable)
        return _variables[term.detail].numbers != 0;
    return term.kind == TermKind::Primitive && maskOf(term.primitive) != 0;
}

TypeName const& Unifier::nameOf(TermId id) const
{
    return _names[_terms[index(resolve(id))].detail];
}

VariableState const& Unifier::state(TermId id) const
{
    return _variables[_terms[index(resolve(id))].detail];
}

bool Unifier::isGeneric(TermId id) const
{
    auto const what = kind(id);
    return (what == TermKind::Variable || what == TermKind::Rigid) && state(id).level == GenericLevel;
}

void Unifier::startVisit()
{
    ++_visit;
    _visits.resize(_terms.size(), 0);
}

bool Unifier::visit(TermId id)
{
    return std::exchange(_visits[index(id)], _visit) != _visit;
}

std::vector<TermId> Unifier::partsFirst(TermId id)
{
    return partsFirst(id, ClosedTypes::Enter);
}

std::vector<TermId> Unifier::partsFirst(TermId id, ClosedTypes closed)
{
    /// A type whose parts are being visited.
    struct Open
    {
        TermId id;        ///< The type.
        std::size_t next; ///< The number of parts that have been visited.
    };

    startVisit();
    auto result = std::vector<TermId> {};
    auto stack = std::vector<Open> { { .id = resolve(id), .next = 0 } };
    std::ignore = visit(stack.back().id);
    while (!stack.empty())
    {
        auto& [current, next] = stack.back();
        auto const& term = _terms[index(current)];
        auto const isWhole = term.isClosed && closed == ClosedTypes::Whole;
        if (isWhole || next == term.parts.size())
        {
            result.push_back(current);
            stack.pop_back();
            continue;
        }
        auto const child = resolve(term.parts[next++]);
        if (visit(child))
            stack.push_back({ .id = child, .next = 0 });
    }
    return result;
}

TermSize Unifier::sizeFrom(Term const& term, std::map<TermId, TermSize> const& sizes) const
{
    auto size = TermSize {};
    for (auto const part: term.parts)
    {
        auto const id = resolve(part);
        auto const known = sizes.find(id);
        auto const& partSize = known == sizes.end() ? _terms[index(id)].size : known->second;
        size.parts = addUpToMax(size.parts, partSize.parts);
        size.depth = std::max(size.depth, addUpToMax(partSize.depth, 1));
    }
    return size;
}

TermSize Unifier::sizeOf(TermId id)
{
    auto sizes = std::map<TermId, TermSize> {};
    for (auto const part: partsFirst(id, ClosedTypes::Whole))
    {
        auto const& term = _terms[index(part)];
        sizes.emplace(part, term.isClosed ? term.size : sizeFrom(term, sizes));
    }
    return sizes.at(resolve(id));
}

bool Unifier::isTooLarge(TermId id)
{
    auto const size = sizeOf(id);
    return size.parts > MaxTypeSize.parts || size.depth > MaxTypeSize.depth;
}

// }}}
// {{{ Changing what is known

VariableState& Unifier::change(TermId id)
{
    auto& state = stateOf(id);
    _changes.emplace_back(id, state);
    return state;
}

void Unifier::rollBack()
{
    for (auto& [id, state]: _changes | std::views::reverse)
        stateOf(id) = std::move(state);
    _changes.clear();
}

template <typename Visit>
Unifier::Result Unifier::visitOpen(TermId id, Visit const& visitTerm)
{
    startVisit();
    auto todo = std::vector<TermId> { resolve(id) };
    while (!todo.empty())
    {
        auto const current = todo.back();
        todo.pop_back();
        auto const& term = _terms[index(current)];
        if (term.isClosed || !visit(current))
            continue;
        if (auto const result = visitTerm(current, term); !result)
            return result;
        for (auto const part: term.parts)
            todo.push_back(resolve(part));
    }
    return {};
}

Unifier::Result Unifier::unify(TermId left, TermId right)
{
    _changes.clear();
    auto const result = unifyAll(left, right);
    if (!result)
        rollBack();
    return result;
}

Unifier::Result Unifier::unifyAll(TermId left, TermId right)
{
    _donePairs.clear();
    _pairs.assign(1, { left, right });
    auto steps = std::size_t { 0 };
    while (!_pairs.empty())
    {
        auto const [first, second] = _pairs.back();
        _pairs.pop_back();
        auto const one = resolve(first);
        auto const other = resolve(second);
        if (one == other)
            continue;
        if (++steps > PairsWithoutMemory && !_donePairs.insert(pairKey(one, other)).second)
            continue;
        if (auto const result = unifyParts(one, other); !result)
            return result;
    }
    return {};
}

Unifier::Result Unifier::unifyParts(TermId left, TermId right)
{
    auto const& one = _terms[index(left)];
    auto const& other = _terms[index(right)];
    auto const isOneOpen = one.kind == TermKind::Variable;
    auto const isOtherOpen = other.kind == TermKind::Variable;
    if (isOneOpen && isOtherOpen)
        // The one that more variables lead to stays, so that no way to it is long.
        return _variables[one.detail].rank < _variables[other.detail].rank ? join(left, right)
                                                                           : join(right, left);
    if (isOneOpen)
        return bind(left, right);
    if (isOtherOpen)
        return bind(right, left);
    if (one.kind == TermKind::Any || other.kind == TermKind::Any)
        return visitOpen(one.kind == TermKind::Any ? right : left,
                         [&](TermId id, Term const& term) -> Result {
                             if (term.kind == TermKind::Variable)
                                 change(id).bound = _any;
                             return {};
                         });

    auto const isSame = one.kind == other.kind && one.kind != TermKind::Rigid
                        && one.primitive == other.primitive && one.detail == other.detail
                        && one.parts.size() == other.parts.size();
    if (!isSame)
        return failed(UnifyError::Kind::Mismatch);
    // From left to right.
    for (auto const& [leftPart, rightPart]: std::views::zip(one.parts, other.parts) | std::views::reverse)
        _pairs.emplace_back(leftPart, rightPart);
    return {};
}

Unifier::Result Unifier::join(TermId variable, TermId other)
{
    auto const from = stateOf(variable);
    auto const& to = stateOf(other);
    auto const areBothNumbers = from.numbers != 0 && to.numbers != 0;
    auto const numbers =
        static_cast<NumberMask>(areBothNumbers ? from.numbers & to.numbers : from.numbers | to.numbers);
    if (areBothNumbers && numbers == 0)
        return failed(UnifyError::Kind::Mismatch);
    auto& joined = change(other);
    joined.level = std::min(joined.level, from.level);
    joined.numbers = numbers;
    joined.rank = std::max(joined.rank, from.rank + 1);
    joined.limits = joined.limits | from.limits;
    change(variable).bound = other;
    return {};
}

Unifier::Result Unifier::bind(TermId variable, TermId type)
{
    auto const state = stateOf(variable);
    auto const& bound = _terms[index(type)];
    if (state.numbers != 0 && bound.kind == TermKind::Rigid)
        return failed(UnifyError::Kind::NoNumber, type);
    if (state.numbers != 0 && bound.kind != TermKind::Any
        && (bound.kind != TermKind::Primitive || (maskOf(bound.primitive) & state.numbers) == 0))
        return failed(UnifyError::Kind::Mismatch);

    auto const result = visitOpen(type, [&](TermId id, Term const& term) -> Result {
        if (id == variable)
            return failed(UnifyError::Kind::Infinite);
        if (term.kind == TermKind::Rigid && stateOf(id).level > state.level)
            return failed(UnifyError::Kind::Mismatch); // It is not known where the variable belongs.
        if (term.kind == TermKind::Variable && stateOf(id).level > state.level)
            change(id).level = state.level;
        return {};
    });
    if (!result)
        return result;
    change(variable).bound = type;
    return require(type, state.limits);
}

bool Unifier::meets(Term const& term, TypeLimit limit) const
{
    constexpr auto NotComparable =
        std::to_array<TermKind>({ TermKind::Function, TermKind::Ref, TermKind::Lazy, TermKind::Seq });
    if (term.kind == TermKind::Any)
        return true;
    if (term.kind == TermKind::Named)
        return _rule(_names[term.detail], limit);
    if (limit == TypeLimit::Ordered)
        return term.kind == TermKind::Primitive
               && (maskOf(term.primitive) != 0 || term.primitive == Primitive::Str);
    if (limit == TypeLimit::Comparable)
        return !std::ranges::contains(NotComparable, term.kind);
    return term.kind != TermKind::Function;
}

bool Unifier::meetsItself(TermId id, TypeLimit limit) const
{
    auto const& term = _terms[index(resolve(id))];
    return term.kind == TermKind::Variable || term.kind == TermKind::Rigid || meets(term, limit);
}

Unifier::Result Unifier::require(TermId id, LimitSet limits)
{
    constexpr auto Limits =
        std::to_array<TypeLimit>({ TypeLimit::Ordered, TypeLimit::Comparable, TypeLimit::FunctionFree });
    if (limits.empty())
        return {};
    startVisit();
    auto todo = std::vector<TermId> { resolve(id) };
    while (!todo.empty())
    {
        auto const current = todo.back();
        todo.pop_back();
        if (!visit(current))
            continue;
        auto const& term = _terms[index(current)];
        if (term.kind == TermKind::Variable || term.kind == TermKind::Rigid)
        {
            auto& state = change(current);
            state.limits = state.limits | limits;
            continue;
        }
        for (auto const limit: Limits)
            if (limits.contains(limit) && !meets(term, limit))
                return std::unexpected { UnifyError {
                    .kind = UnifyError::Kind::Limit, .limit = limit, .culprit = current } };
        for (auto const part: term.parts)
            todo.push_back(resolve(part));
    }
    return {};
}

Unifier::Result Unifier::limit(TermId id, TypeLimit limit)
{
    _changes.clear();
    auto const result = require(id, { limit });
    if (!result)
        rollBack();
    return result;
}

void Unifier::giveUp(TermId id)
{
    std::ignore = visitOpen(id, [&](TermId part, Term const& term) -> Result {
        if (term.kind == TermKind::Variable)
            stateOf(part).bound = _any;
        return {};
    });
}

void Unifier::moveOut(TermId id, uint32_t level)
{
    std::ignore = visitOpen(id, [&](TermId part, Term const& term) -> Result {
        if (term.kind == TermKind::Variable || term.kind == TermKind::Rigid)
            stateOf(part).level = std::min(stateOf(part).level, level);
        return {};
    });
}

InferredScheme Unifier::generalise(TermId id, uint32_t level)
{
    auto result = InferredScheme { .type = id, .variables = {} };
    for (auto const part: partsFirst(id, ClosedTypes::Whole))
    {
        auto const what = _terms[index(part)].kind;
        if (what != TermKind::Variable && what != TermKind::Rigid)
            continue;
        auto& state = stateOf(part);
        if (state.level > level && state.numbers == 0)
            state.level = GenericLevel;
        if (state.level == GenericLevel)
            result.variables.push_back(part);
    }
    if (!result.variables.empty())
        result.type = shareParts(id);
    return result;
}

TermId Unifier::shareParts(TermId id)
{
    auto shared = std::unordered_map<TermId, TermId> {};
    auto known = std::map<std::tuple<TermKind, uint32_t, std::vector<TermId>>, TermId> {};
    for (auto const part: partsFirst(id, ClosedTypes::Whole))
    {
        auto const& term = _terms[index(part)];
        if (term.isClosed || term.parts.empty())
        {
            shared.emplace(part, part);
            continue;
        }
        auto parts = std::vector<TermId> {};
        for (auto const inner: term.parts)
            parts.push_back(shared.at(resolve(inner)));
        auto const [entry, isNew] = known.try_emplace({ term.kind, term.detail, parts }, part);
        if (isNew && parts != term.parts)
            entry->second = add({ .kind = term.kind, .detail = term.detail, .parts = std::move(parts) });
        shared.emplace(part, entry->second);
    }
    return shared.at(resolve(id));
}

InferredScheme Unifier::instantiate(InferredScheme const& scheme, uint32_t level)
{
    auto arguments = std::vector<TermId> {};
    for (auto const id: scheme.variables)
    {
        auto const state = stateOf(id);
        arguments.push_back(variable(level, state.numbers, state.limits));
    }
    auto const type = apply(scheme, arguments);
    return { .type = type, .variables = std::move(arguments) };
}

TermId Unifier::apply(InferredScheme const& scheme, std::span<TermId const> arguments)
{
    if (scheme.variables.empty())
        return scheme.type;
    auto copies = std::unordered_map<TermId, TermId> {};
    for (auto const& [variable, argument]: std::views::zip(scheme.variables, arguments))
        copies.emplace(variable, argument);
    for (auto const id: partsFirst(scheme.type, ClosedTypes::Whole))
    {
        auto const& term = _terms[index(id)];
        auto isCopied = false;
        auto parts = std::vector<TermId> {};
        for (auto const part: term.parts)
        {
            auto const copy = copies.find(resolve(part));
            parts.push_back(copy == copies.end() ? part : copy->second);
            isCopied = isCopied || copy != copies.end();
        }
        if (isCopied)
            copies.emplace(id, add({ .kind = term.kind, .detail = term.detail, .parts = std::move(parts) }));
    }
    auto const copy = copies.find(resolve(scheme.type));
    return copy == copies.end() ? scheme.type : copy->second;
}

void Unifier::settleNumbers(std::size_t first, uint32_t level)
{
    auto kept = first;
    for (auto const position: std::views::iota(first, _numbers.size()))
    {
        auto const id = resolve(_numbers[position]);
        if (_terms[index(id)].kind != TermKind::Variable)
            continue;
        auto& state = stateOf(id);
        if (state.level <= level && level > 0)
            _numbers[kept++] = id;
        else if (state.numbers != 0)
            state.bound = primitive((state.numbers & WholeNumbers) != 0 ? Primitive::I64 : Primitive::F64);
    }
    _numbers.resize(kept);
}

// }}}
// {{{ Writing types

namespace
{
    /// The most parts and levels of a type that a message shows.
    constexpr auto MaxWrittenParts = uint32_t { 60 };
    constexpr auto MaxWrittenDepth = uint32_t { 30 };
    constexpr auto LeftOut = std::string_view { "…" };
} // namespace

std::string TermWriter::operator()(TermId id)
{
    _budget = MaxWrittenParts;
    // A mask alone is no type of a program, so words describe it. Inside another type its default stands.
    if (_unifier.kind(id) == TermKind::Variable && _unifier.state(id).numbers == AllNumbers)
        return "a number";
    return write(id, 0);
}

std::string TermWriter::format(std::format_string<std::string const&, std::string const&> text,
                               TermId first,
                               TermId second)
{
    auto const firstText = (*this)(first);
    auto const secondText = (*this)(second);
    return std::format(text, firstText, secondText);
}

std::string TermWriter::write(TermId id, uint32_t depth)
{
    if (_budget == 0 || depth == MaxWrittenDepth)
        return std::string { LeftOut };
    --_budget;
    auto const kind = _unifier.kind(id);
    switch (kind)
    {
        case TermKind::Variable:
            if (auto const numbers = _unifier.state(id).numbers; numbers != 0)
                return (numbers & WholeNumbers) != 0 ? "i64" : "f64";
            return nameOf(_unifier.resolve(id));
        case TermKind::Rigid: return std::format("'{}", _unifier.state(id).name);
        case TermKind::Any: return "_";
        case TermKind::Primitive: return std::string { primitiveInfo(_unifier.primitiveOf(id)).name };
        case TermKind::Function: {
            auto const parameter = write(_unifier.part(id, 0), depth + 1);
            auto const isFunction = _unifier.kind(_unifier.part(id, 0)) == TermKind::Function;
            auto const result = write(_unifier.part(id, 1), depth + 1);
            return std::format("{}{} -> {}",
                               markOf(_unifier.passingOf(id)),
                               isFunction ? std::format("({})", parameter) : parameter,
                               result);
        }
        case TermKind::Tuple: return std::format("({})", writeAll(_unifier.parts(id), depth));
        default: break;
    }
    auto const* const info = syntax::findRow(TypeConstructorInfos, kind, &TypeConstructorInfo::kind);
    auto const name = info == nullptr ? _unifier.textOf(_unifier.nameOf(id)) : std::string { info->name };
    auto const arguments = _unifier.parts(id);
    return arguments.empty() ? name : std::format("{}<{}>", name, writeAll(arguments, depth));
}

std::string TermWriter::writeAll(std::span<TermId const> ids, uint32_t depth)
{
    auto text = std::string {};
    for (auto const id: ids)
    {
        text += std::format("{}{}", text.empty() ? "" : ", ", write(id, depth + 1));
        if (_budget == 0)
            break;
    }
    return text;
}

std::string TermWriter::nameOf(TermId variable)
{
    constexpr auto Letters = std::string_view { "abcdefghijklmnopqrstuvwxyz" };
    if (auto const known = _named.find(variable); known != _named.end())
        return known->second;
    // The program can have an 'a of its own.
    while (_nextLetter < Letters.size() && _unifier.hasRigid(Letters.substr(_nextLetter, 1)))
        ++_nextLetter;
    auto name =
        _nextLetter < Letters.size() ? std::format("'{}", Letters[_nextLetter++]) : std::string { "_" };
    return _named.emplace(variable, std::move(name)).first->second;
}

// }}}

} // namespace endo::frontend
