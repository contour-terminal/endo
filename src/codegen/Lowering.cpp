// SPDX-License-Identifier: Apache-2.0
#include <core/Overloaded.hpp>

#include <algorithm>
#include <array>
#include <concepts>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <codegen/Counted.hpp>
#include <codegen/Crossing.hpp>
#include <codegen/Lowering.hpp>
#include <runtime/RuntimeModule.hpp>

namespace endo::codegen
{

namespace
{
    /// The words for clauses in the source, by typedtree::ClauseKind.
    constexpr auto ClauseNames = std::to_array<std::string_view>(
        { "requires", "ensures", "where", "decreases", "invariant", "assert", "assume" });
    static_assert(ClauseNames.size() == std::to_underlying(typedtree::ClauseKind::Assume) + 1);

    /// The first id of invented expressions, which no tree reaches.
    constexpr auto FirstInvented = uint32_t { 1 } << 31;

    /// The rules of all groups of nodes.
    constexpr auto RuleGroups =
        std::array { numberRules,  stringRules, dataRules,     patternRules, cleanupRules,
                     controlRules, loopRules,   functionRules, commandRules };

    /// The rules of all groups of built-ins.
    constexpr auto BuiltinRuleGroups = std::array { numberBuiltins,  stringBuiltins, dataBuiltins,
                                                    libraryBuiltins, promptBuiltins, threadBuiltins };

    using RuleTable = std::array<LowerFunction, std::variant_size_v<typedtree::ExprKind>>;

    /// The rules by the position of the kind in ExprKind; null for a kind without one.
    RuleTable makeRuleTable()
    {
        auto table = RuleTable {};
        for (auto const group: RuleGroups)
            for (auto const& rule: group())
                if (std::exchange(table.at(rule.kind), rule.lower) != nullptr)
                    throw BuilderMisuse { std::format("node kind {} has two rules", rule.kind) };
        return table;
    }

    /// The rules for all nodes whose values are collected.
    RuleTable const& collectedRules()
    {
        static auto const rules = makeRuleTable();
        return rules;
    }

    /// The rules if values are counted.
    RuleTable const& rulesWithCounts()
    {
        static auto const rules = [] {
            auto table = collectedRules();
            for (auto const& rule: countedRules())
                table.at(rule.kind) = rule.lower;
            return table;
        }();
        return rules;
    }

    /// Whether @p Node is one of @p Nodes.
    template <typename Node, typename... Nodes>
    constexpr auto IsOneOf = (std::same_as<Node, Nodes> || ...);

    using BuiltinTable = std::map<std::string_view, LowerFunction>;

    /// The rules for built-ins by their names.
    BuiltinTable makeBuiltinTable()
    {
        auto table = BuiltinTable {};
        for (auto const group: BuiltinRuleGroups)
            for (auto const& rule: group())
                if (!table.emplace(rule.name, rule.lower).second)
                    throw BuilderMisuse { std::format("the built-in '{}' has two rules", rule.name) };
        return table;
    }

    /// The reference called @p name, which @p lookUp finds the first time.
    template <typename Known, typename LookUp>
    auto remembered(Known& known, std::string_view name, LookUp const& lookUp)
    {
        auto const found = known.find(name);
        return found != known.end() ? found->second : known.emplace(name, lookUp()).first->second;
    }

