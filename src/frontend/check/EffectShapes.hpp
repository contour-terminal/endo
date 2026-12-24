// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <frontend/check/EffectGraph.hpp>
#include <frontend/check/EffectInference.hpp>
#include <frontend/check/Target.hpp>

/// @file EffectShapes.hpp
/// Types with a set of an EffectGraph for each `->`.

namespace endo::frontend
{

/// A type with a set for each `->` in it.
enum class ShapeId : uint32_t
{
};

/// The shape of all types without a `->` and without type variables: nothing can be lost in them.
inline constexpr auto PlainShape = ShapeId { 0 };

/// The set of an arrow that does nothing and that nothing is ever given to.
inline constexpr auto NoEffects = EffectNode { 0 };

/// What a shape is made of.
enum class ShapeKind : uint8_t
{
    Plain,    ///< See PlainShape.
    Variable, ///< A type variable of the definition around it.
    Mixed,    ///< Nothing is known about it: one set stands for all its arrows, and has NotKnownEffects.
    Function, ///< Its parts are the parameter and the result.
    List,
    Option,
    Result, ///< Its parts are the types of `Ok` and `Error`.
    Tuple,
    Ref,
    Lazy,
    Seq,
    Named, ///< A record or union. Its parts are the type arguments.
};

/// How a part of a type is used when a value of the type goes from one place to another. The values are bits.
enum class Variance : uint8_t
{
    None = 0b00,     ///< Not at all.
    Same = 0b01,     ///< It goes in the same direction.
    Opposite = 0b10, ///< What the whole gives, the part takes, as the parameter of a function.
    Both = 0b11,     ///< In both directions, as the content of a `ref`.
};

/// See ShapeId.
struct Shape
{
    ShapeKind kind {};              ///< What it is.
    bool hasVariables = false;      ///< Whether a type variable is in it.
    uint32_t variable = 0;          ///< The number of a Variable.
    EffectNode arrow { NoEffects }; ///< The set of a Function or Mixed.
    std::vector<ShapeId> parts;     ///< Its parts.
    /// How a Named uses its parts; null if that is not known.
    std::vector<Variance> const* variances = nullptr;
};

/// Who decides which function is at a place of the type of a definition. The parameter of a parameter is up
/// to the definition again. The values are bits.
enum class ArrowPosition : uint8_t
{
    Given = 0b01, ///< The definition gives it.
    Taken = 0b10, ///< Whoever uses the definition gives it.
    Both = 0b11,  ///< Either, as in the arguments of a named type.
};

/// Where a function is given that may only have some effects.
struct EffectLimit
{
    EffectMismatch::Kind kind {};       ///< Where it is.
    typedtree::EffectSet allowed;       ///< The effects.
    std::string taker;                  ///< See EffectMismatch.
    std::optional<SourceRange> written; ///< See EffectMismatch.
    std::optional<SourceRange> body;    ///< The body of a `lazy` or `seq`.
    bool hasUnknownName = false;        ///< Whether it takes everything, see LatentEffects.
};

/// What an edge of the graph stands for.
struct EffectPlace
{
    SourceRange range; ///< Where.
    std::optional<CauseKind>
        kind;         ///< What has the effects; nothing if a function only goes from place to place.
    std::string name; ///< See EffectCause.
};

/// The effects at one arrow of a definition.
struct ArrowEffects
{
    typedtree::EffectSet declared;      ///< Those that callers count.
    typedtree::EffectSet real;          ///< Those that there really are.
    std::vector<uint32_t> ofParameters; ///< See LatentEffects.
    std::optional<SourceRange> written; ///< The FunctionType in this file that has the arrow.
    bool hasUnknownName = false;        ///< See LatentEffects.
};

/// The type of a function or value with its effects.
struct EffectType
{
    typedtree::TypeTable const* types {}; ///< Has the type.
    typedtree::TypeId type {};            ///< The type.
    std::vector<ArrowEffects> arrows;     ///< Its entries, in the order of EffectScheme.
};

/// Whose effects are not known.
struct UnknownEffects
{
    syntax::NodeId definition {}; ///< The definition at the top level.
    uint32_t index = 0;           ///< Which of the parameters in its type.
    std::string name;             ///< The name of the parameter; can be empty.
};

/// Makes shapes and lets one flow into another.
class EffectShapes
{
  public:
    /// @param file The file; must outlive this object.
    /// @param imported The modules that it imports; must outlive this object.
    /// @param graph Receives the sets; must outlive this object.
    /// @param names What the name of an effect that does not exist means in the file.
    EffectShapes(TypedFile const& file,
                 ModuleExports const& imported,
                 EffectGraph& graph,
                 UnknownNames names);

