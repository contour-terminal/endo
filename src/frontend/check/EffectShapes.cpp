// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <iterator>
#include <limits>
#include <ranges>
#include <set>
#include <type_traits>
#include <unordered_set>
#include <variant>

#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/EffectShapes.hpp>

namespace endo::frontend
{

namespace
{
    using typedtree::EffectSet;
    using typedtree::TypeId;
    using typedtree::TypeTable;

    /// A type with more arrows and variables is an error.
    constexpr auto MaxWeight = uint32_t { 1'000 };

    /// The same for one with more levels, so that the functions here can recurse.
    constexpr auto MaxHeight = uint32_t { 256 };

    /// The kinds in the order of typedtree::Type.
    constexpr auto KindsOfTypes = std::to_array<ShapeKind>({
        ShapeKind::Plain,
        ShapeKind::Variable,
        ShapeKind::Function,
        ShapeKind::List,
        ShapeKind::Option,
        ShapeKind::Result,
        ShapeKind::Tuple,
        ShapeKind::Ref,
        ShapeKind::Lazy,
        ShapeKind::Seq,
        ShapeKind::Named,
    });
    static_assert(KindsOfTypes.size() == std::variant_size_v<typedtree::Type>);

    [[nodiscard]] constexpr Variance operator|(Variance left, Variance right)
    {
        return Variance { static_cast<uint8_t>(std::to_underlying(left) | std::to_underlying(right)) };
    }

    /// @return How a type uses a part of one of its parts.
    [[nodiscard]] constexpr Variance within(Variance whole, Variance part)
    {
        if (whole == Variance::None || part == Variance::None)
            return Variance::None;
        if (whole == Variance::Both || part == Variance::Both)
            return Variance::Both;
        return whole == part ? Variance::Same : Variance::Opposite;
    }

    /// @param variances See Shape::variances.
    [[nodiscard]] Variance varianceOf(ShapeKind kind,
                                      std::vector<Variance> const* variances,
                                      std::size_t part)
    {
        if (kind == ShapeKind::Function && part == 0)
            return Variance::Opposite;
        if (kind == ShapeKind::Ref || (kind == ShapeKind::Named && variances == nullptr))
            return Variance::Both;
        // Nothing gets out of one that is not used.
        auto const isUsed =
            kind == ShapeKind::Named && part < variances->size() && (*variances)[part] != Variance::None;
        return isUsed ? (*variances)[part] : Variance::Same;
    }

    [[nodiscard]] ArrowPosition positionOf(ArrowPosition whole, Variance variance)
    {
        if (variance == Variance::Same || whole == ArrowPosition::Both)
            return whole;
        if (variance == Variance::Both)
            return ArrowPosition::Both;
        return whole == ArrowPosition::Given ? ArrowPosition::Taken : ArrowPosition::Given;
    }

    [[nodiscard]] bool isTaken(ArrowPosition position)
    {
        return position != ArrowPosition::Given;
    }

    [[nodiscard]] ShapeKind kindOf(typedtree::Type const& type)
    {
        return KindsOfTypes.at(type.index());
    }

    [[nodiscard]] TypeName nameOf(typedtree::NamedType const& type)
    {
        return { .module = type.module, .name = type.name };
    }

    /// Lists where the function types with the arrows of a type are, in the order of EffectScheme.
    void addRanges(syntax::TypeExpr const& type, std::vector<SourceRange>& ranges)
    {
        auto const* const function = std::get_if<syntax::FunctionType>(&type.node);
        if (function == nullptr)
        {
            syntax::forEachChild(type, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::TypeExpr>)
                    addRanges(child, ranges);
            });
            return;
        }
        for (auto const& parameter: function->parameters)
        {
            ranges.push_back(type.range);
            addRanges(*parameter.type, ranges);
        }
        addRanges(*function->result, ranges);
    }

    [[nodiscard]] EffectSet intersectionOf(EffectSet left, EffectSet right)
    {
        auto const all = typedtree::withImplied(left);
        return typedtree::shortest(all - (all - typedtree::withImplied(right)));
    }

    /// Counts the entries of a type as it is taken apart.
    template <typename Entry>
    class Cursor
    {
      public:
        explicit Cursor(std::span<Entry const> entries): _entries { entries } {}

        /// @return The next entry, or null if it is missing.
        [[nodiscard]] Entry const* next()
        {
            auto const index = _next++;
            return index < _entries.size() ? &_entries[index] : nullptr;
        }

      private:
        std::span<Entry const> _entries;
        std::size_t _next = 0;
    };
} // namespace

// {{{ What is not known

EffectSet EffectShapes::notKnown()
{
    _unknownPlaces.push_back(_place);
    return NotKnownEffects;
}

ShapeId EffectShapes::mixed()
{
    auto const node = _graph.addNode();
    _graph.add(node, NotKnownEffects);
    // Which variables are in it is not known, so it counts as having some.
    _shapes.push_back({ .kind = ShapeKind::Mixed, .hasVariables = true, .variable = 0, .arrow = node });
    return ShapeId { static_cast<uint32_t>(_shapes.size() - 1) };
}

ShapeId EffectShapes::unknownShape()
{
    std::ignore = notKnown();
    return mixed();
}

ShapeId EffectShapes::tooLarge()
{
    if (!_tooLargePlace || _place < *_tooLargePlace)
        _tooLargePlace = _place;
    return mixed();
}

ShapeId EffectShapes::checked(ShapeId shape, std::optional<TypeId> type)
{
    if (shape != PlainShape || (type && isPlain(measure(_file.types, *type))))
        return shape;
    return type && isTooLarge(measure(_file.types, *type)) ? tooLarge() : unknownShape();
}

// }}}
// {{{ Types of the program

EffectShapes::EffectShapes(TypedFile const& file,
                           ModuleExports const& imported,
                           EffectGraph& graph,
                           UnknownNames names):
    _file { file }, _graph { graph }
{
    _shapes.emplace_back();
    _places.emplace_back();
    // The set NoEffects.
    std::ignore = _graph.addNode();
    declareOwn(file.resolved.file.statements, {});
    for (auto const& module: imported | std::views::values)
        declareImported(*module);
    if (names == UnknownNames::AnyEffect)
        findUnknownLimits();
}

