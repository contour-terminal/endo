// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/KeptValues.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>
#include <frontend/syntax/LostNames.hpp>

namespace endo::frontend
{

namespace
{
    constexpr auto Hint = std::string_view { "handle its 'Error' with 'match' or '?', or write ignore (…)" };

    /// Where a part is in a value: the positions in tuples and the names of fields that lead to it, each with
    /// a `/` behind it. The start of a path is the path of a part around it.
    using Path = std::string;

    /// @return The path of a tuple's element or a record's field.
    [[nodiscard]] Path pathOf(Path const& whole, std::string_view part)
    {
        return std::format("{}{}/", whole, part);
    }

    /// @return The parts that are in one of the first and in one of the second.
    [[nodiscard]] std::set<Path> commonParts(std::set<Path> const& first, std::set<Path> const& second)
    {
        auto common = std::set<Path> {};
        auto const addInner = [&](std::set<Path> const& outer, std::set<Path> const& inner) {
            for (auto const& path: outer)
                for (auto const& part: std::ranges::subrange(inner.lower_bound(path), inner.end())
                                           | std::views::take_while([&](Path const& candidate) {
                                                 return candidate.starts_with(path);
                                             }))
                    common.insert(part);
        };
        addInner(first, second);
        addInner(second, first);
        return common;
    }

    /// Finds results that a `let` or `match` takes and nobody looks at.
    class LostResults: public RuleWalk
    {
      public:
        LostResults(RuleInput const& input, Reports& reports):
            _file { input.file },
            _imported { input.imported },
            _held { input.file,
                    input.imported,
                    [](typedtree::Type const& type) {
                        return std::holds_alternative<typedtree::ResultType>(type);
                    } },
            _reports { reports }
        {
        }

        void found(syntax::Stmt const& statement, syntax::Let const& let)
        {
            auto const isPropertyRead = [&](Target const& target) {
                return isProperty(target);
            };
            for (auto const& binding: let.bindings)
            {
                if (!binding.parameters.empty())
                    continue;
                auto const position = Position { .kind = Taker::Let,
                                                 .taker = statement.id,
                                                 .visibility = let.visibility,
                                                 .whole = {},
                                                 .path = {} };
                // To take apart what the program still has loses nothing, but is no look at all of it.
                auto const* const kept = takesApart(*binding.target)
                                             ? keptNameInside(_file, *binding.body, isPropertyRead)
                                             : nullptr;
                if (kept == nullptr)
                    look(*binding.target, position, _parts);
                else if (takeApart(*kept, {}))
                    look(*binding.target, position, _arms.emplace_back().emplace_back());
            }
        }

        void found(syntax::Expr const& expr, syntax::Match const& match)
        {
            // It has no arm only after an error.
            if (match.arms.empty())
                return;
            auto newParts = std::set<Path> {};
            addSubject(*match.subject, {}, newParts);
            _matches.push_back({ .arms = _arms.size(), .newParts = std::move(newParts) });
            auto& arms = _arms.emplace_back();
            for (auto const& arm: match.arms)
                addArms(*arm.pattern, expr.id, arms);
        }

        /// Functions at the top level number their names from 0 again, so a name can replace another one.
        void found(syntax::Pattern const& pattern, syntax::NamePattern const& /*node*/)
        {
            auto const* const local = targetOf<LocalRef>(pattern.id);
            if (local != nullptr && !_definedNames.contains(pattern.id))
                _locals.erase(local->local);
        }

        /// To write to a variable is not to look at it.
        void found(syntax::Expr const& /*expr*/, syntax::Binary const& node)
        {
            if (node.op == syntax::BinaryOp::Assign)
                _written.insert(node.left->id);
        }

        void found(syntax::Expr const& expr, syntax::Name const& /*node*/) { use(expr.id); }

        void found(syntax::Expr const& expr, syntax::Field const& node)
        {
            use(expr.id);
            // `(a, b).0` drops `b`. What a function gives can be in another value too, so only this is sure.
            auto const* base = node.base.get();
            while (auto const* const paren = std::get_if<syntax::Paren>(&base->node))
                base = paren->inner.get();
            if (_file.members.contains(expr.id))
                return;
            if (auto const* const tuple = std::get_if<syntax::Tuple>(&base->node))
                for (auto const& [index, element]: tuple->elements | std::views::enumerate)
                    reportUnread(node, std::to_string(index), *element);
            if (auto const* const record = std::get_if<syntax::Record>(&base->node))
                for (auto const& field: record->fields)
                    reportUnread(node, field.name, *field.value);
        }

