// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <format>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <runtime/RuntimeModule.hpp>
#include <runtime/natives/Calendar.hpp>
#include <runtime/natives/Records.hpp>

/// @file Descriptions.hpp
/// Values of programs as values of C++, as far as that does not depend on the engine. The rest is in
/// Values.hpp for Isoline, and in src/playground for the engine of a browser.
///
/// Crossing<T> says for each C++ type which type of Endo it stands for and how it crosses. What it can read
/// or write is what the functions of the library need: adding a type means adding a Crossing, and for a
/// record a row to objectForms().
///
/// Only the runtime module can make boxes, cells and objects. So ValueWriter describes values, and the
/// runtime module's `decode` makes them.

namespace endo::runtime
{

/// Thrown if a value of a program is not what the type of a function says. That is the fault of the code
/// generator. Never leaves a host function.
class ValueMisuse final: public std::exception
{
  public:
    /// @return What is wrong.
    [[nodiscard]] char const* what() const noexcept override { return "a value has another type"; }
};

/// The structs of objects, by what their fields hold: the numbers that runtime.wat gives them.
enum class ObjectLayout : uint8_t
{
    Empty,       ///< Nothing.
    Value,       ///< A value of any type.
    Number,      ///< An `i64`.
    Error,       ///< An `i64` and a value.
    ThreeValues, ///< As it says.
    DateTime,    ///< Seven `i64`.
    EightValues, ///< As it says.
    Process,     ///< `i64`, `i64`, a value, an `f64`, and two values.
};

/// The types whose objects are written, one for each case.
enum class ObjectFormId : uint8_t
{
    Some,
    None,
    Ok,
    ErrorCase,
    Error,
    Size,
    TimeSpan,
    DateTime,
    FileMode,
    FileInfo,
    ProcessInfo,
    Markdown,
    Completion,
    FileHandle,
    Lock,
    Server,
    Connection,
};

/// Describes the objects of one ObjectFormId: what their descriptor says.
struct ObjectForm
{
    ObjectFormId id {};     ///< Which it is.
    ObjectLayout layout {}; ///< Their struct.
    ObjectKind kind {};     ///< What they are.
    uint8_t caseNumber = 0; ///< The number of the case.
    uint8_t fields = 0;     ///< How many fields they have.
    std::string_view names; ///< The names of type, case and fields, with a space between each.
};

/// @return The forms, in the order of ObjectFormId.
[[nodiscard]] std::span<ObjectForm const> objectForms() noexcept;

/// Describes values for the runtime module's `decode`, which builds them from their parts.
class ValueWriter
{
  public:
    /// Adds `()`.
    void unit();
    /// Adds a `bool`.
    /// @param value The value.
    void boolean(bool value);
    /// Adds an `i64`.
    /// @param value The value.
    void integer(int64_t value);
    /// Adds an `f64`.
    /// @param value The value.
    void real(double value);
    /// Adds a `str`.
    /// @param value The value, in UTF-8.
    void text(std::string_view value);
    /// Adds an empty list.
    void emptyList();
    /// Replaces a list and a value, in this order the last two added, by the list with the value in front.
    void cell();
    /// Replaces the last values added by an object with these fields.
    /// @param id What it is. That says how many fields there are.
    void object(ObjectFormId id);

    /// @return The description of all values.
    [[nodiscard]] std::string take() && { return std::move(_code); }

  private:
    /// Adds the bytes of @p value, the lowest first.
    void number(uint64_t value, std::size_t size);

    std::string _code;
};

/// How values stand in the type of a host function.
enum class Passing : uint8_t
{
    Nothing, ///< Not at all, as `unit`.
    Direct,  ///< As the number or the string itself.
    Object,  ///< As a parameter, the object; as a result, its description for `decode`.
};

/// What a value is in WebAssembly, where it is passed.
enum class Carrier : uint8_t
{
    Truth,   ///< An `i32`, 0 or 1.
    Integer, ///< An `i64`.
    Text,    ///< `(ref array)`, the string.
    List,    ///< `(ref null struct)`, the first cell or null.
    Object,  ///< `(ref struct)`, an object of any kind.
};

/// Says how a type of C++ crosses. Every specialisation has
/// - `Way`, the Passing, and `Kind`, the Carrier of a parameter,
/// - `name()`, the type of Endo,
/// - for a type of parameters `read(reader, value)`, which reads it as passed, and `readGeneric()`, which
/// reads
///   it where its type is not known, as inside a list,
/// - for a type of results `write(writer, value)`.
///
/// A reader has the type `Value` of what it reads, and `integer(value)`, `text(value)`, `field(object,
/// index)` and `forEach(list, function)`: see ValueReader in Values.hpp.
/// @tparam T The type.
template <typename T>
struct Crossing;

/// A value of any type that nobody looks at: `'a`.
struct Anything
{
};

template <>
struct Crossing<Anything>
{
    static std::string name() { return "'a"; }

