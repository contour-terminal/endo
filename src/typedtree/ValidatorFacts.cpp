// SPDX-License-Identifier: Apache-2.0
#include "ValidatorFacts.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <ranges>
#include <set>
#include <unordered_set>
#include <utility>

namespace endo::typedtree::validation
{

namespace
{
    constexpr auto DateTimeFields = std::to_array<BuiltinField>({
        { .name = "year", .type = Primitive::I64 },
        { .name = "month", .type = Primitive::I64 },
        { .name = "day", .type = Primitive::I64 },
        { .name = "hour", .type = Primitive::I64 },
        { .name = "minute", .type = Primitive::I64 },
        { .name = "second", .type = Primitive::I64 },
        { .name = "epoch", .type = Primitive::I64 },
    });
    constexpr auto ErrorFields = std::to_array<BuiltinField>({
        { .name = "code", .type = Primitive::I64 },
        { .name = "message", .type = Primitive::Str },
    });
    constexpr auto FileModeFields =
        std::to_array<BuiltinField>({ { .name = "bits", .type = Primitive::I64 } });
    constexpr auto MarkdownFields =
        std::to_array<BuiltinField>({ { .name = "content", .type = Primitive::Str } });
    constexpr auto SizeFields = std::to_array<BuiltinField>({ { .name = "bytes", .type = Primitive::I64 } });
    constexpr auto TimeSpanFields =
        std::to_array<BuiltinField>({ { .name = "milliseconds", .type = Primitive::I64 } });

    /// The records of the module `builtin` that are printed or ordered in a way of their own, and `Error`,
    /// which commands give and whose fields decide how a script ends.
    constexpr auto BuiltinRecords = std::to_array<BuiltinRecord>({
        {
            .name = "DateTime",
            .fields = DateTimeFields,
            .order = RecordOrder::Ordered,
            .source = RecordSource::OnlyBuiltins,
        },
        { .name = "Error", .fields = ErrorFields },
        { .name = "FileMode", .fields = FileModeFields },
        { .name = "Markdown", .fields = MarkdownFields },
        { .name = "Size", .fields = SizeFields, .order = RecordOrder::Ordered },
        { .name = "TimeSpan", .fields = TimeSpanFields, .order = RecordOrder::Ordered },
    });

    /// How a message says that a type does not meet a restriction, by Constraint.
    constexpr auto BrokenConstraint = std::to_array<std::string_view>({
        "is not comparable",
        "is not ordered",
        "contains a function",
    });

    /// Which restrictions of a generic make its type variable meet a restriction, by Constraint.
    constexpr auto Implies = std::to_array<std::array<Constraint, 3>>({
        { Constraint::Comparable, Constraint::Ordered, Constraint::Ordered },
        { Constraint::Ordered, Constraint::Ordered, Constraint::Ordered },
        { Constraint::Comparable, Constraint::Ordered, Constraint::FunctionFree },
    });

    constexpr std::size_t indexOf(TypeId id) noexcept
    {
        return std::to_underlying(id);
    }

    bool isOrderedRecord(NamedType const& type)
    {
        auto const* const record = findBuiltinRecord(type.module, type.name);
        return record && record->order == RecordOrder::Ordered;
    }

    /// @return A name with its module, which is left out for built-ins and the file's own names.
    std::string qualified(std::string_view module, std::string_view name)
    {
        if (module.empty() || module == BuiltinModule)
            return std::string { name };
        return std::format("{}.{}", module, name);
    }

    /// The word that starts the text form of a type with parts.
    struct HeadOf
    {
        std::string operator()(PrimitiveType const& type) const
        {
            return std::string { primitiveInfo(type.primitive).name };
        }

        std::string operator()(TypeVariable const& type) const { return std::format("(var {})", type.index); }

        std::string operator()(FunctionType const& /*type*/) const { return "fun"; }

        std::string operator()(ListType const& /*type*/) const { return "list"; }

        std::string operator()(OptionType const& /*type*/) const { return "option"; }

        std::string operator()(ResultType const& /*type*/) const { return "result"; }

