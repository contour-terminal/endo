// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <frontend/check/RuleParts.hpp>
#include <frontend/check/Scheme.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// Checks the functions that other files can use.
    class ExportedFunctions
    {
      public:
        ExportedFunctions(TypedFile const& file, Reports& reports): _file { file }, _reports { reports } {}

        /// @param statements The statements at the top level of the file or of an inline module.
        /// @param prefix The names of the inline modules around them, with a dot behind each.
        void check(std::span<syntax::StmtPtr const> statements, std::string const& prefix = {})
        {
            for (auto const& statement: statements)
            {
                if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                {
                    if (let->visibility != syntax::Visibility::Private)
                        for (auto const& binding: let->bindings)
                            check(binding, prefix);
                }
                else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                {
                    if (property->visibility != syntax::Visibility::Private)
                        for (auto const& accessor: property->accessors)
                            check(accessor, prefix + property->name.name);
                }
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        check(block->statements, prefix + module->name.name + ".");
                }
            }
        }

      private:
        /// `let f (x: i64): i64 = …`, or `let f = …` with a function on the right.
        void check(syntax::Binding const& binding, std::string const& prefix)
        {
            auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node);
            if (name == nullptr)
            {
                if (!binding.type)
                    checkNames(*binding.target, prefix);
                return;
            }
            auto const* const type = exportOf(prefix + name->name);
            if (type == nullptr || (binding.type && hasTypes(binding.parameters)))
                return;
            if (!binding.parameters.empty())
            {
                auto const header = headerOf(binding.parameters, *type);
                report(binding.target->range,
                       name->name,
                       header ? std::format("write let {} {}", name->name, *header)
                              : std::format("its type is {}", toString(plain(*type))));
                return;
            }
            if (isFunction(*type) && !isLambdaWithTypes(*binding.body))
                report(binding.target->range,
                       name->name,
                       std::format("write let {}: {}", name->name, toString(plain(*type))));
        }

        /// `let (f, g) = …`: a type behind the pattern would do for all names, so the first one is reported.
        void checkNames(syntax::Pattern const& pattern, std::string const& prefix)
        {
            auto isReported = false;
            syntax::forEachName(pattern, [&](syntax::Pattern const& each) {
                auto const& name = std::get<syntax::NamePattern>(each.node).name;
                auto const* const type = exportOf(prefix + name);
                if (isReported || type == nullptr || !isFunction(*type))
                    return;
                isReported = true;
                report(each.range,
                       name,
                       std::format(
                           "write a 'let' of its own for it: 'let {}: {}'", name, toString(plain(*type))));
            });
        }

        [[nodiscard]] static bool isFunction(Scheme const& type)
        {
            return std::holds_alternative<typedtree::FunctionType>(type.types[type.type]);
        }

        /// `get (): i64 = …` or `set (value: i64) = …`, whose result always is `unit`.
        void check(syntax::Accessor const& accessor, std::string const& property)
        {
            auto const isGet = accessor.kind == syntax::AccessorKind::Get;
            auto const& function = accessor.function;
            auto const* const type = exportOf(property);
            if (type == nullptr || (hasTypes(function.parameters) && (function.type || !isGet)))
                return;
            auto const value = toString(plain(*type));
            report(function.target->range,
                   isGet ? "get" : "set",
                   isGet ? std::format("write get (): {}", value)
                         : std::format("write set (value: {})", value));
        }

        void report(SourceRange const& range, std::string_view name, std::string hint)
        {
            _reports.error(range,
                           std::format("spell out the types of the exported function '{}'", name),
                           std::move(hint));
        }

        /// @return The type of an exported name; null if there is an error in its definition.
        [[nodiscard]] Scheme const* exportOf(std::string const& name) const
        {
            auto const found = _file.exports.find(name);
            return found == _file.exports.end() ? nullptr : &found->second;
        }

        /// @return A type without the limits of its variables, which follow from the definition.
        [[nodiscard]] static Scheme plain(Scheme const& scheme, std::optional<typedtree::TypeId> part = {})
        {
            return { .types = scheme.types, .type = part.value_or(scheme.type), .variables = {} };
        }

        [[nodiscard]] static bool isUnit(syntax::Pattern const& pattern)
        {
            auto const* const literal = std::get_if<syntax::LiteralPattern>(&pattern.node);
            return literal != nullptr && std::holds_alternative<syntax::UnitLit>(literal->literal->node);
        }

        [[nodiscard]] static bool hasTypes(std::span<syntax::Parameter const> parameters)
        {
            return std::ranges::all_of(
                parameters, [](auto const& each) { return each.type != nullptr || isUnit(*each.pattern); });
        }

        [[nodiscard]] static bool isLambdaWithTypes(syntax::Expr const& expr)
        {
            auto const* const lambda = std::get_if<syntax::Lambda>(&expr.node);
            return lambda != nullptr && lambda->type != nullptr && hasTypes(lambda->parameters);
        }

        /// @return The parameters and the result with their types; none if a parameter is no name.
        [[nodiscard]] static std::optional<std::string> headerOf(
            std::span<syntax::Parameter const> parameters, Scheme const& scheme)
        {
            auto text = std::string {};
            auto rest = scheme.type;
            for (auto const& parameter: parameters)
            {
                auto const* const function = std::get_if<typedtree::FunctionType>(&scheme.types[rest]);
                auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
                if (function == nullptr || parameter.kind == syntax::ParameterKind::Variadic
                    || (name == nullptr && !isUnit(*parameter.pattern)))
                    return std::nullopt;
                text += text.empty() ? "" : " ";
                text +=
                    name == nullptr
                        ? std::string { "()" }
                        : std::format("({}: {})", name->name, toString(plain(scheme, function->parameter)));
                rest = function->result;
            }
            return std::format("{}: {}", text, toString(plain(scheme, rest)));
        }

        TypedFile const& _file;
        Reports& _reports;
    };
} // namespace

void checkExportedFunctions(RuleInput const& input, Reports& reports)
{
    if (input.file.resolved.kind == typedtree::FileKind::Module)
        ExportedFunctions { input.file, reports }.check(input.file.resolved.file.statements);
}

} // namespace endo::frontend