    template <typename Reader>
    static Anything readGeneric(Reader const& /*reader*/, Reader::Value const& /*value*/)
    {
        return {};
    }
};

template <>
struct Crossing<void>
{
    static constexpr auto Way = Passing::Nothing;

    static std::string name() { return "unit"; }

    static void write(ValueWriter& writer) { writer.unit(); }
};

template <>
struct Crossing<bool>
{
    static constexpr auto Way = Passing::Direct;
    static constexpr auto Kind = Carrier::Truth;

    static std::string name() { return "bool"; }

    static void write(ValueWriter& writer, bool value) { writer.boolean(value); }
};

template <>
struct Crossing<int64_t>
{
    static constexpr auto Way = Passing::Direct;
    static constexpr auto Kind = Carrier::Integer;

    static std::string name() { return "i64"; }

    template <typename Reader>
    static int64_t read(Reader const& reader, Reader::Value const& value)
    {
        return reader.integer(value);
    }

    template <typename Reader>
    static int64_t readGeneric(Reader const& reader, Reader::Value const& value)
    {
        return read(reader, reader.field(value, 0));
    }

    static void write(ValueWriter& writer, int64_t value) { writer.integer(value); }
};

template <>
struct Crossing<double>
{
    static std::string name() { return "f64"; }

    static void write(ValueWriter& writer, double value) { writer.real(value); }
};

template <>
struct Crossing<std::string>
{
    static constexpr auto Way = Passing::Direct;
    static constexpr auto Kind = Carrier::Text;

    static std::string name() { return "str"; }

    template <typename Reader>
    static std::string read(Reader const& reader, Reader::Value const& value)
    {
        return reader.text(value);
    }

    template <typename Reader>
    static std::string readGeneric(Reader const& reader, Reader::Value const& value)
    {
        return reader.text(value);
    }

    static void write(ValueWriter& writer, std::string_view value) { writer.text(value); }
};

template <typename T>
struct Crossing<std::vector<T>>
{
    static constexpr auto Way = Passing::Object;
    static constexpr auto Kind = Carrier::List;

    static std::string name() { return std::format("list<{}>", Crossing<T>::name()); }

    template <typename Reader>
    static std::vector<T> read(Reader const& reader, Reader::Value const& value)
    {
        auto result = std::vector<T> {};
        reader.forEach(value, [&](Reader::Value const& element) {
            result.push_back(Crossing<T>::readGeneric(reader, element));
        });
        return result;
    }

    template <typename Reader>
    static std::vector<T> readGeneric(Reader const& reader, Reader::Value const& value)
    {
        return read(reader, value);
    }

    static void write(ValueWriter& writer, std::vector<T> const& value)
    {
        // From the last element to the first, as a list grows at its front.
        writer.emptyList();
        for (auto const& element: std::views::reverse(value))
        {
            Crossing<T>::write(writer, element);
            writer.cell();
        }
    }
};

template <typename T>
struct Crossing<std::optional<T>>
{
    static constexpr auto Way = Passing::Object;

    static std::string name() { return std::format("option<{}>", Crossing<T>::name()); }

    static void write(ValueWriter& writer, std::optional<T> const& value)
    {
        if (value)
            Crossing<T>::write(writer, *value);
        writer.object(value ? ObjectFormId::Some : ObjectFormId::None);
    }
};

template <typename T, typename E>
struct Crossing<std::expected<T, E>>
{
    static constexpr auto Way = Passing::Object;

    static std::string name()
    {
        return std::format("result<{}, {}>", Crossing<T>::name(), Crossing<E>::name());
    }

