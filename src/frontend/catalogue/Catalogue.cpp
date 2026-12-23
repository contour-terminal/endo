// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/RepeatedNames.hpp>
#include <frontend/syntax/Natives.hpp>
#include <frontend/syntax/Parser.hpp>
#include <frontend/syntax/Table.hpp>

namespace endo::frontend
{

using typedtree::MarkKind;
using typedtree::TypeId;

namespace
{
    constexpr auto NativesExtension = std::string_view { ".endoi" };
    constexpr auto EndoExtension = std::string_view { ".endo" };

    /// The file whose names stand for themselves.
    constexpr auto PreludeName = std::string_view { "Prelude" };

    /// The module of the built-in types in the typed tree.
    constexpr auto BuiltinModule = std::string_view { "builtin" };

    /// The effects that `uses` can name.
    constexpr auto Effects = std::to_array<std::string_view>({
        "console",
        "fs.read",
        "fs.write",
        "net",
        "process",
        "env",
        "clock",
        "random",
        "state",
        "diverge",
    });

    /// The marks that a call of a built-in can have. The others belong to nodes that are no calls. The same
    /// table is in src/typedtree/ValidatorDeclarations.cpp, which offers no function to ask.
    constexpr auto CallMarks = std::to_array<MarkKind>({
        MarkKind::Overflow,
        MarkKind::DivisionByZero,
        MarkKind::ShiftAmount,
        MarkKind::NegativeExponent,
    });

    constexpr auto NoContracts = std::string_view { "contracts in library files are not supported yet" };

    constexpr auto RemovedFunctions = std::to_array<RemovedFunction>({
        { .name = "Markdown.content", .replacement = "md.content", .kind = ReplacementKind::Field },
        { .name = "int_of_string", .replacement = "parseI64" },
        { .name = "string", .replacement = "toText" },
        { .name = "string_length", .replacement = "grapheme_length" },
        { .name = "string_of_int", .replacement = "toText" },
        { .name = "toList", .replacement = "Seq.toList" },
    });

    /// A type of the language that is made of other types.
    struct TypeConstructor
    {
        std::string_view name;                            ///< Its name.
        std::size_t arity;                                ///< The number of its arguments.
        typedtree::Type (*make)(std::span<TypeId const>); ///< Makes the type from as many arguments.
    };

    constexpr auto TypeConstructors = std::to_array<TypeConstructor>({
        { .name = "list",
          .arity = 1,
          .make = [](std::span<TypeId const> of) -> typedtree::Type {
              return typedtree::ListType { of.front() };
          } },
        { .name = "option",
          .arity = 1,
          .make = [](std::span<TypeId const> of) -> typedtree::Type {
              return typedtree::OptionType { of.front() };
          } },
        { .name = "result",
          .arity = 2,
          .make = [](std::span<TypeId const> of) -> typedtree::Type {
              return typedtree::ResultType { .ok = of.front(), .error = of.back() };
          } },
        { .name = "ref",
          .arity = 1,
          .make = [](std::span<TypeId const> of) -> typedtree::Type {
              return typedtree::RefType { of.front() };
          } },
        { .name = "lazy",
          .arity = 1,
          .make = [](std::span<TypeId const> of) -> typedtree::Type {
              return typedtree::LazyType { of.front() };
          } },
        { .name = "seq",
          .arity = 1,
          .make = [](std::span<TypeId const> of) -> typedtree::Type {
              return typedtree::SeqType { of.front() };
          } },
    });

    /// @return The values of an enum whose values are numbered from 0, up to and including `last`.
    template <typename Enum>
    [[nodiscard]] constexpr auto valuesUpTo(Enum last)
    {
        return std::views::iota(0, std::to_underlying(last) + 1)
               | std::views::transform([](int value) { return static_cast<Enum>(value); });
    }

    /// Looks for a value of an enum by its name.
    /// @param last The last value of the enum.
    /// @param name What toString() returns for it.
    template <typename Enum>
    [[nodiscard]] std::optional<Enum> valueNamed(Enum last, std::string_view name)
    {
        for (auto const value: valuesUpTo(last))
            if (toString(value) == name)
                return value;
        return std::nullopt;
    }