    /// @return What a shape is made of. Another shape can end the reference.
    [[nodiscard]] Shape const& operator[](ShapeId shape) const { return _shapes[std::to_underlying(shape)]; }

    /// @return A part of a shape; what has no parts stands for them itself.
    [[nodiscard]] ShapeId part(ShapeId shape, std::size_t index) const;

    // {{{ What is not known

    /// @param place What is looked at from now on, for notKnown() and tooLarge().
    /// @return What was looked at before.
    SourceRange lookAt(SourceRange place) { return std::exchange(_place, place); }

    /// Something is not known. Every place that finds nothing where there should be something has to call
    /// this or one of the next two, and never may take no effects instead.
    /// @return NotKnownEffects.
    [[nodiscard]] typedtree::EffectSet notKnown();

    /// The same for a value or type.
    /// @return A shape that stands for any type and can do anything.
    [[nodiscard]] ShapeId unknownShape();

    /// @param type The type of a value; nothing if it is not known.
    /// @return The shape, or an unknown one if it says less than the type.
    [[nodiscard]] ShapeId checked(ShapeId shape, std::optional<typedtree::TypeId> type);

    /// @return The places at which something was not known.
    [[nodiscard]] std::vector<SourceRange> const& unknownPlaces() const noexcept { return _unknownPlaces; }

    /// @return The first place with a type that is too large.
    [[nodiscard]] std::optional<SourceRange> const& tooLargePlace() const noexcept { return _tooLargePlace; }

    // }}}
    // {{{ New shapes

    /// @param arrow The set of a function; NoEffects for all others.
    /// @param variances See Shape.
    ShapeId make(ShapeKind kind,
                 std::vector<ShapeId> parts,
                 EffectNode arrow = NoEffects,
                 std::vector<Variance> const* variances = nullptr);

    /// @param type A type of the file; nothing if it is not known.
    /// @return A shape whose sets are new.
    [[nodiscard]] ShapeId fresh(std::optional<typedtree::TypeId> type);

    /// Makes the shape for one use of a definition.
    /// @param type The type of the definition.
    /// @param variables What each type variable stands for.
    /// @param taker The name of the definition.
    /// @param definition The definition, if it is in this file.
    [[nodiscard]] ShapeId instance(EffectType const& type,
                                   std::span<ShapeId const> variables,
                                   std::string_view taker,
                                   std::optional<syntax::NodeId> definition);

    /// What a function type means whose effects are not written.
    enum class Unwritten : uint8_t
    {
        NoEffects,  ///< It has none.
        AnyEffects, ///< It is a parameter that takes any function.
    };

    /// Makes the shape of a type in the source. What is written there is a limit.
    /// @param written The type.
    /// @param type The same as a type of the file; nothing if it is not known.
    /// @param limit Where it is; its `allowed` and `written` do not count.
    [[nodiscard]] ShapeId written(syntax::TypeExpr const& written,
                                  std::optional<typedtree::TypeId> type,
                                  EffectLimit const& limit,
                                  Unwritten unwritten = Unwritten::NoEffects);

    /// @param type A record or union.
    /// @param whole The shape of a value.
    /// @param name The name of a field.
    /// @return The shapes of the field, in a union one for each case that has it.
    [[nodiscard]] std::vector<ShapeId> field(typedtree::NamedType const& type,
                                             ShapeId whole,
                                             std::string_view name);

    /// @param type A case of a union that the file or a module declares.
    /// @param whole The shape of a value.
    /// @return The shape of what the case holds, several parts as a tuple; nothing if it holds nothing.
    [[nodiscard]] std::optional<ShapeId> content(CaseRef const& type, ShapeId whole);

    /// @param name A named type whose values are those of another type.
    /// @param arguments The shapes of its type arguments.
    /// @return The shape of that other type; nothing if it is no such type.
    [[nodiscard]] std::optional<ShapeId> base(TypeName const& name,
                                              std::span<ShapeId const> arguments,
                                              EffectLimit const& limit);

