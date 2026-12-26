// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <format>
#include <ranges>
#include <set>
#include <system_error>
#include <variant>

#include <codegen/Compiler.hpp>
#include <debugger/Expressions.hpp>
#include <frontend/catalogue/Catalogue.hpp>
#include <frontend/check/Scheme.hpp>

namespace endo::debugger
{

namespace
{
    using namespace typedtree;
    using codegen::DebugTables;

    /// Whether a byte can be a part of a name.
    [[nodiscard]] constexpr bool isOfName(char byte) noexcept
    {
        return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9')
               || byte == '_' || byte == '\'' || static_cast<unsigned char>(byte) >= 0x80;
    }

    /// Whether an expression could use a name: it stands there, and is no field. Also in a text, where it
    /// does no harm.
    [[nodiscard]] bool mentions(std::string_view text, std::string_view name)
    {
        for (auto at = text.find(name); at != std::string_view::npos; at = text.find(name, at + 1))
        {
            auto const end = at + name.size();
            auto const isField = at > 0 && text[at - 1] == '.' && (at < 2 || text[at - 2] != '.');
            if ((at == 0 || !isOfName(text[at - 1])) && (end == text.size() || !isOfName(text[end]))
                && !isField)
                return true;
        }
        return false;
    }

    /// Whether a value of a type has a function in it that somebody could call without knowing what it does.
    /// The types of fields say it, and those are checked.
    [[nodiscard]] bool hidesFunction(TypeTable const& types, TypeId id)
    {
        auto const& type = types[id];
        return std::holds_alternative<FunctionType>(type)
               || std::ranges::any_of(partsOf(type), [&](TypeId part) { return hidesFunction(types, part); });
    }

    /// Compares the types of a module with those of the same file with an expression in it.
    class TypeComparison
    {
      public:
        /// @param left The types of the module.
        /// @param leftName What its own types have as their module.
        /// @param right Those of the file with the expression.
        /// @param rightName The same for them.
        TypeComparison(TypeTable const& left,
                       std::string_view leftName,
                       TypeTable const& right,
                       std::string_view rightName) noexcept:
            _left { left }, _leftName { leftName }, _right { right }, _rightName { rightName }
        {
        }

        /// @return Whether two types are the same. The type variables can have other numbers, but each one
        /// has
        ///         the same in all calls.
        [[nodiscard]] bool isSame(TypeId leftId, TypeId rightId)
        {
            auto const& one = _left[leftId];
            auto const& other = _right[rightId];
            if (one.index() != other.index())
                return false;
            if (auto const* const primitive = std::get_if<PrimitiveType>(&one))
                return *primitive == std::get<PrimitiveType>(other);
            if (auto const* const variable = std::get_if<TypeVariable>(&one))
            {
                auto const index = std::get<TypeVariable>(other).index;
                return _toRight.try_emplace(variable->index, index).first->second == index
                       && _toLeft.try_emplace(index, variable->index).first->second == variable->index;
            }
            if (auto const* const named = std::get_if<NamedType>(&one))
            {
                auto const& second = std::get<NamedType>(other);
                auto const isOwn = named->module == _leftName && second.module == _rightName;
                if (named->name != second.name || (named->module != second.module && !isOwn))
                    return false;
            }
            auto const parts = partsOf(one);
            auto const others = partsOf(other);
            return parts.size() == others.size()
                   && std::ranges::all_of(std::views::zip(parts, others), [&](auto const& pair) {
                          return isSame(std::get<0>(pair), std::get<1>(pair));
                      });
        }

        /// @param index A type variable of the file with the expression.
        /// @return That of the module which it was the same as; nothing if there was none.
        [[nodiscard]] std::optional<uint32_t> variableOfModule(uint32_t index) const
        {
            auto const found = _toLeft.find(index);
            return found != _toLeft.end() ? std::optional { found->second } : std::nullopt;
        }

      private:
        TypeTable const& _left;
        std::string_view _leftName;
        TypeTable const& _right;
        std::string_view _rightName;
        std::map<uint32_t, uint32_t> _toRight; ///< The numbers of type variables.
        std::map<uint32_t, uint32_t> _toLeft;
    };

