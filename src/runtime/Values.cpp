// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <new>
#include <ranges>

#include <isoline/binary/Types.hpp>
#include <runtime/Values.hpp>

namespace endo::runtime
{

namespace api = isoline::api;
namespace binary = isoline::binary;

namespace
{
    constexpr auto Forms = std::to_array<ObjectForm>({
        { .id = ObjectFormId::Some,
          .layout = ObjectLayout::Value,
          .kind = ObjectKind::Case,
          .caseNumber = 0,
          .fields = 1,
          .names = "option Some " },
        { .id = ObjectFormId::None,
          .layout = ObjectLayout::Empty,
          .kind = ObjectKind::Case,
          .caseNumber = 1,
          .fields = 0,
          .names = "option None" },
        { .id = ObjectFormId::Ok,
          .layout = ObjectLayout::Value,
          .kind = ObjectKind::Case,
          .caseNumber = 0,
          .fields = 1,
          .names = "result Ok " },
        { .id = ObjectFormId::ErrorCase,
          .layout = ObjectLayout::Value,
          .kind = ObjectKind::Case,
          .caseNumber = 1,
          .fields = 1,
          .names = "result Error " },
        { .id = ObjectFormId::Error,
          .layout = ObjectLayout::Error,
          .kind = ObjectKind::Record,
          .fields = 2,
          .names = "Error  code message" },
        { .id = ObjectFormId::Size,
          .layout = ObjectLayout::Number,
          .kind = ObjectKind::Size,
          .fields = 1,
          .names = "Size  bytes" },
        { .id = ObjectFormId::TimeSpan,
          .layout = ObjectLayout::Number,
          .kind = ObjectKind::TimeSpan,
          .fields = 1,
          .names = "TimeSpan  milliseconds" },
        { .id = ObjectFormId::DateTime,
          .layout = ObjectLayout::DateTime,
          .kind = ObjectKind::DateTime,
          .fields = 7,
          .names = "DateTime  year month day hour minute second epoch" },
        { .id = ObjectFormId::FileMode,
          .layout = ObjectLayout::Number,
          .kind = ObjectKind::FileMode,
          .fields = 1,
          .names = "FileMode  bits" },
        { .id = ObjectFormId::FileInfo,
          .layout = ObjectLayout::EightValues,
          .kind = ObjectKind::Record,
          .fields = 8,
          .names = "FileInfo  name size mode mtime isDir isSymlink target path" },
        { .id = ObjectFormId::ProcessInfo,
          .layout = ObjectLayout::Process,
          .kind = ObjectKind::Record,
          .fields = 6,
          .names = "ProcessInfo  pid ppid user cpu mem command" },
        { .id = ObjectFormId::Markdown,
          .layout = ObjectLayout::Value,
          .kind = ObjectKind::Markdown,
          .fields = 1,
          .names = "Markdown  content" },
        { .id = ObjectFormId::Completion,
          .layout = ObjectLayout::ThreeValues,
          .kind = ObjectKind::Record,
          .fields = 3,
          .names = "Completion  text description detail" },
        { .id = ObjectFormId::FileHandle,
          .layout = ObjectLayout::Number,
          .kind = ObjectKind::Opaque,
          .fields = 1,
          .names = "FileHandle  " },
    });
    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, Forms.size()),
                                      [](std::size_t index) {
                                          return std::to_underlying(Forms.at(index).id) == index;
                                      }));

    /// What `decode` in runtime.wat does.
    enum class Instruction : uint8_t
    {
        Unit,
        True,
        False,
        Integer,
        Real,
        Text,
        EmptyList,
        Cell,
        Object,
    };

    char byteOf(auto value)
    {
        return static_cast<char>(std::to_underlying(value));
    }

    /// Takes what the store returned, or throws what fits its error.
    template <typename T>
    T checked(std::expected<T, api::RefError> result)
    {
        if (result)
        {
            if constexpr (std::is_void_v<T>)
                return;
            else
                return *std::move(result);
        }
        if (result.error() == api::RefError::LimitExceeded)
            throw std::bad_alloc {};
        throw ValueMisuse {};
    }
} // namespace

std::span<ObjectForm const> objectForms() noexcept
{
    return Forms;
}

// ---- ValueWriter

void ValueWriter::unit()
{
    _code += byteOf(Instruction::Unit);
}

void ValueWriter::boolean(bool value)
{
    _code += byteOf(value ? Instruction::True : Instruction::False);
}

void ValueWriter::integer(int64_t value)
{
    _code += byteOf(Instruction::Integer);
    number(static_cast<uint64_t>(value), sizeof(value));
}

void ValueWriter::real(double value)
{
    _code += byteOf(Instruction::Real);
    number(std::bit_cast<uint64_t>(value), sizeof(value));
}

void ValueWriter::text(std::string_view value)
{
    _code += byteOf(Instruction::Text);
    number(value.size(), sizeof(uint32_t));
    _code += value;
}

void ValueWriter::emptyList()
{
    _code += byteOf(Instruction::EmptyList);
}

void ValueWriter::cell()
{
    _code += byteOf(Instruction::Cell);
}

void ValueWriter::object(ObjectFormId id)
{
    auto const& form = objectForms()[std::to_underlying(id)];
    _code += byteOf(Instruction::Object);
    _code += byteOf(form.layout);
    _code += static_cast<char>(form.fields);
    _code += byteOf(id);
}

void ValueWriter::number(uint64_t value, std::size_t size)
{
    for (auto const index: std::views::iota(std::size_t { 0 }, size))
        _code += static_cast<char>((value >> (8 * index)) & 0xFFU);
}

// ---- ValueReader

std::string ValueReader::text(api::Value const& text) const
{
    auto const& array = as<api::Ref>(text);
    auto result = std::string(checked(_store->arrayLength(array)), '\0');
    checked(_store->arrayReadBytes(array, 0, std::as_writable_bytes(std::span { result })));
    return result;
}

api::Value ValueReader::field(api::Value const& object, uint32_t index) const
{
    return checked(_store->structGet(as<api::Ref>(object), index));
}

void ValueReader::forEach(api::Value const& list,
                          std::function<void(api::Value const&)> const& function) const
{
    auto const& first = as<api::Ref>(list);
    if (first.kind == api::RefKind::Null)
        return;
    // Handles live as long as their scope, so each cell has one of its own: a list can have more elements
    // than there may be handles.
    auto cell = std::optional { checked(_store->own(first)) };
    while (cell)
    {
        auto const scope = api::RootScope { *_store };
        function(field(cell->ref(), 0));
        auto const next = as<api::Ref>(field(cell->ref(), 1));
        cell = next.kind == api::RefKind::Null ? std::nullopt : std::optional { checked(_store->own(next)) };
    }
}

api::Ref makeBytes(api::Store& store, std::string_view bytes)
{
    // The store knows the type of the runtime module's `$string` already, so this is only a lookup.
    auto const type = store.defineArrayType(api::ArrayType {
        .element = { .storage = { .packed = binary::PackedType::I8 }, .mutability = api::Mutability::Var } });
    if (!type || bytes.size() > UINT32_MAX)
        throw std::bad_alloc {};
    return checked(store.newArrayFromBytes(*type, std::as_bytes(std::span { bytes })));
}

} // namespace endo::runtime