    /// Gives an error the place @p range unless it has one.
    auto placedAt(typedtree::SourceRange range)
    {
        return [range](CompileError error) {
            error.range = error.range.value_or(range);
            return error;
        };
    }
} // namespace

std::unexpected<CompileError> notSupported(std::string_view what, std::optional<typedtree::SourceRange> range)
{
    return std::unexpected { CompileError { .message = std::format("not supported yet: {}", what),
                                            .range = range,
                                            .kind = CompileErrorKind::NotSupported } };
}

Lowered requireChecked(std::span<typedtree::ClauseKind const> clauses,
                       std::optional<typedtree::SourceRange> range)
{
    if (clauses.empty())
        return {};
    auto names = std::string {};
    for (auto const clause: clauses)
        names += std::format("{}{}", names.empty() ? "" : ", ", ClauseNames.at(std::to_underlying(clause)));
    return notSupported(std::format("the clauses {}", names), range);
}

void pushDefault(ExpressionBuilder& code, wasm::ValueType const& type)
{
    switch (type.kind)
    {
        case wasm::ValueKind::I32: code.constI32(0); return;
        case wasm::ValueKind::I64: code.constI64(0); return;
        case wasm::ValueKind::F32: code.constF32(0); return;
        case wasm::ValueKind::F64: code.constF64(0); return;
        case wasm::ValueKind::Ref: code.emit(wasm::Opcode::RefNull, type); return;
        default: throw BuilderMisuse { "a global has a type without a default value" };
    }
}

LowerFunction builtinInPlace(std::string_view name)
{
    static auto const rules = makeBuiltinTable();
    auto const rule = rules.find(name);
    if (rule == rules.end())
        throw BuilderMisuse { std::format("the built-in '{}' has no rule", name) };
    return rule->second;
}

wasm::FuncType signatureOf(std::span<Representation const> parameters, Representation const& result)
{
    auto signature = wasm::FuncType {};
    for (auto const& parameter: parameters)
        if (parameter.layout != Layout::Nothing)
            signature.params.push_back(parameter.value);
    if (result.layout != Layout::Nothing)
        signature.results.push_back(result.value);
    return signature;
}

wasm::FuncType signatureOf(CallTarget const& target)
{
    auto signature = signatureOf(target.parameters, target.result);
    signature.params.insert(signature.params.end(), target.descriptions, wasm::I32);
    return signature;
}

std::expected<CallTarget, CompileError> signatureOf(ModuleContext& module,
                                                    typedtree::UsedFunction const& used)
{
    auto target = CallTarget {};
    auto type = used.type;
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, used.arity))
    {
        auto const& curried = std::get<typedtree::FunctionType>(module.tree().types()[type]);
        auto parameter = representationOf(module, curried.parameter);
        if (!parameter)
            return std::unexpected { std::move(parameter).error() };
        target.parameters.push_back(*std::move(parameter));
        type = curried.result;
    }
    return representationOf(module, type).transform([&](Representation const& result) {
        target.result = result;
        return std::move(target);
    });
}

// ---- ModuleContext

namespace
{
    /// The types of the module for threads and locks, which few programs need.
    RuntimeTypes const& threadsTypes()
    {
        static auto const types = RuntimeTypes::read(runtime::threadsModule(), RuntimeTypes::ThreadsName);
        if (!types)
            throw BuilderMisuse { types.error() };
        return *types;
    }

    /// The same of the module for buffers.
    RuntimeTypes const& buffersTypes()
    {
        static auto const types = RuntimeTypes::read(runtime::buffersModule(), RuntimeTypes::BuffersName);
        if (!types)
            throw BuilderMisuse { types.error() };
        return *types;
    }
} // namespace

ModuleContext::ModuleContext(typedtree::Tree const& tree,
                             typedtree::ProofTable const& proofs,
                             RuntimeTypes const& runtime,
                             ModuleBuilder& builder,
                             std::optional<LastUses> lastUses,
                             wasm::Sharing sharing) noexcept:
    _tree { tree },
    _proofs { proofs },
    _runtime { runtime },
    _builder { builder },
    _objects { *this },
    _functionValues { *this },
    _lastUses { std::move(lastUses) },
    _sharing { sharing },
    _mode { _lastUses ? ValueMode::Counted : ValueMode::Collected }
{
    if (_lastUses)
        for (auto const& [exit, operands]: _lastUses->leftBehind)
            _leftBehind.insert(operands.begin(), operands.end());
}

void ModuleContext::useHeap()
{
    _builder.importMemory("memory", "memory", { .limits = { .min = 1, .max = 65536 }, .sharing = _sharing });
}

FunctionRef ModuleContext::countedFunction(std::string_view name, wasm::FuncType const& type)
{
    return _builder.importFunction("counted", name, _builder.internType(type));
}

GlobalRef ModuleContext::sharedGlobal(std::string const& key,
                                      wasm::GlobalType const& type,
                                      std::function<void(ExpressionBuilder&)> const& initial)
{
    return remembered(_literalGlobals, key, [&] { return _builder.addGlobal(type, initial); });
}

