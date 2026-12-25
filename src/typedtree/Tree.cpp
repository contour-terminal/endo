// SPDX-License-Identifier: Apache-2.0
#include "Tree.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <format>
#include <iterator>
#include <map>
#include <ranges>
#include <tuple>
#include <type_traits>

namespace endo::typedtree
{

namespace
{
    /// Appends an item to a table.
    /// @return Its position, as the id.
    template <typename Id, typename Item>
    Id append(std::vector<Item>& items, Item item)
    {
        auto const id = Id { static_cast<uint32_t>(items.size()) };
        items.push_back(std::move(item));
        return id;
    }

    template <typename Item, typename Id>
    bool hasItem(std::vector<Item> const& items, Id id) noexcept
    {
        return std::to_underlying(id) < items.size();
    }

    template <typename Item, typename Id>
    Item const& itemAt(std::vector<Item> const& items, Id id)
    {
        assert(hasItem(items, id));
        return items[std::to_underlying(id)];
    }

    /// The text form's names, by MarkKind.
    constexpr auto MarkNames = std::to_array<std::string_view>({
        "overflow",
        "divisionByZero",
        "index",
        "narrowing",
        "shiftAmount",
        "negativeExponent",
        "notANumber",
        "unreachable",
        "requires",
        "ensures",
        "invariant",
        "assert",
        "assume",
        "where",
        "decreases",
        "known",
    });
    static_assert(MarkNames.size() == std::to_underlying(MarkKind::Known) + 1);

    /// What users read about a check that failed, by MarkKind.
    constexpr auto MarkWords = std::to_array<std::string_view>({
        "the result does not fit its type",
        "division by zero",
        "index out of range",
        "the number does not fit the new type",
        "shift amount out of range",
        "negative exponent",
        "the result is not a number",
        "a place was reached that is marked unreachable",
        "the condition of a 'requires' does not hold",
        "the condition of an 'ensures' does not hold",
        "an 'invariant' does not hold",
        "an 'assert' does not hold",
        "what an 'assume' says does not hold",
        "the condition of the type does not hold",
        "a 'decreases' does not get smaller",
        "a known condition does not hold",
    });
    static_assert(MarkWords.size() == MarkNames.size());