        std::string operator()(TupleType const& /*type*/) const { return "tuple"; }

        std::string operator()(RefType const& /*type*/) const { return "ref"; }

        std::string operator()(LazyType const& /*type*/) const { return "lazy"; }

        std::string operator()(SeqType const& /*type*/) const { return "seq"; }

        std::string operator()(NamedType const& type) const { return qualified(type.module, type.name); }
    };

    /// @return Whether two types differ at most in their parts.
    bool isSameHead(Type const& a, Type const& b)
    {
        if (a.index() != b.index())
            return false;
        auto const* const named = std::get_if<NamedType>(&a);
        auto const* const other = std::get_if<NamedType>(&b);
        return !named || (named->module == other->module && named->name == other->name);
    }

    /// @return The fields of all parts of a declaration.
    std::vector<Field> allFields(TypeDecl const& decl)
    {
        auto fields = std::vector<Field> {};
        if (auto const* record = std::get_if<RecordDecl>(&decl.definition))
        {
            fields = record->fields;
        }
        else if (auto const* alternatives = std::get_if<UnionDecl>(&decl.definition))
        {
            for (auto const& alternative: alternatives->cases)
                fields.insert(fields.end(), alternative.fields.begin(), alternative.fields.end());
        }
        return fields;
    }

    /// @return The type of the field with that name, or empty.
    std::optional<TypeId> findField(std::span<Field const> fields, std::string_view name)
    {
        auto const field = std::ranges::find(fields, name, &Field::name);
        return field == fields.end() ? std::nullopt : std::optional { field->type };
    }

    bool isWrittenInteger(std::string_view text)
    {
        auto const digits = text.starts_with('-') ? text.substr(1) : text;
        if (digits.empty() || !std::ranges::all_of(digits, [](char c) { return c >= '0' && c <= '9'; }))
            return false;
        return digits.front() != '0' || text == "0";
    }

    /// @return Whether a written integer is a value of a C++ type.
    template <typename Integer>
    bool fits(std::string_view text)
    {
        auto value = Integer {};
        auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        return error == std::errc {} && end == text.data() + text.size();
    }

    /// Tells whether a written integer is a value of a type.
    struct IntegerRange
    {
        Primitive type {};
        bool (*contains)(std::string_view text);
    };

    /// All types that an integer literal can have.
    constexpr auto IntegerRanges = std::to_array<IntegerRange>({
        { .type = Primitive::I8, .contains = fits<int8_t> },
        { .type = Primitive::I16, .contains = fits<int16_t> },
        { .type = Primitive::I32, .contains = fits<int32_t> },
        { .type = Primitive::I64, .contains = fits<int64_t> },
        { .type = Primitive::U8, .contains = fits<uint8_t> },
        { .type = Primitive::U16, .contains = fits<uint16_t> },
        { .type = Primitive::U32, .contains = fits<uint32_t> },
        { .type = Primitive::U64, .contains = fits<uint64_t> },
        { .type = Primitive::BigInt, .contains = [](std::string_view) { return true; } },
    });

    /// @return The entry for a type, or null if it is no integer type.
    IntegerRange const* integerRangeOf(std::optional<Primitive> type)
    {
        for (auto const& range: IntegerRanges)
            if (range.type == type)
                return &range;
        return nullptr;
    }