GlobalRef ModuleContext::zeroGlobal(std::string const& key)
{
    return remembered(_literalGlobals, key, [&] {
        return _builder.addGlobal(wasm::GlobalType { .type = wasm::I32, .mutability = wasm::Mutability::Var },
                                  [](ExpressionBuilder& initial) { initial.constI32(0); });
    });
}

GlobalRef ModuleContext::countedLiteral(std::string const& text)
{
    return zeroGlobal(std::format("{} {}", CountedText, text));
}

GlobalRef ModuleContext::descriptionGlobal(typedtree::TypeId type)
{
    return zeroGlobal(std::format("description {}", std::to_underlying(type)));
}

GlobalRef ModuleContext::functionGlobal(std::string_view what, FunctionRef code)
{
    return zeroGlobal(std::format("function {} {}", what, std::to_underlying(code)));
}

bool ModuleContext::isProven(typedtree::MarkId mark) const
{
    auto const found = _proofs.find(mark);
    return found != _proofs.end() && found->second == typedtree::MarkState::Proven;
}

TypeRef ModuleContext::runtimeType(std::string_view name)
{
    return remembered(_types, name, [&] { return _runtime.type(_builder, name); });
}

FunctionRef ModuleContext::runtimeFunction(std::string_view name)
{
    return remembered(_functions, name, [&] { return _runtime.function(_builder, name); });
}

TypeRef ModuleContext::threadsType(std::string_view name)
{
    return remembered(_types, name, [&] { return threadsTypes().type(_builder, name); });
}

FunctionRef ModuleContext::threadsFunction(std::string_view name)
{
    return remembered(_functions, name, [&] { return threadsTypes().function(_builder, name); });
}

FunctionRef ModuleContext::buffersFunction(std::string_view name)
{
    // Its names are short, and could be those of others.
    return remembered(
        _functions, std::format("buffers.{}", name), [&] { return buffersTypes().function(_builder, name); });
}

GlobalRef ModuleContext::runtimeGlobal(std::string_view name)
{
    return remembered(_globals, name, [&] { return _runtime.global(_builder, name); });
}

TagRef ModuleContext::runtimeTag(std::string_view name)
{
    return remembered(_tags, name, [&] { return _runtime.tag(_builder, name); });
}

FunctionRef ModuleContext::hostFunction(std::string_view name, wasm::FuncType const& type)
{
    return _builder.importFunction("host", name, _builder.internType(type));
}

GlobalRef ModuleContext::moduleNumber()
{
    return _builder.importGlobal("module", "number", wasm::GlobalType { .type = wasm::I32 });
}

uint32_t ModuleContext::addCommand(CommandDescription command)
{
    _commands.push_back(std::move(command));
    return static_cast<uint32_t>(_commands.size() - 1);
}

uint32_t ModuleContext::addTable(TableDescription table)
{
    _tables.push_back(std::move(table));
    return static_cast<uint32_t>(_tables.size() - 1);
}

void ModuleContext::declare(typedtree::BindingId binding, CallTarget target)
{
    _declared.insert_or_assign(binding, std::move(target));
}

CallTarget const& ModuleContext::function(typedtree::BindingId binding) const
{
    return _declared.at(binding);
}

void ModuleContext::declareValue(typedtree::BindingId binding, Representation const& representation)
{
    auto place = LocalStorage::Place {};
    if (representation.layout != Layout::Nothing)
        place = _builder.addGlobal(wasm::GlobalType { .type = LocalStorage::slotType(representation),
                                                      .mutability = wasm::Mutability::Var },
                                   [&](ExpressionBuilder& initial) {
                                       if (representation.layout == Layout::Counted)
                                           initial.constI32(static_cast<int32_t>(UnsetCounted));
                                       else if (representation.runtimeType == HostNumber)
                                           initial.constI64(UnsetHostNumber);
                                       else
                                           pushDefault(initial, LocalStorage::slotType(representation));
                                   });
    _values.insert_or_assign(binding, LocalStorage { place, representation });
}

