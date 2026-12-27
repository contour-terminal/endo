// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <iterator>
#include <ranges>
#include <span>

#include <codegen/FunctionBuilder.hpp>
#include <isoline/binary/ByteReader.hpp>

namespace endo::codegen
{

namespace
{
    /// An instruction for memory, and what it aligns to.
    struct MemoryAccess
    {
        wasm::Opcode opcode;
        uint32_t alignment; ///< The logarithm of the number of bytes.
    };

    constexpr auto MemoryAccesses = std::to_array<MemoryAccess>({
        { .opcode = wasm::Opcode::I32Load, .alignment = 2 },
        { .opcode = wasm::Opcode::I64Load, .alignment = 3 },
        { .opcode = wasm::Opcode::I64Load8S, .alignment = 0 },
        { .opcode = wasm::Opcode::I64Load8U, .alignment = 0 },
        { .opcode = wasm::Opcode::I64Load16S, .alignment = 1 },
        { .opcode = wasm::Opcode::I64Load16U, .alignment = 1 },
        { .opcode = wasm::Opcode::I64Load32S, .alignment = 2 },
        { .opcode = wasm::Opcode::I64Load32U, .alignment = 2 },
        { .opcode = wasm::Opcode::I32Store, .alignment = 2 },
        { .opcode = wasm::Opcode::I64Store, .alignment = 3 },
        { .opcode = wasm::Opcode::I64Store8, .alignment = 0 },
        { .opcode = wasm::Opcode::I64Store16, .alignment = 1 },
        { .opcode = wasm::Opcode::I64Store32, .alignment = 2 },
    });

    /// Checks that @p opcode is followed by what @p expected says, as far as the binary format goes.
    /// @param opcode The instruction.
    /// @param expected What it has to take.
    /// @param given What the caller gave, for the message.
    void requireImmediate(wasm::Opcode opcode, wasm::ImmediateKind expected, std::string_view given)
    {
        auto const& info = wasm::opcodeInfo(opcode);
        if (info.immediate != expected)
            throw BuilderMisuse { std::format("{} cannot be emitted with {}", info.text, given) };
    }

    /// Checks that @p type, which @p opcode is to be emitted with, is a reference type.
    void requireReference(wasm::Opcode opcode, wasm::ValueType const& type)
    {
        if (type.kind != wasm::ValueKind::Ref)
            throw BuilderMisuse { std::format("{} cannot be emitted with a type that is no reference",
                                              wasm::opcodeInfo(opcode).text) };
    }

    /// The index a side table's next entry gets.
    template <typename Entry>
    uint32_t nextIndex(std::vector<Entry> const& entries)
    {
        return static_cast<uint32_t>(entries.size());
    }
} // namespace

void detail::requireUtf8(std::string_view name)
{
    if (!wasm::isValidUtf8(std::as_bytes(std::span { name })))
        throw BuilderMisuse { "a name is not valid UTF-8" };
}

// ---- RangeScope and Temporary

RangeScope::RangeScope(ExpressionBuilder& builder,
                       typedtree::SourceRange range,
                       InstructionRole role) noexcept:
    _builder { builder },
    _previous { std::exchange(builder._range, range) },
    _previousRole { std::exchange(builder._role, role) }
{
}

RangeScope::~RangeScope()
{
    _builder._range = _previous;
    _builder._role = _previousRole;
}

Temporary::~Temporary()
{
    if (_function != nullptr)
    {
        _function->_loans.erase(_local._index);
        _function->_freeLocals[_type].push_back(_local._index);
    }
}

// ---- ExpressionBuilder

namespace
{
    /// Whether an instruction only opens, divides or closes a block.
    bool isFrame(wasm::Opcode opcode) noexcept
    {
        using enum wasm::Opcode;
        return std::ranges::contains(std::array { Block, Loop, TryTable, Else, End }, opcode);
    }