    bool fitsF32(double value)
    {
        if (!std::isfinite(value))
            return true;
        return std::abs(value) <= static_cast<double>(std::numeric_limits<float>::max())
               && static_cast<double>(static_cast<float>(value)) == value;
    }
} // namespace

BuiltinRecord const* findBuiltinRecord(std::string_view module, std::string_view name)
{
    if (module != BuiltinModule)
        return nullptr;
    auto const records = std::span { BuiltinRecords };
    auto const record = std::ranges::find(records, name, &BuiltinRecord::name);
    return record == records.end() ? nullptr : &*record;
}

std::string counted(std::size_t count, std::string_view one, std::string_view many)
{
    return std::format("{} {}", count, count == 1 ? one : many);
}

Facts::Facts(Tree const& tree): _tree { tree }, _namesChecked(tree.types().size())
{
    auto const& types = tree.types();
    for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(types.size())))
    {
        // Parts come before wholes, so their numbers are known.
        auto const& type = types[TypeId { index }];
        auto const* const variable = std::get_if<TypeVariable>(&type);
        auto needed = variable ? uint64_t { variable->index } + 1 : 0;
        for (auto const part: partsOf(type))
            needed = std::max(needed, _genericsNeeded[indexOf(part)]);
        _genericsNeeded.push_back(needed);
    }

    _hasFunction =
        typesContaining([](Type const& type) { return std::holds_alternative<FunctionType>(type); });
    _isIncomparable = typesContaining([&](Type const& type) {
        if (auto const* named = std::get_if<NamedType>(&type))
        {
            auto const* const decl = tree.findTypeDecl(named->module, named->name);
            return decl && std::holds_alternative<OpaqueDecl>(decl->definition);
        }
        return std::holds_alternative<FunctionType>(type) || std::holds_alternative<RefType>(type)
               || std::holds_alternative<LazyType>(type) || std::holds_alternative<SeqType>(type);
    });
}

template <typename Predicate>
std::vector<bool> Facts::typesContaining(Predicate isSource) const
{
    // Declarations can be recursive, so the property spreads from the sources to the types that use them.
    // Behind the types, the declarations are nodes too: a declaration is used by the types that name it.
    auto const& types = _tree.types();
    auto declNodes = std::unordered_map<TypeDecl const*, std::size_t> {};
    auto users = std::vector<std::vector<std::size_t>>(types.size());
    auto contains = std::vector<bool>(types.size());
    auto pending = std::vector<std::size_t> {};
    auto const mark = [&](std::size_t node) {
        if (!contains[node])
        {
            contains[node] = true;
            pending.push_back(node);
        }
    };

    for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
    {
        auto const id = TypeId { static_cast<uint32_t>(index) };
        for (auto const part: partsOf(types[id]))
            users[indexOf(part)].push_back(index);
        if (auto const* decl = declarationOf(id))
        {
            auto const [entry, isNew] = declNodes.try_emplace(decl, users.size());
            if (isNew)
            {
                users.emplace_back();
                contains.push_back(false);
                for (auto const& field: allFields(*decl))
                    users[indexOf(field.type)].push_back(entry->second);
            }
            users[entry->second].push_back(index);
        }
        if (isSource(types[id]))
            mark(index);
    }
    while (!pending.empty())
    {
        auto const node = pending.back();
        pending.pop_back();
        std::ranges::for_each(users[node], mark);
    }
    contains.resize(types.size());
    return contains;
}

void Facts::report(std::optional<ExprId> where, std::string message)
{
    _errors.push_back({ .message = std::move(message), .where = where });
}

std::string Facts::describe(TypeId id) const
{
    constexpr auto MaxLength = std::size_t { 200 };
    auto text = std::string {};
    auto pending = std::vector<std::variant<TypeId, std::string_view>> { id };
    while (!pending.empty())
    {
        auto const next = pending.back();
        pending.pop_back();
        if (auto const* literal = std::get_if<std::string_view>(&next))
        {
            text += *literal;
            continue;
        }
        if (text.size() > MaxLength)
            return text + "...";
        auto const& type = _tree.types()[std::get<TypeId>(next)];
        auto const head = std::visit(HeadOf {}, type);
        auto const parts = partsOf(type);
        if (parts.empty())
        {
            text += head;
            continue;
        }
        text += "(" + head;
        pending.emplace_back(std::string_view { ")" });
        for (auto const part: parts | std::views::reverse)
        {
            pending.emplace_back(part);
            pending.emplace_back(std::string_view { " " });
        }
    }
    return text;
}

std::string Facts::describe(Target const& target) const
{
    if (auto const* topLevel = std::get_if<TopLevelRef>(&target))
        return _tree.binding(topLevel->binding).name;
    if (auto const* import = std::get_if<ImportRef>(&target))
        return std::format("{}.{}", import->module, import->name);
    return std::get<BuiltinRef>(target).name;
}

