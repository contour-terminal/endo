// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <codegen/DebugTables.hpp>
#include <debugger/CountedReader.hpp>
#include <debugger/ShortText.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <runtime/DebugAccess.hpp>
#include <typedtree/Tree.hpp>

/// @file Values.hpp
/// The variables of a program that is stopped, as text.

namespace endo::debugger
{

/// How many parts of a value can be looked at.
inline constexpr auto MaxParts = uint32_t { 1000 };

/// A type of a module.
struct TypeOfValue
{
    codegen::DebugTables const* tables = nullptr; ///< Those of the module; never null.
    typedtree::TypeId id {};                      ///< The type in there.
    /// If values are counted: for each type variable the address of the description of what it stands for.
    /// Empty if nobody knows.
    std::vector<uint32_t> descriptions = {};
};

/// A collected value that has parts to look at. It keeps the value alive, so it has to go before the program
/// goes on.
struct CollectedWithParts
{
    std::shared_ptr<isoline::api::OwnedRoot> object; ///< Never null.
    std::optional<TypeOfValue> type;                 ///< Nothing if it is not known.
};

/// A value that has parts to look at. A counted one is only alive until the program goes on.
using ValueWithParts = std::variant<CollectedWithParts, CountedValue>;

/// A variable, or a part of a value.
struct ShownValue
{
    std::string name;                    ///< Its name; `[3]` for an element of a list.
    std::string type;                    ///< Its type, as Endo writes it; empty if it is not known.
    std::string text;                    ///< Its value.
    std::optional<ValueWithParts> parts; ///< Nothing if it has none.
};

/// The value of a variable: nothing in it for `()`, which is no value for WebAssembly.
using RawValue = std::optional<isoline::api::Value>;

/// Looks at the values of a paused program. Runs no code of the program, and changes nothing that it can see.
/// To be used only within the IDebugHandler::onStop() that the guest was given to.
///
/// A variable that has no value yet is left out.
class Values
{
  public:
    /// @param guest The program. Must outlive this object, as the other one.
    /// @param access What the runtime module of its session offers.
    Values(isoline::debug::PausedGuest& guest, runtime::DebugAccess const& access) noexcept:
        _guest { &guest }, _access { &access }
    {
    }

    /// @param frame A frame, by its place in PausedGuest::frames().
    /// @param tables Those of its module. Must outlive what is returned.
    /// @param place Where the frame stands in the source.
    /// @return The variables that can be used there.
    [[nodiscard]] std::vector<ShownValue> variables(uint32_t frame,
                                                    codegen::DebugTables const& tables,
                                                    codegen::SourcePlace place);

    /// @param instance An instance of a module, see FrameInfo::instance.
    /// @param tables Those of the module. Must outlive what is returned.
    /// @param main Where its top-level statements stand; nothing if they do not run any more.
    /// @return The top-level values that are set.
    [[nodiscard]] std::vector<ShownValue> topLevelValues(uint32_t instance,
                                                         codegen::DebugTables const& tables,
                                                         std::optional<codegen::SourcePlace> main);

    /// @param frame A frame, by its place in PausedGuest::frames().
    /// @param tables Those of its module.
    /// @param variable One of its variables.
    /// @return The value, as long as the innermost api::RootScope; nothing if it has none yet.
    [[nodiscard]] std::optional<RawValue> valueOf(uint32_t frame,
                                                  codegen::DebugTables const& tables,
                                                  codegen::DebugVariable const& variable);

    /// The same for a top-level value.
    /// @param instance See topLevelValues(), as for the others.
    [[nodiscard]] std::optional<RawValue> valueOf(uint32_t instance,
                                                  codegen::DebugTables const& tables,
                                                  codegen::DebugValue const& value,
                                                  std::optional<codegen::SourcePlace> main);

    /// @param frame A frame, by its place in PausedGuest::frames().
    /// @param variable One of its variables.
    /// @return What TypeOfValue::descriptions has for its type.
    [[nodiscard]] std::vector<uint32_t> descriptionsOf(uint32_t frame,
                                                       codegen::DebugVariable const& variable);

    /// @param name What to call it.
    /// @param type Its type.
    /// @param value A value.
    /// @param runtimeType See codegen::DebugVariable::runtimeType.
    /// @return It, to be shown.
    [[nodiscard]] ShownValue show(std::string name,
                                  TypeOfValue const& type,
                                  RawValue const& value,
                                  std::string_view runtimeType);

    /// @param value A value that this object has shown.
    /// @param first The first part wanted, counted from 0.
    /// @param count How many at most. There are never more than MaxParts.
    /// @return The parts.
    [[nodiscard]] std::vector<ShownValue> parts(ValueWithParts const& value, uint32_t first, uint32_t count);

    /// @param value A string.
    /// @param most How many bytes are wanted at most.
    /// @return Its start; nothing if it is none, or cannot be read.
    [[nodiscard]] std::optional<std::string> stringOf(RawValue const& value, std::size_t most);

  private:
    [[nodiscard]] std::vector<ShownValue> collectedParts(CollectedWithParts const& value,
                                                         uint32_t first,
                                                         uint32_t count);

    isoline::debug::PausedGuest* _guest; ///< Never null.
    runtime::DebugAccess const* _access; ///< Never null.
};

} // namespace endo::debugger
