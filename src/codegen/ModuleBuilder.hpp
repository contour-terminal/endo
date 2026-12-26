// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <codegen/FunctionBuilder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>

namespace endo::codegen
{

/// The type at @p position of the recursion group being declared with ModuleBuilder::internGroup(). It stands
/// for that type only within the group's own declaration.
/// @param position The position, from 0.
/// @return The stand-in.
[[nodiscard]] constexpr TypeRef groupMember(uint32_t position) noexcept
{
    return TypeRef { wasm::intraGroupReference(position) };
}

/// A callable that writes the constant expression of a global's initial value and returns nothing.
template <typename Value>
concept PlainInitialValue = std::invocable<Value const&, ExpressionBuilder&>
                            && std::is_void_v<std::invoke_result_t<Value const&, ExpressionBuilder&>>;

/// A PlainInitialValue that can fail: it returns a `std::expected<void, E>`.
template <typename Value>
concept FallibleInitialValue = std::invocable<Value const&, ExpressionBuilder&>
                               && detail::IsFallible<std::invoke_result_t<Value const&, ExpressionBuilder&>>;

/// A WebAssembly module under construction.
///
/// WebAssembly numbers imports before definitions, but the code generator finds out what to import while it
/// writes bodies. So functions, globals and tags are named by references of this builder's own, in any order,
/// and become indices in finish(). A reference is valid only for the builder that made it.
///
/// A mistake in using it throws BuilderMisuse, except for these:
/// - A reference of another builder is noticed only if this one has not made as many; a TypeRef in an
///   instruction, a block shape or a value type not even then. (A Label or a Local of another function always
///   is.)
/// - A type is checked where functions, imports and tags need a function type. It is not where `call_ref` or
///   a block shape needs one, nor where an instruction needs a struct or an array, nor whether that has the
///   field an instruction names.
/// - What the operand stack holds, which globals an initial value may read, and that a local without a
///   default value is set before it is read.
///
/// Isoline refuses to load a module with a mistake of the last two kinds. One of the first kind it can only
/// notice if the number does not exist or stands for something that does not fit.
class ModuleBuilder
{
  public:
    /// Starts an empty module.
    /// @param name Its name for debugging; may be empty.
    explicit ModuleBuilder(std::string_view name = {});

    ModuleBuilder(ModuleBuilder const&) = delete;
    ModuleBuilder& operator=(ModuleBuilder const&) = delete;
    ModuleBuilder(ModuleBuilder&&) = delete;
    ModuleBuilder& operator=(ModuleBuilder&&) = delete;
    ~ModuleBuilder() = default;

    // ---- Types

    /// A type in a recursion group of its own; the same type gives the same reference. It names itself with
    /// `groupMember(0)`.
    /// @param type The type.
    /// @return Its reference.
    [[nodiscard]] TypeRef internType(wasm::SubType const& type);

    /// A function type; the same type gives the same reference.
    /// @param type The type.
    /// @return Its reference.
    [[nodiscard]] TypeRef internType(wasm::FuncType const& type);

    /// Types that name each other, with `groupMember(position)`; the same group gives the same references.
    /// Types of two modules are the same only if their whole groups are.
    /// @param group The types.
    /// @return Their references, in the same order.
    [[nodiscard]] std::vector<TypeRef> internGroup(std::span<wasm::SubType const> group);

    // ---- Imports. The same import gives the same reference.

    /// Imports a function.
    /// @param module The name of the module it comes from.
    /// @param name What that module exports it as.
    /// @param type Its type, a function type.
    /// @return Its reference.
    [[nodiscard]] FunctionRef importFunction(std::string_view module, std::string_view name, TypeRef type);

    /// Imports a global.
    /// @param module The name of the module it comes from.
    /// @param name What that module exports it as.
    /// @param type Its type.
    /// @return Its reference.
    [[nodiscard]] GlobalRef importGlobal(std::string_view module,
                                         std::string_view name,
                                         wasm::GlobalType const& type);

