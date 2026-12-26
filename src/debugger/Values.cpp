// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <functional>
#include <limits>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <codegen/Representation.hpp>
#include <debugger/ShortText.hpp>
#include <debugger/Values.hpp>
#include <frontend/check/Scheme.hpp>
#include <runtime/FloatFunctions.hpp>
#include <runtime/HostFunctions.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/Values.hpp>

namespace endo::debugger
{

namespace
{
    namespace api = isoline::api;
    using codegen::DebugTables;
    using runtime::DebuggedKind;
    using runtime::ObjectKind;

    /// How long the runtime module may need for one value without its parts.
    constexpr auto Budget = isoline::debug::StepBudget { .steps = 1'000'000 };

    /// The fields of `$descriptor` in runtime.wat.
    enum class DescriptorField : uint8_t
    {
        Kind = 0,
        CaseName = 2,
        CaseNumber = 3,
        FieldNames = 4,
    };

    /// What an object is, from its descriptor.
    struct Description
    {
        ObjectKind kind {};
        std::string caseName;
        uint32_t caseNumber = 0;
        std::vector<std::string> fieldNames; ///< Empty for a field without a name.
    };

    [[nodiscard]] api::Ref const* referenceIn(api::Value const& value) noexcept
    {
        return std::get_if<api::Ref>(&value);
    }

    [[nodiscard]] bool isNull(api::Value const& value) noexcept
    {
        auto const* const reference = referenceIn(value);
        return reference != nullptr && reference->kind == api::RefKind::Null;
    }

    /// Reads values. Nothing here throws but std::bad_alloc: what cannot be read is said to be so.
    class Reader
    {
      public:
        Reader(isoline::debug::PausedGuest& guest, runtime::DebugAccess const& access):
            _guest { &guest }, _access { &access }
        {
            // Out of reach for as long as the runtime module can need. See DebugAccess::countdown.
            _countdown = store().globalValue(access.countdown).value_or(api::I32 {});
            std::ignore =
                store().setGlobal(access.countdown, api::I32 { std::numeric_limits<int32_t>::max() });
        }

        ~Reader() { std::ignore = store().setGlobal(_access->countdown, _countdown); }

        Reader(Reader const&) = delete;
        Reader(Reader&&) = delete;
        Reader& operator=(Reader const&) = delete;
        Reader& operator=(Reader&&) = delete;

        [[nodiscard]] api::Store& store() noexcept { return _guest->store(); }

        [[nodiscard]] runtime::DebugAccess const& access() const noexcept { return *_access; }

        /// @return A collected copy of a counted value, see runtime::CountedFunctions::collected.
        [[nodiscard]] std::optional<api::Value> collected(uint32_t description, uint64_t slot)
        {
            auto const functions = _access->counted();
            auto const arguments =
                std::array { api::Value { api::I32 { description } }, api::Value { api::I64 { slot } } };
            auto results = std::array<api::Value, 1> {};
            if (description == 0 || !functions
                || !_guest->call(functions->collected, arguments, results, Budget))
                return std::nullopt;
            return results.front();
        }

        /// @return What a value is; nothing if it cannot be told.
        [[nodiscard]] std::optional<DebuggedKind> kindOf(api::Value const& value)
        {
            auto const kind = call(_access->kind, value);
            auto const* const number = kind ? std::get_if<api::I32>(&*kind) : nullptr;
            if (number == nullptr || number->bits > std::to_underlying(DebuggedKind::Simple))
                return std::nullopt;
            return static_cast<DebuggedKind>(number->bits);
        }

        /// @return The text of a value that has one without its parts.
        [[nodiscard]] std::optional<std::string> simpleText(api::Value const& value)
        {
            auto const text = call(_access->text, value);
            return text ? stringIn(*text) : std::nullopt;
        }

        /// @return The start of a string, in quotes. It is longer than what is shown if the string is.
        [[nodiscard]] std::optional<std::string> quoted(api::Ref const& string)
        {
            // A character has at most four bytes.
            constexpr auto Enough = uint32_t { MaxValueLength * 4 };
            auto const length = store().arrayLength(string);
            if (!length)
                return std::nullopt;
            if (*length <= Enough)
                return simpleText(string);
            auto bytes = std::string(Enough, '\0');
            if (!store().arrayReadBytes(string, 0, std::as_writable_bytes(std::span { bytes })))
                return std::nullopt;
            return simpleText(runtime::makeBytes(store(), bytes));
        }