void EffectShapes::findUnknownLimits()
{
    auto const visit = [&](this auto const& self, auto const& node) -> void {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::TypeExpr>)
            if (auto const* const function = std::get_if<syntax::FunctionType>(&node.node);
                function != nullptr && function->uses && hasUnknownName(*function->uses))
                _unknownLimits.insert(node.range);
        syntax::forEachChild(node, self);
    };
    for (auto const& statement: _file.resolved.file.statements)
        visit(*statement);
}

void EffectShapes::declareOwn(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
{
    for (auto const& statement: statements)
    {
        if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
            _ownTypes.emplace(prefix + type->name.name, type);
        else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
            if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                declareOwn(block->statements, prefix + module->name.name + ".");
    }
}

void EffectShapes::declareImported(ModuleInterface const& module)
{
    auto left = std::vector { &module };
    while (!left.empty())
    {
        auto const* const next = left.back();
        left.pop_back();
        if (!_modules.emplace(next->name, next).second)
            continue;
        for (auto const& each: next->imports)
            left.push_back(each.get());
    }
}

TypeParts const* EffectShapes::partsOf(TypeName const& name) const
{
    if (name.module.empty())
    {
        auto const own = _file.declared.find(name.name);
        return own == _file.declared.end() ? nullptr : &own->second;
    }
    auto const module = _modules.find(name.module);
    if (module == _modules.end())
        return nullptr;
    auto const type = module->second->types.find(name.name);
    return type == module->second->types.end() || !type->second.parts ? nullptr : &*type->second.parts;
}

std::vector<TypeName> EffectShapes::addUses(TypeName const& name,
                                            std::map<TypeName, std::vector<Variance>>& known) const
{
    auto others = std::vector<TypeName> {};
    auto const* const parts = partsOf(name);
    if (parts == nullptr)
        return others;
    auto const addPart = [&](std::optional<Scheme> const& scheme) {
        // A part with an error is an unknown shape anyway.
        if (!scheme)
            return;
        auto const& types = scheme->types;
        auto const& [whole, part, passing] = std::get<typedtree::FunctionType>(types[scheme->type]);
        auto const* const named = std::get_if<typedtree::NamedType>(&types[whole]);
        if (named == nullptr)
            return;
        known[name].resize(std::max(known[name].size(), named->arguments.size()));
        auto seen = std::set<std::pair<TypeId, Variance>> {};
        auto left = std::vector { std::pair { part, Variance::Same } };
        while (!left.empty())
        {
            auto const next = left.back();
            left.pop_back();
            auto const& [type, use] = next;
            if (use == Variance::None || !seen.insert(next).second)
                continue;
            for (auto const index: std::views::iota(std::size_t { 0 }, named->arguments.size()))
                if (named->arguments[index] == type)
                    known[name][index] = known[name][index] | use;
            auto const* const inner = std::get_if<typedtree::NamedType>(&types[type]);
            if (inner != nullptr)
                others.push_back(nameOf(*inner));
            auto index = std::size_t { 0 };
            for (auto const each: typedtree::partsOf(types[type]))
            {
                auto variance = varianceOf(kindOf(types[type]), nullptr, index);
                if (inner != nullptr && isResolved(*inner))
                {
                    auto const& uses = known[nameOf(*inner)];
                    variance = index < uses.size() ? uses[index] : Variance::None;
                }
                left.emplace_back(each, within(use, variance));
                ++index;
            }
        }
    };
    if (auto const* const fields = std::get_if<std::vector<TypePart>>(&parts->definition))
        for (auto const& field: *fields)
            addPart(field.type);
    else if (auto const* const cases = std::get_if<std::vector<CaseParts>>(&parts->definition))
        for (auto const& each: *cases)
            for (auto const& part: each.parts)
                addPart(part.type);
    else
        addPart(std::get<ConversionParts>(parts->definition).base);
    return others;
}

std::vector<Variance> const* EffectShapes::variancesOf(TypeName const& name)
{
    if (partsOf(name) == nullptr)
        return nullptr;
    if (auto const known = _variances.find(name); known != _variances.end())
        return &known->second;
    // Types can use each other. All begin with "not used", and more is added until nothing changes.
    auto found = _variances;
    auto isChanged = true;
    while (isChanged)
    {
        auto const before = found;
        auto seen = std::set<TypeName> {};
        auto left = std::vector { name };
        while (!left.empty())
        {
            auto const next = std::move(left.back());
            left.pop_back();
            if (_variances.contains(next) || !seen.insert(next).second)
                continue;
            found[next];
            left.append_range(addUses(next, found));
        }
        isChanged = found != before;
    }
    _variances.merge(found);
    return &_variances.at(name);
}

Variance EffectShapes::varianceIn(typedtree::Type const& type, std::size_t part)
{
    auto const* const named = std::get_if<typedtree::NamedType>(&type);
    return varianceOf(kindOf(type), named == nullptr ? nullptr : variancesOf(nameOf(*named)), part);
}

template <typename Whole, typename PartOf>
void EffectShapes::findArguments(TypeName const& name,
                                 Whole whole,
                                 PartOf const& partOf,
                                 std::function<void(std::size_t, Whole)> const& visit) const
{
    auto const* const parts = partsOf(name);
    auto const* const conversion =
        parts == nullptr ? nullptr : std::get_if<ConversionParts>(&parts->definition);
    if (conversion == nullptr || !conversion->base)
        return;
    auto const& types = conversion->base->types;
    auto const& [own, base, passing] = std::get<typedtree::FunctionType>(types[conversion->base->type]);
    auto const* const named = std::get_if<typedtree::NamedType>(&types[own]);
    if (named == nullptr)
        return;
    auto left = std::vector { std::pair { base, whole } };
    while (!left.empty())
    {
        auto const [type, place] = left.back();
        left.pop_back();
        if (isPlain(measure(types, type)))
            continue;
        if (auto const argument = std::ranges::find(named->arguments, type);
            argument != named->arguments.end())
        {
            visit(static_cast<std::size_t>(std::ranges::distance(named->arguments.begin(), argument)), place);
            continue;
        }
        auto const inner = typedtree::partsOf(types[type]);
        auto const* const other = std::get_if<typedtree::NamedType>(&types[type]);
        auto const* const otherParts = other == nullptr ? nullptr : partsOf(nameOf(*other));
        if (otherParts != nullptr && std::holds_alternative<ConversionParts>(otherParts->definition))
        {
            findArguments<Whole>(nameOf(*other), place, partOf, [&](std::size_t index, Whole part) {
                left.emplace_back(inner.at(index), part);
            });
            continue;
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, inner.size()))
            if (auto const part = partOf(place, kindOf(types[type]), index))
                left.emplace_back(inner[index], *part);
    }
}