    /// The types of a module as its own file writes them: without the module in front of those that it
    /// declares.
    /// @param types The types.
    /// @param module The name of the module.
    /// @return The same types with the same ids.
    [[nodiscard]] TypeTable asWrittenIn(TypeTable const& types, std::string const& module)
    {
        auto written = TypeTable {};
        for (auto const index: std::views::iota(std::size_t { 0 }, types.size()))
        {
            auto type = types[TypeId { static_cast<uint32_t>(index) }];
            if (auto* const named = std::get_if<NamedType>(&type);
                named != nullptr && named->module == module)
                named->module.clear();
            written.intern(std::move(type));
        }
        return written.size() == types.size() ? written : types;
    }

    /// A name that an expression uses, and what it stands for.
    struct Name
    {
        std::string name;
        std::string type; ///< As Endo writes it.
        TypeId id {};     ///< The same in the tables of the module.
        Expression::Argument argument;
    };

    /// The names of a place that an expression mentions, as far as they have to be passed to it.
    /// @return They; or why it cannot use one of them.
    [[nodiscard]] std::expected<std::vector<Name>, std::string> namesFor(ExpressionPlace const& where,
                                                                         std::string_view text)
    {
        auto const& tables = where.source->shared->compiled().debug;
        auto const written = asWrittenIn(tables.types, where.source->shared->compiled().name);
        auto names = std::vector<Name> {};
        auto const add = [&](std::string const& name, TypeId type, Expression::Argument argument) {
            names.push_back(
                { .name = name,
                  .type = toString(frontend::Scheme { .types = written, .type = type, .variables = {} }),
                  .id = type,
                  .argument = argument });
        };
        for (auto const* const variable: visibleAt(tables, where.function, where.place))
        {
            if (!mentions(text, variable->name))
                continue;
            if (hidesFunction(tables.types, variable->type))
                return std::unexpected { std::format(
                    "'{}' is or has a function, and nobody knows here what that does", variable->name) };
            add(variable->name, variable->type, { .variable = variable, .value = nullptr });
        }
        for (auto const& value: tables.values)
        {
            if (!mentions(text, value.name) || std::ranges::contains(names, value.name, &Name::name))
                continue;
            if (std::ranges::count(tables.values, value.name, &codegen::DebugValue::name) > 1)
                return std::unexpected { std::format("several values are called '{}'", value.name) };
            // The function could not read it without the effect `state`.
            if (value.isMutable && hidesFunction(tables.types, value.type))
                return std::unexpected { std::format(
                    "'{}' is or has a function, and nobody knows here what that does", value.name) };
            if (value.isMutable)
                add(value.name, value.type, { .variable = nullptr, .value = &value });
        }
        return names;
    }

    /// What a function uses of its file.
    struct Uses
    {
        std::set<BindingId> bindings; ///< Itself, the functions that it calls, and the values.
    };

    [[nodiscard]] Uses usesOf(Tree const& tree, BindingId start)
    {
        auto uses = Uses { .bindings = { start } };
        auto functions = std::vector { start };
        auto const use = [&](Target const& target) {
            auto const* const own = std::get_if<TopLevelRef>(&target);
            if (own != nullptr && uses.bindings.insert(own->binding).second)
                functions.push_back(own->binding);
        };
        while (!functions.empty())
        {
            auto const* const function = std::get_if<Function>(&tree.binding(functions.back()).definition);
            functions.pop_back();
            auto pending = std::vector<ExprId> {};
            if (function != nullptr)
                pending.push_back(function->body);
            while (!pending.empty())
            {
                auto const& expr = tree.expr(pending.back());
                pending.pop_back();
                std::visit(core::Overloaded { [&](CallDirectExpr const& call) { use(call.target); },
                                              [&](PartialExpr const& partial) { use(partial.target); },
                                              [&](TopLevelExpr const& value) { use(value.target); },
                                              [&](BlockExpr const& block) {
                                                  for (auto const& each: block.cleanup)
                                                      use(each.close);
                                              },
                                              [](auto const&) {} },
                           expr.kind);
                pending.append_range(expr.children);
                for (auto const& arm: armsOf(expr))
                {
                    pending.push_back(arm.body);
                    if (arm.guard)
                        pending.push_back(*arm.guard);
                }
            }
        }
        return uses;
    }

    /// The function that an expression is checked as.
    struct Added
    {
        std::string name;           ///< Its name, which the file does not have.
        std::string text;           ///< The file with it at its end.
        uint32_t firstLine = 0;     ///< Where it starts.
        std::size_t parameters = 0; ///< The column of that line at which its parameters start.
        std::size_t effects = 0;    ///< The same for what is behind them.
    };