    /// @return Whether it is known what a type is made of.
    [[nodiscard]] bool isResolved(typedtree::NamedType const& type) const;

    /// @return What the type of a named type is made of; null if it is not known.
    [[nodiscard]] TypeParts const* partsOf(TypeName const& name) const;

    /// @param replacements What type variables stand for, by their numbers.
    /// @return A shape with the same sets, but without these variables.
    [[nodiscard]] ShapeId substitute(ShapeId shape,
                                     std::unordered_map<uint32_t, ShapeId> const& replacements);

    // }}}
    // {{{ Sets

    /// @return A new set that may only have some effects. What is given to it is compared, but not added.
    [[nodiscard]] EffectNode limited(EffectLimit limit);

    /// @return The limit of a set; null if it has none.
    [[nodiscard]] EffectLimit const* limitOf(EffectNode node) const;

    /// @return The number of the place, for EffectEdge::place.
    [[nodiscard]] uint32_t addPlace(EffectPlace place);

    /// @return The place of an edge.
    [[nodiscard]] EffectPlace const& placeOf(EffectEdge const& edge) const { return _places[edge.place]; }

    /// Connects two sets, unless one is NoEffects. If the second one is limited, it takes nothing, and what
    /// the first one has without declaring it goes to codeAround(). That includes every way into a `lazy`, a
    /// `seq` and a type that is written, since all of them end here.
    void connect(EffectEdge const& edge);

    /// @return The set of the code around the current place that is not limited itself; NoEffects if
    /// undeclared
    ///         effects do not matter.
    [[nodiscard]] EffectNode codeAround() const noexcept { return _codeAround; }

    /// @param code The set that takes the place of codeAround() from now on.
    /// @return The former one.
    EffectNode codeAround(EffectNode code) noexcept { return std::exchange(_codeAround, code); }

    /// A value goes where one of another shape is expected.
    /// @param range Where the value stands.
    void flow(ShapeId from, ShapeId to, SourceRange range);

    /// Calls a function for each arrow.
    /// @param position That of the whole.
    void forEachArrow(ShapeId shape,
                      ArrowPosition position,
                      std::function<void(EffectNode, ArrowPosition)> const& visit) const;

    /// @return The definition whose use made a set, if it is in this file.
    [[nodiscard]] std::optional<syntax::NodeId> usedDefinition(EffectNode node) const;

    // }}}
    // {{{ Definitions at the top level

    /// Notes the name of a parameter for messages.
    void nameParameter(ShapeId parameter, std::string const& name);

    /// Gives the number of a parameter to all arrows in it that a caller provides.
    void openParameter(ShapeId parameter, syntax::NodeId definition, uint32_t index);

    /// Does the same for the parameters in the type of the result. One that ends up where only some effects
    /// are allowed gets that limit.
    /// @param count The number of parameters of the definition.
    void openResult(ShapeId result, syntax::NodeId definition, uint32_t count);

    /// @return Whose effects are not known.
    [[nodiscard]] UnknownEffects const& operator[](EffectUnknown unknown) const
    {
        return _unknowns[std::to_underlying(unknown)];
    }

    /// @return What callers have to know about a definition. The graph has to be solved.
    [[nodiscard]] EffectType typeOf(ShapeId shape, typedtree::TypeId type, syntax::NodeId definition);

    /// @param types Has the type; must outlive this object.
    /// @param type The type of the definition; its named types can stand for others.
    /// @return The same in the form for other files.
    [[nodiscard]] EffectScheme schemeOf(ShapeId shape,
                                        typedtree::TypeTable const& types,
                                        typedtree::TypeId type,
                                        syntax::NodeId definition);

    /// @return What a set has of the effects of the parameters of a definition.
    [[nodiscard]] std::vector<uint32_t> parametersIn(EffectNode node, syntax::NodeId definition) const;

    // }}}

  private:
    /// What decides how a type is handled.
    struct Measure
    {
        uint32_t weight = 0;   ///< The number of arrows and variables in it.
        uint32_t height = 0;   ///< The number of levels.
        bool hasBases = false; ///< Whether a named type in it may stand for another type, or is not known.
    };

    /// The effects written in a declaration.
    struct DeclaredArrows
    {
        std::vector<LatentEffects> effects;
        std::vector<SourceRange> ranges; ///< Empty for another file.
    };

    class InstanceBuilder;
    class LimitedBuilder;
    class Reader;