void ModuleContext::noteLocal(typedtree::LocalId local,
                              FunctionBuilder const& code,
                              LocalStorage const& storage,
                              std::span<Local const> descriptions)
{
    _boundLocals.push_back(
        { .owner = _owner,
          .local = local,
          .function = code.ref(),
          .place = storage.placeIn(code),
          .runtimeType = storage.representation().runtimeType,
          .descriptions = descriptions | std::views::transform([&](Local it) { return code.indexOf(it); })
                          | std::ranges::to<std::vector>() });
}

LocalStorage const& ModuleContext::value(typedtree::BindingId binding) const
{
    return _values.at(binding);
}

DataRef ModuleContext::literalData(std::string const& text)
{
    return remembered(
        _literalData, text, [&] { return _builder.addData(std::as_bytes(std::span { text })); });
}

GlobalRef ModuleContext::literalGlobal(std::string_view typeName, std::string const& text)
{
    // No type has a space in its name.
    return remembered(_literalGlobals, std::format("{} {}", typeName, text), [&] {
        auto const type = refOrNullTo(runtimeType(typeName));
        return _builder.addGlobal(wasm::GlobalType { .type = type, .mutability = wasm::Mutability::Var },
                                  [&](ExpressionBuilder& initial) { pushDefault(initial, type); });
    });
}

// ---- LocalStorage

LocalStorage::LocalStorage(Place place, Representation const& representation):
    _place { place }, _representation { representation }
{
    if (std::holds_alternative<std::monostate>(place) != (representation.layout == Layout::Nothing))
        throw BuilderMisuse { "a local has a place but no value, or a value but no place" };
}

wasm::ValueType LocalStorage::slotType(Representation const& representation) noexcept
{
    auto type = representation.value;
    if (type.kind == wasm::ValueKind::Ref)
        type.nullable = wasm::Nullable::Yes;
    return type;
}

VariablePlace LocalStorage::placeIn(FunctionBuilder const& code) const
{
    return std::visit(
        core::Overloaded {
            [&](Local local) -> VariablePlace { return InLocal { .local = code.indexOf(local) }; },
            [&](FrameSlot const& slot) -> VariablePlace {
                return InFrame { .local = code.indexOf(slot.frame), .field = slot.field };
            },
            [](auto const&) -> VariablePlace { return std::monostate {}; },
        },
        _place);
}

std::optional<GlobalRef> LocalStorage::global() const noexcept
{
    auto const* const place = std::get_if<GlobalRef>(&_place);
    return place != nullptr ? std::optional { *place } : std::nullopt;
}

std::optional<Local> LocalStorage::local() const noexcept
{
    auto const* const place = std::get_if<Local>(&_place);
    return place != nullptr ? std::optional { *place } : std::nullopt;
}

void LocalStorage::read(FunctionBuilder& code) const
{
    // What slotType() made nullable.
    auto const restoreType = [&] {
        if (slotType(_representation) != _representation.value)
            code.emit(wasm::Opcode::RefAsNonNull);
    };
    std::visit(core::Overloaded {
                   [](std::monostate) {},
                   [&](Local local) { code.emit(wasm::Opcode::LocalGet, local); },
                   [&](FrameSlot const& slot) {
                       code.emit(wasm::Opcode::LocalGet, slot.frame);
                       code.emit(wasm::Opcode::StructGet, slot.type, slot.field);
                       restoreType();
                   },
                   [&](GlobalRef global) {
                       code.emit(wasm::Opcode::GlobalGet, global);
                       restoreType();
                   },
               },
               _place);
}

void LocalStorage::readIsSet(FunctionBuilder& code) const
{
    auto const* const global = std::get_if<GlobalRef>(&_place);
    if (global != nullptr && _representation.layout == Layout::Counted)
    {
        code.emit(wasm::Opcode::GlobalGet, *global);
        code.constI32(static_cast<int32_t>(UnsetCounted));
        code.emit(wasm::Opcode::I32Ne);
        return;
    }
    if (global != nullptr && _representation.runtimeType == HostNumber)
    {
        code.emit(wasm::Opcode::GlobalGet, *global);
        code.constI64(UnsetHostNumber);
        code.emit(wasm::Opcode::I64Ne);
        return;
    }
    if (global == nullptr || _representation.value.kind != wasm::ValueKind::Ref)
        throw BuilderMisuse { "only a global with a reference tells whether it was written" };
    code.emit(wasm::Opcode::GlobalGet, *global);
    code.emit(wasm::Opcode::RefIsNull);
    code.emit(wasm::Opcode::I32Eqz);
}