        /// @return The fields of an object.
        [[nodiscard]] std::optional<std::vector<api::Value>> fieldsOf(api::Value const& object)
        {
            auto const array = call(_access->fields, object);
            auto const* const reference = array ? referenceIn(*array) : nullptr;
            return reference == nullptr ? std::nullopt : elementsOf(*reference);
        }

        [[nodiscard]] std::optional<Description> describe(api::Ref const& object)
        {
            auto const descriptor = field(object, 0);
            auto const* const reference = descriptor ? referenceIn(*descriptor) : nullptr;
            if (reference == nullptr)
                return std::nullopt;
            auto const part = [&](DescriptorField which) {
                return field(*reference, std::to_underlying(which)).value_or(api::I32 {});
            };
            auto result = Description {};
            auto const kind = part(DescriptorField::Kind);
            auto const number = part(DescriptorField::CaseNumber);
            if (!std::holds_alternative<api::I32>(kind) || !std::holds_alternative<api::I32>(number))
                return std::nullopt;
            result.kind = static_cast<ObjectKind>(std::get<api::I32>(kind).bits);
            result.caseNumber = std::get<api::I32>(number).bits;
            result.caseName = stringIn(part(DescriptorField::CaseName)).value_or("");
            auto const names = part(DescriptorField::FieldNames);
            if (auto const* const array = referenceIn(names))
                for (auto const& name: elementsOf(*array).value_or(std::vector<api::Value> {}))
                    result.fieldNames.push_back(stringIn(name).value_or(""));
            return result;
        }

        /// @return A field of a struct.
        [[nodiscard]] std::optional<api::Value> field(api::Ref const& object, uint32_t index)
        {
            auto const value = store().structGet(object, index);
            return value ? std::optional { *value } : std::nullopt;
        }

        /// Goes through a list. The handles of each element end with it.
        /// @param list The list.
        /// @param visit Gets each element; says whether it wants the next one.
        /// @return Whether all of that could be read.
        [[nodiscard]] bool forEach(api::Ref const& list, std::function<bool(api::Value const&)> const& visit)
        {
            auto cell = store().own(list);
            while (cell)
            {
                auto const scope = api::RootScope { store() };
                auto const head = field(cell->ref(), 0);
                auto const tail = field(cell->ref(), 1);
                if (!head || !tail)
                    return false;
                if (!visit(*head) || isNull(*tail))
                    return true;
                auto const* const next = referenceIn(*tail);
                if (next == nullptr)
                    return false;
                cell = store().own(*next);
            }
            return false;
        }

        /// Writes a value as `println` does, but strings in quotes.
        void write(ShortText& text, api::Value const& value, int depth = 0)
        {
            if (text.isFull())
                return;
            if (depth == MaxDepth)
            {
                text.append("…");
                return;
            }
            auto const scope = api::RootScope { store() };
            auto const kind = kindOf(value);
            if (!kind || !writeKind(text, *kind, value, depth))
                text.append(Unreadable);
        }

      private:
        [[nodiscard]] bool writeKind(ShortText& text, DebuggedKind kind, api::Value const& value, int depth)
        {
            switch (kind)
            {
                case DebuggedKind::EmptyList: text.append("[]"); return true;
                case DebuggedKind::List: return writeList(text, value, depth);
                case DebuggedKind::Text: return writeText(text, quoted(std::get<api::Ref>(value)));
                case DebuggedKind::Ref: {
                    auto const content = field(std::get<api::Ref>(value), 0);
                    if (!content)
                        return false;
                    text.append("ref ");
                    write(text, *content, depth + 1);
                    return true;
                }
                case DebuggedKind::Object: return writeObject(text, value, depth);
                case DebuggedKind::Simple: return writeText(text, simpleText(value));
            }
            return false;
        }

        [[nodiscard]] static bool writeText(ShortText& text, std::optional<std::string> const& written)
        {
            if (written)
                text.append(*written);
            return written.has_value();
        }

        [[nodiscard]] bool writeList(ShortText& text, api::Value const& value, int depth)
        {
            auto separator = std::string_view { "[" };
            auto const isRead = forEach(std::get<api::Ref>(value), [&](api::Value const& element) {
                text.append(std::exchange(separator, "; "));
                write(text, element, depth + 1);
                return !text.isFull();
            });
            text.append("]");
            return isRead;
        }