bool EffectShapes::isResolved(typedtree::NamedType const& type) const
{
    // A type of the catalogue has no function in it.
    return type.module == BuiltinModule || partsOf(nameOf(type)) != nullptr;
}

syntax::TypeDecl const* EffectShapes::ownDeclaration(TypeName const& name) const
{
    auto const own = name.module.empty() ? _ownTypes.find(name.name) : _ownTypes.end();
    return own == _ownTypes.end() ? nullptr : own->second;
}

std::vector<syntax::TypeExpr const*> typeArgumentsOf(TypeParts const* parts,
                                                     std::span<syntax::TypePtr const> arguments)
{
    auto types = std::vector<syntax::TypeExpr const*> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
        if (parts == nullptr || index >= parts->valueTypes.size() || !parts->valueTypes[index])
            types.push_back(arguments[index].get());
    return types;
}

EffectShapes::Measure EffectShapes::measure(TypeTable const& types, TypeId type) const
{
    auto& known = _measures[&types];
    // The parts of a type are in front of it.
    while (known.size() <= std::to_underlying(type))
    {
        auto const& next = types[TypeId { static_cast<uint32_t>(known.size()) }];
        auto const kind = kindOf(next);
        auto result = Measure {
            .weight = kind == ShapeKind::Function || kind == ShapeKind::Variable ? 1U : 0U,
            .height = 1,
            .hasBases = false,
        };
        if (auto const* const named = std::get_if<typedtree::NamedType>(&next))
        {
            auto const* const parts = partsOf(nameOf(*named));
            result.hasBases = parts != nullptr ? std::holds_alternative<ConversionParts>(parts->definition)
                                               : !isResolved(*named);
        }
        for (auto const part: typedtree::partsOf(next))
        {
            auto const& each = known[std::to_underlying(part)];
            result.weight = std::min(result.weight + each.weight, MaxWeight + 1);
            result.height = std::max(result.height, each.height + 1);
            result.hasBases = result.hasBases || each.hasBases;
        }
        known.push_back(result);
    }
    return known[std::to_underlying(type)];
}

bool EffectShapes::isTooLarge(Measure const& measure)
{
    return !isPlain(measure) && (measure.weight > MaxWeight || measure.height > MaxHeight);
}

// }}}
// {{{ Shapes

ShapeId EffectShapes::part(ShapeId shape, std::size_t index) const
{
    auto const& whole = (*this)[shape];
    if (whole.kind == ShapeKind::Mixed)
        return shape;
    return index < whole.parts.size() ? whole.parts[index] : PlainShape;
}

ShapeId EffectShapes::make(ShapeKind kind,
                           std::vector<ShapeId> parts,
                           EffectNode arrow,
                           std::vector<Variance> const* variances)
{
    auto const isPlainPart = [](ShapeId part) {
        return part == PlainShape;
    };
    if (kind != ShapeKind::Function && std::ranges::all_of(parts, isPlainPart))
        return PlainShape;
    auto const hasVariables =
        std::ranges::any_of(parts, [&](ShapeId part) { return (*this)[part].hasVariables; });
    _shapes.push_back({ .kind = kind,
                        .hasVariables = hasVariables,
                        .variable = 0,
                        .arrow = arrow,
                        .parts = std::move(parts),
                        .variances = variances });
    return ShapeId { static_cast<uint32_t>(_shapes.size() - 1) };
}

ShapeId EffectShapes::variable(uint32_t number)
{
    _shapes.push_back({ .kind = ShapeKind::Variable, .hasVariables = true, .variable = number });
    return ShapeId { static_cast<uint32_t>(_shapes.size() - 1) };
}

ShapeId EffectShapes::fresh(std::optional<TypeId> type)
{
    if (!type)
        return unknownShape();
    auto const size = measure(_file.types, *type);
    if (isPlain(size))
        return PlainShape;
    if (isTooLarge(size))
        return tooLarge();
    auto const& known = _file.types[*type];
    if (auto const* const number = std::get_if<typedtree::TypeVariable>(&known))
        return variable(number->index);
    auto parts = typedtree::partsOf(known) | std::views::transform([&](TypeId part) { return fresh(part); })
                 | std::ranges::to<std::vector>();
    auto const* variances = static_cast<std::vector<Variance> const*>(nullptr);
    if (auto const* const named = std::get_if<typedtree::NamedType>(&known))
    {
        if (!isResolved(*named))
            return unknownShape();
        variances = variancesOf(nameOf(*named));
        if (auto const own =
                base(nameOf(*named),
                     parts,
                     { .kind = EffectMismatch::Kind::Argument, .allowed = {}, .taker = named->name }))
            return *own;
    }
    auto const kind = kindOf(known);
    return make(
        kind, std::move(parts), kind == ShapeKind::Function ? _graph.addNode() : NoEffects, variances);
}

ShapeId EffectShapes::substitute(ShapeId shape, std::unordered_map<uint32_t, ShapeId> const& replacements)
{
    auto known = std::unordered_map<ShapeId, ShapeId> {};
    auto const replace = [&](this auto const& self, ShapeId old) -> ShapeId {
        auto const whole = (*this)[old]; // A copy, since new shapes are added.
        if (!whole.hasVariables)
            return old;
        if (auto const done = known.find(old); done != known.end())
            return done->second;
        auto result = old;
        if (whole.kind == ShapeKind::Variable)
        {
            auto const replacement = replacements.find(whole.variable);
            result = replacement == replacements.end() ? old : replacement->second;
        }
        else if (whole.kind == ShapeKind::Mixed)
        {
            for (auto const each: replacements | std::views::values)
                link(whole.arrow, each, 0);
        }
        else
        {
            auto parts = whole.parts | std::views::transform(self) | std::ranges::to<std::vector>();
            result = make(whole.kind, std::move(parts), whole.arrow, whole.variances);
        }
        known.emplace(old, result);
        return result;
    };
    return replace(shape);
}

// }}}
// {{{ The use of a definition

/// Makes the shape for a use of a definition.
class EffectShapes::InstanceBuilder
{
  public:
    InstanceBuilder(EffectShapes& shapes,
                    EffectType const& type,
                    std::span<ShapeId const> variables,
                    std::string_view taker,
                    std::optional<syntax::NodeId> definition):
        _shapes { shapes },
        _type { type },
        _variables { variables },
        _taker { taker },
        _definition { definition },
        _entries { type.arrows }
    {
    }