    [[nodiscard]] Measure measure(typedtree::TypeTable const& types, typedtree::TypeId type) const;

    [[nodiscard]] static bool isPlain(Measure const& measure)
    {
        return measure.weight == 0 && !measure.hasBases;
    }

    [[nodiscard]] static bool isTooLarge(Measure const& measure);
    [[nodiscard]] ShapeId variable(uint32_t number);
    /// Finds the type arguments of a type that stands for another one in something that is made like that
    /// one.
    /// @param name The type.
    /// @param whole What is made like its base type: a type of the file, or a shape.
    /// @param partOf Gives a part of such a thing, by the kind of the whole and its number; nothing if the
    /// whole
    ///               is of another kind.
    /// @param visit Gets the number of an argument and what stands in its place, for each place.
    template <typename Whole, typename PartOf>
    void findArguments(TypeName const& name,
                       Whole whole,
                       PartOf const& partOf,
                       std::function<void(std::size_t, Whole)> const& visit) const;

    /// Finds out from the declaration of a type how it uses its type arguments.
    /// @return One entry for each argument; null if the type is not known.
    [[nodiscard]] std::vector<Variance> const* variancesOf(TypeName const& name);
    /// Adds what the parts of a type use to `known`.
    /// @return The named types in the parts.
    std::vector<TypeName> addUses(TypeName const& name,
                                  std::map<TypeName, std::vector<Variance>>& known) const;
    /// @return How a type uses one of its parts.
    [[nodiscard]] Variance varianceIn(typedtree::Type const& type, std::size_t part);
    [[nodiscard]] ShapeId mixed();
    [[nodiscard]] ShapeId tooLarge();
    void link(EffectNode node, ShapeId shape, uint32_t place);
    [[nodiscard]] std::optional<typedtree::EffectSet> limitBehind(EffectNode node) const;
    void declareOwn(std::span<syntax::StmtPtr const> statements, std::string const& prefix);
    void declareImported(ModuleInterface const& module);
    [[nodiscard]] syntax::TypeDecl const* ownDeclaration(TypeName const& name) const;
    [[nodiscard]] std::vector<ShapeId> partShapes(std::span<TypePart const> parts,
                                                  std::vector<syntax::FieldDecl> const* own,
                                                  ShapeId whole,
                                                  std::string_view taker);
    [[nodiscard]] ShapeId limitedShape(Scheme const& function,
                                       DeclaredArrows const& arrows,
                                       std::span<ShapeId const> variables,
                                       EffectLimit const& limit);

    /// Notes the function types whose `uses` names an effect that does not exist.
    void findUnknownLimits();
    /// Passes undeclared effects to codeAround().
    /// @param edge An edge to a limited set.
    void keepUndeclared(EffectEdge const& edge);

    TypedFile const& _file;
    EffectGraph& _graph;
    EffectNode _codeAround { NoEffects };
    std::set<SourceRange> _unknownLimits; ///< See findUnknownLimits(); empty with UnknownNames::Refused.
    SourceRange _place;                   ///< See lookAt().
    std::vector<SourceRange> _unknownPlaces;
    std::optional<SourceRange> _tooLargePlace;
    std::vector<Shape> _shapes;
    std::vector<EffectLimit> _limits;
    std::unordered_map<EffectNode, std::size_t> _limitOf;
    std::vector<EffectPlace> _places;
    std::vector<UnknownEffects> _unknowns;
    std::unordered_map<EffectNode, std::string> _parameterNames;
    std::unordered_map<EffectNode, syntax::NodeId> _usedDefinitions;
    std::map<std::string, syntax::TypeDecl const*, std::less<>> _ownTypes;
    std::map<std::string_view, ModuleInterface const*>
        _modules;                                         ///< Also those that only other modules import.
    std::map<TypeName, std::vector<Variance>> _variances; ///< What variancesOf() found.
    /// What measure() found, by the table and the number of the type. The tables outlive this object.
    mutable std::unordered_map<typedtree::TypeTable const*, std::vector<Measure>> _measures;
};

/// @return The arguments of a type that stand for types, and not for values.
/// @param parts What the type is made of.
/// @param arguments All of them.
[[nodiscard]] std::vector<syntax::TypeExpr const*> typeArgumentsOf(
    TypeParts const* parts, std::span<syntax::TypePtr const> arguments);

} // namespace endo::frontend