        [[nodiscard]] bool writeObject(ShortText& text, api::Value const& value, int depth)
        {
            // Such as a DateTime.
            if (auto const own = simpleText(value))
                return writeText(text, own);
            auto const description = describe(std::get<api::Ref>(value));
            auto const fields = fieldsOf(value);
            if (!description || !fields)
                return false;
            auto const isRecord = description->kind == ObjectKind::Record;
            auto const isCase = description->kind == ObjectKind::Case;
            text.append(description->caseName);
            if (isCase && fields->empty())
                return true;
            if (isCase)
                text.append(" ");
            if (isCase && fields->size() == 1)
            {
                write(text, fields->front(), depth + 1);
                return true;
            }
            text.append(isRecord ? "{ " : "(");
            for (auto const& [index, field]: std::views::enumerate(*fields))
            {
                if (index > 0)
                    text.append(isRecord ? "; " : ", ");
                if (isRecord && static_cast<std::size_t>(index) < description->fieldNames.size())
                    text.append(description->fieldNames[static_cast<std::size_t>(index)] + " = ");
                write(text, field, depth + 1);
                if (text.isFull())
                    return true;
            }
            auto const endOfRecord = std::string_view { fields->empty() ? "}" : " }" };
            text.append(isRecord ? endOfRecord : ")");
            return true;
        }

        /// Calls a function of the runtime module with one parameter and one result.
        [[nodiscard]] std::optional<api::Value> call(api::Function const& function,
                                                     api::Value const& argument)
        {
            auto results = std::array<api::Value, 1> {};
            if (!_guest->call(function, std::span { &argument, 1 }, results, Budget))
                return std::nullopt;
            return results.front();
        }

        [[nodiscard]] std::optional<std::string> stringIn(api::Value const& value)
        {
            auto const* const reference = referenceIn(value);
            return reference == nullptr || reference->kind == api::RefKind::Null
                       ? std::nullopt
                       : runtime::readText(store(), *reference);
        }

        [[nodiscard]] std::optional<std::vector<api::Value>> elementsOf(api::Ref const& array)
        {
            auto const length = store().arrayLength(array);
            if (!length)
                return std::nullopt;
            auto elements = std::vector<api::Value> {};
            for (auto const index: std::views::iota(uint32_t { 0 }, *length))
            {
                auto const element = store().arrayGet(array, index);
                if (!element)
                    return std::nullopt;
                elements.push_back(*element);
            }
            return elements;
        }

        isoline::debug::PausedGuest* _guest; ///< Never null.
        runtime::DebugAccess const* _access; ///< Never null.
        api::Value _countdown;               ///< That of the program.
    };

    [[nodiscard]] typedtree::Type const* typeOf(std::optional<TypeOfValue> const& type)
    {
        return type ? &type->tables->types[type->id] : nullptr;
    }

    [[nodiscard]] std::string textOf(std::optional<TypeOfValue> const& type)
    {
        return type ? toString(frontend::Scheme {
                          .types = type->tables->types, .type = type->id, .variables = {} })
                    : std::string {};
    }

    /// @param runtimeType See codegen::DebugVariable::runtimeType.
    /// @return The text of a number that is not in a box.
    [[nodiscard]] std::string numberText(api::Value const& value, std::string_view runtimeType)
    {
        auto const isUnsigned = runtimeType.starts_with("box_u");
        return std::visit(
            core::Overloaded {
                [&](api::I32 number) -> std::string {
                    if (runtimeType == "box_bool")
                        return number.bits != 0 ? "true" : "false";
                    return isUnsigned ? std::format("{}", number.bits)
                                      : std::format("{}", std::bit_cast<int32_t>(number.bits));
                },
                [&](api::I64 number) -> std::string {
                    return isUnsigned ? std::format("{}", number.bits)
                                      : std::format("{}", std::bit_cast<int64_t>(number.bits));
                },
                [](api::F32 number) { return runtime::floatText(std::bit_cast<float>(number.bits)); },
                [](api::F64 number) { return runtime::floatText(std::bit_cast<double>(number.bits)); },
                [](auto const&) { return std::string { Unreadable }; },
            },
            value);
    }

    /// Whether the counted values of a type are addresses and not numbers.
    [[nodiscard]] bool canBeCounted(typedtree::Type const* type)
    {
        auto const* const primitive = std::get_if<typedtree::PrimitiveType>(type);
        return type != nullptr
               && (primitive == nullptr || primitive->primitive == typedtree::Primitive::Str
                   || primitive->primitive == typedtree::Primitive::BigInt);
    }