        /// Reports what was lost. Call it at the end, when all uses are known.
        void finish()
        {
            for (auto const& [binding, definition]: _topLevel)
                if (_usedAtTopLevel.contains(binding))
                    _definitions[definition].isUsed = true;
            useWhatIsTakenApart();
            for (auto const& part: _parts)
                reportIfUnused(part);
            for (auto const& match: _matches)
            {
                auto const lost = lostInAll(_arms[match.arms], match.newParts);
                for (auto const& part: _arms[match.arms].front())
                    if (!commonParts(lost, lostIn(part)).empty())
                        reportIfUnused(part);
            }
        }

      private:
        /// What takes a value.
        enum class Taker : uint8_t
        {
            Let,   ///< A `let`, whose pattern fits every value.
            Match, ///< An arm of a `match`.
        };

        /// Where in a `let` or `match` a pattern stands.
        struct Position
        {
            Taker kind {};           ///< Which of the two it is.
            syntax::NodeId taker {}; ///< The `let` or `match`.
            syntax::Visibility visibility {};
            std::optional<std::size_t> whole; ///< The definition of the innermost `as` around it.
            Path path;                        ///< Of what the pattern takes.
        };

        /// A name that a `let` or `match` defines.
        struct Definition
        {
            syntax::NodeId taker {};          ///< The `let` or `match`.
            std::optional<std::size_t> whole; ///< The definition that names a value with this one in it.
            bool isUsed = false;
        };

        /// A pattern that can lose a result: a name, `_`, or a record pattern with `_` for the other fields.
        struct Part
        {
            syntax::Pattern const* pattern = nullptr;
            std::optional<std::size_t> definition; ///< Of the name, or of the innermost `as` around it.
            Path path;                             ///< Of what the pattern takes.
        };

        /// The parts of one pattern for a whole value.
        using Arm = std::vector<Part>;

        /// A `match`, and what in its value has no name in front of it.
        struct NewValue
        {
            std::size_t arms = 0;    ///< The index of its patterns in `_arms`.
            std::set<Path> newParts; ///< Where in the value nothing else has the results.
        };

        /// A place where patterns take a value with a name apart.
        struct Taking
        {
            std::size_t arms = 0; ///< The index of the patterns in `_arms`.
            Path path;            ///< Where the value is in the one that they take.
        };

        /// @return Whether a pattern looks at parts of the value, and does not only name or drop the whole.
        [[nodiscard]] static bool takesApart(syntax::Pattern const& pattern)
        {
            auto const* plain = &pattern;
            while (auto const* const named = std::get_if<syntax::AsPattern>(&plain->node))
                plain = named->pattern.get();
            return !std::holds_alternative<syntax::NamePattern>(plain->node)
                   && !std::holds_alternative<syntax::WildcardPattern>(plain->node);
        }

        /// @return Whether a target is a property.
        [[nodiscard]] bool isProperty(Target const& target) const
        {
            if (auto const* const top = std::get_if<TopLevelRef>(&target))
                return _file.resolved.bindings[std::to_underlying(top->binding)].kind == BindingKind::Getter;
            auto const* const import = std::get_if<ImportRef>(&target);
            if (import == nullptr)
                return false;
            return std::ranges::any_of(_imported | std::views::values, [&](auto const& module) {
                auto const value = module->values.find(import->name);
                return module->name == import->module && value != module->values.end()
                       && value->second.kind != ValueKind::Value;
            });
        }