    [[nodiscard]] std::optional<typedtree::Primitive> primitiveNamed(std::string_view name)
    {
        for (auto const primitive: valuesUpTo(typedtree::Primitive::Unit))
            if (primitiveInfo(primitive).name == name)
                return primitive;
        return std::nullopt;
    }

    /// Reports each name that stands more than once in a list. Empty names do not count.
    /// @param what The start of the error, up to the name.
    /// @param closing What stands behind the name.
    /// @param nameOf Gives the name of an item.
    /// @param rangeOf Gives where to report it.
    template <typename Item, typename NameOf, typename RangeOf>
    void reportRepeated(Diagnostics& diagnostics,
                        std::vector<Item> const& items,
                        std::string_view what,
                        std::string_view closing,
                        NameOf nameOf,
                        RangeOf rangeOf)
    {
        auto seen = std::set<std::string_view> {};
        for (auto const& item: items)
        {
            auto const name = std::string_view { std::invoke(nameOf, item) };
            if (!name.empty() && !seen.insert(name).second)
                diagnostics.error(std::invoke(rangeOf, item),
                                  std::format("{}{}{} is given twice", what, name, closing));
        }
    }

    /// Reports the contracts and assertions in a part of a program and below it, since nothing checks them
    /// yet.
    class ContractFinder
    {
      public:
        /// @param diagnostics Receives the errors.
        explicit ContractFinder(Diagnostics& diagnostics): _diagnostics { diagnostics } {}

        void operator()(syntax::Clauses const& clauses) const
        {
            for (auto const& clause: clauses.conditions)
                _diagnostics.error(clause.range, std::string { NoContracts });
        }

        void operator()(syntax::Expr const& expr) const { syntax::forEachChild(expr, *this); }

        void operator()(syntax::Pattern const& pattern) const { syntax::forEachChild(pattern, *this); }

        void operator()(syntax::TypeExpr const& type) const
        {
            if (std::holds_alternative<syntax::ConditionedType>(type.node))
                _diagnostics.error(type.range, std::string { NoContracts });
            syntax::forEachChild(type, *this);
        }

        void operator()(syntax::Stmt const& statement) const
        {
            if (auto const* const let = std::get_if<syntax::Let>(&statement.node))
                for (auto const& binding: let->bindings)
                    (*this)(binding.clauses);
            if (std::holds_alternative<syntax::Assert>(statement.node)
                || std::holds_alternative<syntax::Assume>(statement.node))
                _diagnostics.error(statement.range, std::string { NoContracts });
            if (auto const* const loop = std::get_if<syntax::While>(&statement.node))
                (*this)(loop->clauses);
            if (auto const* const loop = std::get_if<syntax::For>(&statement.node))
                (*this)(loop->clauses);
            syntax::forEachChild(statement, *this);
        }

      private:
        Diagnostics& _diagnostics;
    };

    /// @return Whether a pattern is `()`.
    [[nodiscard]] bool isUnit(syntax::Pattern const& pattern)
    {
        auto const* const literal = std::get_if<syntax::LiteralPattern>(&pattern.node);
        return literal != nullptr && std::holds_alternative<syntax::UnitLit>(literal->literal->node);
    }

    /// Joins parts with dots, leaving out an empty prefix.
    [[nodiscard]] std::string qualified(std::string_view prefix, std::string_view name)
    {
        return prefix.empty() ? std::string { name } : std::format("{}.{}", prefix, name);
    }
} // namespace

/// Fills a catalogue.
class Catalogue::Loader
{
  public:
    [[nodiscard]] std::expected<Catalogue, std::vector<Diagnostic>> load(std::span<LibraryFile const> files)
    {
        auto sources = std::vector<Source> {};
        for (auto const& file: files)
            sources.push_back(parsed(file));
        // All types come first, since a file can use those of a later one.
        for (auto& source: sources)
            addTypes(source);
        checkTypeDecls();
        for (auto& source: sources)
            addFunctions(source);
        for (auto& source: sources)
            for (auto const& type: source.natives.closedTypes)
                checkClosing(source, type);

        auto errors = std::vector<Diagnostic> {};
        for (auto const& source: sources)
            std::ranges::copy(source.diagnostics.all(), std::back_inserter(errors));
        if (!errors.empty())
            return std::unexpected { std::move(errors) };
        return std::move(_catalogue);
    }

