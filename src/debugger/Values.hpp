// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <codegen/DebugTables.hpp>
#include <isoline/api/Roots.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <runtime/DebugAccess.hpp>
#include <typedtree/Tree.hpp>

/// @file Values.hpp
/// The variables of a program that is stopped, as text.

namespace endo::debugger
{

/// How many characters of a value are shown. What is longer ends with `…`.
inline constexpr auto MaxValueLength = std::size_t { 200 };

/// How many parts of a value can be looked at.
inline constexpr auto MaxParts = uint32_t { 1000 };

/// A type of a module.
struct TypeOfValue
{
    typedtree::TypeTable const* types = nullptr; ///< Never null.
    typedtree::TypeId id {};                     ///< The type in there.
};

/// A value that has parts to look at. It keeps the value alive, so it has to go before the program goes on.
struct ValueWithParts
{
    std::shared_ptr<isoline::api::OwnedRoot> object; ///< Never null.
    std::optional<TypeOfValue> type;                 ///< Nothing if it is not known.
};

/// A variable, or a part of a value.
struct ShownValue
{
    std::string name;                    ///< Its name; `[3]` for an element of a list.
    std::string type;                    ///< Its type, as Endo writes it; empty if it is not known.
    std::string text;                    ///< Its value.
    std::optional<ValueWithParts> parts; ///< Nothing if it has none.
};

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

    /// @param value A value that this object has shown.
    /// @param first The first part wanted, counted from 0.
    /// @param count How many at most. There are never more than MaxParts.
    /// @return The parts.
    [[nodiscard]] std::vector<ShownValue> parts(ValueWithParts const& value, uint32_t first, uint32_t count);

  private:
    isoline::debug::PausedGuest* _guest; ///< Never null.
    runtime::DebugAccess const* _access; ///< Never null.
};

} // namespace endo::debugger