    [[nodiscard]] Added withFunction(std::string const& file,
                                     std::vector<Name> const& names,
                                     std::string_view expression)
    {
        auto name = std::string { "debuggedExpression" };
        while (file.contains(name) || expression.contains(name))
            name += '_';
        auto text = file + "\n\n";
        auto const firstLine = static_cast<uint32_t>(std::ranges::count(text, '\n')) + 1;
        auto const lineStart = text.size();
        text += "let private " + name;
        auto const parameters = text.size() - lineStart + 1;
        for (auto const& each: names)
            text += std::format(" ({}: {})", each.name, each.type);
        if (names.empty())
            text += " ()";
        auto const effects = text.size() - lineStart + 1;
        text += " uses none =\n";
        // Its lines are the body, so nothing in it can end the function.
        expression.remove_prefix(std::min(expression.find_first_not_of(" \t\r\n"), expression.size()));
        for (auto const& line: expression | std::views::split('\n'))
            text += std::format("    {}\n", std::string_view { line });
        return { .name = std::move(name),
                 .text = std::move(text),
                 .firstLine = firstLine,
                 .parameters = parameters,
                 .effects = effects };
    }

    /// What a mistake says, without the function that the user has not written.
    [[nodiscard]] std::string messageOf(std::string message, Added const& added)
    {
        auto const replace = [&](std::string const& what, std::string_view by) {
            for (auto at = message.find(what); at != std::string::npos; at = message.find(what, at))
                message.replace(at, what.size(), by);
        };
        replace(std::format("'{}'", added.name), "the expression");
        for (auto const line: std::views::iota(added.firstLine, added.firstLine + 10))
            replace(std::format(" in line {}", line), "");
        return message;
    }

    /// The binding of a name; the last one, as the file could not have it before.
    [[nodiscard]] std::optional<BindingId> bindingOf(Tree const& tree, std::string_view name)
    {
        auto const bindings = tree.bindings();
        auto const found = std::ranges::find(bindings, name, &Binding::name);
        if (found == bindings.end())
            return std::nullopt;
        return BindingId { static_cast<uint32_t>(found - bindings.begin()) };
    }
} // namespace

std::filesystem::path identityOf(std::filesystem::path const& file)
{
    auto failure = std::error_code {};
    auto known = std::filesystem::weakly_canonical(file, failure);
    return failure ? file.lexically_normal() : known;
}

// ---- KeptSources

void KeptSources::keep(std::filesystem::path const& file, std::string text)
{
    _texts.insert_or_assign(identityOf(file), std::move(text));
}

std::string const* KeptSources::textOf(std::filesystem::path const& file) const
{
    auto const found = _texts.find(identityOf(file));
    return found != _texts.end() ? &found->second : nullptr;
}

KeptSources::Loaded KeptSources::load(std::string_view moduleName, std::filesystem::path const& importer)
{
    auto const key = std::pair { std::string { moduleName }, importer };
    if (auto const known = _modules.find(key); known != _modules.end())
        return known->second;
    if (_isClosed)
        return std::unexpected { frontend::ImportError {
            .message = std::format("the program does not use the module '{}'", moduleName),
            .searched = {},
            .hint = {} } };
    auto loaded = _found.load(moduleName, importer);
    if (loaded)
        keep(loaded->path, loaded->source);
    return _modules.emplace(key, std::move(loaded)).first->second;
}

// ---- Expression

bool Expression::isCondition() const
{
    auto const* const primitive = std::get_if<PrimitiveType>(&module->compiled().debug.types[type]);
    return primitive != nullptr && primitive->primitive == Primitive::Bool;
}

// ---- ExpressionCompiler

ExpressionCompiler::ExpressionCompiler(std::unique_ptr<KeptSources> sources):
    _sources { std::move(sources) },
    _checker { frontend::Catalogue::builtIn(), *_sources, frontend::EffectChecks::On }
{
}

ExpressionCompiler::Result ExpressionCompiler::compile(ExpressionPlace const& where, std::string_view text)
{
    auto key = std::pair {
        where.source->shared.get(),
        std::format("{}:{}:{}:{}", where.function, where.place.line, where.place.column, text),
    };
    auto known = _known.find(key);
    if (known == _known.end())
        known = _known.emplace(std::move(key), make(where, text)).first;
    return known->second;
}

ExpressionCompiler::Result ExpressionCompiler::make(ExpressionPlace const& where, std::string_view text)
{
    if (text.find_first_not_of(" \t\r\n") == std::string_view::npos)
        return std::unexpected { std::string { "there is no expression" } };
    auto const names = namesFor(where, text);
    if (!names)
        return std::unexpected { names.error() };
    auto const* const file = _sources->textOf(where.source->file);
    if (file == nullptr)
        return std::unexpected { std::string { "the text of this file is not known" } };

    auto const added = withFunction(*file, *names, text);
    auto const results = _checker.check(added.text, where.source->file);
    auto const& checked = results.front();
    auto const isError = [](frontend::Diagnostic const& each) {
        return each.severity == frontend::Severity::Error;
    };
    if (auto const mistake = std::ranges::find_if(checked.diagnostics, isError);
        mistake != checked.diagnostics.end())
    {
        // The user has not written those.
        if (auto const& range = mistake->range;
            range.line == added.firstLine && range.column >= added.parameters && range.column < added.effects)
            return std::unexpected { std::string {
                "the type of a variable in it has no name in this file" } };
        return std::unexpected { messageOf(mistake->message, added) };
    }
    if (!checked.tree)
        return std::unexpected { checked.notSupported.empty() ? std::string { "it cannot be checked here" }
                                                              : checked.notSupported.front().what };
    auto const& tree = *checked.tree;
    auto const function = bindingOf(tree, added.name);
    auto const* const definition =
        function ? std::get_if<Function>(&tree.binding(*function).definition) : nullptr;
    if (definition == nullptr)
        return std::unexpected { std::string { "it is no expression" } };

    // A type is written as its name, which can mean another one at the end of the file.
    auto const& tables = where.source->shared->compiled().debug;
    auto comparison = TypeComparison {
        tables.types, where.source->shared->compiled().name, tree.types(), tree.moduleName()
    };
    for (auto const& [name, param]: std::views::zip(*names, definition->params))
        if (!comparison.isSame(name.id, param.type))
            return std::unexpected { std::format("the type of '{}' has no name in this file", name.name) };

    // Code for counted values gets a description of what each of its type variables stands for. The function
    // that has stopped knows that of its own ones.
    auto typeVariables = std::vector<uint32_t> {};
    if (tables.isCounted)
        for (auto const index:
             std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(tree.binding(*function).generics.size())))
        {
            auto const known = comparison.variableOfModule(index);
            if (!known)
                return std::unexpected { std::string { "not all types in it are known" } };
            typeVariables.push_back(*known);
        }