  private:
    /// A parsed file.
    struct Source
    {
        std::string module;                      ///< What the names start with; may be empty.
        Diagnostics diagnostics;                 ///< Its errors.
        syntax::NativesFile natives;             ///< The declarations of the runtime.
        std::vector<syntax::StmtPtr> statements; ///< The statements in Endo.
    };

    /// What introduces a type variable.
    enum class VariableRule : uint8_t
    {
        FirstUse, ///< Its first use, in the type of a function.
        Declared, ///< The list behind the name of a type.
    };

    /// Turns the types as written in one signature or declaration into those of the typed tree.
    class Signature
    {
      public:
        /// @param loader Knows the names of the types.
        /// @param source Receives the errors.
        /// @param rule Whether the type can have other variables than those of `variables`.
        /// @param variables The variables that are declared, without the tick.
        Signature(Loader const& loader,
                  Source& source,
                  VariableRule rule = VariableRule::FirstUse,
                  std::vector<std::string> variables = {}):
            _loader { loader }, _source { source }, _rule { rule }, _variables { std::move(variables) }
        {
        }

        /// @return The type; `unit` in place of one that is wrong, which is reported.
        [[nodiscard]] TypeId convert(syntax::TypeExpr const& type)
        {
            return std::visit([&](auto const& node) { return convertNode(type.range, node); }, type.node);
        }

        /// @return A function type with one more parameter.
        [[nodiscard]] TypeId function(TypeId parameter, TypeId result)
        {
            return _types.intern(typedtree::FunctionType { .parameter = parameter, .result = result });
        }

        [[nodiscard]] TypeId primitive(typedtree::Primitive primitive)
        {
            return _types.intern(typedtree::PrimitiveType { primitive });
        }

        /// @return The variables in the order of their first use.
        [[nodiscard]] std::vector<std::string> const& variables() const noexcept { return _variables; }

        /// Ends the conversion.
        /// @param type The type of the function or value.
        /// @param limits The limits of each variable.
        /// @return Both, with the parts of the type.
        [[nodiscard]] Scheme scheme(TypeId type, std::vector<std::vector<TypeLimit>> limits) &&
        {
            return { .types = std::move(_types), .type = type, .variables = std::move(limits) };
        }

      private:
        [[nodiscard]] TypeId wrong(SourceRange range, std::string message)
        {
            _source.diagnostics.error(range, std::move(message));
            return primitive(typedtree::Primitive::Unit);
        }

        [[nodiscard]] TypeId convertNode(SourceRange range, syntax::NamedType const& type)
        {
            auto arguments = std::vector<TypeId> {};
            for (auto const& argument: type.arguments)
                arguments.push_back(convert(*argument));

            auto const arity = _loader.arityOf(type.name);
            if (!arity)
                return wrong(range, std::format("there is no type '{}'", type.name));
            if (*arity != arguments.size())
                return wrong(range,
                             std::format("the type '{}' needs {} type argument(s), but {} are given",
                                         type.name,
                                         *arity,
                                         arguments.size()));

            if (auto const primitiveType = primitiveNamed(type.name))
                return primitive(*primitiveType);
            if (auto const* const constructor =
                    syntax::findRow(TypeConstructors, type.name, &TypeConstructor::name))
                return _types.intern(constructor->make(arguments));
            return _types.intern(typedtree::NamedType { .module = std::string { BuiltinModule },
                                                        .name = type.name,
                                                        .arguments = std::move(arguments) });
        }

        [[nodiscard]] TypeId convertNode(SourceRange range, syntax::TickType const& type)
        {
            auto const position = std::ranges::find(_variables, type.name);
            auto const index = static_cast<uint32_t>(std::ranges::distance(_variables.begin(), position));
            if (position == _variables.end())
            {
                if (_rule == VariableRule::Declared)
                    return wrong(range, std::format("there is no type variable '{}", type.name));
                _variables.push_back(type.name);
            }
            return _types.intern(typedtree::TypeVariable { index });
        }

        [[nodiscard]] TypeId convertNode(SourceRange /*range*/, syntax::UnitType const& /*type*/)
        {
            return primitive(typedtree::Primitive::Unit);
        }

        [[nodiscard]] TypeId convertNode(SourceRange /*range*/, syntax::TupleType const& type)
        {
            auto elements = std::vector<TypeId> {};
            for (auto const& element: type.elements)
                elements.push_back(convert(*element));
            return _types.intern(typedtree::TupleType { std::move(elements) });
        }