    [[nodiscard]] ShapeId run() &&
    {
        auto const size = _shapes.measure(*_type.types, _type.type);
        if (isTooLarge(size))
            return _shapes.tooLarge();
        auto parameters = std::vector<ShapeId> {};
        auto arrows = std::vector<EffectNode> {};
        // The parameters of the type itself have numbers.
        auto type = _type.type;
        while (auto const* const function = std::get_if<typedtree::FunctionType>(&(*_type.types)[type]))
        {
            arrows.push_back(arrow(ArrowPosition::Given));
            _parameter = static_cast<uint32_t>(parameters.size());
            _sources.emplace_back();
            parameters.push_back(build(function->parameter, ArrowPosition::Taken));
            _parameter.reset();
            type = function->result;
        }
        auto shape = build(type, ArrowPosition::Given);
        for (auto const& [parameter, each]: std::views::zip(parameters, arrows) | std::views::reverse)
            shape = _shapes.make(ShapeKind::Function, { parameter, shape }, each);
        for (auto const& [node, parameter]: _added)
            if (parameter < _sources.size())
                for (auto const source: _sources[parameter])
                    _shapes.connect({ .from = source,
                                      .to = node,
                                      .kind = _shapes.limitOf(node) == nullptr ? EffectEdgeKind::Call
                                                                               : EffectEdgeKind::Grant });
        return shape;
    }

  private:
    [[nodiscard]] ArrowEffects unknownArrow()
    {
        auto const all = _shapes.notKnown();
        return { .declared = all, .real = all, .ofParameters = {}, .written = {} };
    }

    void note(EffectNode node)
    {
        if (_definition)
            _shapes._usedDefinitions.emplace(node, *_definition);
    }

    [[nodiscard]] EffectNode arrow(ArrowPosition position)
    {
        auto const* const known = _entries.next();
        auto const entry = known != nullptr ? *known : unknownArrow();
        auto const isOpen =
            isTaken(position) && _parameter && std::ranges::contains(entry.ofParameters, *_parameter);
        if (isTaken(position) && !isOpen)
        {
            auto const limited = _shapes.limited({ .kind = EffectMismatch::Kind::Argument,
                                                   .allowed = entry.declared,
                                                   .taker = std::string { _taker },
                                                   .written = entry.written,
                                                   .hasUnknownName = entry.hasUnknownName });
            _shapes._graph.add(limited, entry.real, EffectCount::Real);
            // The definition gives a function here too, which can have the effects of its parameters.
            if (position == ArrowPosition::Both)
                for (auto const parameter: entry.ofParameters)
                    _added.emplace_back(limited, parameter);
            return limited;
        }
        if (position == ArrowPosition::Given && entry.declared.empty() && entry.real.empty()
            && entry.ofParameters.empty())
            return NoEffects;
        auto const node = _shapes._graph.addNode();
        _shapes._graph.add(node, entry.declared, EffectCount::Declared);
        _shapes._graph.add(node, entry.real, EffectCount::Real);
        note(node);
        for (auto const parameter: entry.ofParameters)
            _added.emplace_back(node, parameter);
        if (isOpen)
            _sources[*_parameter].push_back(node);
        return node;
    }

    [[nodiscard]] ShapeId build(TypeId type, ArrowPosition position)
    {
        if (isPlain(_shapes.measure(*_type.types, type)))
            return PlainShape;
        auto const& known = (*_type.types)[type];
        if (auto const* const number = std::get_if<typedtree::TypeVariable>(&known))
            return number->index < _variables.size() ? _variables[number->index] : _shapes.unknownShape();
        auto const kind = kindOf(known);
        auto const node = kind == ShapeKind::Function ? arrow(position) : NoEffects;
        auto parts = std::vector<ShapeId> {};
        for (auto const part: typedtree::partsOf(known))
            parts.push_back(build(part, positionOf(position, _shapes.varianceIn(known, parts.size()))));
        if (auto const* const named = std::get_if<typedtree::NamedType>(&known))
        {
            if (!_shapes.isResolved(*named))
                return _shapes.unknownShape();
            if (auto const base = _shapes.base(nameOf(*named),
                                               parts,
                                               { .kind = EffectMismatch::Kind::Argument,
                                                 .allowed = {},
                                                 .taker = std::string { _taker } }))
                return *base;
            return _shapes.make(kind, std::move(parts), node, _shapes.variancesOf(nameOf(*named)));
        }
        return _shapes.make(kind, std::move(parts), node);
    }

    EffectShapes& _shapes;
    EffectType const& _type;
    std::span<ShapeId const> _variables;
    std::string_view _taker;
    std::optional<syntax::NodeId> _definition;
    Cursor<ArrowEffects> _entries;
    std::optional<uint32_t> _parameter;                  ///< The parameter that is being built.
    std::vector<std::vector<EffectNode>> _sources;       ///< For each parameter the arrows with its number.
    std::vector<std::pair<EffectNode, uint32_t>> _added; ///< Whose effects are to be added where.
};

ShapeId EffectShapes::instance(EffectType const& type,
                               std::span<ShapeId const> variables,
                               std::string_view taker,
                               std::optional<syntax::NodeId> definition)
{
    return InstanceBuilder { *this, type, variables, taker, definition }.run();
}

// }}}
// {{{ Types that are written

/// Makes the shape of a part of a declared type, whose effects are all written.
class EffectShapes::LimitedBuilder
{
  public:
    LimitedBuilder(EffectShapes& shapes,
                   TypeTable const& types,
                   DeclaredArrows const& arrows,
                   std::span<ShapeId const> variables,
                   EffectLimit const& limit):
        _shapes { shapes },
        _types { types },
        _variables { variables },
        _limit { limit },
        _effects { arrows.effects },
        _ranges { arrows.ranges }
    {
    }