    /// Whether a place still has the null that it starts with: only a list, or what could be one, is null.
    [[nodiscard]] bool isUnset(api::Value const& value, std::optional<TypeOfValue> const& type)
    {
        auto const* const known = typeOf(type);
        if (type && type->tables->isCounted)
        {
            // An empty list is 0, and so is the first case of a type, if that has no fields.
            auto const isObject =
                known != nullptr
                && (std::holds_alternative<typedtree::TupleType>(*known)
                    || std::holds_alternative<typedtree::FunctionType>(*known)
                    || std::holds_alternative<typedtree::RefType>(*known)
                    || std::holds_alternative<typedtree::LazyType>(*known)
                    || std::holds_alternative<typedtree::SeqType>(*known)
                    || std::holds_alternative<typedtree::OptionType>(*known)
                    || std::holds_alternative<typedtree::ResultType>(*known)
                    || *known == typedtree::Type { typedtree::PrimitiveType { typedtree::Primitive::Str } }
                    || *known
                           == typedtree::Type { typedtree::PrimitiveType { typedtree::Primitive::BigInt } });
            auto const* const address = std::get_if<api::I32>(&value);
            return address != nullptr
                   && ((isObject && address->bits == 0)
                       || (canBeCounted(known) && address->bits == codegen::UnsetCounted));
        }
        return isNull(value) && known != nullptr && !std::holds_alternative<typedtree::ListType>(*known)
               && !std::holds_alternative<typedtree::TypeVariable>(*known);
    }

    /// The memory with counted values.
    class MemoryOfProgram final: public IValueMemory
    {
      public:
        explicit MemoryOfProgram(Reader& reader) noexcept: _reader { &reader } {}

        [[nodiscard]] std::expected<void, OutsideOfMemory> read(uint32_t address,
                                                                std::span<std::byte> into) override
        {
            if (!_reader->access().readMemory(address, into))
                return std::unexpected { OutsideOfMemory {} };
            return {};
        }

        [[nodiscard]] std::optional<std::string> describedText(uint32_t description, uint64_t slot) override
        {
            auto const scope = api::RootScope { _reader->store() };
            return _reader->collected(description, slot).transform([&](api::Value const& copy) {
                auto text = ShortText {};
                _reader->write(text, copy);
                return std::move(text).take();
            });
        }

      private:
        Reader* _reader; ///< Never null.
    };

    /// @return What a slot with the value holds, see counted.wat; nothing if no counted value looks like
    /// this.
    [[nodiscard]] std::optional<uint64_t> slotWith(api::Value const& value) noexcept
    {
        return std::visit(core::Overloaded {
                              [](api::I32 it) { return std::optional { uint64_t { it.bits } }; },
                              [](api::I64 it) { return std::optional { it.bits }; },
                              [](api::F32 it) { return std::optional { uint64_t { it.bits } }; },
                              [](api::F64 it) { return std::optional { it.bits }; },
                              [](auto const&) { return std::optional<uint64_t> {}; },
                          },
                          value);
    }

    [[nodiscard]] ShownValue shown(Reader& reader,
                                   std::string name,
                                   std::optional<TypeOfValue> const& type,
                                   api::Value const& value,
                                   std::string_view runtimeType = {});

    /// @return A counted value, to be shown.
    [[nodiscard]] ShownValue shownCounted(Reader& reader, std::string name, CountedValue const& value)
    {
        auto memory = MemoryOfProgram { reader };
        auto counted = CountedReader { memory };
        auto const type = resolved(value.type);
        if (type && type->description)
        {
            // The copy says itself what it is, but not its type.
            auto result =
                ShownValue { .name = name, .type = {}, .text = std::string { Unreadable }, .parts = {} };
            if (auto const copy = reader.collected(*type->description, value.slot))
                result = shown(reader, std::move(name), std::nullopt, *copy);
            result.type = CountedReader::typeOf(value.type);
            return result;
        }
        auto result = ShownValue { .name = std::move(name),
                                   .type = CountedReader::typeOf(value.type),
                                   .text = counted.textOf(value),
                                   .parts = {} };
        if (!counted.partsOf(value, 0, 1).empty())
            result.parts = value;
        return result;
    }

