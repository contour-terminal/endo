// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/DocComment.hpp>
#include <frontend/SourcePosition.hpp>
#include <frontend/check/EffectScheme.hpp>
#include <frontend/check/Signatures.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    /// What a line starts with that says something about the entry above it.
    constexpr auto RemarkStart = std::string_view { "#   " };

    /// Joins the entries of a file.
    class SignatureWriter
    {
      public:
        /// @param file The module; must outlive this object.
        /// @param source Its text.
        SignatureWriter(TypedFile const& file, std::string_view source):
            _file { file },
            _lines { std::string { source } },
            // Without a name, the types of the file are written without the module in front of them.
            _interface { interfaceOf(file, {}, {}) }
        {
            for (auto const& binding: file.resolved.bindings)
                _last.insert_or_assign(binding.name, binding.node);
        }

        [[nodiscard]] std::string run() &&
        {
            visitAll(_file.resolved.file.statements, {});
            auto text = std::format("{}\n", SignatureHeader);
            for (auto const& part: { _types, _values })
                if (!part.empty())
                    text += "\n" + part;
            return text;
        }

      private:
        /// @param prefix The names of the inline modules around the statements, with a dot behind each.
        void visitAll(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
        {
            for (auto const& statement: statements)
            {
                auto const line = statement->range.line;
                if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                    addType(*type, statement->range, prefix);
                else if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                    addLet(*let, line, prefix);
                else if (auto const* const property = std::get_if<syntax::PropertyDecl>(&statement->node))
                    addProperty(*property, line, prefix);
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        visitAll(block->statements, prefix + module->name.name + ".");
            }
        }

        // {{{ Entries

        void addType(syntax::TypeDecl const& type, SourceRange const& range, std::string const& prefix)
        {
            auto names = std::map<SourcePosition, Name> {};
            names.emplace(startOf(type.name.range),
                          Name { .length = type.name.name.size(), .full = prefix + type.name.name });
            syntax::forEachChild(type, [&](auto const& child) { addNames(child, names); });
            addComment(_types, range.line);
            _types += textOf(range, names) + "\n";
        }

        void addLet(syntax::Let const& let, uint32_t firstLine, std::string const& prefix)
        {
            if (let.visibility == syntax::Visibility::Private)
                return;
            for (auto const& binding: let.bindings)
            {
                auto const line = &binding == &let.bindings.front() ? firstLine : binding.range.line;
                if (auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node))
                {
                    auto const path = prefix + name->name;
                    if (isHidden(path, binding.target->id))
                        continue;
                    addComment(_values, line);
                    addDefinition(path, parametersOf(binding));
                    addConditions(binding);
                    continue;
                }
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                    auto const path = prefix + std::get<syntax::NamePattern>(pattern.node).name;
                    if (!isHidden(path, pattern.id))
                        addDefinition(path, {});
                });
            }
        }

        void addProperty(syntax::PropertyDecl const& property, uint32_t line, std::string const& prefix)
        {
            auto const path = prefix + property.name.name;
            if (property.visibility == syntax::Visibility::Private
                || isHidden(path, property.accessors.back().function.target->id))
                return;
            addComment(_values, line);
            addDefinition(path, {});
            for (auto const& [kind, function]: property.accessors)
            {
                auto const* const word = kind == syntax::AccessorKind::Get ? "get" : "set";
                if (function.clauses.uses && !function.clauses.uses->effects.empty())
                    addRemark(std::format("{} {}", word, textOf(function.clauses.uses->range)));
                for (auto const& clause: function.clauses.conditions)
                    addRemark(std::format("{} {}", word, textOf(clause.range)));
            }
        }

        /// Writes a name with its type, and says so if something about it is not known.
        /// @param parameters The names of the parameters of a function; empty for a value.
        void addDefinition(std::string const& path, std::span<std::string const> parameters)
        {
            auto const& value = _interface.values.at(path);
            if (!value.type)
            {
                addRemark(std::format("{}: its type is not known", path));
                return;
            }
            auto const isKnown = value.effects.has_value();
            auto const count = countArrows(value.type->types, value.type->type);
            auto const effects =
                isKnown ? value.effects->type
                        : EffectScheme { .arrows = std::vector<LatentEffects>(
                                             count, { .own = NotKnownEffects, .ofParameters = {} }),
                                         .shown = {} };
            _values += std::format("val {}\n", declarationOf(path, *value.type, effects, parameters));
            if (!isKnown && (count > 0 || value.kind != ValueKind::Value))
                addRemark("its effects are not known");
        }

        /// Adds what the type of a definition does not say.
        void addConditions(syntax::Binding const& binding)
        {
            auto const* const lambda = lambdaOf(binding);
            for (auto const& parameter: lambda == nullptr ? binding.parameters : lambda->parameters)
            {
                auto const name = nameOf(parameter);
                addCondition(name.empty() ? "a parameter" : name, parameter.type);
            }
            auto const isFunction = lambda != nullptr || !binding.parameters.empty();
            addCondition(isFunction ? "result" : "type", lambda == nullptr ? binding.type : lambda->type);
            for (auto const& clause: binding.clauses.conditions)
                addRemark(textOf(clause.range));
        }

        /// Adds a type as written if it has a condition, which its Scheme does not have.
        void addCondition(std::string_view what, syntax::TypePtr const& type)
        {
            if (!type || !hasCondition(*type))
                return;
            auto names = std::map<SourcePosition, Name> {};
            addNames(*type, names);
            addRemark(std::format("{}: {}", what, textOf(type->range, names)));
        }

        /// Adds the `///` lines above a definition.
        void addComment(std::string& entries, uint32_t line) const
        {
            for (auto const text: docCommentAbove(_lines, line))
                entries.append(text).append("\n");
        }

        /// Adds comments about the last value.
        /// @param text One line or several.
        void addRemark(std::string_view text)
        {
            for (auto const line: text | std::views::split('\n'))
                _values.append(RemarkStart).append(std::string_view { line }).append("\n");
        }

        // }}}
        // {{{ Parts of the source

        /// The name of a type in the source.
        struct Name
        {
            std::size_t length = 0; ///< Its length there in bytes.
            std::string full;       ///< The name by which the reader of the signatures knows it.
        };

        /// @return A part of the source as it is written, moved to the left as far as its first line starts.
        /// @param names The names in it that are written in another way.
        [[nodiscard]] std::string textOf(SourceRange const& range,
                                         std::map<SourcePosition, Name> const& names = {}) const
        {
            auto const source = std::string_view { _lines.source() };
            auto position = _lines.offsetOf(startOf(range));
            auto written = std::string {};
            auto const copyTo = [&](std::size_t end) {
                written += source.substr(position, end - position);
            };
            for (auto const& [place, name]: names)
            {
                auto const start = _lines.offsetOf(place);
                copyTo(start);
                written += name.full;
                position = start + name.length;
            }
            copyTo(_lines.offsetOf(endOf(range)));

            auto const first = _lines.line(range.line);
            auto const indentation = std::min(first.find_first_not_of(" \t"), first.size());
            auto text = std::string {};
            for (auto const part: written | std::views::split('\n'))
            {
                auto line = std::string_view { part };
                if (line.ends_with('\r'))
                    line.remove_suffix(1);
                if (!text.empty())
                {
                    text += '\n';
                    line.remove_prefix(std::min({ line.find_first_not_of(" \t"), indentation, line.size() }));
                }
                text += line;
            }
            return text;
        }

        /// Collects the names of types in a node and below that a reader outside would not understand.
        template <typename Node>
        void addNames(Node const& node, std::map<SourcePosition, Name>& names) const
        {
            if constexpr (std::is_same_v<Node, syntax::TypeExpr>)
                if (auto const* const named = std::get_if<syntax::NamedType>(&node.node))
                    if (auto const target = _file.resolved.targets.find(node.id);
                        target != _file.resolved.targets.end())
                        if (auto const* const type = std::get_if<TypeRef>(&target->second))
                            names.emplace(startOf(node.range),
                                          Name { .length = named->name.size(),
                                                 .full = toString(TypeName { .module = type->module,
                                                                             .name = type->name }) });
            syntax::forEachChild(node, [&](auto const& child) { addNames(child, names); });
        }

        [[nodiscard]] static bool hasCondition(syntax::TypeExpr const& type)
        {
            auto found = std::holds_alternative<syntax::ConditionedType>(type.node);
            syntax::forEachChild(type, [&](auto const& child) {
                if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::TypeExpr>)
                    found = found || hasCondition(child);
            });
            return found;
        }

        // }}}
        // {{{ Definitions

        /// @return The function that a definition without parameters and type consists of; null if it is
        /// none.
        ///         With a type, that one counts, and it has no names.
        [[nodiscard]] static syntax::Lambda const* lambdaOf(syntax::Binding const& binding)
        {
            return binding.parameters.empty() && !binding.type
                       ? std::get_if<syntax::Lambda>(&binding.body->node)
                       : nullptr;
        }

        /// @return The names of the parameters, an empty one for a pattern; none for a value.
        [[nodiscard]] static std::vector<std::string> parametersOf(syntax::Binding const& binding)
        {
            auto const* const lambda = lambdaOf(binding);
            auto names = std::vector<std::string> {};
            for (auto const& parameter: lambda == nullptr ? binding.parameters : lambda->parameters)
                names.push_back(nameOf(parameter));
            return names;
        }

        [[nodiscard]] static std::string nameOf(syntax::Parameter const& parameter)
        {
            auto const* const name = std::get_if<syntax::NamePattern>(&parameter.pattern->node);
            return name == nullptr ? std::string {} : name->name;
        }

        /// @return Whether a later definition has the same name, so that nobody can use this one.
        [[nodiscard]] bool isHidden(std::string const& path, syntax::NodeId node) const
        {
            auto const last = _last.find(path);
            return last == _last.end() || last->second != node;
        }

        // }}}

        TypedFile const& _file;
        SourceLines _lines;
        ModuleInterface _interface;
        std::unordered_map<std::string, syntax::NodeId> _last; ///< The last definition of each name.
        std::string _types;                                    ///< The entries of the types.
        std::string _values;                                   ///< And those of all else.
    };
} // namespace

bool hasSignatureHeader(std::string_view text)
{
    auto line = text.substr(0, text.find('\n'));
    if (line.ends_with('\r'))
        line.remove_suffix(1);
    return line == SignatureHeader;
}

std::string signaturesOf(TypedFile const& file, std::string_view source)
{
    return SignatureWriter { file, source }.run();
}

} // namespace endo::frontend