        /// Looks for the names in the value of a `match`. In `match (a, b) with`, the patterns take `a` and
        /// `b` apart.
        /// @param path Where the value is in the whole one.
        /// @param newParts Where to add the parts that have no name.
        void addSubject(syntax::Expr const& subject, Path const& path, std::set<Path>& newParts)
        {
            // What holds no result has nothing to lose.
            if (auto const type = _file.typeOf.find(subject.id);
                type == _file.typeOf.end() || !_held.holds(type->second))
                return;
            if (auto const* const paren = std::get_if<syntax::Paren>(&subject.node))
                addSubject(*paren->inner, path, newParts);
            else if (auto const* const tuple = std::get_if<syntax::Tuple>(&subject.node))
                for (auto const& [index, element]: tuple->elements | std::views::enumerate)
                    addSubject(*element, pathOf(path, std::to_string(index)), newParts);
            else if (auto const* const record = std::get_if<syntax::Record>(&subject.node))
                for (auto const& field: record->fields)
                    addSubject(*field.value, pathOf(path, field.name), newParts);
            else if (auto const* const kept = keptNameInside(
                         _file, subject, [&](Target const& target) { return isProperty(target); }))
                takeApart(*kept, path);
            else
                newParts.insert(path);
        }

        /// Notes that the next entry of `_arms` takes the value of a name apart, so that this mention of it
        /// is no look at all of it.
        /// @param path Where the value is in the one that the patterns take.
        /// @return Whether a `let` or `match` defines the name; nothing is noted if not.
        bool takeApart(syntax::Expr const& name, Path const& path)
        {
            // A value is always defined above its use, also at the top level.
            auto definition = std::optional<std::size_t> {};
            if (auto const* const local = targetOf<LocalRef>(name.id))
            {
                if (auto const known = _locals.find(local->local); known != _locals.end())
                    definition = known->second;
            }
            else if (auto const* const top = targetOf<TopLevelRef>(name.id))
            {
                if (auto const known = _topLevel.find(top->binding); known != _topLevel.end())
                    definition = known->second;
            }
            if (!definition)
                return false;
            _takenApartAt.insert(name.id);
            _takenApart[*definition].push_back({ .arms = _arms.size(), .path = path });
            return true;
        }

        /// Looks at the pattern of an arm; each of its alternatives counts as an arm.
        void addArms(syntax::Pattern const& pattern, syntax::NodeId match, std::vector<Arm>& arms)
        {
            if (auto const* const either = std::get_if<syntax::OrPattern>(&pattern.node))
                for (auto const& alternative: either->alternatives)
                    addArms(*alternative, match, arms);
            else
                look(pattern,
                     { .kind = Taker::Match,
                       .taker = match,
                       .visibility = syntax::Visibility::Plain,
                       .whole = {},
                       .path = {} },
                     arms.emplace_back());
        }

        /// Counts the names as used whose results are all looked at by the patterns that take them apart.
        void useWhatIsTakenApart()
        {
            // A pattern can take a part that is taken apart itself: the last names come first.
            for (auto const& [definition, takings]: _takenApart)
            {
                auto lost = std::set { Path {} };
                for (auto const& taking: takings)
                    lost = commonParts(lost, lostIn(taking));
                if (lost.empty())
                    _definitions[definition].isUsed = true;
            }
        }

        /// @return The results in the value of a name that are left out where it is taken apart.
        [[nodiscard]] std::set<Path> lostIn(Taking const& taking)
        {
            return lostInAll(_arms[taking.arms], { taking.path })
                   | std::views::transform([&](Path const& path) { return path.substr(taking.path.size()); })
                   | std::ranges::to<std::set>();
        }

        /// @return The results that a pattern leaves out, if it does.
        [[nodiscard]] std::set<Path> lostIn(Part const& part)
        {
            auto const type = _file.typeOf.find(part.pattern->id);
            if (isUsed(part.definition) || type == _file.typeOf.end())
                return {};
            auto const* const record = std::get_if<syntax::RecordPattern>(&part.pattern->node);
            if (record == nullptr)
                return _held.holds(type->second) ? std::set { part.path } : std::set<Path> {};
            return _held.otherFieldsHolding(type->second, namesIn(*record))
                   | std::views::transform([&](auto const field) { return pathOf(part.path, field); })
                   | std::ranges::to<std::set>();
        }

        /// @param lost The parts to look at.
        /// @return The results in them that every arm leaves out.
        [[nodiscard]] std::set<Path> lostInAll(std::vector<Arm> const& arms, std::set<Path> lost)
        {
            for (auto const& arm: arms)
            {
                auto inArm = std::set<Path> {};
                for (auto const& part: arm)
                    inArm.merge(lostIn(part));
                lost = commonParts(lost, inArm);
                if (lost.empty())
                    break;
            }
            return lost;
        }