    /// Whether an instruction calls a function.
    bool isCall(wasm::Opcode opcode) noexcept
    {
        using enum wasm::Opcode;
        return std::ranges::contains(std::array { Call, CallRef, ReturnCall, ReturnCallRef }, opcode);
    }
} // namespace

void ExpressionBuilder::append(wasm::Instruction const& instruction)
{
    if (_stage == Stage::Ended)
        throw BuilderMisuse { std::format("{} was emitted after finish()",
                                          wasm::opcodeInfo(instruction.opcode).text) };
    auto const role = _isAddedOnly || isFrame(instruction.opcode) ? InstructionRole::Added : _role;
    checkBefore(instruction.opcode, role);
    store(instruction, role);
}

void ExpressionBuilder::store(wasm::Instruction const& instruction, InstructionRole role)
{
    _instructions.push_back(instruction);
    _ranges.push_back(_range);
    _roles.push_back(role);
}

void ExpressionBuilder::checkBefore(wasm::Opcode opcode, InstructionRole role)
{
    if (!_check)
        return;
    // With its role the line begins with the check, so that a program that stops there has not passed it.
    if (role != InstructionRole::Added && _begunLines.emplace(_range.line, role).second)
        storeCheck(*_check, role);
    else if ((role == InstructionRole::Work && isCall(opcode))
             || (opcode == wasm::Opcode::Return && !_begunLines.empty()))
        storeCheck(*_check, InstructionRole::Added);
}

void ExpressionBuilder::storeCheck(EndCheck const& check, InstructionRole role)
{
    using enum wasm::Opcode;
    store({ .opcode = GlobalGet, .a = std::to_underlying(check.isWanted) }, role);
    // Its `end` is the second one behind it.
    auto const end = static_cast<uint32_t>(_instructions.size()) + 2;
    store({ .opcode = If, .endIndex = end, .elseIndex = end }, InstructionRole::Added);
    store({ .opcode = Call, .a = std::to_underlying(check.ask) }, InstructionRole::Added);
    store({ .opcode = End }, InstructionRole::Added);
}

std::vector<wasm::Instruction> ExpressionBuilder::takeInstructions()
{
    // The end returns as well.
    checkBefore(wasm::Opcode::Return, InstructionRole::Added);
    append({ .opcode = wasm::Opcode::End });
    _stage = Stage::Ended;
    return std::move(_instructions);
}

void ExpressionBuilder::emit(wasm::Opcode opcode)
{
    requireImmediate(opcode, wasm::ImmediateKind::None, "nothing");
    if (opcode == wasm::Opcode::End || opcode == wasm::Opcode::Else)
        throw BuilderMisuse { std::format("{} cannot be emitted: the constructs write it",
                                          wasm::opcodeInfo(opcode).text) };
    append({ .opcode = opcode });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, FunctionRef function)
{
    requireImmediate(opcode, wasm::ImmediateKind::FunctionIndex, "a function");
    append({ .opcode = opcode, .a = std::to_underlying(function) });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, GlobalRef global)
{
    requireImmediate(opcode, wasm::ImmediateKind::GlobalIndex, "a global");
    append({ .opcode = opcode, .a = std::to_underlying(global) });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, TagRef tag)
{
    requireImmediate(opcode, wasm::ImmediateKind::TagIndex, "a tag");
    append({ .opcode = opcode, .a = std::to_underlying(tag) });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, TypeRef type)
{
    requireImmediate(opcode, wasm::ImmediateKind::TypeIndex, "a type");
    append({ .opcode = opcode, .a = std::to_underlying(type) });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, TypeRef type, uint32_t number)
{
    if (wasm::opcodeInfo(opcode).immediate != wasm::ImmediateKind::TypeLength)
        requireImmediate(opcode, wasm::ImmediateKind::TypeField, "a type and a number");
    append({ .opcode = opcode, .a = std::to_underlying(type), .b = number });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, TypeRef destination, TypeRef source)
{
    requireImmediate(opcode, wasm::ImmediateKind::TypeType, "two types");
    append({ .opcode = opcode, .a = std::to_underlying(destination), .b = std::to_underlying(source) });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, TypeRef type, DataRef data)
{
    requireImmediate(opcode, wasm::ImmediateKind::TypeData, "a type and a data segment");
    append({ .opcode = opcode, .a = std::to_underlying(type), .b = std::to_underlying(data) });
}

void ExpressionBuilder::emit(wasm::Opcode opcode, wasm::ValueType type)
{
    requireReference(opcode, type);
    if (type.nullable == wasm::Nullable::No)
        requireImmediate(opcode, wasm::ImmediateKind::HeapTypeNonNull, "a reference type without null");
    else if (opcode != wasm::Opcode::RefNull)
        requireImmediate(opcode, wasm::ImmediateKind::HeapTypeNullable, "a reference type with null");
    append({ .opcode = opcode, .type = type });
}

void ExpressionBuilder::constI32(int32_t value)
{
    append({ .opcode = wasm::Opcode::I32Const, .c = std::bit_cast<uint32_t>(value) });
}

void ExpressionBuilder::constI64(int64_t value)
{
    append({ .opcode = wasm::Opcode::I64Const, .c = std::bit_cast<uint64_t>(value) });
}

void ExpressionBuilder::constF32(float value)
{
    append({ .opcode = wasm::Opcode::F32Const, .c = std::bit_cast<uint32_t>(value) });
}

void ExpressionBuilder::emitCallOfTable(wasm::Opcode opcode, TypeRef type)
{
    requireImmediate(opcode, wasm::ImmediateKind::CallIndirect, "a type and a table");
    append({ .opcode = opcode, .a = std::to_underlying(type), .b = 0 });
}

void ExpressionBuilder::emitAccess(wasm::Opcode opcode, uint32_t offset)
{
    auto const rows = std::span { MemoryAccesses };
    auto const row = std::ranges::find(rows, opcode, &MemoryAccess::opcode);
    if (row == rows.end())
        throw BuilderMisuse { "an instruction for memory was expected" };
    append(wasm::Instruction { .opcode = opcode, .a = row->alignment, .c = offset });
}

void ExpressionBuilder::constF64(double value)
{
    append({ .opcode = wasm::Opcode::F64Const, .c = std::bit_cast<uint64_t>(value) });
}

// ---- FunctionBuilder

FunctionBuilder::FunctionBuilder(FunctionRef self,
                                 TypeRef type,
                                 wasm::FuncType const& signature,
                                 std::string_view name,
                                 std::optional<EndCheck> check):
    _self { self },
    _type { type },
    _parameterCount { static_cast<uint32_t>(signature.params.size()) },
    _resultCount { signature.results.size() },
    _name { name }
{
    detail::requireUtf8(name);
    if (check)
        checkWith(*check);
}

void FunctionBuilder::leaveEmpty()
{
    if (_resultCount != 0)
        throw BuilderMisuse { std::format("{} has results, so its body cannot be empty", described()) };
    _emptiness = Emptiness::Intended;
}

Local FunctionBuilder::parameter(uint32_t index) const
{
    if (index >= _parameterCount)
        throw BuilderMisuse { std::format("{} has no parameter {}", described(), index) };
    return Local { *this, index };
}

Local FunctionBuilder::local(wasm::ValueType type, std::string_view name)
{
    if (_runs.empty() || _runs.back().type != type)
        _runs.push_back(wasm::LocalRun { .count = 0, .type = type });
    ++_runs.back().count;
    auto const added = Local { *this, _parameterCount + _localCount };
    ++_localCount;
    setName(added, name);
    return added;
}

Temporary FunctionBuilder::temporary(wasm::ValueType type)
{
    auto& free = _freeLocals[type];
    if (free.empty())
        free.push_back(local(type)._index);
    auto const index = free.back();
    free.pop_back();
    auto const loan = ++_loanCount;
    _loans.emplace(index, loan);
    return Temporary { *this, Local { *this, index, loan }, type };
}

void FunctionBuilder::setName(Local local, std::string_view name)
{
    detail::requireUtf8(name);
    auto const index = indexOf(local);
    if (local._loan != Local::NotLent)
        throw BuilderMisuse { std::format("{} was to name a temporary local", described()) };
    if (name.empty())
        _localNames.erase(index);
    else
        _localNames.insert_or_assign(index, std::string { name });
}

std::vector<wasm::NameAssoc> FunctionBuilder::localNames() const
{
    return _localNames | std::views::transform([](auto const& entry) {
               return wasm::NameAssoc { .index = entry.first, .name = entry.second };
           })
           | std::ranges::to<std::vector>();
}

void FunctionBuilder::emit(wasm::Opcode opcode, Local local)
{
    requireImmediate(opcode, wasm::ImmediateKind::LocalIndex, "a local");
    append({ .opcode = opcode, .a = indexOf(local) });
}

void FunctionBuilder::emit(wasm::Opcode opcode, Label target)
{
    requireImmediate(opcode, wasm::ImmediateKind::LabelIndex, "a label");
    append({ .opcode = opcode, .a = depthOf(target) });
}

void FunctionBuilder::emit(wasm::Opcode opcode, Label target, wasm::ValueType from, wasm::ValueType to)
{
    requireImmediate(opcode, wasm::ImmediateKind::CastBranch, "a label and two types");
    requireReference(opcode, from);
    requireReference(opcode, to);
    auto instruction = wasm::Instruction { .opcode = opcode, .a = depthOf(target), .type = to };
    instruction.packCastSource(from);
    append(instruction);
}

void FunctionBuilder::select(wasm::ValueType type)
{
    append({ .opcode = wasm::Opcode::SelectTyped, .a = nextIndex(_selectTypes), .b = 1 });
    _selectTypes.push_back(type);
}

void FunctionBuilder::branchTable(std::span<Label const> targets, Label otherwise)
{
    auto const first = nextIndex(_brTableLabels);
    std::ranges::transform(
        targets, std::back_inserter(_brTableLabels), [&](Label target) { return depthOf(target); });
    _brTableLabels.push_back(depthOf(otherwise));
    append({ .opcode = wasm::Opcode::BrTable, .a = first, .b = nextIndex(_brTableLabels) - first });
}

Label FunctionBuilder::open(wasm::Opcode opcode, BlockShape shape)
{
    return openWith({ .opcode = opcode }, shape);
}

Label FunctionBuilder::openTryTable(BlockShape shape, std::vector<Handler> const& handlers)
{
    auto const first = nextIndex(_catchClauses);
    // The targets are counted from outside the try_table, so before it is opened.
    std::ranges::transform(handlers, std::back_inserter(_catchClauses), [&](Handler const& handler) {
        return wasm::CatchClause { .kind = handler.kind,
                                   .tag = std::to_underlying(handler.tag.value_or(TagRef {})),
                                   .label = depthOf(handler.target) };
    });
    return openWith({ .opcode = wasm::Opcode::TryTable, .b = nextIndex(_catchClauses) - first, .c = first },
                    shape);
}

Label FunctionBuilder::openWith(wasm::Instruction instruction, BlockShape shape)
{
    auto const& type = shape.type();
    instruction.blockKind = type.kind;
    instruction.type = type.value;
    instruction.a = type.typeIndex;
    append(instruction);
    // Something can have been put in front of it.
    auto const opener = static_cast<uint32_t>(instructions().size()) - 1;
    auto const number = _constructCount++;
    _open.push_back(Construct { .number = number, .opener = opener, .elseIndex = std::nullopt });
    return Label { *this, number };
}

void FunctionBuilder::startElse()
{
    _open.back().elseIndex = static_cast<uint32_t>(instructions().size());
    append({ .opcode = wasm::Opcode::Else });
}

void FunctionBuilder::close()
{
    auto const construct = _open.back();
    _open.pop_back();
    auto const end = static_cast<uint32_t>(instructions().size());
    append({ .opcode = wasm::Opcode::End });

    auto& opener = instructions()[construct.opener];
    opener.endIndex = end;
    if (opener.opcode == wasm::Opcode::If)
        opener.elseIndex = construct.elseIndex.value_or(end);
    if (construct.elseIndex)
        instructions()[*construct.elseIndex].endIndex = end;
}

void FunctionBuilder::closeFailed()
{
    _completeness = Completeness::Incomplete;
    close();
}

uint32_t FunctionBuilder::depthOf(Label label) const
{
    if (label._function != this)
        throw BuilderMisuse { std::format("{} was given a label of another function", described()) };
    // Innermost first: the position in this order is the depth.
    auto const outwards = _open | std::views::reverse;
    auto const found = std::ranges::find(outwards, label._construct, &Construct::number);
    if (found == outwards.end())
        throw BuilderMisuse { std::format("{} was given a label outside its construct", described()) };
    return static_cast<uint32_t>(std::ranges::distance(outwards.begin(), found));
}

std::string FunctionBuilder::described() const
{
    return _name.empty() ? std::string { "a function without a name" } : _name;
}

void FunctionBuilder::requireComplete() const
{
    if (!_open.empty())
        throw BuilderMisuse { std::format("finish() was called while a construct of {} is still open",
                                          described()) };
    if (_completeness == Completeness::Incomplete)
        throw BuilderMisuse { std::format("a body of {} reported an error, so code is missing",
                                          described()) };
    if (_emptiness == Emptiness::Unintended && ranges().empty())
        throw BuilderMisuse { std::format("{} has no body; leaveEmpty() is for one that needs none",
                                          described()) };
    if (_emptiness == Emptiness::Intended && !ranges().empty())
        throw BuilderMisuse { std::format("{} was to stay empty but has a body", described()) };
}

uint32_t FunctionBuilder::indexOf(Local local) const
{
    if (local._function != this)
        throw BuilderMisuse { std::format("{} was given a local of another function", described()) };
    auto const loan = _loans.find(local._index);
    if (local._loan != (loan != _loans.end() ? loan->second : Local::NotLent))
        throw BuilderMisuse { std::format("{} was given a temporary local that was handed back",
                                          described()) };
    return local._index;
}

wasm::Function FunctionBuilder::finish()
{
    auto function = wasm::Function {};
    function.typeIndex = std::to_underlying(_type);
    function.locals = _runs;
    function.localCount = _localCount;
    function.body = takeInstructions();
    function.brTableLabels = std::move(_brTableLabels);
    function.selectTypes = std::move(_selectTypes);
    function.catchClauses = std::move(_catchClauses);
    return function;
}

} // namespace endo::codegen