    [[nodiscard]] ShapeId build(TypeId type)
    {
        if (isPlain(_shapes.measure(_types, type)))
            return PlainShape;
        auto const& known = _types[type];
        if (auto const* const number = std::get_if<typedtree::TypeVariable>(&known))
            return number->index < _variables.size() ? _variables[number->index] : _shapes.unknownShape();
        auto const kind = kindOf(known);
        auto node = NoEffects;
        if (kind == ShapeKind::Function)
        {
            auto limit = _limit;
            auto const* const effects = _effects.next();
            limit.allowed = effects != nullptr ? effects->own : _shapes.notKnown();
            // Another file has no ranges.
            auto const* const range = _ranges.next();
            limit.written = range == nullptr ? std::nullopt : std::optional { *range };
            // Those of this file are among _unknownLimits.
            limit.hasUnknownName = range == nullptr && effects != nullptr && effects->hasUnknownName;
            node = _shapes.limited(std::move(limit));
        }
        auto parts = typedtree::partsOf(known)
                     | std::views::transform([&](TypeId part) { return build(part); })
                     | std::ranges::to<std::vector>();
        if (auto const* const named = std::get_if<typedtree::NamedType>(&known))
        {
            if (!_shapes.isResolved(*named))
                return _shapes.unknownShape();
            if (auto const base = _shapes.base(nameOf(*named), parts, _limit))
                return *base;
            return _shapes.make(kind, std::move(parts), node, _shapes.variancesOf(nameOf(*named)));
        }
        return _shapes.make(kind, std::move(parts), node);
    }

  private:
    EffectShapes& _shapes;
    TypeTable const& _types;
    std::span<ShapeId const> _variables;
    EffectLimit const& _limit;
    Cursor<LatentEffects> _effects;
    Cursor<SourceRange> _ranges;
};

ShapeId EffectShapes::limitedShape(Scheme const& function,
                                   DeclaredArrows const& arrows,
                                   std::span<ShapeId const> arguments,
                                   EffectLimit const& limit)
{
    auto const& [whole, part, passing] = std::get<typedtree::FunctionType>(function.types[function.type]);
    // The variables are numbered in the order of their first use, which are the arguments of the whole.
    auto found = std::vector<std::optional<ShapeId>>(function.variables.size());
    if (auto const* const named = std::get_if<typedtree::NamedType>(&function.types[whole]))
        for (auto const& [argument, shape]: std::views::zip(named->arguments, arguments))
            if (auto const* const number = std::get_if<typedtree::TypeVariable>(&function.types[argument]);
                number != nullptr && number->index < found.size())
                found[number->index] = shape;
    if (isTooLarge(measure(function.types, part)))
        return tooLarge();
    auto variables = std::vector<ShapeId> {};
    for (auto const& each: found)
        variables.push_back(each ? *each : unknownShape());
    return LimitedBuilder { *this, function.types, arrows, variables, limit }.build(part);
}

std::vector<ShapeId> EffectShapes::partShapes(std::span<TypePart const> parts,
                                              std::vector<syntax::FieldDecl> const* own,
                                              ShapeId whole,
                                              std::string_view taker)
{
    auto shapes = std::vector<ShapeId> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, parts.size()))
    {
        auto const& each = parts[index];
        if (!each.type)
        {
            shapes.push_back(unknownShape());
            continue;
        }
        auto arrows = DeclaredArrows { .effects = each.effects.arrows, .ranges = {} };
        if (own != nullptr && index < own->size())
        {
            arrows.effects = effectsOfType(*(*own)[index].type).arrows;
            addRanges(*(*own)[index].type, arrows.ranges);
        }
        auto const& [record, field, passing] =
            std::get<typedtree::FunctionType>(each.type->types[each.type->type]);
        auto const* const named = std::get_if<typedtree::NamedType>(&each.type->types[record]);
        auto const count = named == nullptr ? std::size_t { 0 } : named->arguments.size();
        auto const arguments =
            std::views::iota(std::size_t { 0 }, count)
            | std::views::transform([&](std::size_t argument) { return part(whole, argument); })
            | std::ranges::to<std::vector>();
        shapes.push_back(limitedShape(*each.type,
                                      arrows,
                                      arguments,
                                      { .kind = EffectMismatch::Kind::Field,
                                        .allowed = {},
                                        .taker = each.name.empty() ? std::string { taker } : each.name }));
    }
    return shapes;
}

std::vector<ShapeId> EffectShapes::field(typedtree::NamedType const& type,
                                         ShapeId whole,
                                         std::string_view name)
{
    auto const typeName = nameOf(type);
    auto const* const parts = partsOf(typeName);
    if (parts == nullptr)
        return {};
    auto const* const own = ownDeclaration(typeName);
    auto result = std::vector<ShapeId> {};
    auto const add = [&](std::vector<TypePart> const& all, std::vector<syntax::FieldDecl> const* declared) {
        auto const place = std::ranges::find(all, name, &TypePart::name);
        if (place == all.end())
            return;
        auto const index = static_cast<std::size_t>(std::ranges::distance(all.begin(), place));
        result.push_back(partShapes(all, declared, whole, name)[index]);
    };
    if (auto const* const fields = std::get_if<std::vector<TypePart>>(&parts->definition))
    {
        auto const* const record =
            own == nullptr ? nullptr : std::get_if<syntax::RecordDecl>(&own->definition);
        add(*fields, record == nullptr ? nullptr : &record->fields);
    }
    else if (auto const* const cases = std::get_if<std::vector<CaseParts>>(&parts->definition))
    {
        auto const* const choice =
            own == nullptr ? nullptr : std::get_if<syntax::UnionDecl>(&own->definition);
        for (auto const index: std::views::iota(std::size_t { 0 }, cases->size()))
            add((*cases)[index].parts,
                choice == nullptr || index >= choice->cases.size() ? nullptr : &choice->cases[index].parts);
    }
    return result;
}

std::optional<ShapeId> EffectShapes::content(CaseRef const& type, ShapeId whole)
{
    auto const typeName = TypeName { .module = type.type.module, .name = type.type.name };
    auto const* const parts = partsOf(typeName);
    auto const* const cases =
        parts == nullptr ? nullptr : std::get_if<std::vector<CaseParts>>(&parts->definition);
    if (cases == nullptr)
        return std::nullopt;
    auto const found = std::ranges::find(*cases, type.name, &CaseParts::name);
    if (found == cases->end() || found->parts.empty())
        return std::nullopt;
    auto const* const own = ownDeclaration(typeName);
    auto const* const choice = own == nullptr ? nullptr : std::get_if<syntax::UnionDecl>(&own->definition);
    auto const* declared = static_cast<std::vector<syntax::FieldDecl> const*>(nullptr);
    if (choice != nullptr)
        for (auto const& each: choice->cases)
            if (each.name.name == type.name)
                declared = &each.parts;
    auto shapes = partShapes(found->parts, declared, whole, type.name);
    return shapes.size() == 1 ? shapes.front() : make(ShapeKind::Tuple, std::move(shapes));
}

