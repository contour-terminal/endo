// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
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
#include <frontend/check/OpenFacts.hpp>
#include <frontend/check/OwnershipRemarks.hpp>
#include <frontend/check/Resolver.hpp>
#include <frontend/check/Signatures.hpp>
#include <frontend/check/Target.hpp>
#include <frontend/check/TypeConditions.hpp>
#include <frontend/syntax/LostNames.hpp>
#include <frontend/syntax/StringEscape.hpp>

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
        /// @param module The module; must outlive this object.
        /// @param catalogue The built-in functions; must outlive this object.
        SignatureWriter(ExaminedFile const& module, Catalogue const& catalogue):
            _file { module.typed },
            _imported { module.imported },
            _catalogue { catalogue },
            _lines { module.source },
            // Without a name, the types of the file are written without the module in front of them.
            _interface { interfaceOf(module.typed, {}, module.imported, &module.ownership) },
            _facts { openFactsOf(module.typed, module.imported) }
        {
            for (auto const& [binding, valueName]:
                 std::views::zip(_file.resolved.bindings, interfaceNamesOf(_file.resolved)))
            {
                _last.insert_or_assign(binding.name, binding.node);
                if (valueName)
                    _valueNames.insert_or_assign(binding.name, *valueName);
            }
            collect(_file.resolved.file.statements);
        }

        [[nodiscard]] std::string run() &&
        {
            visitAll(_file.resolved.file.statements, {});
            auto text = std::format("{}\n", SignatureHeader);
            if (mayBe(_facts.importWaits))
                text += "# Whether the code that runs at the import ends waits for a proof.\n";
            for (auto const& part: { _types, _values })
                if (!part.empty())
                    text += "\n" + part;
            return onPlainLines(text);
        }

      private:
        /// Some programs begin a line at other characters than the line feed too. A text that is copied could
        /// look like an entry there.
        [[nodiscard]] static std::string onPlainLines(std::string_view text)
        {
            constexpr auto Breaks =
                std::to_array<std::string_view>({ "\r", "\v", "\f", "\u0085", "\u2028", "\u2029" });
            // 0 if none stands at the start.
            auto const breakSizeOf = [&](std::string_view rest) {
                for (auto const each: Breaks)
                    if (rest.starts_with(each))
                        return each.size();
                return std::size_t { 0 };
            };
            auto plain = std::string {};
            while (!text.empty())
            {
                auto const breakSize = breakSizeOf(text);
                plain += breakSize != 0 ? ' ' : text.front();
                text.remove_prefix(std::max(breakSize, std::size_t { 1 }));
            }
            return plain;
        }

        /// Notes the definitions of the names that a value can stand for.
        void collect(std::span<syntax::StmtPtr const> statements)
        {
            for (auto const& statement: statements)
            {
                if (auto const* const let = std::get_if<syntax::Let>(&statement->node))
                {
                    for (auto const& binding: let->bindings)
                        _definitions.emplace(binding.target->id, &binding);
                }
                else if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                {
                    if (auto const* const block = std::get_if<syntax::Block>(&module->body->node))
                        collect(block->statements);
                }
            }
        }

        /// @param prefix The names of the inline modules around the statements, with a dot behind each.
        void visitAll(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
        {
            for (auto const& [index, statement]: std::views::enumerate(statements))
            {
                auto const line = statement->range.line;
                if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                    addType(*type,
                            conditionsBehind(statements.subspan(static_cast<std::size_t>(index) + 1)),
                            statement->range,
                            prefix);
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

        /// @param behind The statements behind a type.
        /// @return Its conditions that are in functions by now, see liftConditions().
        [[nodiscard]] static std::vector<syntax::Expr const*> conditionsBehind(
            std::span<syntax::StmtPtr const> behind)
        {
            auto conditions = std::vector<syntax::Expr const*> {};
            for (auto const& statement: behind)
            {
                auto const* const let = std::get_if<syntax::Let>(&statement->node);
                if (let == nullptr || let->bindings.front().purpose != syntax::BindingPurpose::Condition)
                    break;
                conditions.push_back(let->bindings.front().body.get());
            }
            return conditions;
        }

        /// @param conditions See conditionsBehind().
        void addType(syntax::TypeDecl const& type,
                     std::span<syntax::Expr const* const> conditions,
                     SourceRange const& range,
                     std::string const& prefix)
        {
            auto names = std::map<SourcePosition, Name> {};
            names.emplace(startOf(type.name.range),
                          Name { .length = type.name.name.size(), .full = prefix + type.name.name });
            auto const add = [&](auto const& child) {
                addNames(child, names);
                addLongTexts(child, names);
            };
            syntax::forEachChild(type, add);
            for (auto const* const condition: conditions)
                add(*condition);
            addComment(_types, range.line);
            _types += textOf(range, names, Comments::LeftOut) + "\n";
        }

        void addLet(syntax::Let const& let, uint32_t firstLine, std::string const& prefix)
        {
            if (let.visibility == syntax::Visibility::Private)
                return;
            for (auto const& binding: let.bindings)
            {
                // It stands in the type, see liftConditions().
                if (binding.purpose == syntax::BindingPurpose::Condition)
                    continue;
                auto const line = &binding == &let.bindings.front() ? firstLine : binding.range.line;
                if (auto const* const name = std::get_if<syntax::NamePattern>(&binding.target->node))
                {
                    auto const path = prefix + name->name;
                    if (isHidden(path, binding.target->id))
                        continue;
                    addComment(_values, line);
                    addDefinition(path, parameterNamesOf(binding));
                    addReading(path);
                    addConditions(path, binding);
                    addEnding(path);
                    addOwners(path, parameterNamesOf(binding));
                    continue;
                }
                syntax::forEachName(*binding.target, [&](syntax::Pattern const& pattern) {
                    auto const path = prefix + std::get<syntax::NamePattern>(pattern.node).name;
                    if (isHidden(path, pattern.id))
                        return;
                    addDefinition(path, {});
                    addReading(path);
                    addCondition(std::format("type of {}", textOf(binding.target->range)), binding.type);
                    if (mayBe(_facts.names.at(path).isOfOthers))
                        addRemark(HiddenConditions);
                    addEnding(path);
                    addOwners(path, {});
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
                auto const isGet = kind == syntax::AccessorKind::Get;
                auto const word = std::string { isGet ? "get" : "set" };
                auto const hasEffects = function.clauses.uses && !function.clauses.uses->effects.empty();
                addRemark(hasEffects ? std::format("{} {}", word, textOf(function.clauses.uses->range))
                                     : word);
                if (isGet)
                    addCondition(word, function.type);
                else
                    for (auto const& parameter: function.parameters)
                        addCondition(std::format("{} {}", word, nameOf(parameter)), parameter.type);
                for (auto const& clause: function.clauses.conditions)
                {
                    auto const text = textOf(clause.range, namesIn(*clause.condition));
                    if (!clause.self)
                        addRemark(std::format("{} {}", word, text));
                    else if (isGet)
                        addRemark(std::format("{}: {}", word, text));
                    else
                        addRemark(
                            std::format("{} {}: {}", word, selfOf(function.parameters, *clause.self), text));
                }
            }
            if (mayBe(_facts.names.at(path).isOfOthers))
                addRemark(HiddenConditions);
            addEnding(path);
            addOwners(path, {});
        }

        /// @param path A name that is not private.
        /// @return What others know about its last definition.
        [[nodiscard]] ModuleValue const& valueAt(std::string const& path) const
        {
            return _interface.values.at(_valueNames.at(path));
        }

        /// Adds what reading a name does that is no property: what a `let mut` holds can change.
        void addReading(std::string const& path)
        {
            auto const& effects = valueAt(path).effects;
            auto const own = effects && effects->get ? effects->get->own : typedtree::EffectSet {};
            if (!own.empty())
                addRemark(std::format("get uses {}", typedtree::toString(own)));
        }

        void addEnding(std::string const& path)
        {
            if (mayBe(_facts.names.at(path).waitsForProof))
                addRemark(EndingWaits);
        }

        /// Adds who closes the values that go in and come out.
        /// @param parameters See addDefinition().
        void addOwners(std::string const& path, std::span<std::string const> parameters)
        {
            auto const& value = valueAt(path);
            if (!value.type)
                return;
            for (auto const& remark: ownershipRemarks({ .type = *value.type,
                                                        .sources = value.sources,
                                                        .kind = value.kind,
                                                        .parameters = parameters },
                                                      _file,
                                                      _imported,
                                                      _catalogue.ownedKinds()))
                addRemark(remark);
        }

        /// Writes a name with its type, and says so if something about it is not known.
        /// @param parameters The names of the parameters of a function; empty for a value.
        void addDefinition(std::string const& path, std::span<std::string const> parameters)
        {
            auto const& value = valueAt(path);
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
                                         .shown = {},
                                         .kept = {} };
            _values += std::format("val {}\n", declarationOf(path, *value.type, effects, parameters));
            if (!isKnown)
                addRemark("its effects are not known");
        }

        /// Adds the conditions that the type of a definition does not have.
        void addConditions(std::string const& path, syntax::Binding const& binding)
        {
            addWritten(binding);
            if (!mayBe(_facts.names.at(path).isOfOthers))
                return;
            // A value that is another function of the file has the conditions of that one.
            if (auto const* const function = functionIn(binding))
                addWritten(*function);
            else
                addRemark(HiddenConditions);
        }

        /// Adds the conditions that a definition states itself.
        void addWritten(syntax::Binding const& binding)
        {
            auto const* const lambda = wholeLambdaOf(binding);
            for (auto const& parameter: lambda == nullptr ? binding.parameters : lambda->parameters)
            {
                auto const name = nameOf(parameter);
                if (parameter.kind == syntax::ParameterKind::Variadic)
                    addRemark(std::format("{} takes all further arguments", name));
                addCondition(name.empty() ? "a parameter" : name, parameter.type);
            }
            addCondition(binding.parameters.empty() ? "type" : "result", binding.type);
            if (lambda != nullptr)
            {
                addCondition("result", lambda->type);
                addClauses(lambda->clauses, lambda->parameters);
            }
            addClauses(binding.clauses, binding.parameters);
        }

        /// @param parameters Those of the function; empty for a value.
        void addClauses(syntax::Clauses const& clauses, std::span<syntax::Parameter const> parameters)
        {
            for (auto const& clause: clauses.conditions)
            {
                auto const text = textOf(clause.range, namesIn(*clause.condition));
                if (!clause.self)
                    addRemark(text);
                else if (clause.kind != syntax::ClauseKind::Ensures)
                    addRemark(std::format("{}: {}", selfOf(parameters, *clause.self), text));
                else
                    addRemark(std::format("{}: {}", parameters.empty() ? "type" : "result", text));
            }
        }

        /// @return The function of this file that a value consists of, also through others, as `half` in
        ///         `let api = half`. Null if there is none, or if not all of its conditions are its own.
        [[nodiscard]] syntax::Binding const* functionIn(syntax::Binding const& value) const
        {
            auto const* binding = &value;
            while (binding->parameters.empty() && wholeLambdaOf(*binding) == nullptr)
            {
                auto const target = _file.resolved.targets.find(binding->body->id);
                auto const* const own = target == _file.resolved.targets.end()
                                            ? nullptr
                                            : std::get_if<TopLevelRef>(&target->second);
                if (own == nullptr)
                    return nullptr;
                auto const& named = _file.resolved.bindings.at(std::to_underlying(own->binding));
                auto const known = _definitions.find(named.node);
                // What stands in the type of a value in between would be lost.
                if (known == _definitions.end() || (binding != &value && hasWrittenCondition(*binding)))
                    return nullptr;
                binding = known->second;
                if (!binding->parameters.empty() || wholeLambdaOf(*binding) != nullptr)
                    return mayBe(_facts.names.at(named.name).isOfOthers) ? nullptr : binding;
            }
            return nullptr;
        }

        [[nodiscard]] static bool hasWrittenCondition(syntax::Binding const& binding)
        {
            return binding.type && hasCondition(*binding.type);
        }

        /// @return The name of the parameter with a pattern.
        [[nodiscard]] static std::string selfOf(std::span<syntax::Parameter const> parameters,
                                                syntax::NodeId pattern)
        {
            for (auto const& parameter: parameters)
                if (parameter.pattern->id == pattern)
                    return nameOf(parameter);
            return {};
        }

        /// Adds a type as written if it has a condition, which its Scheme does not have.
        void addCondition(std::string_view what, syntax::TypePtr const& type)
        {
            if (type && hasCondition(*type))
                addRemark(std::format("{}: {}", what, textOf(type->range, namesIn(*type))));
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

        /// What happens to the comments in a part of the source.
        enum class Comments : uint8_t
        {
            Kept,    ///< They are copied. Only for what becomes a comment as a whole.
            LeftOut, ///< They are not, and neither are lines with nothing else.
        };

        /// @return A part of the source as it is written, moved to the left as far as its first line starts.
        /// @param names The names in it that are written in another way.
        /// @param comments What happens to the comments in it.
        [[nodiscard]] std::string textOf(SourceRange const& range,
                                         std::map<SourcePosition, Name> names = {},
                                         Comments comments = Comments::Kept) const
        {
            auto const source = std::string_view { _lines.source() };
            if (comments == Comments::LeftOut)
                for (auto const& comment: _file.resolved.file.comments)
                    if (startOf(range) <= startOf(comment.range) && endOf(comment.range) <= endOf(range))
                        names.emplace(startOf(comment.range), withoutComment(comment.range));
            auto position = _lines.offsetOf(startOf(range));
            auto written = std::string {};
            auto const copyTo = [&](std::size_t end) {
                written += source.substr(position, end - position);
            };
            for (auto const& [place, name]: names)
            {
                auto const start = _lines.offsetOf(place);
                if (start < position)
                    continue; // It is inside of what was replaced as a whole.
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
                if (comments == Comments::LeftOut)
                {
                    line = line.substr(0, line.find_last_not_of(" \t") + 1);
                    if (line.empty())
                        continue;
                }
                if (!text.empty())
                {
                    text += '\n';
                    line.remove_prefix(std::min({ line.find_first_not_of(" \t"), indentation, line.size() }));
                }
                text += line;
            }
            return text;
        }

        /// @return What stands in the place of a comment.
        [[nodiscard]] Name withoutComment(SourceRange const& range) const
        {
            auto const source = std::string_view { _lines.source() };
            auto const start = _lines.offsetOf(startOf(range));
            auto const end = _lines.offsetOf(endOf(range));
            // What is behind it stays on its line and in its column, since both can matter.
            if (range.line != range.endLine)
                return { .length = end - start,
                         .full = std::format("\n{}", std::string(range.endColumn - 1, ' ')) };
            // Otherwise one blank is left.
            auto const isBlankInFront = start > 0 && source[start - 1] == ' ';
            auto const isBlankBehind = end < source.size() && source[end] == ' ';
            return { .length = end - start + (isBlankInFront && isBlankBehind ? 1 : 0),
                     .full = isBlankInFront || isBlankBehind ? "" : " " };
        }

        /// Collects the strings in a node and below that go over several lines, to write them on one: a line
        /// of a string could look like an entry.
        template <typename Node>
        void addLongTexts(Node const& node, std::map<SourcePosition, Name>& names) const
        {
            if constexpr (std::is_same_v<Node, syntax::Expr>)
            {
                auto const* const text = std::get_if<syntax::StringLit>(&node.node);
                auto const isInterpolated = std::holds_alternative<syntax::Interpolation>(node.node);
                if (node.range.line != node.range.endLine && (text != nullptr || isInterpolated))
                {
                    auto const start = _lines.offsetOf(startOf(node.range));
                    auto const written = std::string_view { _lines.source() }.substr(
                        start, _lines.offsetOf(endOf(node.range)) - start);
                    names.insert_or_assign(
                        startOf(node.range),
                        Name { .length = written.size(),
                               .full = text != nullptr
                                           ? std::format("\"{}\"", syntax::escapedText(text->value))
                                           : withEscapedBreaks(written) });
                    return;
                }
            }
            syntax::forEachChild(node, [&](auto const& child) { addLongTexts(child, names); });
        }

        [[nodiscard]] static std::string withEscapedBreaks(std::string_view text)
        {
            auto escaped = std::string {};
            for (auto const character: text)
                escaped += character == '\n' ? std::string { "\\n" } : std::string { character };
            return escaped;
        }

        /// Collects the names of types and values in a node and below that mean something else outside of
        /// their module.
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
            if constexpr (std::is_same_v<Node, syntax::Expr>)
                if (auto const* const used = std::get_if<syntax::Name>(&node.node))
                    if (auto const full = fullNameOf(node.id))
                        names.emplace(startOf(node.range),
                                      Name { .length = used->name.size(), .full = *full });
            syntax::forEachChild(node, [&](auto const& child) { addNames(child, names); });
        }

        /// @return The name of a function or value with its modules; nothing for any other target.
        [[nodiscard]] std::optional<std::string> fullNameOf(syntax::NodeId node) const
        {
            auto const target = _file.resolved.targets.find(node);
            if (target == _file.resolved.targets.end())
                return std::nullopt;
            if (auto const* const own = std::get_if<TopLevelRef>(&target->second))
                return _file.resolved.bindings.at(std::to_underlying(own->binding)).name;
            if (auto const* const import = std::get_if<ImportRef>(&target->second))
                return std::format("{}.{}", import->module, import->name);
            return std::nullopt;
        }

        /// @return What addNames() finds.
        template <typename Node>
        [[nodiscard]] std::map<SourcePosition, Name> namesIn(Node const& node) const
        {
            auto names = std::map<SourcePosition, Name> {};
            addNames(node, names);
            return names;
        }

        // }}}
        // {{{ Definitions

        /// @return Whether a later definition has the same name, so that nobody can use this one.
        [[nodiscard]] bool isHidden(std::string const& path, syntax::NodeId node) const
        {
            auto const last = _last.find(path);
            return last == _last.end() || last->second != node;
        }

        // }}}

        TypedFile const& _file;
        ModuleExports const& _imported;
        Catalogue const& _catalogue;
        SourceLines _lines;
        ModuleInterface _interface;
        OpenFactsOfFile _facts;
        /// Each `let` outside of functions, by the node of its pattern.
        std::unordered_map<syntax::NodeId, syntax::Binding const*> _definitions;
        /// The names of the definitions in the interface, see interfaceNamesOf(). Of each name, the last one.
        std::unordered_map<std::string, std::string> _valueNames;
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

std::string signaturesOf(ExaminedFile const& file, Catalogue const& catalogue)
{
    return SignatureWriter { file, catalogue }.run();
}

} // namespace endo::frontend