    /// @return The type, with what the program knows of its variables.
    [[nodiscard]] TypeInScope inScope(TypeOfValue const& type)
    {
        auto variables = std::vector<TypeInScope> {};
        for (auto const description: type.descriptions)
            variables.push_back({ .tables = type.tables, .id = type.id, .description = description });
        // A variable is written with its own name.
        for (auto const index: std::views::iota(std::size_t { 0 }, type.tables->types.size()))
        {
            auto const id = typedtree::TypeId { static_cast<uint32_t>(index) };
            if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&type.tables->types[id]);
                variable != nullptr && variable->index < variables.size())
                variables[variable->index].id = id;
        }
        return { .tables = type.tables,
                 .id = type.id,
                 .variables = std::make_shared<std::vector<TypeInScope> const>(std::move(variables)) };
    }

    [[nodiscard]] ShownValue shown(Reader& reader,
                                   std::string name,
                                   std::optional<TypeOfValue> const& type,
                                   api::Value const& value,
                                   std::string_view runtimeType)
    {
        if (type && type->tables->isCounted)
        {
            return shownCounted(
                reader, std::move(name), { .type = inScope(*type), .slot = slotWith(value).value_or(0) });
        }
        auto result = ShownValue { .name = std::move(name), .type = textOf(type), .text = {}, .parts = {} };
        auto const* const reference = referenceIn(value);
        if (reference == nullptr)
        {
            result.text = numberText(value, runtimeType);
            return result;
        }
        auto text = ShortText {};
        reader.write(text, value);
        result.text = std::move(text).take();

        auto const kind = reader.kindOf(value).value_or(DebuggedKind::Simple);
        auto hasParts = kind == DebuggedKind::List || kind == DebuggedKind::Ref;
        if (kind == DebuggedKind::Object)
        {
            auto const scope = api::RootScope { reader.store() };
            auto const description = reader.describe(*reference);
            hasParts = description && description->kind != ObjectKind::Opaque
                       && !reader.fieldsOf(value).value_or(std::vector<api::Value> {}).empty();
        }
        if (hasParts)
            if (auto root = reader.store().own(*reference))
                result.parts =
                    CollectedWithParts { .object = std::make_shared<api::OwnedRoot>(*std::move(root)),
                                         .type = type };
        return result;
    }

    /// Whether a type has a type variable in it.
    [[nodiscard]] bool isGeneric(typedtree::TypeTable const& types, typedtree::TypeId id)
    {
        auto const& type = types[id];
        return std::holds_alternative<typedtree::TypeVariable>(type)
               || std::ranges::any_of(partsOf(type),
                                      [&](typedtree::TypeId part) { return isGeneric(types, part); });
    }

    /// The type of a field of an object.
    [[nodiscard]] std::optional<TypeOfValue> typeOfField(std::optional<TypeOfValue> const& object,
                                                         Description const& description,
                                                         std::size_t index)
    {
        auto const* const type = typeOf(object);
        if (type == nullptr)
            return std::nullopt;
        auto const as = [&](typedtree::TypeId id) {
            return std::optional { TypeOfValue { .tables = object->tables, .id = id } };
        };
        if (auto const* const tuple = std::get_if<typedtree::TupleType>(type))
            return index < tuple->elements.size() ? as(tuple->elements[index]) : std::nullopt;
        if (auto const* const option = std::get_if<typedtree::OptionType>(type))
            return as(option->value);
        if (auto const* const result = std::get_if<typedtree::ResultType>(type))
            return as(description.caseNumber == 0 ? result->ok : result->error);
        auto const* const named = std::get_if<typedtree::NamedType>(type);
        if (named == nullptr)
            return std::nullopt;
        auto const& declared = object->tables->declared;
        auto const found = declared.find({ named->module, named->name });
        if (found == declared.end() || description.caseNumber >= found->second.size())
            return std::nullopt;
        auto const& fields = found->second[description.caseNumber].types;
        if (index >= fields.size())
            return std::nullopt;
        auto const& types = object->tables->types;
        if (auto const* const variable = std::get_if<typedtree::TypeVariable>(&types[fields[index]]))
            return variable->index < named->arguments.size() ? as(named->arguments[variable->index])
                                                             : std::nullopt;
        // The table has no `list<i64>` for a `list<'a>` that nobody has written.
        return isGeneric(types, fields[index]) ? std::nullopt : as(fields[index]);
    }

    /// The value of a variable, see Values::valueOf().
    [[nodiscard]] std::optional<RawValue> variableOf(Reader& reader,
                                                     std::vector<isoline::debug::DebugValue> const& locals,
                                                     DebugTables const& tables,
                                                     codegen::DebugVariable const& variable)
    {
        if (std::holds_alternative<std::monostate>(variable.place))
            return RawValue {};
        auto const localAt = [&](uint32_t index) -> std::optional<api::Value> {
            auto const* const value =
                index < locals.size() ? std::get_if<api::Value>(&locals[index]) : nullptr;
            return value == nullptr ? std::nullopt : std::optional { *value };
        };
        auto value = std::optional<api::Value> {};
        if (auto const* const inLocal = std::get_if<codegen::InLocal>(&variable.place))
            value = localAt(inLocal->local);
        else if (auto const* const inFrame = std::get_if<codegen::InFrame>(&variable.place))
            if (auto const object = localAt(inFrame->local);
                object && referenceIn(*object) && !isNull(*object))
                value = reader.field(*referenceIn(*object), inFrame->field);
        if (!value || isUnset(*value, TypeOfValue { .tables = &tables, .id = variable.type }))
            return std::nullopt;
        return RawValue { value };
    }

    /// See Values::descriptionsOf().
    [[nodiscard]] std::vector<uint32_t> descriptionsIn(std::vector<isoline::debug::DebugValue> const& locals,
                                                       codegen::DebugVariable const& variable)
    {
        auto result = std::vector<uint32_t> {};
        for (auto const index: variable.descriptions)
        {
            auto const* const value =
                index < locals.size() ? std::get_if<api::Value>(&locals[index]) : nullptr;
            auto const* const address = value != nullptr ? std::get_if<api::I32>(value) : nullptr;
            result.push_back(address != nullptr ? address->bits : 0);
        }
        return result;
    }

    [[nodiscard]] ShownValue shownRaw(Reader& reader,
                                      std::string name,
                                      TypeOfValue const& type,
                                      RawValue const& value,
                                      std::string_view runtimeType)
    {
        if (value)
            return shown(reader, std::move(name), type, *value, runtimeType);
        return { .name = std::move(name), .type = textOf(type), .text = "()", .parts = {} };
    }
} // namespace

