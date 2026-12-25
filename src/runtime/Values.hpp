// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <variant>

#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <runtime/Descriptions.hpp>
#include <runtime/HostFunctions.hpp>
#include <runtime/natives/Files.hpp>
#include <runtime/natives/Processes.hpp>

/// @file Values.hpp
/// Values of programs as values of C++, and back, with Isoline as the engine. Descriptions.hpp has what does
/// not depend on that. Reading goes through the store.

namespace endo::runtime
{

/// Reads values of a program. Every function throws ValueMisuse for a value of another type than it expects,
/// and std::bad_alloc if the store has no room for a handle.
class ValueReader
{
  public:
    using Value = isoline::api::Value; ///< What it reads.

    /// @param store The store of the program; must outlive this object.
    explicit ValueReader(isoline::api::Store& store) noexcept: _store { &store } {}

    /// @param text A `$string`.
    /// @return It.
    [[nodiscard]] std::string text(isoline::api::Value const& text) const;

    /// @param number An `i64`.
    /// @return It.
    [[nodiscard]] static int64_t integer(isoline::api::Value const& number);

    /// @param object A struct.
    /// @param index The position of a field in it.
    /// @return The field, in the innermost RootScope.
    [[nodiscard]] isoline::api::Value field(isoline::api::Value const& object, uint32_t index) const;

    /// Calls a function with each element of a list, in their order.
    /// @param list The first cell or null.
    /// @param function Gets the element, which lives only as long as the call.
    void forEach(isoline::api::Value const& list,
                 std::function<void(isoline::api::Value const&)> const& function) const;

    /// Takes a value out of the variant.
    /// @tparam Expected Its type.
    /// @param value The value.
    /// @return It.
    template <typename Expected>
    [[nodiscard]] static Expected as(isoline::api::Value const& value)
    {
        auto const* const found = std::get_if<Expected>(&value);
        if (found == nullptr)
            throw ValueMisuse {};
        return *found;
    }

  private:
    isoline::api::Store* _store; ///< Never null.
};

/// `(ref struct)`, for objects of all kinds.
inline constexpr auto AnyStruct = isoline::api::ValueType {
    .kind = isoline::api::ValueKind::Ref,
    .nullable = isoline::binary::Nullable::No,
    .heap = { .kind = isoline::binary::AbstractHeapType::Struct },
};

/// `(ref null struct)`, for lists.
inline constexpr auto AnyList = isoline::api::ValueType {
    .kind = isoline::api::ValueKind::Ref,
    .nullable = isoline::binary::Nullable::Yes,
    .heap = { .kind = isoline::binary::AbstractHeapType::Struct },
};

/// @param kind What a parameter is passed as.
/// @return Its type.
[[nodiscard]] constexpr isoline::api::ValueType typeOf(Carrier kind)
{
    switch (kind)
    {
        case Carrier::Truth: return { .kind = isoline::api::ValueKind::I32 };
        case Carrier::Integer: return { .kind = isoline::api::ValueKind::I64 };
        case Carrier::Text: return AnyArray;
        case Carrier::List: return AnyList;
        case Carrier::Object: break;
    }
    return AnyStruct;
}

/// @return A `bool` as it is passed.
[[nodiscard]] inline isoline::api::Value direct(bool value)
{
    return isoline::api::I32 { value ? 1U : 0U };
}

/// @return An `i64` as it is passed.
[[nodiscard]] inline isoline::api::Value direct(int64_t value)
{
    return isoline::api::I64 { static_cast<uint64_t>(value) };
}

template <>
struct Crossing<natives::CommandError>:
    RecordCrossing<natives::CommandError,
                   ObjectFormId::Error,
                   &natives::CommandError::code,
                   &natives::CommandError::message>
{
};

template <>
struct Crossing<natives::FileInfo>:
    RecordCrossing<natives::FileInfo,
                   ObjectFormId::FileInfo,
                   &natives::FileInfo::name,
                   Wrapped<natives::Size, natives::FileInfo> { &natives::FileInfo::size },
                   Wrapped<natives::FileMode, natives::FileInfo> { &natives::FileInfo::mode },
                   &natives::FileInfo::mtime,
                   &natives::FileInfo::isDir,
                   &natives::FileInfo::isSymlink,
                   &natives::FileInfo::target,
                   &natives::FileInfo::path>
{
};

template <>
struct Crossing<natives::ProcessInfo>:
    RecordCrossing<natives::ProcessInfo,
                   ObjectFormId::ProcessInfo,
                   &natives::ProcessInfo::pid,
                   &natives::ProcessInfo::ppid,
                   &natives::ProcessInfo::user,
                   &natives::ProcessInfo::cpu,
                   Wrapped<natives::Size, natives::ProcessInfo> { &natives::ProcessInfo::mem },
                   &natives::ProcessInfo::command>
{
};

/// Makes the array in which a description, or a string, goes to the runtime module.
/// @param store The store of the program.
/// @param bytes The description or the string.
/// @return The array, in the innermost RootScope. Throws std::bad_alloc if there is no room.
[[nodiscard]] isoline::api::Ref makeBytes(isoline::api::Store& store, std::string_view bytes);

} // namespace endo::runtime