std::optional<ShapeId> EffectShapes::base(TypeName const& name,
                                          std::span<ShapeId const> arguments,
                                          EffectLimit const& limit)
{
    auto const* const parts = partsOf(name);
    auto const* const conversion =
        parts == nullptr ? nullptr : std::get_if<ConversionParts>(&parts->definition);
    if (conversion == nullptr || !conversion->base)
        return std::nullopt;
    auto arrows = DeclaredArrows { .effects = conversion->effects.arrows, .ranges = {} };
    auto const* const own = ownDeclaration(name);
    if (auto const* const alias = own == nullptr ? nullptr : std::get_if<syntax::AliasDecl>(&own->definition))
    {
        arrows.effects = effectsOfType(*alias->type).arrows;
        addRanges(*alias->type, arrows.ranges);
    }
    return limitedShape(*conversion->base, arrows, arguments, limit);
}

ShapeId EffectShapes::written(syntax::TypeExpr const& written,
                              std::optional<TypeId> type,
                              EffectLimit const& limit,
                              Unwritten unwritten)
{
    if (type)
    {
        auto const size = measure(_file.types, *type);
        if (isPlain(size))
            return PlainShape;
        if (isTooLarge(size))
            return tooLarge();
    }
    auto const partIds = type ? typedtree::partsOf(_file.types[*type]) : std::vector<TypeId> {};
    auto const partId = [&](std::size_t index) {
        return index < partIds.size() ? std::optional { partIds[index] } : std::nullopt;
    };
    if (auto const* const conditioned = std::get_if<syntax::ConditionedType>(&written.node))
        return this->written(*conditioned->base, type, limit, unwritten);
    if (auto const* const tuple = std::get_if<syntax::TupleType>(&written.node))
    {
        auto parts = std::vector<ShapeId> {};
        for (auto const& element: tuple->elements)
            parts.push_back(this->written(*element, partId(parts.size()), limit));
        return make(ShapeKind::Tuple, std::move(parts));
    }
    if (auto const* const function = std::get_if<syntax::FunctionType>(&written.node))
    {
        auto parameters = std::vector<ShapeId> {};
        auto rest = type;
        for (auto const& parameter: function->parameters)
        {
            auto const* const arrow =
                rest ? std::get_if<typedtree::FunctionType>(&_file.types[*rest]) : nullptr;
            parameters.push_back(
                this->written(*parameter.type,
                              arrow == nullptr ? std::nullopt : std::optional { arrow->parameter },
                              limit));
            rest = arrow == nullptr ? std::nullopt : std::optional { arrow->result };
        }
        auto const isOpen = unwritten == Unwritten::AnyEffects && !function->uses;
        auto shape = this->written(
            *function->result, rest, limit, isOpen ? Unwritten::AnyEffects : Unwritten::NoEffects);
        for (auto const parameter: parameters | std::views::reverse)
        {
            auto own = limit;
            own.allowed = function->uses ? effectsIn(*function->uses) : EffectSet {};
            own.written = written.range;
            auto const node = isOpen ? _graph.addNode() : limited(std::move(own));
            shape = make(ShapeKind::Function, { parameter, shape }, node);
        }
        return shape;
    }
    auto const* const named = std::get_if<syntax::NamedType>(&written.node);
    auto const target = _file.resolved.targets.find(written.id);
    auto const* const name = named == nullptr || target == _file.resolved.targets.end()
                                 ? nullptr
                                 : std::get_if<TypeRef>(&target->second);
    if (name == nullptr)
        return fresh(type);
    auto const typeName = TypeName { .module = name->module, .name = name->name };
    auto const* const declared = partsOf(typeName);
    auto const isBase = declared != nullptr && std::holds_alternative<ConversionParts>(declared->definition);
    auto const writtenArguments = typeArgumentsOf(declared, named->arguments);
    auto arguments = std::vector<ShapeId> {};
    if (isBase)
    {
        // The type of the file is the base, in which the arguments stand somewhere.
        auto types = std::vector<std::optional<TypeId>>(writtenArguments.size());
        auto const partOf = [&](TypeId whole, ShapeKind kind, std::size_t index) {
            auto const& known = _file.types[whole];
            return kindOf(known) == kind ? std::optional { typedtree::partsOf(known).at(index) }
                                         : std::nullopt;
        };
        if (type)
            findArguments<TypeId>(
                typeName, *type, partOf, [&](std::size_t index, TypeId part) { types.at(index) = part; });
        for (auto const& [argument, part]: std::views::zip(writtenArguments, types))
            // No value has anything of one that the base does not use.
            arguments.push_back(type && !part ? PlainShape : this->written(*argument, part, limit));
        auto const shape = base(typeName, arguments, limit);
        return shape ? *shape : unknownShape();
    }
    for (auto const* const argument: writtenArguments)
        arguments.push_back(this->written(*argument, partId(arguments.size()), limit));
    if (!type)
        return unknownShape();
    auto const kind = kindOf(_file.types[*type]);
    return arguments.size() == partIds.size()
               ? make(kind,
                      std::move(arguments),
                      NoEffects,
                      kind == ShapeKind::Named ? variancesOf(typeName) : nullptr)
               : fresh(type);
}

// }}}
// {{{ Sets

EffectNode EffectShapes::limited(EffectLimit limit)
{
    limit.hasUnknownName = limit.hasUnknownName || (limit.written && _unknownLimits.contains(*limit.written));
    auto const node = _graph.addNode();
    _graph.add(node, limit.allowed);
    if (limit.hasUnknownName)
        _graph.add(node, NotKnownEffects, EffectCount::Real);
    _graph.fix(node);
    _limitOf.emplace(node, _limits.size());
    _limits.push_back(std::move(limit));
    return node;
}

EffectLimit const* EffectShapes::limitOf(EffectNode node) const
{
    auto const known = _limitOf.find(node);
    return known == _limitOf.end() ? nullptr : &_limits[known->second];
}

uint32_t EffectShapes::addPlace(EffectPlace place)
{
    _places.push_back(std::move(place));
    return static_cast<uint32_t>(_places.size() - 1);
}

void EffectShapes::connect(EffectEdge const& edge)
{
    if (edge.from == NoEffects || edge.to == NoEffects)
        return;
    _graph.connect(edge);
    if (_codeAround != NoEffects && edge.kind != EffectEdgeKind::Grant && _graph.isFixed(edge.to))
        keepUndeclared(edge);
}

