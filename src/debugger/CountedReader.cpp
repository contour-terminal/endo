// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>

#include <codegen/CountedValues.hpp>
#include <debugger/CountedReader.hpp>
#include <frontend/check/Scheme.hpp>
#include <runtime/FloatFunctions.hpp>
#include <typedtree/TextScalars.hpp>

namespace endo::debugger
{

namespace
{
    using codegen::DirectSlots;
    using codegen::FirstAddress;
    using codegen::FirstSlot;
    using typedtree::Primitive;
    using typedtree::TypeId;

    constexpr auto SlotSize = uint32_t { 8 };

    /// Where the number of a case is in the second word of an object.
    constexpr auto CaseShift = 24U;

    /// How many digits of 32 bits a bigint can have to be shown.
    constexpr auto MostDigits = uint32_t { 1000 };

    /// Puts what the variables of a type stand for in their place.
    /// @param table Gets what it lacks for that.
    TypeId closed(typedtree::TypeTable& table, TypeInScope const& type)
    {
        auto const known = resolved(type);
        if (!known || known->description)
            return table.intern(type.tables->types[known ? known->id : type.id]);
        auto const part = [&](TypeId id) {
            return closed(table, { .tables = known->tables, .id = id, .variables = known->variables });
        };
        auto const parts = [&](std::vector<TypeId> const& ids) {
            return ids | std::views::transform(part) | std::ranges::to<std::vector>();
        };
        auto what = known->tables->types[known->id];
        std::visit(core::Overloaded {
                       [](typedtree::PrimitiveType&) {},
                       [](typedtree::TypeVariable&) {},
                       [&](typedtree::FunctionType& it) {
                           it.parameter = part(it.parameter);
                           it.result = part(it.result);
                       },
                       [&](typedtree::ListType& it) { it.element = part(it.element); },
                       [&](typedtree::OptionType& it) { it.value = part(it.value); },
                       [&](typedtree::ResultType& it) {
                           it.ok = part(it.ok);
                           it.error = part(it.error);
                       },
                       [&](typedtree::TupleType& it) { it.elements = parts(it.elements); },
                       [&](typedtree::RefType& it) { it.value = part(it.value); },
                       [&](typedtree::LazyType& it) { it.value = part(it.value); },
                       [&](typedtree::SeqType& it) { it.element = part(it.element); },
                       [&](typedtree::NamedType& it) { it.arguments = parts(it.arguments); },
                   },
                   what);
        return table.intern(std::move(what));
    }

    [[nodiscard]] uint32_t addressIn(uint64_t slot) noexcept
    {
        return static_cast<uint32_t>(slot);
    }