        /// @return Whether a pattern fits only some values. Who asks which one it is has looked at the value.
        [[nodiscard]] static bool isChoice(syntax::Pattern const& pattern)
        {
            return std::holds_alternative<syntax::ConstructorPattern>(pattern.node)
                   || std::holds_alternative<syntax::ListPattern>(pattern.node)
                   || std::holds_alternative<syntax::ConsPattern>(pattern.node)
                   || std::holds_alternative<syntax::OrPattern>(pattern.node);
        }

        /// Looks at a pattern and what is inside.
        /// @param parts Where to add what it can lose.
        void look(syntax::Pattern const& pattern, Position position, std::vector<Part>& parts)
        {
            if (auto const* const named = std::get_if<syntax::AsPattern>(&pattern.node))
            {
                // The patterns inside take the same value, so the name itself loses nothing more.
                position.whole = define(*named->name, position);
                look(*named->pattern, position, parts);
                return;
            }
            if (std::holds_alternative<syntax::NamePattern>(pattern.node))
            {
                auto const known = _definitions.size();
                auto const definition = define(pattern, position);
                // The alternatives in the pattern of a `let` define a name several times.
                if (definition == known || position.kind == Taker::Match)
                    parts.push_back(
                        { .pattern = &pattern, .definition = definition, .path = std::move(position.path) });
                return;
            }
            auto const* const record = std::get_if<syntax::RecordPattern>(&pattern.node);
            if (std::holds_alternative<syntax::WildcardPattern>(pattern.node)
                || (record != nullptr && record->others == syntax::OtherFields::Ignored))
                parts.push_back({ .pattern = &pattern, .definition = position.whole, .path = position.path });
            auto const lookInside = [&](syntax::Pattern const& child, std::string_view part) {
                auto inside = position;
                inside.path = pathOf(position.path, part);
                look(child, std::move(inside), parts);
            };
            if (record != nullptr)
                for (auto const& field: record->fields)
                    lookInside(*field.pattern, field.name);
            else if (auto const* const tuple = std::get_if<syntax::TuplePattern>(&pattern.node))
                for (auto const& [index, element]: tuple->elements | std::views::enumerate)
                    lookInside(*element, std::to_string(index));
            else if (position.kind == Taker::Let || !isChoice(pattern))
                syntax::forEachChild(pattern, [&](auto const& child) {
                    if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Pattern>)
                        look(child, position, parts);
                });
        }

        /// @return The index of the definition of a name.
        std::size_t define(syntax::Pattern const& name, Position const& position)
        {
            _definedNames.insert(name.id);
            auto const* const local = targetOf<LocalRef>(name.id);
            auto const* const top = targetOf<TopLevelRef>(name.id);
            if (local != nullptr)
                if (auto const known = _locals.find(local->local);
                    known != _locals.end() && _definitions[known->second].taker == position.taker)
                    return known->second;

            auto const index = _definitions.size();
            // What other files can use counts as used.
            _definitions.push_back({ .taker = position.taker,
                                     .whole = position.whole,
                                     .isUsed = top != nullptr && !isOwn(position.visibility) });
            if (local != nullptr)
                _locals.insert_or_assign(local->local, index);
            else if (top != nullptr)
                _topLevel.emplace(top->binding, index);
            return index;
        }

        /// @return Whether a name or one for a value around it is used.
        [[nodiscard]] bool isUsed(std::optional<std::size_t> definition) const
        {
            while (definition && !_definitions[*definition].isUsed)
                definition = _definitions[*definition].whole;
            return definition.has_value();
        }

        /// @return Whether only this file can use a name of the top level.
        [[nodiscard]] bool isOwn(syntax::Visibility visibility) const
        {
            return visibility == syntax::Visibility::Private
                   || (visibility == syntax::Visibility::Plain
                       && _file.resolved.kind == typedtree::FileKind::Script);
        }