Lowered LocalStorage::write(FunctionBuilder& code, std::function<Lowered()> const& pushValue) const
{
    if (auto const* const slot = std::get_if<FrameSlot>(&_place))
        code.emit(wasm::Opcode::LocalGet, slot->frame);
    return pushValue().transform([&] {
        std::visit(
            core::Overloaded {
                [](std::monostate) {},
                [&](Local local) { code.emit(wasm::Opcode::LocalSet, local); },
                [&](FrameSlot const& slot) { code.emit(wasm::Opcode::StructSet, slot.type, slot.field); },
                [&](GlobalRef global) { code.emit(wasm::Opcode::GlobalSet, global); },
            },
            _place);
    });
}

// ---- Lowering

Lowering::Lowering(ModuleContext& module,
                   FunctionBuilder& code,
                   Representation const& result,
                   BodyKind kind) noexcept:
    _module { module },
    _code { code },
    _result { result },
    _kind { kind },
    _countdown { module, code },
    _exits { *this }
{
}

typedtree::Expr const& Lowering::expr(typedtree::ExprId id) const
{
    auto const number = std::to_underlying(id);
    return number < FirstInvented ? _module.tree().expr(id) : _invented.at(number - FirstInvented);
}

typedtree::ExprId Lowering::invent(typedtree::Expr expr)
{
    _invented.push_back(std::move(expr));
    return typedtree::ExprId { FirstInvented + static_cast<uint32_t>(_invented.size() - 1) };
}

InstructionRole roleOf(typedtree::ExprKind const& kind) noexcept
{
    using namespace typedtree;
    return std::visit(
        []<typename Node>(Node const&) {
            if constexpr (IsOneOf<Node,
                                  IntExpr,
                                  FloatExpr,
                                  StringExpr,
                                  BoolExpr,
                                  UnitExpr,
                                  LocalExpr,
                                  TopLevelExpr,
                                  ImportExpr,
                                  BuiltinExpr,
                                  LambdaExpr,
                                  SeqExpr>)
                return InstructionRole::Operand;
            // They store what their children compute, or put it together.
            else if constexpr (
                IsOneOf<Node, BlockExpr, LetExpr, LetRecExpr, InitTopLevelExpr, TryWithExpr, TryFinallyExpr>)
                return InstructionRole::Added;
            else
                return InstructionRole::Work;
        },
        kind);
}

Lowered Lowering::lower(typedtree::ExprId id)
{
    if (_module.mode() == ValueMode::Island)
        return lowerForIsland(*this, id);
    if (!_module.isCounted())
        return lower(expr(id));
    releaseAtStart(*this, id);
    auto const outer = std::exchange(_current, id);
    auto lowered = lower(expr(id)).transform([&] { releaseAtEnd(*this, id); });
    _current = outer;
    if (!lowered || !_module.canBeLeftBehind(id))
        return lowered;
    return representationOf(_module, expr(id).type).transform([&](Representation const& representation) {
        hold(id, representation);
    });
}

void Lowering::hold(typedtree::ExprId id, Representation const& representation)
{
    if (representation.layout != Layout::Counted && representation.layout != Layout::Slot)
        return;
    // Its local is used for nothing else, as the value can be in it for long.
    _held.erase(id);
    auto const place =
        _held.emplace(id, std::pair { representation, _code.temporary(representation.value) }).first;
    _code.emit(wasm::Opcode::LocalTee, place->second.second);
}

Lowered lowerCollected(std::size_t kind, Lowering& lowering, typedtree::Expr const& expr)
{
    return collectedRules().at(kind)(lowering, expr);
}