    static void write(ValueWriter& writer, std::expected<T, E> const& value)
    {
        if (!value)
            Crossing<E>::write(writer, value.error());
        else if constexpr (std::is_void_v<T>)
            Crossing<T>::write(writer);
        else
            Crossing<T>::write(writer, *value);
        writer.object(value ? ObjectFormId::Ok : ObjectFormId::ErrorCase);
    }
};

/// A field of a record that C++ keeps in the only field of a record of its own, as FileInfo does with the
/// number of bytes.
/// @tparam Record The type of the field in Endo.
/// @tparam Owner The struct that has it.
template <typename Record, typename Owner>
struct Wrapped
{
    int64_t Owner::* member; ///< The number.
};

/// Crosses records, and opaque values as records of a number.
/// @tparam T The struct.
/// @tparam Id What its objects are.
/// @tparam Members Its members, or a Wrapped for one, in the order of the fields in Endo.
template <typename T, ObjectFormId Id, auto... Members>
struct RecordCrossing
{
    static constexpr auto Way = Passing::Object;
    static constexpr auto Kind = Carrier::Object;

    static std::string name()
    {
        auto const names = objectForms()[std::to_underlying(Id)].names;
        return std::string { names.substr(0, names.find(' ')) };
    }

    template <typename Reader>
    static T read(Reader const& reader, Reader::Value const& value)
    {
        auto result = T {};
        // The first field is the descriptor.
        auto position = uint32_t { 1 };
        (readMember(result.*Members, reader, reader.field(value, position++)), ...);
        return result;
    }

    template <typename Reader>
    static T readGeneric(Reader const& reader, Reader::Value const& value)
    {
        return read(reader, value);
    }

    static void write(ValueWriter& writer, T const& value)
    {
        (writeMember(writer, value, Members), ...);
        writer.object(Id);
    }

  private:
    template <typename Reader, typename Member>
    static void readMember(Member& member, Reader const& reader, Reader::Value const& field)
    {
        // A number has no box in a field that is declared as one.
        member = Crossing<Member>::read(reader, field);
    }

    template <typename Member>
    static void writeMember(ValueWriter& writer, T const& value, Member T::* member)
    {
        Crossing<Member>::write(writer, value.*member);
    }

    template <typename Record>
    static void writeMember(ValueWriter& writer, T const& value, Wrapped<Record, T> wrapped)
    {
        Crossing<Record>::write(writer, Record { value.*(wrapped.member) });
    }
};

template <>
struct Crossing<natives::Size>: RecordCrossing<natives::Size, ObjectFormId::Size, &natives::Size::bytes>
{
};

template <>
struct Crossing<natives::TimeSpan>:
    RecordCrossing<natives::TimeSpan, ObjectFormId::TimeSpan, &natives::TimeSpan::milliseconds>
{
};

template <>
struct Crossing<natives::DateTime>:
    RecordCrossing<natives::DateTime,
                   ObjectFormId::DateTime,
                   &natives::DateTime::year,
                   &natives::DateTime::month,
                   &natives::DateTime::day,
                   &natives::DateTime::hour,
                   &natives::DateTime::minute,
                   &natives::DateTime::second,
                   &natives::DateTime::epoch>
{
};

template <>
struct Crossing<natives::FileMode>:
    RecordCrossing<natives::FileMode, ObjectFormId::FileMode, &natives::FileMode::bits>
{
};

template <>
struct Crossing<natives::Markdown>:
    RecordCrossing<natives::Markdown, ObjectFormId::Markdown, &natives::Markdown::content>
{
};

template <>
struct Crossing<natives::Completion>:
    RecordCrossing<natives::Completion,
                   ObjectFormId::Completion,
                   &natives::Completion::text,
                   &natives::Completion::description,
                   &natives::Completion::detail>
{
};

template <>
struct Crossing<natives::FileHandle>:
    RecordCrossing<natives::FileHandle, ObjectFormId::FileHandle, &natives::FileHandle::number>
{
};

template <>
struct Crossing<natives::Server>:
    RecordCrossing<natives::Server, ObjectFormId::Server, &natives::Server::number>
{
};

template <>
struct Crossing<natives::Connection>:
    RecordCrossing<natives::Connection, ObjectFormId::Connection, &natives::Connection::number>
{
};

/// Describes the arguments of a function value for the runtime module.
/// @param arguments The arguments; none stands for `()`.
/// @return Their description.
template <typename... Arguments>
[[nodiscard]] std::string describeArguments(Arguments const&... arguments)
{
    auto writer = ValueWriter {};
    if constexpr (sizeof...(Arguments) == 0)
        writer.unit();
    else
        (Crossing<Arguments>::write(writer, arguments), ...);
    return std::move(writer).take();
}

} // namespace endo::runtime
