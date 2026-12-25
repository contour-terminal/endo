// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>

#include <runtime/Descriptions.hpp>

namespace endo::runtime
{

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
        { .id = ObjectFormId::Lock,
          .layout = ObjectLayout::Number,
          .kind = ObjectKind::Opaque,
          .fields = 1,
          .names = "Lock  " },
        { .id = ObjectFormId::Server,
          .layout = ObjectLayout::Number,
          .kind = ObjectKind::Opaque,
          .fields = 1,
          .names = "Server  " },
        { .id = ObjectFormId::Connection,
          .layout = ObjectLayout::Number,
          .kind = ObjectKind::Opaque,
          .fields = 1,
          .names = "Connection  " },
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
} // namespace

std::span<ObjectForm const> objectForms() noexcept
{
    return Forms;
}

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

} // namespace endo::runtime