void EffectShapes::keepUndeclared(EffectEdge const& edge)
{
    auto start = edge.from;
    if (edge.kind == EffectEdgeKind::Hold)
    {
        start = _graph.addNode();
        _graph.connect({ .from = edge.from, .to = start, .kind = edge.kind, .place = edge.place });
    }
    auto const from = _graph.addNode();
    _graph.connect({ .from = start,
                     .to = from,
                     .kind = EffectEdgeKind::Undeclared,
                     .count = EffectCount::Real,
                     .place = edge.place });
    _graph.connect({ .from = from,
                     .to = _codeAround,
                     .kind = EffectEdgeKind::Call,
                     .count = EffectCount::Real,
                     .place = edge.place });
}

void EffectShapes::link(EffectNode node, ShapeId shape, uint32_t place)
{
    forEachArrow(shape, ArrowPosition::Both, [&](EffectNode each, ArrowPosition /*position*/) {
        connect({ .from = node, .to = each, .place = place });
        connect({ .from = each, .to = node, .place = place });
    });
}

void EffectShapes::flow(ShapeId from, ShapeId to, SourceRange range)
{
    auto place = std::optional<uint32_t> {};
    auto const placeOfFlow = [&] {
        if (!place)
            place = addPlace({ .range = range, .kind = std::nullopt, .name = {} });
        return *place;
    };
    auto left = std::vector { std::pair { from, to } };
    while (!left.empty())
    {
        auto const [lower, upper] = left.back();
        left.pop_back();
        auto const& source = (*this)[lower];
        auto const& target = (*this)[upper];
        if (lower == upper)
            continue;
        if (source.kind == ShapeKind::Mixed || target.kind == ShapeKind::Mixed)
        {
            auto const isSourceMixed = source.kind == ShapeKind::Mixed;
            link(isSourceMixed ? source.arrow : target.arrow, isSourceMixed ? upper : lower, placeOfFlow());
            continue;
        }
        if (source.kind != target.kind)
        {
            // Both have the same type, so one of the shapes says too little.
            auto const unknown = unknownShape();
            left.emplace_back(lower, unknown);
            left.emplace_back(unknown, upper);
            continue;
        }
        if (source.kind == ShapeKind::Function && target.kind == ShapeKind::Function)
            connect({ .from = source.arrow, .to = target.arrow, .place = placeOfFlow() });
        for (auto const index:
             std::views::iota(std::size_t { 0 }, std::min(source.parts.size(), target.parts.size())))
        {
            auto const variance = varianceOf(source.kind, source.variances, index);
            if (variance != Variance::Opposite)
                left.emplace_back(source.parts[index], target.parts[index]);
            if (variance != Variance::Same)
                left.emplace_back(target.parts[index], source.parts[index]);
        }
    }
}

void EffectShapes::forEachArrow(ShapeId shape,
                                ArrowPosition position,
                                std::function<void(EffectNode, ArrowPosition)> const& visit) const
{
    auto left = std::vector { std::pair { shape, position } };
    auto known = std::set<std::pair<ShapeId, ArrowPosition>> {};
    while (!left.empty())
    {
        auto const next = left.back();
        left.pop_back();
        auto const& whole = (*this)[next.first];
        if (next.first == PlainShape || !known.insert(next).second)
            continue;
        if (whole.kind == ShapeKind::Mixed)
            visit(whole.arrow, ArrowPosition::Both);
        if (whole.kind == ShapeKind::Function && whole.arrow != NoEffects)
            visit(whole.arrow, next.second);
        for (auto const index: std::views::iota(std::size_t { 0 }, whole.parts.size()))
            left.emplace_back(whole.parts[index],
                              positionOf(next.second, varianceOf(whole.kind, whole.variances, index)));
    }
}

std::optional<syntax::NodeId> EffectShapes::usedDefinition(EffectNode node) const
{
    auto const known = _usedDefinitions.find(node);
    return known == _usedDefinitions.end() ? std::nullopt : std::optional { known->second };
}

// }}}
// {{{ Definitions at the top level

void EffectShapes::nameParameter(ShapeId parameter, std::string const& name)
{
    forEachArrow(parameter, ArrowPosition::Taken, [&](EffectNode node, ArrowPosition position) {
        if (isTaken(position))
            _parameterNames.emplace(node, name);
    });
}

void EffectShapes::openParameter(ShapeId parameter, syntax::NodeId definition, uint32_t index)
{
    auto unknown = std::optional<EffectUnknown> {};
    forEachArrow(parameter, ArrowPosition::Taken, [&](EffectNode node, ArrowPosition position) {
        if (!isTaken(position) || limitOf(node) != nullptr)
            return;
        if (!unknown)
        {
            auto const name = _parameterNames.find(node);
            unknown = EffectUnknown { static_cast<uint32_t>(_unknowns.size()) };
            _unknowns.push_back({ .definition = definition,
                                  .index = index,
                                  .name = name == _parameterNames.end() ? std::string {} : name->second });
        }
        _graph.add(node, *unknown);
    });
}

std::optional<EffectSet> EffectShapes::limitBehind(EffectNode node) const
{
    auto found = std::optional<EffectSet> {};
    auto known = std::unordered_set<EffectNode> { node };
    auto left = std::vector { node };
    while (!left.empty())
    {
        auto const next = left.back();
        left.pop_back();
        for (auto const id: _graph.edgesFrom(next))
        {
            auto const& edge = _graph.edge(id);
            if (edge.kind != EffectEdgeKind::Flow || !known.insert(edge.to).second)
                continue;
            if (auto const* const limit = limitOf(edge.to))
                found = found ? intersectionOf(*found, limit->allowed) : limit->allowed;
            else
                left.push_back(edge.to);
        }
    }
    return found;
}

void EffectShapes::openResult(ShapeId result, syntax::NodeId definition, uint32_t count)
{
    auto const addLimits = [&](ShapeId shape, ArrowPosition position) {
        auto isLimited = false;
        forEachArrow(shape, position, [&](EffectNode node, ArrowPosition each) {
            if (each != ArrowPosition::Taken || limitOf(node) != nullptr)
                return;
            if (auto const limit = limitBehind(node))
            {
                isLimited = true;
                _graph.add(node, *limit);
            }
        });
        return isLimited;
    };
    auto rest = result;
    while ((*this)[rest].kind == ShapeKind::Function)
    {
        auto const parameter = part(rest, 0);
        if (!addLimits(parameter, ArrowPosition::Taken))
            openParameter(parameter, definition, count);
        rest = part(rest, 1);
        ++count;
    }
    addLimits(rest, ArrowPosition::Given);
}