        [[nodiscard]] TypeId convertNode(SourceRange /*range*/, syntax::FunctionType const& type)
        {
            if (type.uses)
                checkEffects(_source, *type.uses);
            // From left to right, since that is how variables are numbered.
            auto parameters = std::vector<TypeId> {};
            for (auto const& parameter: type.parameters)
                parameters.push_back(convert(*parameter.type));
            auto result = convert(*type.result);
            for (auto const parameter: parameters | std::views::reverse)
                result = function(parameter, result);
            return result;
        }

        [[nodiscard]] TypeId convertNode(SourceRange range, syntax::ConditionedType const& /*type*/)
        {
            return wrong(range, std::string { NoContracts });
        }

        [[nodiscard]] TypeId convertNode(SourceRange range, syntax::ValueArgument const& /*type*/)
        {
            return wrong(range, "a type in a library file cannot depend on a value");
        }

        [[nodiscard]] TypeId convertNode(SourceRange /*range*/, syntax::ErrorType const& /*type*/)
        {
            return primitive(typedtree::Primitive::Unit); // reported by the parser
        }

        Loader const& _loader;
        Source& _source;
        VariableRule _rule;
        typedtree::TypeTable _types;
        std::vector<std::string> _variables;
    };

    [[nodiscard]] static Source parsed(LibraryFile const& file)
    {
        auto source = Source {
            .module = {}, .diagnostics = Diagnostics { file.name }, .natives = {}, .statements = {}
        };
        if (file.name.ends_with(NativesExtension))
        {
            source.natives = syntax::parseNatives(file.content, file.name, source.diagnostics);
            return source;
        }
        auto name = std::string_view { file.name };
        if (name.ends_with(EndoExtension))
            name.remove_suffix(EndoExtension.size());
        if (name != PreludeName)
            source.module = name;
        source.statements = syntax::parse(file.content, file.name, source.diagnostics).statements;
        reportRepeatedNames(source.statements, source.diagnostics);
        return source;
    }

    // {{{ Types

    void addTypes(Source& source)
    {
        for (auto const& type: source.natives.closedTypes)
            addType(source,
                    type.name,
                    { .name = type.name.name, .declaration = nullptr, .closedBy = type.closedBy.name });
        for (auto& statement: source.natives.types)
            addTypeDecl(source, std::move(statement));
        for (auto& statement: source.statements)
            if (std::holds_alternative<syntax::TypeDecl>(statement->node))
                addTypeDecl(source, std::move(statement));
        std::erase(source.statements, nullptr);
    }

    /// Adds a type that is declared as in every file, and takes the declaration.
    void addTypeDecl(Source& source, syntax::StmtPtr statement)
    {
        if (auto const* const declaration = std::get_if<syntax::TypeDecl>(&statement->node))
        {
            addType(source,
                    declaration->name,
                    { .name = declaration->name.name, .declaration = declaration, .closedBy = {} });
            _pending.push_back({ .source = &source, .declaration = declaration });
        }
        _catalogue._declarations.push_back(std::move(statement));
    }

    void addType(Source& source, syntax::Identifier const& name, CatalogueType&& type)
    {
        if (isLanguageType(name.name) || !_catalogue._types.try_emplace(name.name, std::move(type)).second)
            source.diagnostics.error(name.range, std::format("the type '{}' is defined twice", name.name));
    }

