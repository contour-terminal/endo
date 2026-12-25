// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <frontend/check/FileNames.hpp>
#include <frontend/check/HeldTypes.hpp>
#include <frontend/check/OwnTypes.hpp>
#include <frontend/check/RuleParts.hpp>
#include <frontend/check/RuleWalk.hpp>

/// @file RuleLending.cpp
/// Where values with one owner can be kept, and where one can lend. What happens to the values along each way
/// is in Lending.cpp.
namespace endo::frontend
{

namespace
{
    /// Finds words at places where they mean nothing.
    class LendingWords: public RuleWalk
    {
      public:
        /// @param reports Receives the errors; must outlive this object.
        LendingWords(ResolvedFile const& file, Reports& reports): _file { file }, _reports { reports } {}

        void found(syntax::Expr const& /*whole*/, syntax::Paren const& node)
        {
            // An element is found by a number that is known only while the program runs.
            auto const* inner = node.inner.get();
            while (auto const* const field = std::get_if<syntax::Field>(&inner->node))
                inner = field->base.get();
            if (node.lending && std::holds_alternative<syntax::Index>(inner->node))
                _reports.error(inner->range,
                               "an element of a list cannot be lent for a change",
                               "give the list itself, and let the function give a new one back");
        }

        void found(syntax::Expr const& /*whole*/, syntax::Lambda const& node)
        {
            lookAt(node.parameters);
            allowOld(node.parameters, node.clauses);
        }

        void found(syntax::Expr const& whole, syntax::Name const& /*node*/)
        {
            auto const target = _file.targets.find(whole.id);
            auto const* const builtin =
                target == _file.targets.end() ? nullptr : std::get_if<BuiltinRef>(&target->second);
            if (builtin != nullptr && builtin->name == OldValue && !_allowed.contains(whole.id))
                _reports.error(
                    whole.range,
                    "'old' means something only in the 'ensures' of a function with a 'mut' parameter",
                    "keep the value in a 'let' before it changes");
        }

        void found(syntax::Stmt const& /*whole*/, syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
            {
                lookAt(binding.parameters);
                allowOld(binding.parameters, binding.clauses);
            }
        }

        void found(syntax::Stmt const& /*whole*/, syntax::TypeDecl const& node)
        {
            if (node.closing && (!node.owned || node.collected))
                _reports.error(node.closing->range,
                               "only a value with one owner can be closed at the end of its name",
                               std::format("write: own type {} closed by …", node.name.name));
            if (node.closing && !node.parameters.empty())
                _reports.error(node.closing->range,
                               "a type with parameters cannot be closed by a function yet",
                               "declare a type for each kind of content");
            auto const* const record = std::get_if<syntax::RecordDecl>(&node.definition);
            if (record == nullptr || node.owned)
                return;
            for (auto const& field: record->fields)
                if (field.changing)
                    _reports.error(
                        *field.changing,
                        "only a value with one owner can have a field that changes",
                        std::format("write 'own type {}', or leave out the 'mut'", node.name.name));
        }

      private:
        /// Notes the names in the promises of a function that are called with one argument.
        void allowOld(std::span<syntax::Parameter const> parameters, syntax::Clauses const& clauses)
        {
            // Without a parameter that changes, nothing would keep the old value.
            if (std::ranges::find(parameters, syntax::Passing::Change, &syntax::Parameter::passing)
                == parameters.end())
                return;
            auto const look = [&](this auto const& self, syntax::Expr const& expr) -> void {
                if (auto const* const call = std::get_if<syntax::Call>(&expr.node);
                    call != nullptr && call->arguments.size() == 1)
                    _allowed.insert(call->callee->id);
                std::visit(
                    [&](auto const& node) {
                        syntax::forEachChild(node, [&](auto const& child) {
                            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(child)>, syntax::Expr>)
                                self(child);
                        });
                    },
                    expr.node);
            };
            for (auto const& clause: clauses.conditions)
                if (clause.kind == syntax::ClauseKind::Ensures)
                    look(*clause.condition);
        }

        void lookAt(std::span<syntax::Parameter const> parameters)
        {
            // Nobody would check what the function writes.
            for (auto const& each: parameters)
                if (each.passing == syntax::Passing::Change && each.type != nullptr
                    && std::holds_alternative<syntax::ConditionedType>(each.type->node))
                    _reports.error(each.type->range,
                                   "the type of a parameter with 'mut' cannot have a condition of its own",
                                   "declare a type with it, or write 'requires' and 'ensures'");
        }

        ResolvedFile const& _file;
        std::unordered_set<syntax::NodeId> _allowed; ///< The names that may be `old`.
        Reports& _reports;
    };

    /// Looks at where values with one owner are kept. Whatever holds one has one owner itself, and that has
    /// to be known: from the type, or from its declaration.
    class OwnedContent: public RuleWalk
    {
      public:
        /// @param reports Receives the errors; must outlive this object, like @p input.
        OwnedContent(RuleInput const& input, OwnTypes owned, Reports& reports):
            _file { input.file },
            _held { input.file, input.imported, std::move(owned) },
            _closing { input.file,
                       input.imported,
                       [&input](typedtree::Type const& it) {
                           return input.file.ownedKinds.find(it) != nullptr;
                       } },
            _reports { reports }
        {
        }