std::vector<ShownValue> Values::variables(uint32_t frame,
                                          DebugTables const& tables,
                                          codegen::SourcePlace place)
{
    auto const frames = _guest->frames();
    if (frame >= frames.size())
        return {};
    auto reader = Reader { *_guest, *_access };
    auto const scope = api::RootScope { reader.store() };
    auto const locals = _guest->locals(frame);
    if (!locals)
        return {};
    auto result = std::vector<ShownValue> {};
    for (auto const* const variable: visibleAt(tables, frames[frame].location.function, place))
        if (auto const value = variableOf(reader, *locals, tables, *variable))
            result.push_back(shownRaw(reader,
                                      variable->name,
                                      { .tables = &tables,
                                        .id = variable->type,
                                        .descriptions = descriptionsIn(*locals, *variable) },
                                      *value,
                                      variable->runtimeType));
    return result;
}

std::optional<RawValue> Values::valueOf(uint32_t frame,
                                        DebugTables const& tables,
                                        codegen::DebugVariable const& variable)
{
    auto reader = Reader { *_guest, *_access };
    return _guest->locals(frame)
        .transform([&](auto const& locals) { return variableOf(reader, locals, tables, variable); })
        .value_or(std::nullopt);
}

std::optional<RawValue> Values::valueOf(uint32_t instance,
                                        DebugTables const& tables,
                                        codegen::DebugValue const& value,
                                        std::optional<codegen::SourcePlace> main)
{
    if (main && *main < value.setAt)
        return std::nullopt;
    if (!value.global)
        return RawValue {};
    auto const read = _guest->global(instance, *value.global);
    auto const* const found = read ? std::get_if<api::Value>(&*read) : nullptr;
    if (found == nullptr || isUnset(*found, TypeOfValue { .tables = &tables, .id = value.type }))
        return std::nullopt;
    return RawValue { *found };
}

std::vector<uint32_t> Values::descriptionsOf(uint32_t frame, codegen::DebugVariable const& variable)
{
    return _guest->locals(frame)
        .transform([&](auto const& locals) { return descriptionsIn(locals, variable); })
        .value_or(std::vector<uint32_t> {});
}

