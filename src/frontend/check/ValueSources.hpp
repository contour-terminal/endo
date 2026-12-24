// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <frontend/catalogue/ResultSources.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/OwnedValues.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

/// Whose the values are that an expression gives and that somebody has to finish.
struct Origin
{
    /// What is known about them. Whoever is not sure never finishes a value.
    enum class Kind : uint8_t
    {
        New,     ///< Each of them is new for sure, or there is none.
        Belongs, ///< Each of them belongs to a name.
        NotSure, ///< Anything else.
    };

    Kind kind {};
    bool hasNew = false; ///< Whether there can be a new one.
    std::string owner;   ///< The name that one of them belongs to; empty if none does.
    bool isOutside =
        false; ///< Whether that name is outside of all functions, so that others can use it, too.
};

/// Finds out where the values come from that an expression or function gives and that somebody has to finish.
///
/// Each function is looked at once, or until nothing changes if it is recursive. What its result holds is
/// then known at each call: new values, those of some of its arguments, or those of a name outside.
class ValueSources
{
  public:
    /// @param file The file, which can have errors; must outlive this object.
    /// @param values Tells by the types what can hold a value; must outlive this object.
    ValueSources(TypedFile const& file, OwnedValues& values);

    /// @return Whose the values are that an expression gives.
    [[nodiscard]] Origin originOf(syntax::Expr const& expr);

    /// @param locals Some names of values.
    /// @return How often one of these values is in what an expression gives.
    [[nodiscard]] Kept keptIn(syntax::Expr const& expr, std::span<typedtree::LocalId const> locals);

    /// @param locals Some names of values.
    /// @return Whether nothing gives these values on but functions that the program takes as arguments, of
    ///         which the type does not say that they give such a value.
    [[nodiscard]] bool isGivenByCallerOnly(syntax::Expr const& expr,
                                           std::span<typedtree::LocalId const> locals);

    /// @return The arguments of a call that are in its result exactly once for sure. Those for a function
    /// that
    ///         is passed on do not count.
    [[nodiscard]] std::vector<syntax::Expr const*> givenOnBy(syntax::Expr const& call);

    /// @return What is known about the functions at the top level and the properties that can be read, by
    /// their
    ///         names in ResolvedFile::bindings.
    [[nodiscard]] std::map<std::string, ResultSources, std::less<>> functions() const;

  private:
    /// Tells apart what is in a value: a local, or a `_` that stands for an argument.
    using Name = uint64_t;

    /// What the value of an expression holds.
    struct Held
    {
        struct Local
        {
            Kept kept {};
            std::string_view text;
            bool isFunction = false; ///< Whether the value is a result of the function with this name.
            bool isByCaller = false; ///< Whether only a function that is an argument can give it on.

            bool operator==(Local const&) const = default;
        };

        bool hasNew = false;
        bool isUnsure = false;
        bool isCircle = false;        ///< Whether it only comes from a function that is still looked at.
        std::string owner;            ///< See ResultSources::owner.
        std::map<Name, Local> locals; ///< The names in the expression whose values it holds.

        bool operator==(Held const&) const = default;
    };

    /// What a function gives.
    struct Function
    {
        Held given; ///< Whatever its arguments are.
        std::vector<Kept> parameters;

        bool operator==(Function const&) const = default;
    };

    /// What a name in the file stands for.
    struct Definition
    {
        std::string_view text;
        /// The key in _functions, if it is a function of the file that is always the same.
        std::optional<syntax::NodeId> function;
        /// What it is a name for, if a pattern takes that as a whole; null if it does not.
        syntax::Expr const* value = nullptr;
    };

    /// A function of the file.
    struct Source
    {
        syntax::NodeId name {};
        syntax::Binding const* binding = nullptr;
    };

    /// An argument and the parameter that takes it.
    struct Argument
    {
        std::size_t parameter = 0;
        syntax::Expr const* value = nullptr;
    };

    /// A function with the arguments that it is given.
    struct Application
    {
        syntax::Expr const* function = nullptr;
        std::vector<Argument> arguments;
    };

    // {{{ The functions of the file