std::vector<uint32_t> EffectShapes::parametersIn(EffectNode node, syntax::NodeId definition) const
{
    auto numbers = std::vector<uint32_t> {};
    for (auto const unknown: _graph.value(node).unknowns)
        if (auto const& known = (*this)[unknown]; known.definition == definition)
            numbers.push_back(known.index);
    std::ranges::sort(numbers);
    auto const same = std::ranges::unique(numbers);
    numbers.erase(same.begin(), same.end());
    return numbers;
}

/// Lists the effects of a definition from its shape.
class EffectShapes::Reader
{
  public:
    Reader(EffectShapes& shapes, TypeTable const& types, syntax::NodeId definition):
        _shapes { shapes }, _types { types }, _definition { definition }
    {
    }

    [[nodiscard]] std::vector<ArrowEffects> run(ShapeId shape, TypeId type) &&
    {
        auto index = uint32_t { 0 };
        while (auto const* const function = std::get_if<typedtree::FunctionType>(&_types[type]))
        {
            add(shape, ArrowPosition::Given);
            _parameter = index++;
            read(_shapes.part(shape, 0), function->parameter, ArrowPosition::Taken);
            _parameter.reset();
            shape = _shapes.part(shape, 1);
            type = function->result;
        }
        read(shape, type, ArrowPosition::Given);
        return std::move(_arrows);
    }

  private:
    void add(ShapeId shape, ArrowPosition position)
    {
        auto const kind = _shapes[shape].kind;
        if (kind != ShapeKind::Function && kind != ShapeKind::Mixed)
        {
            auto const all = _shapes.notKnown();
            _arrows.push_back({ .declared = all, .real = all, .ofParameters = {}, .written = {} });
            return;
        }
        auto const node = _shapes[shape].arrow;
        auto const& value = _shapes._graph.value(node);
        auto const* const limit = _shapes.limitOf(node);
        auto entry = ArrowEffects { .declared = value.declared,
                                    .real = value.real,
                                    .ofParameters = _shapes.parametersIn(node, _definition),
                                    .written = limit == nullptr ? std::nullopt : limit->written,
                                    .hasUnknownName = limit != nullptr && limit->hasUnknownName };
        // What a caller gives is only known there. Where the definition can give something too, its number
        // stays beside the others.
        if (position == ArrowPosition::Taken && _parameter
            && std::ranges::contains(entry.ofParameters, *_parameter))
            entry = { .declared = {}, .real = {}, .ofParameters = { *_parameter }, .written = {} };
        _arrows.push_back(std::move(entry));
    }

    void read(ShapeId shape, TypeId type, ArrowPosition position)
    {
        if (_shapes.measure(_types, type).weight == 0)
            return;
        auto const& known = _types[type];
        auto const kind = kindOf(known);
        if (kind == ShapeKind::Function)
            add(shape, position);
        auto const* const named = std::get_if<typedtree::NamedType>(&known);
        auto const* const parts = named == nullptr ? nullptr : _shapes.partsOf(nameOf(*named));
        auto const isBase = parts != nullptr && std::holds_alternative<ConversionParts>(parts->definition);
        // The shape of one that stands for another type is that of its base, where an argument can stand in
        // several places.
        auto places = std::vector<std::vector<ShapeId>>(typedtree::partsOf(known).size());
        if (isBase)
            _shapes.findArguments<ShapeId>(
                nameOf(*named),
                shape,
                [&](ShapeId whole, ShapeKind /*kind*/, std::size_t index) {
                    return std::optional { _shapes.part(whole, index) };
                },
                [&](std::size_t index, ShapeId part) { places.at(index).push_back(part); });
        else
            for (auto const index: std::views::iota(std::size_t { 0 }, places.size()))
                places[index].push_back(_shapes.part(shape, index));
        auto index = std::size_t { 0 };
        for (auto const part: typedtree::partsOf(known))
        {
            readAll(places[index], part, positionOf(position, _shapes.varianceIn(known, index)));
            ++index;
        }
    }

    /// Reads a type that several shapes have, whose effects are added.
    void readAll(std::span<ShapeId const> shapes, TypeId type, ArrowPosition position)
    {
        auto const start = _arrows.size();
        // One that is used nowhere is not known.
        read(shapes.empty() ? PlainShape : shapes.front(), type, position);
        for (auto const shape: shapes | std::views::drop(1))
        {
            auto const end = _arrows.size();
            read(shape, type, position);
            for (auto const index: std::views::iota(std::size_t { 0 }, end - start))
            {
                auto& all = _arrows[start + index];
                auto const& more = _arrows[end + index];
                all.declared = all.declared | more.declared;
                all.real = all.real | more.real;
                all.hasUnknownName = all.hasUnknownName || more.hasUnknownName;
                auto numbers = std::vector<uint32_t> {};
                std::ranges::set_union(all.ofParameters, more.ofParameters, std::back_inserter(numbers));
                all.ofParameters = std::move(numbers);
            }
            _arrows.resize(end);
        }
    }

    EffectShapes& _shapes;
    TypeTable const& _types;
    syntax::NodeId _definition;
    std::optional<uint32_t> _parameter;
    std::vector<ArrowEffects> _arrows;
};

EffectType EffectShapes::typeOf(ShapeId shape, TypeId type, syntax::NodeId definition)
{
    // Each use of one that is too large is an unknown shape anyway.
    auto const isReadable = !isTooLarge(measure(_file.types, type));
    return { .types = &_file.types,
             .type = type,
             .arrows = isReadable ? Reader { *this, _file.types, definition }.run(shape, type)
                                  : std::vector<ArrowEffects> {} };
}

EffectScheme EffectShapes::schemeOf(ShapeId shape,
                                    TypeTable const& types,
                                    TypeId type,
                                    syntax::NodeId definition)
{
    if (isTooLarge(measure(types, type)))
    {
        std::ignore = tooLarge();
        return {};
    }
    return { .arrows = Reader { *this, types, definition }.run(shape, type)
                       | std::views::transform([](ArrowEffects const& each) {
                             return LatentEffects { .own = each.declared,
                                                    .ofParameters = each.ofParameters,
                                                    .hasUnknownName = each.hasUnknownName };
                         })
                       | std::ranges::to<std::vector>() };
}

// }}}

} // namespace endo::frontend