    /// @return The description that the active alternative of a node variant declares.
    template <typename Kind>
    NodeInfo const& infoOf(Kind const& kind) noexcept
    {
        return *std::visit([]<typename Node>(Node const& /*node*/) { return &Node::Info; }, kind);
    }
} // namespace

std::string conditionOfVariable(std::string_view variable)
{
    return std::format("{} =", variable);
}

std::string conditionOfParameter(std::string_view function, std::size_t parameter)
{
    return std::format("{} {}", function, parameter);
}

std::string conditionName(std::string_view type)
{
    return std::format("{} where", type);
}

bool isConditionName(std::string_view name)
{
    // The second one of a session has a number behind it.
    return name.contains(" where");
}

std::string_view toString(MarkKind kind) noexcept
{
    return MarkNames[std::to_underlying(kind)];
}

std::string_view inWords(MarkKind kind) noexcept
{
    return MarkWords[std::to_underlying(kind)];
}

NodeInfo const& nodeInfo(ExprKind const& kind) noexcept
{
    return infoOf(kind);
}

NodeInfo const& nodeInfo(PatternKind const& kind) noexcept
{
    return infoOf(kind);
}

std::span<Arm const> armsOf(Expr const& expr) noexcept
{
    if (auto const* match = std::get_if<MatchExpr>(&expr.kind))
        return match->arms;
    if (auto const* tryWith = std::get_if<TryWithExpr>(&expr.kind))
        return tryWith->arms;
    return {};
}

std::vector<ExprId> operandsOf(CommandExpr const& command)
{
    auto operands = std::vector<ExprId> {};
    std::ranges::transform(command.variables, std::back_inserter(operands), &CommandVariable::value);
    if (command.input)
        operands.push_back(command.input->text);
    for (auto const& stage: command.stages)
    {
        if (auto const* program = std::get_if<ExternalProgram>(&stage.runs))
            operands.push_back(program->name);
        std::ranges::transform(stage.arguments, std::back_inserter(operands), &CommandArgument::value);
        for (auto const& redirect: stage.redirects)
            if (redirect.target)
                operands.push_back(*redirect.target);
    }
    return operands;
}

Target toTarget(ExternalRef const& reference)
{
    return std::visit([](auto const& target) { return Target { target }; }, reference);
}

bool isSessionName(std::string_view module) noexcept
{
    constexpr auto Prefix = std::string_view { "session:" };
    return module.size() > Prefix.size() && module.starts_with(Prefix);
}

bool isPromptBuiltin(std::string_view builtin) noexcept
{
    return builtin.starts_with("Prompt.");
}

bool isPromptCommand(std::string_view command) noexcept
{
    constexpr auto Commands = std::to_array<std::string_view>(
        { ".", "bg", "bind", "dirconfig", "fg", "history", "jobs", "source", "source-env", "unset", "wait" });
    return std::ranges::contains(Commands, command);
}

std::vector<std::optional<std::string>> exportNamesOf(Tree const& tree)
{
    auto const isSession = tree.kind() == FileKind::Session;
    auto names = std::vector<std::optional<std::string>>(tree.bindings().size());
    if (tree.moduleName().empty())
        return names;
    auto seen = std::map<std::string_view, uint32_t> {};
    for (auto const& [name, binding]: std::views::zip(names, tree.bindings()))
    {
        if (binding.isPrivate || (isSession && !binding.outlivesCommand))
            continue;
        auto const count = ++seen[binding.name];
        name = isSession && count > 1 ? std::format("{}:{}", binding.name, count) : binding.name;
    }
    return names;
}

Tree::Tree(std::string fileName, FileKind kind, std::string sessionName, std::string moduleName):
    _fileName { std::move(fileName) },
    _kind { kind },
    _sessionName { std::move(sessionName) },
    _moduleName { std::move(moduleName) }
{
}

std::string_view Tree::moduleName() const noexcept
{
    if (_kind != FileKind::Module)
        return _sessionName;
    if (!_moduleName.empty())
        return _moduleName;
    auto name = std::string_view { _fileName };
    name.remove_prefix(name.find_last_of("/\\") + 1);
    constexpr auto Extension = std::string_view { ".endo" };
    if (name.ends_with(Extension))
        name.remove_suffix(Extension.size());
    return name;
}

ExprId Tree::addExpr(Expr expr)
{
    return append<ExprId>(_exprs, std::move(expr));
}

PatternId Tree::addPattern(Pattern pattern)
{
    return append<PatternId>(_patterns, std::move(pattern));
}

MarkId Tree::addMark(Mark mark)
{
    return append<MarkId>(_marks, mark);
}

void Tree::reorderMarks(std::span<MarkId const> order)
{
    auto marks = std::vector<Mark> {};
    auto numbers = std::unordered_map<MarkId, MarkId> {};
    for (auto const old: order)
    {
        auto const isNew = numbers.emplace(old, append<MarkId>(marks, mark(old))).second;
        assert(isNew);
        std::ignore = isNew;
    }
    for (auto& expr: _exprs)
    {
        std::erase_if(expr.marks, [&](MarkId mark) { return !numbers.contains(mark); });
        std::ranges::transform(expr.marks, expr.marks.begin(), [&](MarkId mark) { return numbers.at(mark); });
    }
    _marks = std::move(marks);
}

BindingId Tree::addBinding(Binding binding)
{
    return append<BindingId>(_bindings, std::move(binding));
}

BindingId Tree::nextBindingId() const noexcept
{
    return BindingId { static_cast<uint32_t>(_bindings.size()) };
}

TypeDeclId Tree::addTypeDecl(TypeDecl decl)
{
    _typeIndex.try_emplace({ decl.module, decl.name }, DeclOrigin::Declared, _typeDecls.size());
    return append<TypeDeclId>(_typeDecls, std::move(decl));
}

void Tree::useModule(std::string module)
{
    _usedModules.push_back(std::move(module));
}

void Tree::useFunction(UsedFunction function)
{
    _functionIndex.try_emplace(toTarget(function.target), _usedFunctions.size());
    _usedFunctions.push_back(std::move(function));
}

void Tree::useType(UsedType type)
{
    _typeIndex.try_emplace({ type.module, type.name }, DeclOrigin::Used, _usedTypes.size());
    _usedTypes.push_back(std::move(type));
}

void Tree::useCommand(std::string name)
{
    _usedCommands.push_back(std::move(name));
}

void Tree::setMain(Main main)
{
    _main = std::move(main);
}

Expr const& Tree::expr(ExprId id) const
{
    return itemAt(_exprs, id);
}

Pattern const& Tree::pattern(PatternId id) const
{
    return itemAt(_patterns, id);
}

Mark const& Tree::mark(MarkId id) const
{
    return itemAt(_marks, id);
}

Binding const& Tree::binding(BindingId id) const
{
    return itemAt(_bindings, id);
}

bool Tree::contains(ExprId id) const noexcept
{
    return hasItem(_exprs, id);
}

bool Tree::contains(PatternId id) const noexcept
{
    return hasItem(_patterns, id);
}

bool Tree::contains(MarkId id) const noexcept
{
    return hasItem(_marks, id);
}

bool Tree::contains(BindingId id) const noexcept
{
    return hasItem(_bindings, id);
}

UsedFunction const* Tree::findUsedFunction(Target const& target) const
{
    auto const entry = _functionIndex.find(target);
    return entry == _functionIndex.end() ? nullptr : &_usedFunctions[entry->second];
}

TypeDecl const* Tree::findTypeDecl(std::string const& module, std::string const& name) const
{
    auto const entry = _typeIndex.find({ module, name });
    if (entry == _typeIndex.end())
        return nullptr;
    auto const [origin, position] = entry->second;
    return origin == DeclOrigin::Declared ? &_typeDecls[position] : &_usedTypes[position];
}

} // namespace endo::typedtree