    /// Imports the only memory of the module. Another call does nothing.
    /// @param module The name of the module it comes from.
    /// @param name What that module exports it as.
    /// @param type Its type.
    void importMemory(std::string_view module, std::string_view name, wasm::MemoryType const& type);

    /// Imports the only table of the module, which holds functions. Another call does nothing.
    /// @param module The name of the module it comes from.
    /// @param name What that module exports it as.
    void importTable(std::string_view module, std::string_view name);

    /// Imports an exception tag.
    /// @param module The name of the module it comes from.
    /// @param name What that module exports it as.
    /// @param type The function type whose parameters are the exception's payload.
    /// @return Its reference.
    [[nodiscard]] TagRef importTag(std::string_view module, std::string_view name, TypeRef type);

    // ---- Definitions

    /// Has all functions check whether the program is to end: where a line of the source begins, before each
    /// call that the source has, and before a function returns. Code that nothing in the source stands for
    /// does not. Before the first function is added.
    /// @param check The check.
    void checkEverywhere(EndCheck check);

    /// Adds a function. It can be called and referred to before its body is written.
    /// @param type Its type, a function type.
    /// @param name Its name for debugging; may be empty.
    /// @return Its body, to be written before finish(). Valid as long as this builder.
    [[nodiscard]] FunctionBuilder& addFunction(TypeRef type, std::string_view name = {});

    /// Adds a global.
    /// @param type Its type.
    /// @param initialValue Writes the constant expression of its initial value.
    /// @return Its reference.
    template <PlainInitialValue Value>
    [[nodiscard]] GlobalRef addGlobal(wasm::GlobalType const& type, Value const& initialValue)
    {
        requireOpen();
        auto expression = ExpressionBuilder {};
        initialValue(expression);
        return addGlobal(type, expression);
    }

    /// As above, for an initial value that can fail. Then no global is added.
    /// @return Its reference; or the error that @p initialValue returned.
    template <FallibleInitialValue Value>
    [[nodiscard]] auto addGlobal(wasm::GlobalType const& type, Value const& initialValue)
        -> std::expected<GlobalRef,
                         typename std::invoke_result_t<Value const&, ExpressionBuilder&>::error_type>
    {
        requireOpen();
        auto expression = ExpressionBuilder {};
        return initialValue(expression).transform([&] { return addGlobal(type, expression); });
    }

    /// Adds an exception tag.
    /// @param type The function type whose parameters are the exception's payload.
    /// @return Its reference.
    [[nodiscard]] TagRef addTag(TypeRef type);

    /// Adds a data segment, from which `array.new_data` makes arrays.
    /// @param bytes Its content.
    /// @return Its reference.
    [[nodiscard]] DataRef addData(std::span<std::byte const> bytes);

    // ---- Exports

    /// Exports a function.
    /// @param name What as; each name at most once in a module.
    /// @param function The function.
    void exportAs(std::string_view name, FunctionRef function);

    /// Exports a global.
    /// @param name What as; each name at most once in a module.
    /// @param global The global.
    void exportAs(std::string_view name, GlobalRef global);

    /// Exports an exception tag.
    /// @param name What as; each name at most once in a module.
    /// @param tag The tag.
    void exportAs(std::string_view name, TagRef tag);

    // ---- The result

    /// Assembles the module. Afterwards nothing can be added to this builder or its functions; what they can
    /// be asked stays.
    ///
    /// The names of the module, its functions and locals go into the name section. Functions that a body
    /// refers to with `ref.func` are declared, as WebAssembly demands it.
    /// @return The module, ready for wasm::encodeModule().
    [[nodiscard]] wasm::Module finish();

    /// The index of @p function in the module. Known only after finish().
    /// @param function The function.
    /// @return Its index, imported functions counted.
    [[nodiscard]] uint32_t indexOf(FunctionRef function) const;

    /// The index of @p global in the module. Known only after finish().
    /// @param global The global.
    /// @return Its index, imported globals counted.
    [[nodiscard]] uint32_t indexOf(GlobalRef global) const;

