// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/syntax/Syntax.hpp>
#include <typedtree/Effects.hpp>

/// @file FileEffects.hpp
/// What is known about the effects of a file, and about whether what repeats in it ends.

namespace endo::frontend
{

/// Whether something that repeats ends.
enum class Ending : uint8_t
{
    Shown,         ///< It ends.
    WaitsForProof, ///< It has a measure, found or written, that only a proof can confirm.
    NotShown,      ///< Nothing says that it ends: it has the effect `diverge`.
};

/// The same with the place that decides it.
struct EndingOf
{
    Ending ending {};  ///< Whether it ends.
    SourceRange range; ///< The call that decides, or the `while`.
    /// With NotShown: what a `decreases` could name, as in `b` for `gcd b (a % b)`; else empty.
    std::string measure;
    /// If several functions call each other, the first of them in the file, at its NamePattern. Those with
    /// the same one end together or not at all.
    std::optional<syntax::NodeId> circle;
    /// Then also the one that is called at `range`.
    std::optional<syntax::NodeId> callee;
};

/// What repeats in a file.
struct Endings
{
    std::unordered_map<syntax::NodeId, EndingOf>
        functions; ///< Each function that calls itself, also through others, at its NamePattern.
    std::unordered_map<syntax::NodeId, EndingOf> loops; ///< Each `while`, at its statement.
    /// The other functions of each `let rec`, at their NamePatterns: they have no call of themselves that
    /// matters. One that is in neither list counts as if it never ended.
    std::unordered_set<syntax::NodeId> straight;
};

/// What has an effect.
enum class CauseKind : uint8_t
{
    Call,      ///< The call of a function.
    Command,   ///< A command.
    Prints,    ///< A pipeline whose output is not captured.
    Redirect,  ///< A redirect of a command.
    Pattern,   ///< A word of a command that matches files.
    Home,      ///< A `~` in a command.
    Property,  ///< Reading or writing a property.
    Export,    ///< A `let export`.
    Finishes,  ///< The end of a block, which finishes the value of a `let use`.
    Ref,       ///< The use of a `ref`.
    Keeps,     ///< Keeping a value that holds a ref, or a function that uses one.
    Variable,  ///< The use of a `let mut` at the top level.
    Loop,      ///< A `while` that may not end.
    Sequence,  ///< Going through a `seq`, which may not end. The name is that of the function that does it.
    Collected, ///< Building a value of a type that is marked with `gc`. The name is that of the type.
    Recursion, ///< A function that calls itself and may not end. The name is that of the one between, if any.
};

/// Why a body has an effect.
struct EffectCause
{
    typedtree::Effect effect {};           ///< The effect.
    CauseKind kind {};                     ///< What has it.
    std::string name;                      ///< What is called or used, as the source writes it; can be empty.
    SourceRange range;                     ///< Where.
    std::optional<syntax::NodeId> through; ///< The definition in this file that brings it, to follow the way.
};

/// What the code of a function does.
struct BodyEffects
{
    /// All of them, where callers count what is declared. The numbers of a local function are left out: what
    /// it does with the parameters of the function around it counts there.
    LatentEffects effects;
    /// The same, but with what the definitions of this file really do. Of an exported one, what it declares
    /// counts too. A fix writes these, so that few passes are enough, but `diverge` only where a called
    /// function declares it. The `diverge` of an EndingOf with a `measure` is not in it.
    typedtree::EffectSet complete;
    /// The first in the source for each effect, in the order of the places. The end of a block counts only if
    /// nothing else has the effect. For `diverge`, a loop or recursion of the body itself comes first.
    std::vector<EffectCause> causes;
    /// Whether it also has the effects of a function that it is given: one of its own parameters, or of the
    /// function around it.
    bool hasOthers = false;
    /// Its own type variables that cannot stand for a type that holds a ref, see EffectScheme::shown: indices
    /// in Generics::variables, ascending.
    std::vector<uint32_t> shown;
    /// The same for EffectScheme::kept.
    std::vector<uint32_t> kept;
};

/// A function that is given where its effects are not allowed.
struct EffectMismatch
{
    /// Where it is given.
    enum class Kind : uint8_t
    {
        Argument,  ///< To a function.
        Written,   ///< As a value whose type is written.
        Field,     ///< To a field of a record or a case of a union.
        Lazy,      ///< It is called in a `lazy`.
        Seq,       ///< It is called in a `seq`.
        Condition, ///< It is called in the condition of a clause.
        /// No function is given: the type at this place is too large, so that nothing is known about the
        /// functions in it. Only the first place is reported.
        TooLarge,
        /// A value that holds a ref, although `taker` makes a text of values of any type. The place is that
        /// of the argument, and `what` its name if it is a ref itself. If `taker` is only given on as a
        /// function, the place is its own.
        Text,
        /// The same if `taker` keeps the value in a `lazy`, a `seq` or a function that it gives out. Then a
        /// function that uses a ref is wrong as well.
        Kept,
        Thread, ///< It runs on another thread, where nobody may change what others see.
        Lock,   ///< It runs while a lock is held.
    };

    /// Why it does not fit.
    enum class Reason : uint8_t
    {
        Effects,   ///< It has too many.
        Parameter, ///< The effects of a parameter are not known.
        Kept,      ///< It keeps a parameter whose effects are not known.
        Holder,    ///< It keeps a value that holds a ref.
        Ref,       ///< It uses a local ref, or holds a ref.
        TooLarge,  ///< Its type is too large to look through, so it may hold a ref.
    };

    Kind kind {};                 ///< Where it is given.
    Reason reason {};             ///< Why it does not fit.
    SourceRange range;            ///< The function, or in a `lazy` or `seq` the call.
    typedtree::EffectSet given;   ///< Its effects. Empty if `what` is the reason.
    typedtree::EffectSet allowed; ///< Those that it may have.
    std::string taker;            ///< The function that takes it, or the field.
    std::string what;   ///< The parameter whose effects are not known, or the local ref; else empty.
    std::string helper; ///< A local function whose uses share their effects, if that is the reason.
    std::optional<SourceRange> written; ///< The FunctionType in this file that would have to change.
};

/// The effects in a file.
struct EffectsOfFile
{
    /// What functions do, by the NamePattern, or by the word `get` or `set`; also local functions.
    std::unordered_map<syntax::NodeId, BodyEffects> bodies;
    /// The effects in the types of the names at the top level only, by the NamePattern. The entries belong to
    /// the type in TypedFile::exports. A private name is not there; they belong to TypedFile::typeOf then.
    std::unordered_map<syntax::NodeId, EffectScheme> definitions;
    BodyEffects main;                       ///< The code at the top level.
    std::vector<EffectMismatch> mismatches; ///< In the order of the places.
    /// Where something was not known, so that it counts as NotKnownEffects. In a file without errors, only
    /// what a module does not say about its functions.
    std::vector<SourceRange> notKnown;
};

} // namespace endo::frontend