uint64_t Facts::genericsNeeded(TypeId id) const
{
    return _genericsNeeded[indexOf(id)];
}

void Facts::checkNames(TypeId id, std::optional<ExprId> where)
{
    auto pending = std::vector { id };
    while (!pending.empty())
    {
        auto const next = pending.back();
        pending.pop_back();
        if (_namesChecked[indexOf(next)])
            continue;
        _namesChecked[indexOf(next)] = true;
        std::ranges::copy(partsOf(_tree.types()[next]), std::back_inserter(pending));

        auto const* const named = as<NamedType>(next);
        if (!named)
            continue;
        auto const* const decl = declarationOf(next);
        if (!decl)
            report(where,
                   std::format("type '{}' is not listed in uses", qualified(named->module, named->name)));
        else if (decl->parameters != named->arguments.size())
            report(where,
                   std::format("type '{}' expects {}, got {}",
                               qualified(named->module, named->name),
                               counted(decl->parameters, "type argument", "type arguments"),
                               named->arguments.size()));
    }
}

void Facts::checkDeclaredType(TypeId id, std::string_view name, std::size_t parameters)
{
    checkNames(id, std::nullopt);
    if (genericsNeeded(id) > parameters)
        report(std::nullopt,
               std::format("{} uses type variable {}, but has {}",
                           name,
                           genericsNeeded(id) - 1,
                           counted(parameters, "type parameter", "type parameters")));
}

bool Facts::meets(TypeId id, Constraint constraint, std::span<Generic const> generics) const
{
    if (constraint == Constraint::Ordered)
    {
        auto const* const named = as<NamedType>(id);
        if (numberClass(id) != NumberClass::None || primitive(id) == Primitive::Str
            || (named && isOrderedRecord(*named)))
            return true;
        if (!as<TypeVariable>(id))
            return false;
    }
    else if ((constraint == Constraint::Comparable ? _isIncomparable : _hasFunction)[indexOf(id)])
    {
        return false;
    }

    // What is left are the variables in the type, whose generics must imply the restriction.
    auto const isImpliedBy = [&](Constraint listed) {
        auto const& implying = Implies[std::to_underlying(constraint)];
        return std::ranges::find(implying, listed) != implying.end();
    };
    auto seen = std::unordered_set<TypeId> {};
    auto pending = std::vector { id };
    while (!pending.empty())
    {
        auto const next = pending.back();
        pending.pop_back();
        if (genericsNeeded(next) == 0 || !seen.insert(next).second)
            continue;
        if (auto const* variable = as<TypeVariable>(next);
            variable && variable->index < generics.size()
            && std::ranges::none_of(generics[variable->index], isImpliedBy))
            return false;
        std::ranges::copy(partsOf(_tree.types()[next]), std::back_inserter(pending));
    }
    return true;
}

void Facts::requireConstraint(TypeId id,
                              Constraint constraint,
                              std::span<Generic const> generics,
                              ExprId where)
{
    if (!meets(id, constraint, generics))
        report(where, std::format("{} {}", describe(id), BrokenConstraint[std::to_underlying(constraint)]));
}

bool Facts::isSame(Instance const& expected, TypeId actual) const
{
    if (!expected.arguments)
        return expected.type == actual;

    // The replaced type need not be in the table, so both are compared part by part. Types share parts;
    // remembering the pairs seen keeps that from being repeated.
    auto seen = std::set<std::pair<TypeId, TypeId>> {};
    auto pending = std::vector<std::pair<TypeId, TypeId>> { { expected.type, actual } };
    while (!pending.empty())
    {
        auto const pair = pending.back();
        pending.pop_back();
        auto const [declared, found] = pair;
        if (genericsNeeded(declared) == 0)
        {
            if (declared != found)
                return false;
            continue;
        }
        if (auto const* variable = as<TypeVariable>(declared))
        {
            if (variable->index >= expected.arguments->size()
                || (*expected.arguments)[variable->index] != found)
                return false;
            continue;
        }
        if (!seen.insert(pair).second)
            continue;
        auto const& types = _tree.types();
        auto const declaredParts = partsOf(types[declared]);
        auto const foundParts = partsOf(types[found]);
        if (!isSameHead(types[declared], types[found]) || declaredParts.size() != foundParts.size())
            return false;
        std::ranges::transform(
            declaredParts,
            foundParts,
            std::back_inserter(pending),
            [](TypeId declaredPart, TypeId foundPart) { return std::pair { declaredPart, foundPart }; });
    }
    return true;
}