    /// Checks what the declarations of types are made of, once all their names are known.
    void checkTypeDecls()
    {
        for (auto const& [source, declaration]: _pending)
        {
            auto signature =
                Signature { *this,
                            *source,
                            VariableRule::Declared,
                            declaration->parameters | std::views::transform(&syntax::TypeParameter::name)
                                | std::ranges::to<std::vector>() };
            if (declaration->condition || std::holds_alternative<syntax::AliasDecl>(declaration->definition))
                source->diagnostics.error(
                    declaration->name.range,
                    "a type in a library file is a record or a union, without a condition");
            checkNames(source->diagnostics, *declaration);
            auto const check = [&](auto const& node) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, syntax::TypeExpr>)
                    std::ignore = signature.convert(node);
            };
            std::visit([&](auto const& definition) { syntax::forEachChild(definition, check); },
                       declaration->definition);
        }
        _pending.clear();
    }

    /// Reports names that a declaration has twice, and parameters that stand for a value.
    static void checkNames(Diagnostics& diagnostics, syntax::TypeDecl const& type)
    {
        checkTypeVariables(diagnostics, type.parameters);
        for (auto const& parameter: type.parameters)
            if (parameter.type)
                diagnostics.error(parameter.range, "a type in a library file cannot depend on a value");
        if (auto const* const record = std::get_if<syntax::RecordDecl>(&type.definition))
            checkFields(diagnostics, record->fields);
        if (auto const* const cases = std::get_if<syntax::UnionDecl>(&type.definition))
        {
            reportRepeated(
                diagnostics,
                cases->cases,
                "the case '",
                "'",
                [](syntax::CaseDecl const& item) { return std::string_view { item.name.name }; },
                [](syntax::CaseDecl const& item) { return item.name.range; });
            for (auto const& unionCase: cases->cases)
                checkFields(diagnostics, unionCase.parts);
        }
    }

    static void checkFields(Diagnostics& diagnostics, std::vector<syntax::FieldDecl> const& fields)
    {
        reportRepeated(
            diagnostics, fields, "the field '", "'", &syntax::FieldDecl::name, &syntax::FieldDecl::range);
    }

    static void checkTypeVariables(Diagnostics& diagnostics,
                                   std::vector<syntax::TypeParameter> const& parameters)
    {
        reportRepeated(diagnostics,
                       parameters,
                       "the type variable '",
                       "",
                       &syntax::TypeParameter::name,
                       &syntax::TypeParameter::range);
    }

    /// @return The number of parameters of a type, or nothing if there is no such type.
    [[nodiscard]] std::optional<std::size_t> arityOf(std::string_view name) const
    {
        if (primitiveNamed(name))
            return 0;
        if (auto const* const constructor = syntax::findRow(TypeConstructors, name, &TypeConstructor::name))
            return constructor->arity;
        auto const* const type = _catalogue.findType(name);
        if (type == nullptr)
            return std::nullopt;
        return type->declaration == nullptr ? 0 : type->declaration->parameters.size();
    }

    /// Reports a type whose closing function cannot close it.
    void checkClosing(Source& source, syntax::ClosedType const& type) const
    {
        auto const expected = std::array { std::format("{} -> unit", type.name.name),
                                           std::format("{} -> result<unit, Error>", type.name.name) };
        auto const* const function = _catalogue.findFunction(type.closedBy.name);
        if (function == nullptr)
            source.diagnostics.error(type.closedBy.range,
                                     std::format("there is no function '{}'", type.closedBy.name));
        else if (!std::ranges::contains(expected, toString(function->type)) || !function->marks.empty())
            source.diagnostics.error(
                type.closedBy.range,
                std::format("'{}' cannot close a '{}': it must have the type '{}' or '{}', "
                            "and no marks",
                            type.closedBy.name,
                            type.name.name,
                            expected.front(),
                            expected.back()));
    }

    // }}}
    // {{{ Functions

    void addFunctions(Source& source)
    {
        for (auto const& value: source.natives.values)
            addNative(source, value);
        for (auto const& statement: source.statements)
            addStatement(source, source.module, *statement);
    }

    /// Adds a function that programs can use.
    void addFunction(Source& source, SourceRange range, CatalogueFunction&& function)
    {
        takeName(source, range, function.name);
        auto name = function.name;
        _catalogue._functions.try_emplace(std::move(name), std::move(function));
    }

    /// Reports a name that another function has already, whether that one is private or not.
    void takeName(Source& source, SourceRange range, std::string const& name)
    {
        if (!_names.insert(name).second)
            source.diagnostics.error(range, std::format("'{}' is defined twice", name));
    }

    void addNative(Source& source, syntax::NativeValue const& value)
    {
        auto signature = Signature { *this, source };
        auto const type = signature.convert(*value.type);
        auto limits = std::vector<std::vector<TypeLimit>>(signature.variables().size());
        checkTypeVariables(source.diagnostics, value.parameters);
        for (auto const& parameter: value.parameters)
            addLimit(source, parameter, signature.variables(), limits);

        auto const* const function = std::get_if<syntax::FunctionType>(&value.type->node);
        if (function == nullptr && !value.marks.empty())
            source.diagnostics.error(value.marks.front().range, "only a function has marks");
        addFunction(source,
                    value.name.range,
                    { .name = value.name.name,
                      .type = std::move(signature).scheme(type, std::move(limits)),
                      .arity = function == nullptr ? 0 : static_cast<uint32_t>(function->parameters.size()),
                      .isNative = true,
                      .marks = marksOf(source, value.marks) });
    }

    /// Reads the limit of a variable, as in `<'n: integer>`.
    static void addLimit(Source& source,
                         syntax::TypeParameter const& parameter,
                         std::vector<std::string> const& variables,
                         std::vector<std::vector<TypeLimit>>& limits)
    {
        auto const position = std::ranges::find(variables, parameter.name);
        if (position == variables.end())
        {
            source.diagnostics.error(parameter.range,
                                     std::format("the type does not use '{}", parameter.name));
            return;
        }
        if (!parameter.type)
            return;
        auto const* const name = std::get_if<syntax::NamedType>(&parameter.type->node);
        auto const limit = name == nullptr ? std::nullopt : valueNamed(TypeLimit::Number, name->name);
        if (!limit)
        {
            source.diagnostics.error(parameter.type->range, "unknown limit of a type variable");
            return;
        }
        limits[static_cast<std::size_t>(std::ranges::distance(variables.begin(), position))] = { *limit };
    }

    [[nodiscard]] static std::vector<MarkKind> marksOf(Source& source,
                                                       std::vector<syntax::Identifier> const& names)
    {
        auto marks = std::vector<MarkKind> {};
        for (auto const& name: names)
            if (auto const kind = valueNamed(MarkKind::Unreachable, name.name); !kind)
                source.diagnostics.error(name.range, std::format("unknown mark '{}'", name.name));
            else if (std::ranges::contains(marks, *kind))
                source.diagnostics.error(name.range, std::format("the mark '{}' is given twice", name.name));
            else if (!std::ranges::contains(CallMarks, *kind))
                source.diagnostics.error(
                    name.range, std::format("a call of a built-in cannot have the mark '{}'", name.name));
            else
                marks.push_back(*kind);
        std::ranges::sort(marks);
        return marks;
    }

    /// Adds the functions that a statement defines.
    /// @param module What their names start with; may be empty.
    void addStatement(Source& source, std::string_view module, syntax::Stmt const& statement)
    {
        if (auto const* const let = std::get_if<syntax::Let>(&statement.node))
            for (auto const& binding: let->bindings)
                addBinding(source, module, *let, binding);
        else if (auto const* const inner = std::get_if<syntax::ModuleDecl>(&statement.node))
            addModule(source, qualified(module, inner->name.name), *inner);
        // Those outside of modules have been taken out before.
        else if (std::holds_alternative<syntax::TypeDecl>(statement.node))
            source.diagnostics.error(statement.range, "a type in a library file stands outside of modules");
        else if (!std::holds_alternative<syntax::ErrorStmt>(statement.node))
            source.diagnostics.error(statement.range, "a library file has only functions, types and modules");
    }

    void addModule(Source& source, std::string const& name, syntax::ModuleDecl const& module)
    {
        // It is of another kind only after an error.
        if (auto const* const block = std::get_if<syntax::Block>(&module.body->node))
            for (auto const& statement: block->statements)
                addStatement(source, name, *statement);
    }

    void addBinding(Source& source,
                    std::string_view module,
                    syntax::Let const& let,
                    syntax::Binding const& binding)
    {
        auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
        if (name == nullptr || binding.parameters.empty())
        {
            source.diagnostics.error(binding.target->range, "a library file defines only functions");
            return;
        }
        if (let.kind != syntax::LetKind::Plain)
            source.diagnostics.error(binding.target->range,
                                     "a library function is defined with 'let' or 'let private'");
        auto scheme = schemeOf(source, name->name, binding);
        auto const findContracts = ContractFinder { source.diagnostics };
        findContracts(binding.clauses);
        findContracts(*binding.body);
        auto fullName = qualified(module, name->name);
        // The other functions of the file can use a private one, but no program can.
        if (let.visibility == syntax::Visibility::Private)
        {
            takeName(source, binding.target->range, fullName);
            return;
        }
        addFunction(source,
                    binding.target->range,
                    { .name = std::move(fullName),
                      .type = std::move(scheme),
                      .arity = static_cast<uint32_t>(binding.parameters.size()),
                      .isNative = false,
                      .marks = {} });
    }

    /// @return The type that the head of a function states.
    [[nodiscard]] Scheme schemeOf(Source& source, std::string_view name, syntax::Binding const& binding)
    {
        if (binding.clauses.uses)
            checkEffects(source, *binding.clauses.uses);
        auto signature = Signature { *this, source };
        auto parameters = std::vector<TypeId> {};
        for (auto const& parameter: binding.parameters)
        {
            if (parameter.kind == syntax::ParameterKind::Variadic)
                source.diagnostics.error(parameter.range,
                                         "a library function has a fixed number of parameters");
            // The type of `()` needs no words.
            if (!parameter.type && isUnit(*parameter.pattern))
                parameters.push_back(signature.primitive(typedtree::Primitive::Unit));
            else
                parameters.push_back(statedType(signature, source, parameter.type, parameter.range, name));
        }
        auto type = statedType(signature, source, binding.type, binding.target->range, name);
        for (auto const parameter: parameters | std::views::reverse)
            type = signature.function(parameter, type);
        // Inference finds the limits, from the body.
        auto limits = std::vector<std::vector<TypeLimit>>(signature.variables().size());
        return std::move(signature).scheme(type, std::move(limits));
    }

    /// @return A type in the head of a function; `unit` if there is none, which is reported.
    /// @param range Where to report it.
    [[nodiscard]] static TypeId statedType(Signature& signature,
                                           Source& source,
                                           syntax::TypePtr const& type,
                                           SourceRange range,
                                           std::string_view function)
    {
        if (type)
            return signature.convert(*type);
        source.diagnostics.error(range, std::format("'{}' must state all its types", function));
        return signature.primitive(typedtree::Primitive::Unit);
    }

    static void checkEffects(Source& source, syntax::EffectList const& uses)
    {
        for (auto const& effect: uses.effects)
            if (!std::ranges::contains(Effects, effect.name))
                source.diagnostics.error(effect.range, std::format("unknown effect '{}'", effect.name));
    }

    // }}}

    /// A declaration of a type whose parts have not been checked.
    struct PendingType
    {
        Source* source;                      ///< Its file.
        syntax::TypeDecl const* declaration; ///< The declaration.
    };

    Catalogue _catalogue;
    std::vector<PendingType> _pending;
    std::set<std::string, std::less<>> _names; ///< The names of all functions, also of the private ones.
};

