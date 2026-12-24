// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <frontend/Diagnostic.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Modules.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/syntax/Syntax.hpp>

namespace endo::frontend
{

class NameTable;

/// What a name at the top level of a file, or of an inline module in it, stands for.
enum class BindingKind : uint8_t
{
    Value,    ///< A value.
    Function, ///< It has parameters, or its whole right side is a `fun`.
    Getter,   ///< The `get` of a property.
    Setter,   ///< The `set` of a property.
};

/// A function or value of a file. Its index in ResolvedFile::bindings is its number in a TopLevelRef.
struct ResolvedBinding
{
    /// The name, with its inline modules, as in `Inner.x`. Empty for `let use _`.
    std::string name;
    BindingKind kind {};              ///< What it is.
    syntax::Visibility visibility {}; ///< Where it can be seen.
    syntax::NodeId node {};           ///< The NamePattern; for a property that of the word `get` or `set`.
    /// The number of locals of a function; more can be numbered from there on. A value has none of its own,
    /// those in its definition belong to `main`.
    uint32_t localCount = 0;
    uint32_t arity = 0; ///< The number of parameters, those of a `fun` included; 0 for a value.
    /// The number of parameters in front of `...rest`; nothing if there is no such parameter.
    std::optional<uint32_t> fixedArguments;
    bool isMutable = false; ///< Whether it is made with `let mut`.
};

/// A name that is defined and that nothing uses.
struct UnusedName
{
    std::string name;
    SourceRange range; ///< Where it is defined.
};

/// A place with a name of which nothing is known because of an error elsewhere.
struct LostName
{
    SourceRange range; ///< The place.
    std::string name;  ///< The name, up to the part that is not known.
};

/// A file with what its names refer to.
struct ResolvedFile
{
    syntax::File file;           ///< The file.
    typedtree::FileKind kind {}; ///< What kind of file it is.
    SourceAccess sources {};     ///< Whether a session file can run others; a typed line always can.
    /// What the names in expressions, patterns and types refer to; a name with an error is not there. For a
    /// name with modules in front, `M.x` in an expression, it is stored at the Field that names `x`. A
    /// pattern that defines a name has the target of that definition.
    std::unordered_map<syntax::NodeId, Target> targets;
    /// The assignments that do nothing, by the nodes of the `<-`: those to settings that do not exist for
    /// now. A warning has been reported. Nothing in them has a target or type, and they are not in the tree.
    std::unordered_set<syntax::NodeId> withoutEffect;
    /// The modules that the file imports itself, by their names in the whole program, in the order in which
    /// they initialise. Each is there once.
    std::vector<std::string> imports;
    /// The statements that are read as something else than what was meant, in the order of their places: they
    /// have a clause behind the body. This has been reported, and their types would only cause more errors.
    std::vector<SourceRange> misread;
    std::vector<LostName> lost; ///< Names that are unknown because of an error that has been reported.
    /// What a session opens at its top level, since it stays open for later commands; null for other files.
    std::shared_ptr<NameTable const> opened;
    std::vector<ResolvedBinding> bindings; ///< Its functions and values, in the order of their definitions.
    uint32_t mainLocalCount =
        0; ///< The number of locals outside of functions, see ResolvedBinding::localCount.
    /// What a `let` in a block defines, the private definitions, and the values of a script, if nothing uses
    /// them. Those of `let use` and `let export` have an effect of their own, and a name that begins with `_`
    /// is meant to be unused.
    std::vector<UnusedName> unused;
};

/// Finds out what each name in a file refers to, and reports those that refer to nothing.
/// @param file The file.
/// @param kind What kind of file it is.
/// @param catalogue The built-in names.
/// @param imported The modules that the file imports. One that is missing there has been reported.
/// @param diagnostics Receives the errors, in the order of their places.
/// @param access What a session file can do with the properties of the shell. The kind does not tell, since a
///               completer is a session file too. All other files have none of them.
/// @param earlier Names of earlier commands: behind the file's own, before the built-in ones. Null for a
/// file,
///                which sees none of them.
/// @return The file with the targets of its names.
[[nodiscard]] ResolvedFile resolve(syntax::File file,
                                   typedtree::FileKind kind,
                                   Catalogue const& catalogue,
                                   ModuleExports const& imported,
                                   Diagnostics& diagnostics,
                                   PropertyAccess access = PropertyAccess::Full,
                                   NameTable const* earlier = nullptr);

/// @param file A file.
/// @return What its bindings are in a ModuleInterface, by their numbers. In a session, a second `x` is `x:2`,
///         and private bindings are nothing. The halves of a property have one name.
[[nodiscard]] std::vector<std::optional<std::string>> interfaceNamesOf(ResolvedFile const& file);

/// @param file A module or session.
/// @param name Its name in the whole program, see ImportedModule::name.
/// @return What other files can know about it.
[[nodiscard]] ModuleInterface interfaceOf(ResolvedFile const& file, std::string name);

} // namespace endo::frontend