        void use(syntax::NodeId node)
        {
            if (_written.contains(node) || _takenApartAt.contains(node))
                return;
            if (auto const* const local = targetOf<LocalRef>(node))
            {
                if (auto const known = _locals.find(local->local); known != _locals.end())
                    _definitions[known->second].isUsed = true;
            }
            else if (auto const* const top = targetOf<TopLevelRef>(node))
            {
                // A function can use a name that is defined further down.
                _usedAtTopLevel.insert(top->binding);
            }
        }

        /// Reports an element or field of a new value, unless it is the one that is read.
        void reportUnread(syntax::Field const& read, std::string_view name, syntax::Expr const& value)
        {
            auto const type = _file.typeOf.find(value.id);
            if (name != read.name && type != _file.typeOf.end() && _held.holds(type->second))
                _reports.error(value.range, "this result is not used", std::string { Hint });
        }

        void reportIfUnused(Part const& part)
        {
            if (!isUsed(part.definition))
                std::visit([&](auto const& node) { report(*part.pattern, node); }, part.pattern->node);
        }

        void report(syntax::Pattern const& pattern, syntax::NamePattern const& name)
        {
            if (holdsResult(pattern))
                _reports.error(pattern.range,
                               std::format("'{}' holds a result that is never looked at", name.name),
                               std::string { Hint });
        }

        void report(syntax::Pattern const& pattern, syntax::WildcardPattern const& /*node*/)
        {
            if (holdsResult(pattern))
                _reports.error(pattern.range, "this result is not used", std::string { Hint });
        }

        void report(syntax::Pattern const& pattern, syntax::RecordPattern const& record)
        {
            auto const type = _file.typeOf.find(pattern.id);
            if (type == _file.typeOf.end())
                return;
            auto const fields = _held.otherFieldsHolding(type->second, namesIn(record));
            if (!fields.empty())
                _reports.error(pattern.range,
                               std::format("'_' drops the field '{}', which holds a result", fields.front()),
                               std::string { Hint });
        }

        /// The others lose nothing themselves.
        template <typename Node>
        void report(syntax::Pattern const& /*pattern*/, Node const& /*node*/)
        {
        }

        /// @return The names of the fields that a pattern mentions.
        [[nodiscard]] static std::set<std::string_view> namesIn(syntax::RecordPattern const& record)
        {
            return record.fields
                   | std::views::transform([](auto const& field) { return std::string_view { field.name }; })
                   | std::ranges::to<std::set>();
        }

        [[nodiscard]] bool holdsResult(syntax::Pattern const& pattern)
        {
            auto const type = _file.typeOf.find(pattern.id);
            return type != _file.typeOf.end() && _held.holds(type->second);
        }

        /// @return What a node refers to, if it is of a certain kind.
        template <typename Ref>
        [[nodiscard]] Ref const* targetOf(syntax::NodeId node) const
        {
            auto const target = _file.resolved.targets.find(node);
            return target == _file.resolved.targets.end() ? nullptr : std::get_if<Ref>(&target->second);
        }

        TypedFile const& _file;
        ModuleExports const& _imported;
        HeldTypes _held;
        Reports& _reports;
        std::vector<Definition> _definitions;
        std::vector<Part> _parts; ///< What a `let` can lose of a new value.
        std::vector<std::vector<Arm>>
            _arms; ///< What the patterns of each `match`, or `let` of a name, can lose.
        std::vector<NewValue> _matches;
        /// The definitions whose values patterns take apart, the last ones first, and where.
        std::map<std::size_t, std::vector<Taking>, std::greater<>> _takenApart;
        /// The indices of the definitions that can be used at the current place.
        std::unordered_map<typedtree::LocalId, std::size_t> _locals;
        std::unordered_map<typedtree::BindingId, std::size_t> _topLevel; ///< Those of the top level.
        std::unordered_set<typedtree::BindingId> _usedAtTopLevel;
        std::unordered_set<syntax::NodeId> _definedNames; ///< The patterns with a Definition.
        std::unordered_set<syntax::NodeId> _written;      ///< The names in front of a `<-`.
        std::unordered_set<syntax::NodeId> _takenApartAt; ///< The names that are only taken apart.
    };
} // namespace

void checkLostResults(RuleInput const& input, Reports& reports)
{
    auto rule = LostResults { input, reports };
    rule.visitAll(input.file.resolved.file);
    rule.finish();
}

} // namespace endo::frontend
