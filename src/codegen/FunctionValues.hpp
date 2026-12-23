// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/FunctionBuilder.hpp>
#include <typedtree/Tree.hpp>

/// @file FunctionValues.hpp
/// How functions look as values: see "Functions" in runtime.wat.

namespace endo::codegen
{

class Lowering;
class ModuleContext;

/// The most arguments that a generic entry takes one by one. If there are more, it takes all of them in one
/// array.
inline constexpr auto MostSeparateArguments = std::size_t { 8 };

/// The fields of `$function` in runtime.wat. What the function captured follows them.
enum class FunctionField : uint8_t
{
    Arity,        ///< The number of parameters.
    Code,         ///< The generic entry.
    FirstCapture, ///< The first captured value.
};

/// Names the type or function in runtime.wat for a number of arguments.
/// @param prefix What it starts with, such as "code_".
/// @param count The number of arguments.
/// @return Such as "code_2", or "code_many" above MostSeparateArguments.
[[nodiscard]] std::string nameForArguments(std::string_view prefix, std::size_t count);

/// Adds a generic entry to the module: a function that takes and returns values in generic form, and first
/// the function value it belongs to. It counts for the next question for Ctrl-C.
/// @param module The module under construction.
/// @param name Its name for debugging.
/// @param params What it takes.
/// @param range The place of its code that comes before the body.
/// @param prepare Called with the parameters bound. It binds what else the body needs and returns the body.
/// @return The function, or why it cannot be compiled.
[[nodiscard]] std::expected<FunctionRef, CompileError> addGenericEntry(
    ModuleContext& module,
    std::string_view name,
    std::span<typedtree::Param const> params,
    typedtree::SourceRange range,
    std::function<std::expected<typedtree::ExprId, CompileError>(Lowering&)> const& prepare);

/// A function that has a name in the tree, to be used as a value.
struct KnownFunction
{
    typedtree::Target target;                  ///< Which one.
    std::vector<typedtree::TypeId> parameters; ///< The types of all its parameters.
    typedtree::TypeId result {};               ///< The type of its result.

    auto operator<=>(KnownFunction const&) const = default;
};

/// Describes a function that has a name in the tree.
/// @param module The module under construction.
/// @param target The function.
/// @param arguments The types of its first arguments, if some are given.
/// @param rest The type of the function that takes the others.
/// @return The function; or the error that it is not supported yet.
[[nodiscard]] std::expected<KnownFunction, CompileError> knownFunction(
    ModuleContext& module,
    typedtree::Target const& target,
    std::vector<typedtree::TypeId> arguments,
    typedtree::TypeId rest);

/// The function values of a module under construction that capture nothing: each exists once.
class FunctionValues
{
  public:
    /// @param module The module under construction, which has to outlive this object.
    explicit FunctionValues(ModuleContext& module) noexcept: _module { module } {}

    FunctionValues(FunctionValues const&) = delete;
    FunctionValues& operator=(FunctionValues const&) = delete;
    FunctionValues(FunctionValues&&) = delete;
    FunctionValues& operator=(FunctionValues&&) = delete;
    ~FunctionValues() = default;

    /// Finds the value of a function that has a name, and gives it a generic entry the first time.
    /// @param function The function.
    /// @param range Where it is used, for the code and messages.
    /// @return A constant global; or why it cannot be compiled.
    [[nodiscard]] std::expected<GlobalRef, CompileError> of(KnownFunction const& function,
                                                            typedtree::SourceRange range);

    /// Adds the value of a function.
    /// @param entry Its generic entry.
    /// @param arity The number of its parameters.
    /// @return A constant global.
    [[nodiscard]] GlobalRef add(FunctionRef entry, std::size_t arity);

  private:
    ModuleContext& _module;
    std::map<KnownFunction, GlobalRef> _known; ///< The values so far.
};

/// Finds the top-level functions that return their result in generic form: WebAssembly allows a tail call
/// only between functions with the same result type, and what a function value returns is in generic form. So
/// these are all functions with a tail call of a function value, of an import, or of another function that
/// returns its result in generic form.
/// @param tree The tree.
/// @return The functions.
[[nodiscard]] std::set<typedtree::BindingId> functionsWithGenericResult(typedtree::Tree const& tree);

} // namespace endo::codegen