ShownValue Values::show(std::string name,
                        TypeOfValue const& type,
                        RawValue const& value,
                        std::string_view runtimeType)
{
    auto reader = Reader { *_guest, *_access };
    return shownRaw(reader, std::move(name), type, value, runtimeType);
}

std::vector<ShownValue> Values::topLevelValues(uint32_t instance,
                                               DebugTables const& tables,
                                               std::optional<codegen::SourcePlace> main)
{
    auto reader = Reader { *_guest, *_access };
    auto const scope = api::RootScope { reader.store() };
    auto result = std::vector<ShownValue> {};
    for (auto const& each: tables.values)
        if (auto const value = valueOf(instance, tables, each, main))
            result.push_back(shownRaw(
                reader, each.name, { .tables = &tables, .id = each.type }, *value, each.runtimeType));
    return result;
}

std::vector<ShownValue> Values::parts(ValueWithParts const& value, uint32_t first, uint32_t count)
{
    if (auto const* const collected = std::get_if<CollectedWithParts>(&value))
        return collectedParts(*collected, first, count);
    auto collected = Reader { *_guest, *_access };
    auto const scope = api::RootScope { collected.store() };
    auto memory = MemoryOfProgram { collected };
    auto reader = CountedReader { memory };
    auto result = std::vector<ShownValue> {};
    for (auto& [name, part]: reader.partsOf(
             std::get<CountedValue>(value), first, std::min(count, MaxParts - std::min(first, MaxParts))))
        result.push_back(shownCounted(collected, std::move(name), part));
    return result;
}

std::optional<std::string> Values::stringOf(RawValue const& value, std::size_t most)
{
    if (!value)
        return std::nullopt;
    if (auto const* const reference = referenceIn(*value))
        return runtime::readText(_guest->store(), *reference).transform([&](std::string const& text) {
            return text.substr(0, most);
        });
    auto collected = Reader { *_guest, *_access };
    auto memory = MemoryOfProgram { collected };
    auto const* const address = std::get_if<api::I32>(&*value);
    return address != nullptr ? CountedReader { memory }.stringAt(address->bits, most) : std::nullopt;
}

std::vector<ShownValue> Values::collectedParts(CollectedWithParts const& value,
                                               uint32_t first,
                                               uint32_t count)
{
    auto reader = Reader { *_guest, *_access };
    auto const scope = api::RootScope { reader.store() };
    auto const object = value.object->ref();
    auto const end = first + std::min(count, MaxParts - std::min(first, MaxParts));
    auto const isWanted = [&](std::size_t index) {
        return index >= first && index < end;
    };
    auto result = std::vector<ShownValue> {};
    auto const kind = reader.kindOf(object);
    if (kind == DebuggedKind::List)
    {
        auto const* const list = std::get_if<typedtree::ListType>(typeOf(value.type));
        auto const type =
            list == nullptr
                ? std::nullopt
                : std::optional { TypeOfValue { .tables = value.type->tables, .id = list->element } };
        auto index = uint32_t { 0 };
        std::ignore = reader.forEach(object, [&](api::Value const& element) {
            if (isWanted(index))
                result.push_back(shown(reader, std::format("[{}]", index), type, element));
            return ++index < end;
        });
        return result;
    }
    if (kind == DebuggedKind::Ref && isWanted(0))
    {
        auto const* const ref = std::get_if<typedtree::RefType>(typeOf(value.type));
        auto const type =
            ref == nullptr ? std::nullopt
                           : std::optional { TypeOfValue { .tables = value.type->tables, .id = ref->value } };
        if (auto const content = reader.field(object, 0))
            result.push_back(shown(reader, "value", type, *content));
        return result;
    }
    if (kind != DebuggedKind::Object)
        return result;
    auto const description = reader.describe(object);
    auto const fields = reader.fieldsOf(object);
    if (!description || !fields)
        return result;
    for (auto const& [position, field]: std::views::enumerate(*fields))
    {
        auto const index = static_cast<std::size_t>(position);
        if (!isWanted(index))
            continue;
        auto const isNamed =
            index < description->fieldNames.size() && !description->fieldNames[index].empty();
        result.push_back(shown(reader,
                               isNamed ? description->fieldNames[index] : std::to_string(index),
                               typeOfField(value.type, *description, index),
                               field));
    }
    return result;
}

} // namespace endo::debugger