Lowered Lowering::lower(typedtree::Expr const& node)
{
    auto const& rules = _module.isCounted() ? rulesWithCounts() : collectedRules();
    auto const scope = _code.within(node.range, roleOf(node.kind));
    auto const lowerNode = rules.at(node.kind.index());
    if (lowerNode == nullptr)
        return notSupported(typedtree::nodeInfo(node.kind).name, node.range);
    return lowerNode(*this, node).transform_error(placedAt(node.range));
}

Lowered Lowering::lowerAll(std::span<typedtree::ExprId const> ids)
{
    for (auto const id: ids)
        if (auto lowered = lower(id); !lowered)
            return lowered;
    return {};
}

Lowered Lowering::lowerAs(typedtree::ExprId id, Representation const& wanted)
{
    return lower(id)
        .and_then([&] { return representationOf(_module, expr(id).type); })
        .transform([&](Representation const& actual) {
            auto const scope = _code.within(expr(id).range);
            changeRepresentation(_module, _code, actual, wanted);
        })
        .transform_error(placedAt(expr(id).range));
}

void Lowering::bind(typedtree::LocalId local, LocalStorage const& storage)
{
    _locals.insert_or_assign(local, storage);
    _module.noteLocal(local, _code, storage, _descriptions);
}

LocalStorage const& Lowering::declareLocal(typedtree::LocalId local,
                                           std::string_view name,
                                           Representation const& representation)
{
    if (auto const known = _locals.find(local); known != _locals.end())
        return known->second;
    auto place = LocalStorage::Place {};
    if (representation.layout != Layout::Nothing)
        place = _code.local(representation.value, name);
    bind(local, LocalStorage { place, representation });
    return storageOf(local);
}

LocalStorage const& Lowering::storageOf(typedtree::LocalId local) const
{
    return _locals.at(local);
}

void Lowering::call(FunctionRef function, typedtree::CallPosition position)
{
    if (position == typedtree::CallPosition::Tail)
        _countdown.leave([&] { _code.emit(wasm::Opcode::ReturnCall, function); });
    else
        _countdown.call([&] { _code.emit(wasm::Opcode::Call, function); });
}

Lowered Lowering::lowerLoopBody(LoopLabels const& labels, typedtree::ExprId body)
{
    return lowerLoopBody(labels, [&] { return lower(body); });
}

Lowered Lowering::lowerLoopBody(LoopLabels const& labels, std::function<Lowered()> const& writeBody)
{
    auto const to = [this](Label label) {
        return _exits.target([this, label] { _code.branch(label); });
    };
    _loops.push_back({ .end = to(labels.end), .next = to(labels.next) });
    auto lowered = writeBody();
    _loops.pop_back();
    return lowered;
}

LoopTargets const& Lowering::innermostLoop() const
{
    if (_loops.empty())
        throw BuilderMisuse { "a break or continue is in no loop" };
    return _loops.back();
}

std::optional<typedtree::MarkId> Lowering::openMark(typedtree::Expr const& expr,
                                                    typedtree::MarkKind kind) const
{
    if (!typedtree::isComputed(kind))
        return std::nullopt;
    if (isRedirected(kind))
        return typedtree::MarkId {};
    auto const mark = std::ranges::find(
        expr.marks, kind, [&](typedtree::MarkId id) { return _module.tree().mark(id).kind; });
    if (mark == expr.marks.end())
        throw BuilderMisuse { std::format("a node lacks its mark {}", typedtree::toString(kind)) };
    return _module.isProven(*mark) ? std::nullopt : std::optional { *mark };
}

Lowered Lowering::redirectChecks(std::span<typedtree::MarkKind const> kinds,
                                 std::function<void()> instead,
                                 std::function<Lowered()> const& body)
{
    _redirection = Redirection { .kinds = kinds, .instead = std::move(instead) };
    auto lowered = body();
    _redirection.reset();
    return lowered;
}

void Lowering::fail(typedtree::MarkId mark)
{
    _code.emit(wasm::Opcode::GlobalGet, _module.moduleNumber());
    _code.constI32(static_cast<int32_t>(std::to_underlying(mark)));
    _countdown.leave([&] { _code.emit(wasm::Opcode::Throw, _module.runtimeTag("failure")); });
}

} // namespace endo::codegen