std::expected<Catalogue, std::vector<Diagnostic>> Catalogue::load(std::span<LibraryFile const> files)
{
    return Loader {}.load(files);
}

Catalogue const& Catalogue::builtIn()
{
    // The files are a part of the program and tested, so an error in them is one of the programmer.
    static auto const catalogue = load(embeddedLibraryFiles()).value();
    return catalogue;
}

CatalogueFunction const* Catalogue::findFunction(std::string_view name) const
{
    auto const position = _functions.find(name);
    return position == _functions.end() ? nullptr : &position->second;
}

CatalogueType const* Catalogue::findType(std::string_view name) const
{
    auto const position = _types.find(name);
    return position == _types.end() ? nullptr : &position->second;
}

bool Catalogue::hasModule(std::string_view name) const
{
    auto const prefix = std::format("{}.", name);
    auto const first = _functions.lower_bound(prefix);
    return first != _functions.end() && first->first.starts_with(prefix);
}

std::vector<std::string_view> languageTypes()
{
    auto names = std::vector<std::string_view> {};
    for (auto const primitive: valuesUpTo(typedtree::Primitive::Unit))
        names.push_back(primitiveInfo(primitive).name);
    std::ranges::transform(TypeConstructors, std::back_inserter(names), &TypeConstructor::name);
    return names;
}

bool isLanguageType(std::string_view name)
{
    return primitiveNamed(name).has_value()
           || syntax::findRow(TypeConstructors, name, &TypeConstructor::name) != nullptr;
}

std::span<RemovedFunction const> removedFunctions() noexcept
{
    return RemovedFunctions;
}

} // namespace endo::frontend