    /// @param digits The digits of 32 bits, the lowest one first.
    /// @return The number in decimal digits.
    std::string decimalOf(std::vector<uint32_t> digits)
    {
        constexpr auto Billion = uint64_t { 1'000'000'000 };
        auto groups = std::vector<uint32_t> {}; // of nine decimal digits, the lowest one first
        while (!digits.empty())
        {
            auto rest = uint64_t { 0 };
            for (auto& digit: digits | std::views::reverse)
            {
                auto const all = (rest << 32U) | digit;
                digit = static_cast<uint32_t>(all / Billion);
                rest = all % Billion;
            }
            groups.push_back(static_cast<uint32_t>(rest));
            while (!digits.empty() && digits.back() == 0)
                digits.pop_back();
        }
        if (groups.empty())
            return "0";
        auto text = std::format("{}", groups.back());
        for (auto const group: groups | std::views::reverse | std::views::drop(1))
            text += std::format("{:09}", group);
        return text;
    }
} // namespace

std::optional<TypeInScope> resolved(TypeInScope type)
{
    while (!type.description)
    {
        auto const* const variable = std::get_if<typedtree::TypeVariable>(&type.tables->types[type.id]);
        if (variable == nullptr)
            break;
        if (type.variables == nullptr || variable->index >= type.variables->size())
            return std::nullopt;
        auto next = (*type.variables)[variable->index];
        type = std::move(next);
    }
    return type;
}

std::optional<uint32_t> CountedReader::word(uint32_t address)
{
    auto bytes = std::array<std::byte, sizeof(uint32_t)> {};
    if (!_memory->read(address, bytes))
        return std::nullopt;
    return std::bit_cast<uint32_t>(bytes);
}

std::optional<uint64_t> CountedReader::slotOf(uint32_t object, std::size_t slot)
{
    // Smaller ones are constants without an object.
    if (object < FirstAddress)
        return std::nullopt;
    // A value with many parts has the next ones in another object.
    for (; slot >= DirectSlots; slot -= DirectSlots)
    {
        auto const next = word(object + FirstSlot + (static_cast<uint32_t>(DirectSlots) * SlotSize));
        if (!next || *next < FirstAddress)
            return std::nullopt;
        object = *next;
    }
    auto bytes = std::array<std::byte, sizeof(uint64_t)> {};
    if (!_memory->read(object + FirstSlot + (static_cast<uint32_t>(slot) * SlotSize), bytes))
        return std::nullopt;
    return std::bit_cast<uint64_t>(bytes);
}

std::optional<CountedReader::Fields> CountedReader::fieldsOf(CountedValue const& value)
{
    auto const& [type, slot] = value;
    auto const object = addressIn(slot);
    auto number = object; // a case without fields is only its number
    if (object >= FirstAddress)
    {
        auto const info = word(object + sizeof(uint32_t));
        if (!info)
            return std::nullopt;
        number = *info >> CaseShift;
    }
    auto result = Fields {};
    auto types = std::vector<TypeInScope> {};
    auto names = std::vector<std::string> {};
    auto const add = [&](std::span<TypeId const> ids, auto const& variables) {
        for (auto const id: ids)
            types.push_back({ .tables = type.tables, .id = id, .variables = variables });
    };
    auto const isKnown = std::visit(
        core::Overloaded {
            [&](typedtree::TupleType const& tuple) {
                add(tuple.elements, type.variables);
                return true;
            },
            [&](typedtree::OptionType const& option) {
                result.caseName = number == 0 ? "Some" : "None";
                if (number == 0)
                    add(std::array { option.value }, type.variables);
                return number <= 1;
            },
            [&](typedtree::ResultType const& either) {
                result.caseName = number == 0 ? "Ok" : "Error";
                add(std::array { number == 0 ? either.ok : either.error }, type.variables);
                return number <= 1;
            },
            [&](typedtree::NamedType const& named) {
                auto const declared = type.tables->declared.find({ named.module, named.name });
                if (declared == type.tables->declared.end() || number >= declared->second.size())
                    return false;
                auto const& form = declared->second[number];
                auto arguments = std::vector<TypeInScope> {};
                for (auto const id: named.arguments)
                    arguments.push_back({ .tables = type.tables, .id = id, .variables = type.variables });
                result.caseName = form.caseName;
                result.isRecord = form.caseName.empty();
                names = form.names;
                add(form.types, std::make_shared<std::vector<TypeInScope> const>(std::move(arguments)));
                return true;
            },
            [](auto const&) { return false; },
        },
        type.tables->types[type.id]);
    if (!isKnown || (object < FirstAddress && !types.empty()))
        return std::nullopt;
    names.resize(types.size());
    for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
    {
        auto const content = slotOf(object, index);
        if (!content)
            return std::nullopt;
        auto& name = names[index];
        result.parts.push_back({ .name = name.empty() ? std::to_string(index) : std::move(name),
                                 .value = { .type = std::move(types[index]), .slot = *content } });
    }
    return result;
}

bool CountedReader::forEach(CountedValue const& list, std::function<bool(CountedValue const&)> const& visit)
{
    auto const* const type = std::get_if<typedtree::ListType>(&list.type.tables->types[list.type.id]);
    if (type == nullptr)
        return false;
    auto const element =
        TypeInScope { .tables = list.type.tables, .id = type->element, .variables = list.type.variables };
    auto cell = addressIn(list.slot);
    while (cell >= FirstAddress)
    {
        auto const head = slotOf(cell, codegen::HeadSlot);
        auto const tail = slotOf(cell, codegen::TailSlot);
        if (!head || !tail)
            return false;
        if (!visit({ .type = element, .slot = *head }))
            return true;
        cell = addressIn(*tail);
    }
    return cell == 0;
}

void CountedReader::write(ShortText& text, CountedValue const& value, int depth)
{
    if (text.isFull())
        return;
    if (depth == MaxDepth)
    {
        text.append("…");
        return;
    }
    auto const type = resolved(value.type);
    if (type && type->description)
        text.append(
            _memory->describedText(*type->description, value.slot).value_or(std::string { Unreadable }));
    else if (!type || !writeResolved(text, { .type = *type, .slot = value.slot }, depth))
        text.append(Unreadable);
}

bool CountedReader::writeResolved(ShortText& text, CountedValue const& value, int depth)
{
    auto const name = [&](std::string_view what) {
        text.append(what);
        return true;
    };
    return std::visit(core::Overloaded {
                          [&](typedtree::PrimitiveType const& it) {
                              return writePrimitive(text, it.primitive, value.slot);
                          },
                          [](typedtree::TypeVariable const&) { return false; },
                          [&](typedtree::FunctionType const&) { return name("<function>"); },
                          [&](typedtree::LazyType const&) { return name("<lazy>"); },
                          [&](typedtree::SeqType const&) { return name("<seq>"); },
                          [&](typedtree::ListType const&) { return writeList(text, value, depth); },
                          [&](typedtree::RefType const& cell) {
                              auto const content = slotOf(addressIn(value.slot), 0);
                              if (!content)
                                  return false;
                              text.append("ref ");
                              write(text,
                                    { .type = { .tables = value.type.tables,
                                                .id = cell.value,
                                                .variables = value.type.variables },
                                      .slot = *content },
                                    depth + 1);
                              return true;
                          },
                          [&](typedtree::NamedType const& it) {
                              auto const declared = value.type.tables->declared.find({ it.module, it.name });
                              // Such as a `Buffer`: nothing of it is visible.
                              if (declared != value.type.tables->declared.end() && declared->second.empty())
                                  return name(std::format("<{}>", it.name));
                              return writeFields(text, value, depth);
                          },
                          [&](auto const&) { return writeFields(text, value, depth); },
                      },
                      value.type.tables->types[value.type.id]);
}

bool CountedReader::writePrimitive(ShortText& text, Primitive primitive, uint64_t slot)
{
    auto const low = addressIn(slot);
    switch (primitive)
    {
        case Primitive::I8:
        case Primitive::I16:
        case Primitive::I32: text.append(std::format("{}", std::bit_cast<int32_t>(low))); return true;
        case Primitive::I64: text.append(std::format("{}", std::bit_cast<int64_t>(slot))); return true;
        case Primitive::U8:
        case Primitive::U16:
        case Primitive::U32: text.append(std::format("{}", low)); return true;
        case Primitive::U64: text.append(std::format("{}", slot)); return true;
        case Primitive::F32: text.append(runtime::floatText(std::bit_cast<float>(low))); return true;
        case Primitive::F64: text.append(runtime::floatText(std::bit_cast<double>(slot))); return true;
        case Primitive::Bool: text.append(low != 0 ? "true" : "false"); return true;
        case Primitive::Unit: text.append("()"); return true;
        case Primitive::Str: return writeString(text, low);
        case Primitive::BigInt: return writeBigint(text, low);
    }
    return false;
}

bool CountedReader::writeString(ShortText& text, uint32_t object)
{
    // A character has at most four bytes.
    auto const content = stringAt(object, MaxValueLength * 4);
    if (!content)
        return false;
    text.append(typedtree::text::quote(*content));
    return true;
}

std::optional<std::string> CountedReader::stringAt(uint32_t address, std::size_t most)
{
    auto const length = slotOf(address, 0);
    if (!length)
        return std::nullopt;
    auto content = std::string(static_cast<std::size_t>(std::min(*length, uint64_t { most })), '\0');
    if (!_memory->read(address + FirstSlot + SlotSize, std::as_writable_bytes(std::span { content })))
        return std::nullopt;
    return content;
}

bool CountedReader::writeBigint(ShortText& text, uint32_t object)
{
    auto const size = slotOf(object, 0);
    if (!size || *size < sizeof(uint32_t))
        return false;
    auto const count = (*size / sizeof(uint32_t)) - 1;
    if (count > MostDigits)
    {
        text.append("<large bigint>");
        return true;
    }
    auto words = std::vector<uint32_t>(static_cast<std::size_t>(count) + 1);
    if (!_memory->read(object + FirstSlot + SlotSize, std::as_writable_bytes(std::span { words })))
        return false;
    auto const isNegative = words.front() != 0;
    words.erase(words.begin());
    text.append((isNegative ? "-" : "") + decimalOf(std::move(words)));
    return true;
}

bool CountedReader::writeList(ShortText& text, CountedValue const& list, int depth)
{
    auto separator = std::string_view {};
    text.append("[");
    auto const isRead = forEach(list, [&](CountedValue const& element) {
        text.append(std::exchange(separator, "; "));
        write(text, element, depth + 1);
        return !text.isFull();
    });
    text.append("]");
    return isRead;
}

bool CountedReader::writeFields(ShortText& text, CountedValue const& value, int depth)
{
    auto const fields = fieldsOf(value);
    if (!fields)
        return false;
    auto const isCase = !fields->caseName.empty();
    text.append(fields->caseName);
    if (isCase && fields->parts.empty())
        return true;
    if (isCase)
        text.append(" ");
    if (isCase && fields->parts.size() == 1)
    {
        write(text, fields->parts.front().value, depth + 1);
        return true;
    }
    auto const isRecord = fields->isRecord;
    text.append(isRecord ? "{ " : "(");
    auto separator = std::string_view {};
    for (auto const& [name, part]: fields->parts)
    {
        text.append(std::exchange(separator, isRecord ? "; " : ", "));
        if (isRecord)
            text.append(name + " = ");
        write(text, part, depth + 1);
        if (text.isFull())
            return true;
    }
    auto const endOfRecord = std::string_view { fields->parts.empty() ? "}" : " }" };
    text.append(isRecord ? endOfRecord : ")");
    return true;
}

std::string CountedReader::typeOf(TypeInScope const& type)
{
    // The table may lack `list<i64>` for a `list<'a>` that nobody has written.
    auto table = type.tables->types;
    auto const id = closed(table, type);
    return toString(frontend::Scheme { .types = std::move(table), .type = id, .variables = {} });
}

std::string CountedReader::textOf(CountedValue const& value)
{
    auto text = ShortText {};
    write(text, value, 0);
    return std::move(text).take();
}

std::vector<CountedPart> CountedReader::partsOf(CountedValue const& value, uint32_t first, uint32_t count)
{
    auto const type = resolved(value.type);
    if (!type || type->description)
        return {};
    auto const known = CountedValue { .type = *type, .slot = value.slot };
    auto const end = uint64_t { first } + count;
    auto result = std::vector<CountedPart> {};
    auto const& what = type->tables->types[type->id];
    if (std::holds_alternative<typedtree::ListType>(what))
    {
        auto index = uint64_t { 0 };
        std::ignore = forEach(known, [&](CountedValue const& element) {
            if (index >= end)
                return false;
            if (index >= first)
                result.push_back({ .name = std::format("[{}]", index), .value = element });
            return ++index < end;
        });
        return result;
    }
    if (auto const* const cell = std::get_if<typedtree::RefType>(&what))
    {
        if (auto const content = slotOf(addressIn(value.slot), 0); content && first == 0 && count > 0)
            result.push_back(
                { .name = "value",
                  .value = {
                      .type = { .tables = type->tables, .id = cell->value, .variables = type->variables },
                      .slot = *content } });
        return result;
    }
    if (auto fields = fieldsOf(known))
        for (auto& part: fields->parts | std::views::drop(first) | std::views::take(count))
            result.push_back(std::move(part));
    return result;
}

} // namespace endo::debugger
