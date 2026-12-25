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
/// Where values with one owner can be kept. What happens to them along each way is in Lending.cpp. Lending
/// for a change, with `mut`, cannot be compiled yet, so that word is refused.
namespace endo::frontend
{

namespace
{
    /// Finds the words.
    class LendingWalk: public RuleWalk
    {
      public:
        /// @param reports Receives the errors; must outlive this object.
        explicit LendingWalk(Reports& reports): _reports { reports } {}

        void found(syntax::Expr const& /*whole*/, syntax::Paren const& node)
        {
            if (node.lending)
                refuse(*node.lending, "mut");
        }

        void found(syntax::Expr const& /*whole*/, syntax::Lambda const& node) { lookAt(node.parameters); }

        void found(syntax::Stmt const& /*whole*/, syntax::Let const& node)
        {
            for (auto const& binding: node.bindings)
                lookAt(binding.parameters);
        }

        void found(syntax::TypeExpr const& /*whole*/, syntax::FunctionType const& node)
        {
            lookAt(node.parameters);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::PropertyDecl const& node)
        {
            for (auto const& accessor: node.accessors)
                lookAt(accessor.function.parameters);
        }

        void found(syntax::Stmt const& /*whole*/, syntax::TypeDecl const& node)
        {
            if (auto const* const record = std::get_if<syntax::RecordDecl>(&node.definition))
                for (auto const& field: record->fields)
                    if (field.changing)
                        refuse(*field.changing, "mut");
        }

      private:
        /// @param parameters Those of a function or of a function type.
        void lookAt(auto const& parameters)
        {
            for (auto const& each: parameters)
                if (each.passing == syntax::Passing::Change)
                    refuse(each.range, "mut");
        }

        void refuse(SourceRange const& range, std::string_view word)
        {
            _reports.error(range,
                           std::format("'{}' is not available here yet", word),
                           "give the new value back as the result");
        }

        Reports& _reports;
    };

    /// Looks at where values with one owner are kept. Whatever holds one has one owner itself, and that has
    /// to be known: from the type, or from its declaration.
    class OwnedContent: public RuleWalk
    {
      public:
        /// @param reports Receives the errors; must outlive this object, like @p input.
        OwnedContent(RuleInput const& input, OwnTypes owned, Reports& reports):
            _file { input.file }, _held { input.file, input.imported, std::move(owned) }, _reports { reports }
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
            if ((type.owned && !type.collected) || !field.type)
                return;
            auto const& scheme = *field.type;
            auto const& function = std::get<typedtree::FunctionType>(scheme.types[scheme.type]);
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
            std::visit(core::Overloaded {
                           [&](typedtree::RefType const& it) { report("ref", it.value); },
                           [&](typedtree::LazyType const& it) { report("lazy", it.value); },
                           [&](typedtree::SeqType const& it) { report("seq", it.element); },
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
    auto walk = LendingWalk { reports };
    walk.visitAll(input.file.resolved.file);
}

} // namespace endo::frontend