    /// Notes what the names in a part of the file stand for, and all functions in it, the inner ones first.
    template <typename Part>
    void collect(Part const& part, std::vector<Source>& found);
    void define(syntax::Pattern const& name, bool isFunction);
    /// Notes which names of a pattern stand for a whole expression that is written in the subject.
    void noteValues(syntax::Pattern const& pattern, syntax::Expr const& subject);
    /// Finds out what these functions give, which can call each other.
    void examine(std::span<Source const> functions);
    [[nodiscard]] Function functionOf(syntax::Binding const& binding);
    /// @return Whether a `?` in a function gives out an `Error` that can hold a value.
    template <typename Part>
    [[nodiscard]] bool givesErrors(Part const& part);

    // }}}
    // {{{ Values

    [[nodiscard]] Held const& heldIn(syntax::Expr const& expr);
    [[nodiscard]] Held find(syntax::Expr const& expr);
    /// @return Something that can hold, or give when it is called, the value of every name in a part of the
    ///         file.
    template <typename Part>
    [[nodiscard]] Held unknownIn(Part const& part);
    [[nodiscard]] Held ofName(syntax::Expr const& name, Target const* target);
    [[nodiscard]] Held ofCall(syntax::Expr const& call);
    [[nodiscard]] Held ofMatch(syntax::Match const& match);
    [[nodiscard]] Held ofBlock(std::span<syntax::StmtPtr const> statements, syntax::Expr const* last);
    [[nodiscard]] Held ofElements(syntax::Comprehension const& list);
    [[nodiscard]] Held all(std::span<syntax::ExprPtr const> parts);
    [[nodiscard]] Held all(std::span<syntax::FieldInit const> fields);
    /// @return Whether a field is the only part of its record or tuple that can hold a value.
    [[nodiscard]] bool isOnlyPart(syntax::Field const& field);

    // }}}
    // {{{ Calls

    [[nodiscard]] Application applicationOf(syntax::Expr const& call) const;
    /// @return What an expression that is a function gives.
    [[nodiscard]] Function functionIn(syntax::Expr const& expr);
    /// @param function What an Application applies. The base of a member is one of its arguments there.
    [[nodiscard]] Function rootFunction(syntax::Expr const& function);
    [[nodiscard]] Function namedFunction(syntax::Expr const& name);
    [[nodiscard]] Function functionOf(std::span<syntax::Pattern const* const> parameters,
                                      syntax::Expr const& body);
    /// @param application A function with some or all of its arguments.
    /// @return What it still needs and gives.
    [[nodiscard]] Function apply(Application const& application);
    /// @return How often an argument is in the result.
    [[nodiscard]] Kept keptAs(Function const& function, Argument const& argument, Kept byFunctions) const;
    /// @return What the functions among the arguments do with what they are given.
    [[nodiscard]] Kept keptByFunctions(Application const& application);

    // }}}
    // {{{ Sets of values

    /// @return How often what a pattern takes apart is in a result.
    /// @param held The result, from which the names of the pattern are not taken out.
    [[nodiscard]] Kept keptBy(syntax::Pattern const& pattern, Held const& held);
    /// Takes the names of a pattern out, whose values are now those of what it takes apart.
    void forget(syntax::Pattern const& pattern, Held& held) const;
    /// @return What of a value is in something that holds it so often.
    [[nodiscard]] static Held scaled(Held held, Kept kept);
    /// @return The same if a name stands for the value, so that nobody sees which of several it is.
    [[nodiscard]] static Held named(Held held, Kept kept);
    /// @return Held::Local::isByCaller of a name that is in two values.
    [[nodiscard]] static bool isByCallerInBoth(Held::Local const& left, Held::Local const& right);
    /// @return One of two values.
    [[nodiscard]] static Held either(Held left, Held const& right);
    /// @return Something with both values in it.
    [[nodiscard]] static Held both(Held left, Held const& right);

    // }}}

    TypedFile const& _file;
    OwnedValues& _values;
    std::map<typedtree::LocalId, Definition>
        _locals; ///< Those of the current definition; only for collect().
    std::unordered_map<syntax::NodeId, syntax::Expr const*>
        _named;                                                  ///< See Definition::value, by the patterns.
    std::unordered_map<syntax::NodeId, Definition> _definitions; ///< By the uses and definitions of locals.
    std::unordered_map<syntax::NodeId, Function> _functions;     ///< By the nodes of their names.
    std::unordered_map<syntax::NodeId, Held> _held;              ///< The answers of heldIn().
};

} // namespace endo::frontend