    auto question = codegen::compileQuestion(
        tree, *function, tables.isCounted ? codegen::ValueMemory::Counted : codegen::ValueMemory::Collected);
    if (!question)
        return std::unexpected { std::move(question).error().message };

    auto expression = std::make_shared<Expression>();
    expression->typeVariables = std::move(typeVariables);
    for (auto const& name: *names)
        expression->arguments.push_back(name.argument);
    // Both list the values in the order of the source.
    auto position = std::size_t { 0 };
    auto const uses = usesOf(tree, *function);
    for (auto const& [index, binding]: std::views::enumerate(tree.bindings()))
    {
        if (!std::holds_alternative<Value>(binding.definition) || binding.name.empty())
            continue;
        if (position == tables.values.size() || tables.values[position].name != binding.name)
            return std::unexpected { std::string { "the values of the file are not known" } };
        auto const id = BindingId { static_cast<uint32_t>(index) };
        if (uses.bindings.contains(id))
            expression->values.push_back(
                { .value = &tables.values[position], .name = codegen::questionValueName(id) });
        ++position;
    }
    auto type = tree.binding(*function).type;
    for ([[maybe_unused]] auto const& param: definition->params)
        type = std::get<FunctionType>(tree.types()[type]).result;
    expression->type = type;
    expression->runtimeType = std::move(question->runtimeType);
    expression->hasResult = question->hasResult;
    expression->module = std::make_shared<runtime::SharedModule const>(std::move(question->module));
    return expression;
}

std::string expressionOfMessage(std::string_view message)
{
    auto text = std::string { "$\"" };
    auto depth = 0;
    for (auto const byte: message)
    {
        if (byte == '{')
            ++depth;
        // Within braces it is an expression, which stays as it is.
        if (depth == 0 && (byte == '"' || byte == '\\' || byte == '$'))
            text += '\\';
        if (byte == '\n')
            text += depth == 0 ? "\\n" : " ";
        else
            text += byte;
        if (byte == '}' && depth > 0)
            --depth;
    }
    return text + '"';
}

} // namespace endo::debugger