std::optional<Primitive> Facts::primitive(TypeId id) const
{
    auto const* const type = as<PrimitiveType>(id);
    return type ? std::optional { type->primitive } : std::nullopt;
}

NumberClass Facts::numberClass(TypeId id) const
{
    auto const type = primitive(id);
    return type ? primitiveInfo(*type).numberClass : NumberClass::None;
}

TypeDecl const* Facts::declarationOf(TypeId id) const
{
    auto const* const named = as<NamedType>(id);
    return named ? _tree.findTypeDecl(named->module, named->name) : nullptr;
}

bool Facts::isBuiltinError(TypeId id) const
{
    auto const* const type = as<NamedType>(id);
    return type && type->module == BuiltinModule && type->name == "Error";
}

std::optional<Signature> Facts::signatureOf(TypeId type, std::size_t count) const
{
    auto signature = Signature { .parameters = {}, .result = type };
    while (signature.parameters.size() < count)
    {
        auto const* const function = as<FunctionType>(signature.result);
        if (!function)
            return std::nullopt;
        signature.parameters.push_back(function->parameter);
        signature.result = function->result;
    }
    return signature;
}

std::optional<Signature> Facts::requireSignature(TypeId type,
                                                 std::size_t count,
                                                 std::string_view name,
                                                 std::optional<ExprId> where)
{
    auto signature = signatureOf(type, count);
    if (!signature)
        report(where,
               std::format("{} has type {}, which does not take {}",
                           name,
                           describe(type),
                           counted(count, "argument", "arguments")));
    return signature;
}

std::optional<Definition> Facts::resolve(Target const& target, std::optional<ExprId> where)
{
    if (auto const* topLevel = std::get_if<TopLevelRef>(&target))
    {
        if (!_tree.contains(topLevel->binding))
        {
            report(where, std::format("unknown binding {}", std::to_underlying(topLevel->binding)));
            return std::nullopt;
        }
        auto const& binding = _tree.binding(topLevel->binding);
        auto const* const function = std::get_if<Function>(&binding.definition);
        return Definition {
            .type = binding.type,
            .arity = function ? static_cast<uint32_t>(function->params.size()) : 0,
            .generics = binding.generics,
            .callMarks = {},
        };
    }
    auto const* const used = _tree.findUsedFunction(target);
    if (!used)
    {
        report(where, std::format("'{}' is not listed in uses", describe(target)));
        return std::nullopt;
    }
    return Definition {
        .type = used->type,
        .arity = used->arity,
        .generics = used->generics,
        .callMarks = used->marks,
    };
}

std::optional<FieldsOf> Facts::recordFields(TypeId id) const
{
    auto const* const decl = declarationOf(id);
    auto const* const record = decl ? std::get_if<RecordDecl>(&decl->definition) : nullptr;
    if (!record)
        return std::nullopt;
    return FieldsOf { .fields = record->fields, .arguments = as<NamedType>(id)->arguments };
}