        void checkTypes(std::span<syntax::StmtPtr const> statements, std::string const& prefix)
        {
            for (auto const& statement: statements)
                if (auto const* const module = std::get_if<syntax::ModuleDecl>(&statement->node))
                    checkTypes(statementsOf(*module), std::format("{}{}.", prefix, module->name.name));
                else if (auto const* const type = std::get_if<syntax::TypeDecl>(&statement->node))
                    checkType(*type, prefix + type->name.name);
        }

        void found(syntax::Expr const& whole, auto const& /*node*/) { checkUse(whole); }

        void found(syntax::Pattern const& whole, auto const& node)
        {
            checkUse(whole);
            using Node = std::remove_cvref_t<decltype(node)>;
            if constexpr (std::is_same_v<Node, syntax::RecordPattern>
                          || std::is_same_v<Node, syntax::ConstructorPattern>)
                checkTakenApart(whole.id, whole.range);
        }

        void found(syntax::Expr const& whole, syntax::Update const& node)
        {
            checkUse(whole);
            checkTakenApart(node.base->id, node.base->range);
        }

      private:
        void checkType(syntax::TypeDecl const& type, std::string const& name)
        {
            auto const parts = _file.declared.find(name);
            if (parts == _file.declared.end())
                return;
            auto const look = [&](std::vector<TypePart> const& fields) {
                for (auto const& field: fields)
                    checkField(type, field);
            };
            std::visit(core::Overloaded {
                           look,
                           [&](std::vector<CaseParts> const& cases) {
                               for (auto const& each: cases)
                                   look(each.parts);
                           },
                           [](ConversionParts const& /*conversions*/) {},
                       },
                       parts->second.definition);
        }

        void checkField(syntax::TypeDecl const& type, TypePart const& field)
        {
            if (!field.type)
                return;
            auto const& scheme = *field.type;
            auto const& function = std::get<typedtree::FunctionType>(scheme.types[scheme.type]);
            if (type.owned && !type.collected)
            {
                if (type.closing == nullptr && _closing.holdsIn(scheme.types, function.result))
                    _reports.error(
                        type.name.range,
                        std::format("a '{}' holds a value that has to be closed, and nobody would do that",
                                    type.name.name),
                        std::format("write 'closed by' and a function that takes a '{}' apart",
                                    type.name.name));
                return;
            }
            if (!_held.holdsIn(scheme.types, function.result))
                return;
            auto const part = field.name.empty() ? std::string { "a part" } : std::format("'{}'", field.name);
            if (type.collected)
                _reports.error(
                    type.name.range,
                    std::format("{} of '{}' has one owner, but nobody knows when a value of a 'gc' type ends",
                                part,
                                type.name.name),
                    "keep it outside, and refer to it by a number or a name");
            else
                _reports.error(
                    type.name.range,
                    std::format("{0} of '{1}' has one owner, so a '{1}' has one, too", part, type.name.name),
                    std::format("write 'own type {}'", type.name.name));
        }

        /// Reports a type that shares what has one owner, at the first place that has it.
        void checkUse(auto const& place)
        {
            auto const type = _file.typeOf.find(place.id);
            if (type == _file.typeOf.end() || !_seen.insert(type->second).second)
                return;
            auto const report = [&](std::string_view holder, typedtree::TypeId content) {
                if (_held.holds(content))
                    _reports.error(
                        place.range,
                        std::format("a '{}' can be shared, so it cannot hold a value with one owner", holder),
                        "give the value itself on, or make it where it is needed");
            };
            std::visit(
                core::Overloaded {
                    [&](typedtree::RefType const& it) { report("ref", it.value); },
                    [&](typedtree::LazyType const& it) { report("lazy", it.value); },
                    [&](typedtree::SeqType const& it) { report("seq", it.element); },
                    [&](typedtree::NamedType const& it) {
                        if (it.module != BuiltinModule)
                            return;
                        for (auto const argument: it.arguments)
                            if (_held.holds(argument))
                                _reports.error(
                                    place.range,
                                    std::format("a '{}' cannot hold values with one owner yet", it.name),
                                    "keep them in a list, or keep numbers or names of them");
                    },
                    [](auto const& /*other*/) {},
                },
                _file.types[type->second]);
        }

        /// Only the file with the declaration knows what has to happen instead of the closing function.
        void checkTakenApart(syntax::NodeId value, SourceRange const& range)
        {
            auto const type = _file.typeOf.find(value);
            if (type == _file.typeOf.end())
                return;
            auto const* const kind = _file.ownedKinds.find(_file.types[type->second]);
            auto const* const closing = kind == nullptr ? nullptr : std::get_if<ImportRef>(&kind->function);
            if (closing == nullptr)
                return;
            auto const& name = std::get<typedtree::NamedType>(_file.types[type->second]).name;
            _reports.error(
                range,
                std::format("only the module '{}' can take a '{}' apart, since it is closed as a whole",
                            closing->module,
                            name),
                "use the functions of the module, or read a field with '.'");
        }

        TypedFile const& _file;
        HeldTypes _held;
        HeldTypes _closing;                          ///< Finds what has to be closed.
        std::unordered_set<typedtree::TypeId> _seen; ///< Each type is reported once.
        Reports& _reports;
    };
} // namespace

void checkLending(RuleInput const& input, Reports& reports)
{
    if (auto owned = OwnTypes { input }; owned.hasSome())
    {
        auto content = OwnedContent { input, std::move(owned), reports };
        content.checkTypes(input.file.resolved.file.statements, {});
        content.visitAll(input.file.resolved.file);
    }
    auto walk = LendingWords { input.file.resolved, reports };
    walk.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
