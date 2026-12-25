// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include <codegen/CompiledModule.hpp>
#include <codegen/FunctionBuilder.hpp>
#include <codegen/Representation.hpp>
#include <runtime/RuntimeModule.hpp>
#include <typedtree/Tree.hpp>

/// @file Objects.hpp
/// How tuples, options, results, records and unions look in generated code, and how lists do: see "Values" in
/// runtime.wat.

namespace endo::codegen
{

/// The module of the types that no file declares.
inline constexpr auto BuiltinModule = std::string_view { "builtin" };

/// The fields of `$cell` in runtime.wat.
enum class CellField : uint8_t
{
    Head, ///< The element, a GenericValue.
    Tail, ///< The rest of the list.
};

/// The fields of `$descriptor` in runtime.wat.
enum class DescriptorField : uint8_t
{
    Kind,       ///< An ObjectKind.
    TypeName,   ///< The name of the type.
    CaseName,   ///< The name of the case.
    CaseNumber, ///< The number of the case.
    FieldNames, ///< The names of the fields.
    Unpack,     ///< The function that gives the fields.
};

/// The struct of an object. It is the same for all objects whose fields look the same.
struct ObjectLayout
{
    TypeRef type {}; ///< The struct. Its first field is the descriptor.
    /// The fields in the order of declaration: Unboxed if they are declared with a number type of a fixed
    /// size, otherwise Generic.
    std::vector<Representation> fields;

    /// @param field The position of a field, from 0.
    /// @return Its position in the struct.
    [[nodiscard]] static constexpr uint32_t indexOf(uint32_t field) noexcept { return field + 1; }
};

/// One of the forms that the values of a type have: a tuple and a record have one, every other type one for
/// each case.
struct ObjectForm
{
    runtime::ObjectKind kind {};         ///< What it is.
    std::optional<std::string> module;   ///< The module that declares the type; nothing if none does.
    std::string typeName;                ///< The name of the type; empty for a tuple.
    std::string caseName;                ///< The name of the case; else empty.
    uint32_t caseNumber = 0;             ///< The number of the case, in the order of declaration.
    std::vector<std::string> fieldNames; ///< The names of the fields; empty for one without a name.
    ObjectLayout layout;                 ///< Its struct.

    /// @param name The name of one of the fields.
    /// @return Its position, from 0.
    [[nodiscard]] uint32_t positionOf(std::string const& name) const;
};

/// Lists the forms of a type.
/// @param module The module under construction.
/// @param id A tuple, an option, a result, or a declared record or union.
/// @return The forms, by the number of their case.
[[nodiscard]] std::vector<ObjectForm> formsOf(ModuleContext& module, typedtree::TypeId id);

/// @param module The module under construction.
/// @param name The name of a built-in type whose values are a number of the host, such as `Lock`.
/// @return The form of its values.
[[nodiscard]] ObjectForm opaqueForm(ModuleContext& module, std::string_view name);

/// The descriptors and constant objects of a module under construction.
class Objects
{
  public:
    /// @param module The module under construction, which has to outlive this object.
    explicit Objects(ModuleContext& module) noexcept: _module { module } {}

    Objects(Objects const&) = delete;
    Objects& operator=(Objects const&) = delete;
    Objects(Objects&&) = delete;
    Objects& operator=(Objects&&) = delete;
    ~Objects() = default;

    /// Defines and exports the descriptors of all types that the file declares.
    /// @return Nothing, or why it cannot be done.
    [[nodiscard]] std::expected<void, CompileError> defineDeclared();

    /// Finds the descriptor of a form: from the module that declares the type, or one of this module's own
    /// for a type that none declares, such as a built-in one.
    /// @param form The form.
    /// @return A constant global; or the error that it is not supported yet.
    [[nodiscard]] std::expected<GlobalRef, CompileError> descriptor(ObjectForm const& form);

    /// Finds the object that stands for all values of a form without fields.
    /// @param form The form.
    /// @return A constant global; or the error that it is not supported yet.
    [[nodiscard]] std::expected<GlobalRef, CompileError> constant(ObjectForm const& form);

    /// @param layout The struct of some objects.
    /// @return The function that makes such an object of values in generic form: `$pack` in runtime.wat.
    [[nodiscard]] FunctionRef pack(ObjectLayout const& layout);

  private:
    /// What tells the forms used in one module apart: the module and the name of the type, the name of the
    /// case, and the number of fields, which is all that tells tuples apart.
    using Key = std::tuple<std::optional<std::string>, std::string, std::string, std::size_t>;

    /// @return The key of @p form.
    [[nodiscard]] static Key keyOf(ObjectForm const& form);
    /// Adds the global with the descriptor of @p form.
    [[nodiscard]] GlobalRef define(ObjectForm const& form);
    /// The function that gives the fields of objects with the struct @p layout.
    [[nodiscard]] FunctionRef unpack(ObjectLayout const& layout);

    ModuleContext& _module;
    std::map<Key, GlobalRef> _descriptors; ///< The descriptors so far.
    std::map<Key, GlobalRef> _constants;   ///< The objects without fields so far.
    /// The functions so far, by the runtime types of the fields: the struct does not tell an `i8` from a
    /// `u8`.
    std::map<std::vector<std::string_view>, FunctionRef> _unpack;
    std::map<std::vector<std::string_view>, FunctionRef> _pack; ///< The same for pack().
};

/// How the elements of a list look in its cells.
inline constexpr auto Element = GenericRepresentation;

/// Replaces the cell on the stack with one of its fields.
/// @param module The module under construction.
/// @param code The function under construction.
/// @param field The field.
void readCell(ModuleContext& module, FunctionBuilder& code, CellField field);

/// Replaces the object on the stack with the number of its case.
/// @param module The module under construction.
/// @param code The function under construction.
void readCaseNumber(ModuleContext& module, FunctionBuilder& code);

/// Replaces the object on the stack with one of its fields.
/// @param module The module under construction.
/// @param code The function under construction.
/// @param layout The struct of the object, as its static type has to say.
/// @param field The position of the field, from 0.
/// @param wanted How the field is to look.
void readField(ModuleContext& module,
               FunctionBuilder& code,
               ObjectLayout const& layout,
               uint32_t field,
               Representation const& wanted);

} // namespace endo::codegen