std::optional<FieldsOf> Facts::caseFields(TypeId id, std::string_view name) const
{
    auto const builtIn = [](std::vector<Field> fields) {
        return FieldsOf { .fields = std::move(fields), .arguments = std::nullopt };
    };
    if (auto const* option = as<OptionType>(id))
    {
        if (name == "Some")
            return builtIn({ { .name = "", .type = option->value } });
        if (name == "None")
            return builtIn({});
    }
    if (auto const* result = as<ResultType>(id))
    {
        if (name == "Ok")
            return builtIn({ { .name = "", .type = result->ok } });
        if (name == "Error")
            return builtIn({ { .name = "", .type = result->error } });
    }
    auto const* const decl = declarationOf(id);
    auto const* const alternatives = decl ? std::get_if<UnionDecl>(&decl->definition) : nullptr;
    if (!alternatives)
        return std::nullopt;
    auto const found = std::ranges::find(alternatives->cases, name, &UnionCase::name);
    if (found == alternatives->cases.end())
        return std::nullopt;
    return FieldsOf { .fields = found->fields, .arguments = as<NamedType>(id)->arguments };
}

std::optional<Instance> Facts::fieldType(TypeId id, std::string_view name) const
{
    auto const* const decl = declarationOf(id);
    if (!decl || name.empty())
        return std::nullopt;
    auto type = std::optional<TypeId> {};
    if (auto const* record = std::get_if<RecordDecl>(&decl->definition))
    {
        type = findField(record->fields, name);
    }
    else if (auto const* alternatives = std::get_if<UnionDecl>(&decl->definition);
             alternatives && !alternatives->cases.empty())
    {
        type = findField(alternatives->cases.front().fields, name);
        if (!std::ranges::all_of(alternatives->cases, [&](UnionCase const& alternative) {
                return findField(alternative.fields, name) == type;
            }))
            return std::nullopt;
    }
    return type.transform(
        [&](TypeId found) { return Instance { .type = found, .arguments = as<NamedType>(id)->arguments }; });
}

std::vector<std::optional<Instance>> Facts::fieldTypes(TypeId record,
                                                       std::span<std::string const> names,
                                                       ExprId where)
{
    auto types = std::vector<std::optional<Instance>> {};
    auto seen = std::set<std::string_view> {};
    for (auto const& name: names)
    {
        types.push_back(fieldType(record, name));
        if (!types.back())
            report(where, std::format("type {} has no field '{}'", describe(record), name));
        else if (!seen.insert(name).second)
            report(where, std::format("field '{}' is named twice", name));
    }
    return types;
}

void Facts::checkCloses(TypeId type, Target const& close, std::optional<ExprId> where)
{
    auto const* const decl = declarationOf(type);
    if (!decl || decl->closedBy != close)
        report(where, std::format("'{}' is not the closing function of {}", describe(close), describe(type)));
}

void Facts::checkLiteral(IntExpr const& literal,
                         TypeId type,
                         std::string_view name,
                         std::optional<ExprId> where)
{
    auto const& text = literal.value;
    if (!isWrittenInteger(text))
    {
        report(where, std::format("'{}' is not a written integer", text));
        return;
    }
    auto const* const range = integerRangeOf(primitive(type));
    if (!range)
        reportKind(type, "an integer type", name, where);
    else if (!range->contains(text))
        report(where, std::format("{} is not a value of {}", text, describe(type)));
}

void Facts::checkLiteral(FloatExpr const& literal,
                         TypeId type,
                         std::string_view name,
                         std::optional<ExprId> where)
{
    if (numberClass(type) != NumberClass::Float)
        reportKind(type, "f32 or f64", name, where);
    else if (primitive(type) == Primitive::F32 && !fitsF32(literal.value))
        report(where, std::format("{} is not a value of f32", literal.value));
}

void Facts::expectType(TypeId actual,
                       Instance const& expected,
                       std::string_view name,
                       std::optional<ExprId> where)
{
    if (!isSame(expected, actual))
        reportKind(actual, describe(expected.type), name, where);
}

void Facts::expectType(TypeId actual, Primitive expected, std::string_view name, std::optional<ExprId> where)
{
    if (primitive(actual) != expected)
        reportKind(actual, primitiveInfo(expected).name, name, where);
}

void Facts::reportKind(TypeId actual,
                       std::string_view expected,
                       std::string_view name,
                       std::optional<ExprId> where)
{
    report(where, std::format("{} has type {}, expected {}", name, describe(actual), expected));
}

} // namespace endo::typedtree::validation