    /// The functions added, in the order of their indices, for their source ranges and names.
    /// @return The functions.
    [[nodiscard]] std::deque<FunctionBuilder> const& functions() const noexcept { return _functions; }

  private:
    /// Whether something is imported or defined here.
    enum class Origin : uint8_t
    {
        Imported,
        Defined,
    };

    /// The functions, globals or tags: tells the index behind a reference.
    class IndexSpace
    {
      public:
        /// Adds an entry.
        /// @param origin Whether it is imported.
        /// @return The number of its reference.
        [[nodiscard]] uint32_t add(Origin origin);

        /// The index of the entry with the reference @p number, if no import follows.
        /// @param number The number.
        /// @return The index.
        [[nodiscard]] uint32_t indexOf(uint32_t number) const;

      private:
        /// One function, global or tag.
        struct Entry
        {
            Origin origin;     ///< Whether it is imported.
            uint32_t position; ///< Its position among those of the same origin.
        };

        std::vector<Entry> _entries; ///< By the number of the reference.
        uint32_t _importedCount = 0; ///< How many are imported.
        uint32_t _definedCount = 0;  ///< How many are defined.
    };

    /// What makes an import the same as another.
    struct ImportKey
    {
        std::string module;          ///< The module it comes from.
        std::string name;            ///< Its name there.
        wasm::ExternKind kind;       ///< What it is.
        uint32_t typeIndex;          ///< The type of a function or tag.
        wasm::ValueType value;       ///< The type of a global.
        wasm::Mutability mutability; ///< Whether a global can be set.

        auto operator<=>(ImportKey const&) const = default;
    };

    /// Whether finish() was called.
    enum class Stage : uint8_t
    {
        Open,     ///< No.
        Finished, ///< Yes.
    };

    /// Checks that finish() was not called yet.
    void requireOpen() const;
    /// Adds a global with the initial value @p expression, which is used up.
    [[nodiscard]] GlobalRef addGlobal(wasm::GlobalType const& type, ExpressionBuilder& expression);
    /// The function type behind @p type, after checking that it is one.
    [[nodiscard]] wasm::FuncType const& signatureOf(TypeRef type) const;
    /// Imports what @p key says into @p space, unless it is there already.
    /// @return The number of its reference.
    [[nodiscard]] uint32_t import(IndexSpace& space, ImportKey key);
    /// The index of a module name among those imported from.
    [[nodiscard]] uint32_t importModuleIndex(std::string_view name);
    /// Exports the entry of the reference @p number.
    void addExport(std::string_view name, wasm::ExternKind kind, uint32_t number);
    /// The functions, globals or tags.
    [[nodiscard]] IndexSpace const& spaceOf(wasm::ExternKind kind) const;
    /// What an instruction with @p immediate refers to; null if to none of the three.
    [[nodiscard]] IndexSpace const* spaceNamedBy(wasm::ImmediateKind immediate) const noexcept;
    /// Turns the references of @p instructions into indices.
    void resolve(std::span<wasm::Instruction> instructions) const;
    /// Declares every function that a body refers to with `ref.func`.
    void declareReferencedFunctions();
    /// Adds the names of the module, its functions and locals.
    void addNameSection();

    std::string _name;    ///< The module's name, or empty.
    wasm::Module _module; ///< The module so far. Until finish(), references stand where indices will.
    std::map<std::vector<wasm::SubType>, uint32_t> _groups; ///< The first type of each group, by its content.
    std::set<std::string, std::less<>> _exportNames;        ///< The names exported so far.
    std::map<ImportKey, uint32_t> _imports;                 ///< The references of the imports.
    IndexSpace _functionSpace;                              ///< The functions.
    IndexSpace _globalSpace;                                ///< The globals.
    IndexSpace _tagSpace;                                   ///< The tags.
    std::deque<FunctionBuilder> _functions;                 ///< The defined functions; never move.
    Stage _stage = Stage::Open;                             ///< Whether finish() was called.
    std::optional<EndCheck> _check;                         ///< See checkEverywhere().
};

} // namespace endo::codegen
