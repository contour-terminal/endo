// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <list>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <codegen/FunctionBuilder.hpp>
#include <codegen/ModuleBuilder.hpp>
#include <codegen/RuntimeTypes.hpp>
#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Types.hpp>
#include <runtime/RuntimeModule.hpp>
#include <runtime/TestEngine.hpp>
#include <typedtree/Tree.hpp>

namespace api = isoline::api;

using namespace endo::codegen;

using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::MessageMatches;
using endo::typedtree::SourceRange;
using wasm::I32;
using wasm::I64;
using wasm::Opcode;

namespace
{

/// A store with an engine of its own, into which a test loads the modules it built.
class Machine
{
  public:
    /// Creates the store.
    /// @param engine The kind of engine.
    explicit Machine(api::ExecutionEngine engine): _engine { endo::runtime::testing::configFor(engine) }
    {
        REQUIRE(_engine.prepareThread().has_value());
        // As in RuntimeModule_test.cpp: the main thread of a Windows program has a small stack.
        auto options = api::StoreOptions {};
        options.stackFit = api::StackFit::FitToThisThread;
        auto store = api::Store::create(_engine, _allocator, options);
        REQUIRE(store.has_value());
        _store = std::move(*store);
        endo::runtime::testing::defineUnexpected(_imports, { "poll" });
        _imports.define("host",
                        "poll",
                        api::FuncType { .params = { I32 }, .results = { I32 } },
                        api::makeTypedHostFunction<int32_t(int32_t)>([](int32_t) noexcept { return 0; }));
    }

    Machine(Machine const&) = delete;
    Machine& operator=(Machine const&) = delete;
    Machine(Machine&&) = delete;
    Machine& operator=(Machine&&) = delete;
    ~Machine() = default;

    /// Loads a module, which may import from those loaded before. Skips the test where the engine cannot run.
    /// @param name What later modules import it as.
    /// @param bytes The module.
    void load(std::string const& name, std::span<std::byte const> bytes)
    {
        auto const module = endo::runtime::testing::loadOrSkip(_engine, bytes);
        auto instance = _store->instantiate(module, _imports);
        REQUIRE(instance.has_value());
        auto const& loaded = _instances.emplace_back(std::move(*instance));
        for (auto const& exported: module.exports())
            _imports.define(name, std::string { exported.name }, loaded, exported.name);
    }

    /// Finishes and loads a module.
    /// @param name What later modules import it as.
    /// @param module The module under construction.
    void load(std::string const& name, ModuleBuilder& module)
    {
        load(name, wasm::encodeModule(module.finish()));
    }

    /// Calls a function of the module loaded last.
    /// @param name What it is exported as.
    /// @param arguments The arguments.
    /// @return Its result.
    template <typename... Arguments>
    [[nodiscard]] int32_t call(std::string_view name, Arguments... arguments)
    {
        auto const function = _instances.back().template typed<int32_t(Arguments...)>(name);
        REQUIRE(function.has_value());
        auto const result = function->call(*_store, arguments...);
        REQUIRE(result.has_value());
        return *result;
    }

  private:
    api::Engine _engine;
    api::HeapMemoryAllocator _allocator;
    std::unique_ptr<api::Store> _store;
    api::Imports _imports;
    std::list<api::Instance> _instances;
};

/// Runs the rest of the test once on each engine.
/// @return The kind of engine.
api::ExecutionEngine eachEngine()
{
    return GENERATE(api::ExecutionEngine::Interpreter, api::ExecutionEngine::Compiled);
}

/// A function type with @p count `i32` parameters and one `i32` result.
wasm::FuncType numbersToNumber(std::size_t count)
{
    return wasm::FuncType { .params = std::vector(count, I32), .results = { I32 } };
}

/// The list cell `(struct (field i32) (field (ref null $cell)))` with its companion, a struct that refers to
/// it: a recursion group of two.
/// @return Cell and companion.
std::array<wasm::SubType, 2> cellGroup()
{
    auto const field = [](wasm::ValueType type) {
        return wasm::FieldType { .storage = { .packed = wasm::PackedType::None, .value = type },
                                 .mutability = wasm::Mutability::Const };
    };
    return {
        wasm::SubType {
            .composite = wasm::StructType { .fields = { field(I32), field(refOrNullTo(groupMember(0))) } } },
        wasm::SubType { .composite = wasm::StructType { .fields = { field(refTo(groupMember(0))) } } },
    };
}

/// Exports a function that sums up the odd numbers from its parameter down to 1.
void addOddSum(ModuleBuilder& module, std::string_view name = "f")
{
    auto& f = module.addFunction(module.internType(numbersToNumber(1)), "oddSum");
    module.exportAs(name, f.ref());
    auto const n = f.parameter(0);
    f.setName(n, "n");
    auto const sum = f.local(I32, "sum");
    auto const decrement = [&] {
        f.emit(Opcode::LocalGet, n);
        f.constI32(1);
        f.emit(Opcode::I32Sub);
        f.emit(Opcode::LocalTee, n);
    };
    f.loop({}, [&](Label next) {
        f.block({}, [&](Label even) {
            f.emit(Opcode::LocalGet, n);
            f.constI32(1);
            f.emit(Opcode::I32And);
            f.emit(Opcode::I32Eqz);
            f.branchIf(even);
            f.emit(Opcode::LocalGet, sum);
            f.emit(Opcode::LocalGet, n);
            f.emit(Opcode::I32Add);
            f.emit(Opcode::LocalSet, sum);
            decrement();
            f.branchIf(next);
            f.emit(Opcode::LocalGet, sum);
            f.emit(Opcode::Return);
        });
        decrement();
        f.branch(next);
    });
    f.emit(Opcode::Unreachable);
}

/// Exports a function that throws its parameter if it is not 0 and catches it again. Returns 100 if nothing
/// was thrown, by a branch out of the `try_table`; else the number thrown plus 1.
void addThrowAndCatch(ModuleBuilder& module, std::string_view name = "f")
{
    auto const tag = module.addTag(module.internType(wasm::FuncType { .params = { I32 }, .results = {} }));
    auto& f = module.addFunction(module.internType(numbersToNumber(1)));
    module.exportAs(name, f.ref());
    f.block(I32, [&](Label done) {
        f.block(I32, [&](Label caught) {
            f.tryTable({}, { catchTag(tag, caught) }, [&] {
                f.constI32(100);
                f.emit(Opcode::LocalGet, f.parameter(0));
                f.emit(Opcode::I32Eqz);
                f.branchIf(done);
                f.emit(Opcode::Drop);
                f.emit(Opcode::LocalGet, f.parameter(0));
                f.emit(Opcode::Throw, tag);
            });
            f.emit(Opcode::Unreachable);
        });
        f.constI32(1);
        f.emit(Opcode::I32Add);
    });
}

/// Exports a function that returns 10, 20 or 30 for the parameters 0, 1 and any other, with 1 added if it is
/// above 1 or 2 if not.
void addChoices(ModuleBuilder& module, std::string_view name = "f")
{
    auto& f = module.addFunction(module.internType(numbersToNumber(1)));
    module.exportAs(name, f.ref());
    auto const n = f.parameter(0);
    auto const result = f.local(I32);
    auto const set = [&](int32_t value) {
        f.constI32(value);
        f.emit(Opcode::LocalSet, result);
    };
    f.block({}, [&](Label done) {
        f.block({}, [&](Label otherwise) {
            f.block({}, [&](Label one) {
                f.block({}, [&](Label zero) {
                    f.emit(Opcode::LocalGet, n);
                    f.branchTable(std::array { zero, one }, otherwise);
                });
                set(10);
                f.branch(done);
            });
            set(20);
            f.branch(done);
        });
        set(30);
    });
    f.emit(Opcode::LocalGet, n);
    f.constI32(1);
    f.emit(Opcode::I32GtS);
    f.ifElse(I32, [&] { f.constI32(1); }, [&] { f.constI32(2); });
    f.emit(Opcode::LocalGet, result);
    f.emit(Opcode::I32Add);
}

/// What names the functions and locals of @p module have in its name section.
wasm::NameSection namesOf(wasm::Module const& module)
{
    auto const section = std::ranges::find(module.customs, wasm::NameSectionName, &wasm::CustomSection::name);
    REQUIRE(section != module.customs.end());
    auto names = wasm::decodeNameSection(section->bytes);
    REQUIRE(names.has_value());
    return *std::move(names);
}

/// Checks that @p action throws BuilderMisuse with a message that contains @p part.
void throwsMisuse(auto const& action, std::string const& part)
{
    CHECK_THROWS_MATCHES(action(), BuilderMisuse, MessageMatches(ContainsSubstring(part)));
}

/// An array type with elements of @p storage that can be set.
wasm::SubType arrayOf(wasm::StorageType storage)
{
    return wasm::SubType { .composite = wasm::ArrayType {
                               .element = { .storage = storage, .mutability = wasm::Mutability::Var } } };
}

} // namespace

TEST_CASE("Builder.loop_with_nested_block")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    addOddSum(module);
    machine.load("m", module);
    CHECK(machine.call("f", int32_t { 10 }) == 25);
    CHECK(machine.call("f", int32_t { 1 }) == 1);
}

TEST_CASE("Builder.branch_out_of_try_table")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    addThrowAndCatch(module);
    machine.load("m", module);
    CHECK(machine.call("f", int32_t { 0 }) == 100);
    CHECK(machine.call("f", int32_t { 41 }) == 42);
}

TEST_CASE("Builder.every_kind_of_handler")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const payload = module.internType(wasm::FuncType { .params = { I32 }, .results = {} });
    auto const known = module.addTag(payload);
    auto const other = module.addTag(payload);
    auto const payloadAndException =
        module.internType(wasm::FuncType { .params = {}, .results = { I32, wasm::ExnRef } });

    /// Exports a function that throws 5 with the tag its parameter chooses, `known` for 1. What the first
    /// `try_table` catches with its exception is thrown on into the second.
    auto& f = module.addFunction(module.internType(numbersToNumber(1)));
    module.exportAs("f", f.ref());
    auto const throwChosen = [&] {
        f.constI32(5);
        f.emit(Opcode::LocalGet, f.parameter(0));
        f.ifElse(payload, [&] { f.emit(Opcode::Throw, known); }, [&] { f.emit(Opcode::Throw, other); });
    };
    f.block({}, [&](Label anything) {
        f.block(I32, [&](Label number) {
            f.tryTable({}, { catchTag(known, number), catchAll(anything) }, [&] {
                f.block(wasm::ExnRef, [&](Label unknown) {
                    f.block(payloadAndException, [&](Label both) {
                        f.tryTable({}, { catchTagRef(known, both), catchAllRef(unknown) }, throwChosen);
                        f.emit(Opcode::Unreachable);
                    });
                    f.emit(Opcode::ThrowRef);
                });
                f.emit(Opcode::ThrowRef);
            });
            f.emit(Opcode::Unreachable);
        });
        f.emit(Opcode::Return);
    });
    f.constI32(-1);

    machine.load("m", module);
    CHECK(machine.call("f", int32_t { 1 }) == 5);
    CHECK(machine.call("f", int32_t { 0 }) == -1);
}

TEST_CASE("Builder.branch_table_and_if")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    addChoices(module);
    machine.load("m", module);
    CHECK(machine.call("f", int32_t { 0 }) == 12);
    CHECK(machine.call("f", int32_t { 1 }) == 22);
    CHECK(machine.call("f", int32_t { 2 }) == 31);
    CHECK(machine.call("f", int32_t { 9 }) == 31);
}

TEST_CASE("Builder.branches_on_references")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const cell = module.internGroup(cellGroup()).at(0);
    constexpr auto Eq = wasm::ValueType { .kind = wasm::ValueKind::Ref,
                                          .nullable = wasm::Nullable::Yes,
                                          .heap = { .kind = wasm::AbstractHeapType::Eq } };
    /// Exports a function that takes a number: for 0 it looks at null, for others at a cell with that number.
    /// It returns the cell's number, or -1.
    auto& f = module.addFunction(module.internType(numbersToNumber(1)));
    module.exportAs("f", f.ref());
    f.block(refTo(cell), [&](Label isCell) {
        f.emit(Opcode::LocalGet, f.parameter(0));
        f.emit(Opcode::RefNull, refOrNullTo(cell));
        f.emit(Opcode::StructNew, cell);
        f.emit(Opcode::RefNull, Eq);
        f.emit(Opcode::LocalGet, f.parameter(0));
        f.select(Eq);
        f.emit(Opcode::BrOnCast, isCell, Eq, refTo(cell));
        f.emit(Opcode::Drop);
        f.constI32(-1);
        f.emit(Opcode::Return);
    });
    f.emit(Opcode::StructGet, cell, 0);

    machine.load("m", module);
    CHECK(machine.call("f", int32_t { 7 }) == 7);
    CHECK(machine.call("f", int32_t { 0 }) == -1);
}

TEST_CASE("Builder.side_data_is_what_the_decoder_finds")
{
    auto module = ModuleBuilder {};
    addOddSum(module, "oddSum");
    addThrowAndCatch(module, "throwAndCatch");
    addChoices(module, "choices");
    auto const built = module.finish();
    auto const decoded = wasm::decodeModule(wasm::encodeModule(built), isoline::FeatureSet::wasm3());
    REQUIRE(decoded.has_value());
    REQUIRE(built.code.size() == 3);
    REQUIRE(decoded->code.size() == 3);
    for (auto const [ours, theirs]: std::views::zip(built.code, decoded->code))
    {
        CHECK(std::ranges::equal(
            ours.body, theirs.body, {}, &wasm::Instruction::endIndex, &wasm::Instruction::endIndex));
        CHECK(std::ranges::equal(
            ours.body, theirs.body, {}, &wasm::Instruction::elseIndex, &wasm::Instruction::elseIndex));
        CHECK(ours.localCount == theirs.localCount);
        CHECK(ours.brTableLabels == theirs.brTableLabels);
        CHECK(ours.catchClauses == theirs.catchClauses);
    }
}

TEST_CASE("Builder.interns_types")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const type = module.internType(numbersToNumber(2));
    CHECK(module.internType(numbersToNumber(2)) == type);
    CHECK(module.internType(numbersToNumber(1)) != type);
    auto const cells = module.internGroup(cellGroup());
    REQUIRE(cells.size() == 2);
    CHECK(cells[0] != cells[1]);
    CHECK(module.internGroup(cellGroup()) == cells);

    auto& f = module.addFunction(type);
    module.exportAs("f", f.ref());
    f.emit(Opcode::LocalGet, f.parameter(0));
    f.emit(Opcode::LocalGet, f.parameter(1));
    f.emit(Opcode::I32Sub);

    auto const built = module.finish();
    CHECK(built.types.size() == 4);
    CHECK(built.recursionGroups.size() == 3);
    machine.load("m", wasm::encodeModule(built));
    CHECK(machine.call("f", int32_t { 5 }, int32_t { 3 }) == 2);
}

TEST_CASE("Builder.instructions_have_the_range_set_last")
{
    constexpr auto First = SourceRange { .line = 1, .column = 2, .endLine = 3, .endColumn = 4 };
    constexpr auto Second = SourceRange { .line = 5, .column = 6, .endLine = 7, .endColumn = 8 };
    constexpr auto Third = SourceRange { .line = 9, .column = 1, .endLine = 9, .endColumn = 2 };

    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto& f = module.addFunction(module.internType(numbersToNumber(0)));
    module.exportAs("f", f.ref());
    f.constI32(1);
    f.at(First);
    f.constI32(2);
    {
        auto const scope = f.within(Second);
        f.emit(Opcode::I32Add);
        f.at(Third);
        f.constI32(3);
    }
    f.emit(Opcode::I32Add);
    f.block({}, [&] {
        f.at(Second);
        f.emit(Opcode::Nop);
    });

    auto const built = module.finish();
    auto const expected =
        std::vector { SourceRange {}, First, Second, Third, First, First, Second, Second, Second };
    CHECK(std::ranges::equal(f.ranges(), expected));
    REQUIRE(built.code.size() == 1);
    CHECK(built.code[0].body.size() == expected.size());
    machine.load("m", wasm::encodeModule(built));
    CHECK(machine.call("f") == 6);
}

TEST_CASE("Builder.cell_passes_between_modules")
{
    auto machine = Machine { eachEngine() };

    auto producer = ModuleBuilder {};
    auto const made = producer.internGroup(cellGroup()).at(0);
    auto& make = producer.addFunction(
        producer.internType(wasm::FuncType { .params = {}, .results = { refTo(made) } }));
    producer.exportAs("make", make.ref());
    make.constI32(40);
    make.constI32(2);
    make.emit(Opcode::RefNull, refOrNullTo(made));
    make.emit(Opcode::StructNew, made);
    make.emit(Opcode::StructNew, made);
    machine.load("producer", producer);

    // Another number of types before the group, so that the indices differ.
    auto consumer = ModuleBuilder {};
    auto& sum = consumer.addFunction(consumer.internType(numbersToNumber(0)));
    consumer.exportAs("f", sum.ref());
    auto const cell = consumer.internGroup(cellGroup()).at(0);
    REQUIRE(cell != made);
    auto const imported = consumer.importFunction(
        "producer", "make", consumer.internType(wasm::FuncType { .params = {}, .results = { refTo(cell) } }));
    auto const list = sum.local(refOrNullTo(cell), "list");
    sum.emit(Opcode::Call, imported);
    sum.emit(Opcode::LocalTee, list);
    sum.emit(Opcode::StructGet, cell, 0);
    sum.emit(Opcode::LocalGet, list);
    sum.emit(Opcode::StructGet, cell, 1);
    sum.emit(Opcode::StructGet, cell, 0);
    sum.emit(Opcode::I32Add);
    machine.load("consumer", consumer);
    CHECK(machine.call("f") == 42);
}

TEST_CASE("Builder.imports_found_while_writing_bodies")
{
    auto machine = Machine { eachEngine() };

    auto library = ModuleBuilder {};
    auto& triple = library.addFunction(library.internType(numbersToNumber(1)));
    library.exportAs("triple", triple.ref());
    triple.emit(Opcode::LocalGet, triple.parameter(0));
    triple.constI32(3);
    triple.emit(Opcode::I32Mul);
    library.exportAs("ten", library.addGlobal({ .type = I32 }, [](ExpressionBuilder& e) { e.constI32(10); }));
    machine.load("library", library);

    auto module = ModuleBuilder {};
    auto const type = module.internType(numbersToNumber(1));
    auto const variable = module.addGlobal({ .type = I32, .mutability = wasm::Mutability::Var },
                                           [](ExpressionBuilder& e) { e.constI32(1); });
    // f calls g, whose body comes later, and g calls f.
    auto& f = module.addFunction(type);
    auto& g = module.addFunction(type);
    module.exportAs("f", f.ref());
    f.emit(Opcode::LocalGet, f.parameter(0));
    f.emit(Opcode::Call, g.ref());
    f.emit(Opcode::GlobalGet, variable);
    f.emit(Opcode::I32Add);

    auto const imported = module.importFunction("library", "triple", type);
    CHECK(module.importFunction("library", "triple", type) == imported);
    CHECK(imported != f.ref());
    auto const ten = module.importGlobal("library", "ten", { .type = I32 });
    CHECK(module.importGlobal("library", "ten", { .type = I32 }) == ten);
    g.emit(Opcode::LocalGet, g.parameter(0));
    g.emit(Opcode::I32Eqz);
    g.ifElse(
        I32,
        [&] { g.emit(Opcode::GlobalGet, ten); },
        [&] {
            g.constI32(0);
            g.emit(Opcode::Call, f.ref());
            g.emit(Opcode::Call, imported);
        });

    auto const built = module.finish();
    CHECK(built.imports.size() == 2);
    CHECK(module.indexOf(imported) == 0);
    CHECK(module.indexOf(f.ref()) == 1);
    CHECK(module.indexOf(g.ref()) == 2);
    REQUIRE(module.functions().size() == 2);
    CHECK(module.functions().front().ref() == f.ref());

    machine.load("m", wasm::encodeModule(built));
    CHECK(machine.call("f", int32_t { 0 }) == 11);
    CHECK(machine.call("f", int32_t { 1 }) == 34);
}

TEST_CASE("Builder.functions_as_values")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const type = module.internType(numbersToNumber(1));
    // Neither is exported, so they have to be declared to be referred to.
    auto& increment = module.addFunction(type);
    increment.emit(Opcode::LocalGet, increment.parameter(0));
    increment.constI32(1);
    increment.emit(Opcode::I32Add);
    auto& negate = module.addFunction(type);
    negate.constI32(0);
    negate.emit(Opcode::LocalGet, negate.parameter(0));
    negate.emit(Opcode::I32Sub);
    auto const kept = module.addGlobal({ .type = refTo(type) },
                                       [&](ExpressionBuilder& e) { e.emit(Opcode::RefFunc, negate.ref()); });
    // Moves the indices of the functions above.
    static_cast<void>(module.importFunction("host", "poll", type));

    auto& f = module.addFunction(type);
    module.exportAs("f", f.ref());
    f.emit(Opcode::LocalGet, f.parameter(0));
    f.emit(Opcode::RefFunc, increment.ref());
    f.emit(Opcode::CallRef, type);
    f.emit(Opcode::GlobalGet, kept);
    f.emit(Opcode::CallRef, type);

    machine.load("m", module);
    CHECK(machine.call("f", int32_t { 4 }) == -5);
}

TEST_CASE("Builder.temporaries_are_reused")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto& f = module.addFunction(module.internType(numbersToNumber(0)));
    module.exportAs("f", f.ref());
    auto const set = [&](Local local, int32_t value) {
        f.constI32(value);
        f.emit(Opcode::LocalSet, local);
    };
    auto const total = f.local(I32);
    auto const add = [&](Local local) {
        f.emit(Opcode::LocalGet, total);
        f.emit(Opcode::LocalGet, local);
        f.emit(Opcode::I32Add);
        f.emit(Opcode::LocalSet, total);
    };
    {
        auto const first = f.temporary(I32);
        auto second = f.temporary(I32);
        auto const moved = std::move(second);
        set(first, 1);
        set(moved, 10);
        add(first);
        add(moved);
    }
    {
        auto const wide = f.temporary(I64); // Of another type, so a local of its own.
        auto const third = f.temporary(I32);
        auto const fourth = f.temporary(I32);
        set(third, 100);
        auto const fifth = f.temporary(I32); // Only two were given back.
        set(fourth, 1000);
        set(fifth, 10000);
        add(third);
        add(fourth);
        add(fifth);
        f.constI64(5);
        f.emit(Opcode::LocalSet, wide);
    }
    f.emit(Opcode::LocalGet, total);

    auto const built = module.finish();
    REQUIRE(built.code.size() == 1);
    CHECK(built.code[0].localCount == 5);
    machine.load("m", wasm::encodeModule(built));
    CHECK(machine.call("f") == 11111);
}

TEST_CASE("Builder.names")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    addOddSum(module);
    static_cast<void>(module.importFunction("host", "poll", module.internType(numbersToNumber(1))));
    auto& unnamed = module.addFunction(module.internType(numbersToNumber(0)));
    static_cast<void>(unnamed.local(I32));
    unnamed.constI32(0);

    auto const built = module.finish();
    auto const names = namesOf(built);
    CHECK(names.direct.at(std::to_underlying(wasm::NameKind::Function))
          == std::vector { wasm::NameAssoc { .index = 1, .name = "oddSum" } });
    auto const locals = std::vector { wasm::NameAssoc { .index = 0, .name = "n" },
                                      wasm::NameAssoc { .index = 1, .name = "sum" } };
    CHECK(names.indirect.at(std::to_underlying(wasm::NameKind::Local))
          == std::vector { wasm::IndirectNameMap { .index = 1, .names = locals } });
    machine.load("m", wasm::encodeModule(built));
    CHECK(machine.call("f", int32_t { 3 }) == 4);
}

TEST_CASE("Builder.bodies_can_fail")
{
    using Outcome = std::expected<void, std::string>;
    auto const succeed = [] {
        return Outcome {};
    };
    auto const fail = [] {
        return Outcome { std::unexpected { std::string { "no" } } };
    };

    auto module = ModuleBuilder {};
    auto& f = module.addFunction(module.internType(wasm::FuncType {}), "f");

    SECTION("success")
    {
        CHECK(f.block({}, succeed).has_value());
        CHECK(f.loop({}, succeed).has_value());
        CHECK(f.tryTable({}, {}, succeed).has_value());
        f.constI32(1);
        CHECK(f.ifThen(succeed).has_value());
        f.constI32(1);
        CHECK(f.ifElse({}, succeed, succeed).has_value());
        f.constI32(1);
        CHECK(f.ifElse({}, succeed, [] {}).has_value());
        f.constI32(1);
        CHECK(f.ifElse({}, [](Label) {}, succeed).has_value());
        CHECK_NOTHROW(static_cast<void>(module.finish()));
    }
    SECTION("an error comes back, and the module cannot be finished")
    {
        SECTION("block")
        {
            CHECK(f.block({}, fail).error() == "no");
        }
        SECTION("loop")
        {
            CHECK(f.loop({}, fail).error() == "no");
        }
        SECTION("tryTable")
        {
            CHECK(f.tryTable({}, {}, fail).error() == "no");
        }
        SECTION("ifThen")
        {
            CHECK(f.ifThen(fail).error() == "no");
        }
        SECTION("ifElse, first part")
        {
            auto otherwiseWritten = 0;
            auto const otherwise = [&] {
                ++otherwiseWritten;
                return Outcome {};
            };
            CHECK(f.ifElse({}, fail, otherwise).error() == "no");
            CHECK(otherwiseWritten == 0);
        }
        SECTION("ifElse, second part")
        {
            CHECK(f.ifElse({}, succeed, fail).error() == "no");
        }
        SECTION("ifElse with one part that can fail")
        {
            SECTION("the first")
            {
                CHECK(f.ifElse({}, fail, [] {}).error() == "no");
            }
            SECTION("the second")
            {
                CHECK(f.ifElse({}, [] {}, fail).error() == "no");
            }
        }
        SECTION("dropped inside another body")
        {
            f.block({}, [&] { [[maybe_unused]] auto const dropped = f.block({}, fail); });
        }
        // Names the error, not a construct left open: everything was closed.
        throwsMisuse([&] { static_cast<void>(module.finish()); }, "a body of f reported an error");
    }
}

TEST_CASE("Builder.initial_values_can_fail")
{
    using Outcome = std::expected<void, std::string>;
    constexpr auto Constant = wasm::GlobalType { .type = I32 };
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};

    auto const failed = module.addGlobal(
        Constant, [](ExpressionBuilder&) { return Outcome { std::unexpected { std::string { "no" } } }; });
    CHECK(failed.error() == "no");

    // The failed one leaves nothing behind: the next is the only global.
    auto const global = module.addGlobal(Constant, [](ExpressionBuilder& value) {
        value.constI32(42);
        return Outcome {};
    });
    REQUIRE(global.has_value());
    auto& f = module.addFunction(module.internType(numbersToNumber(0)));
    module.exportAs("f", f.ref());
    f.emit(Opcode::GlobalGet, *global);
    auto const built = module.finish();
    CHECK(built.globals.size() == 1);
    machine.load("m", wasm::encodeModule(built));
    CHECK(machine.call("f") == 42);

    // What else a callable returns would be lost, so it does not compile.
    auto const returnsNumber = [](ExpressionBuilder&) {
        return 1;
    };
    STATIC_CHECK_FALSE(PlainInitialValue<decltype(returnsNumber)>);
    STATIC_CHECK_FALSE(FallibleInitialValue<decltype(returnsNumber)>);
}

TEST_CASE("Builder.misuse")
{
    auto module = ModuleBuilder {};
    auto const type = module.internType(numbersToNumber(1));
    auto& f = module.addFunction(type, "f");
    auto& g = module.addFunction(type, "g");
    SECTION("a label outside its construct")
    {
        auto escaped = std::optional<Label> {};
        f.block({}, [&](Label label) { escaped = label; });
        throwsMisuse([&] { f.branch(*escaped); }, "outside its construct");
        f.block({}, [&] { throwsMisuse([&] { f.branch(*escaped); }, "outside its construct"); });
    }
    SECTION("a handler that goes to its own try_table")
    {
        auto inner = std::optional<Label> {};
        f.tryTable({}, {}, [&](Label label) { inner = label; });
        throwsMisuse([&] { f.tryTable({}, { catchAll(*inner) }, [] {}); }, "outside its construct");
    }
    SECTION("a label of another function")
    {
        f.block({}, [&](Label label) { throwsMisuse([&] { g.branch(label); }, "another function"); });
    }
    SECTION("a local of another function")
    {
        throwsMisuse([&] { g.emit(Opcode::LocalGet, f.parameter(0)); }, "another function");
        throwsMisuse([&] { static_cast<void>(f.parameter(1)); }, "no parameter 1");
    }
    SECTION("a body left open")
    {
        f.block({}, [&] { throwsMisuse([&] { static_cast<void>(module.finish()); }, "is still open"); });
    }
    SECTION("a function without a body")
    {
        throwsMisuse([&] { static_cast<void>(module.finish()); }, "f has no body");
    }
    SECTION("a function without results and without a body")
    {
        f.constI32(1);
        g.constI32(1);
        static_cast<void>(module.addFunction(module.internType(wasm::FuncType {}), "h"));
        throwsMisuse([&] { static_cast<void>(module.finish()); }, "h has no body");
    }
    SECTION("an empty body that is none")
    {
        throwsMisuse([&] { f.leaveEmpty(); }, "f has results");
        f.constI32(1);
        g.constI32(1);
        auto& h = module.addFunction(module.internType(wasm::FuncType {}), "h");
        h.leaveEmpty();
        h.emit(Opcode::Nop);
        throwsMisuse([&] { static_cast<void>(module.finish()); }, "h was to stay empty");
    }
    SECTION("a temporary local after it was handed back")
    {
        // Taking the local from a temporary that nobody keeps does not even compile.
        STATIC_CHECK(std::is_convertible_v<Temporary const&, Local>);
        STATIC_CHECK_FALSE(std::is_convertible_v<Temporary, Local>);
        STATIC_CHECK_FALSE(std::is_convertible_v<Temporary const, Local>);

        auto copy = std::optional<Local> {};
        {
            auto const lent = f.temporary(I32);
            copy = lent;
            CHECK_NOTHROW(f.emit(Opcode::LocalGet, *copy));
        }
        throwsMisuse([&] { f.emit(Opcode::LocalGet, *copy); }, "handed back");
        auto const again = f.temporary(I32);
        CHECK_NOTHROW(f.emit(Opcode::LocalGet, again));
        throwsMisuse([&] { f.emit(Opcode::LocalGet, *copy); }, "handed back");
    }
    SECTION("a temporary local that another object took over")
    {
        auto lent = std::vector<Temporary> {};
        lent.push_back(f.temporary(I32));
        auto const taken = std::move(lent.front());
        CHECK_NOTHROW(f.emit(Opcode::LocalGet, taken));
        throwsMisuse([&] { f.emit(Opcode::LocalGet, lent.front()); }, "handed back");
    }
    SECTION("a name for a temporary local, which the next user would inherit")
    {
        auto const lent = f.temporary(I32);
        throwsMisuse([&] { f.setName(lent, "x"); }, "temporary");
        CHECK(f.localNames().empty());
    }
    SECTION("names")
    {
        auto const* const broken = "\xff";
        module.exportAs("f", f.ref());
        throwsMisuse([&] { module.exportAs("f", g.ref()); }, "exports f twice");
        throwsMisuse([&] { module.exportAs(broken, g.ref()); }, "UTF-8");
        throwsMisuse([&] { static_cast<void>(module.importFunction(broken, "f", type)); }, "UTF-8");
        throwsMisuse([&] { static_cast<void>(module.importGlobal("m", broken, { .type = I32 })); }, "UTF-8");
        throwsMisuse([&] { static_cast<void>(module.addFunction(type, broken)); }, "UTF-8");
        throwsMisuse([&] { static_cast<void>(f.local(I32, broken)); }, "UTF-8");
    }
    SECTION("a cast between types that are no references")
    {
        f.block({}, [&](Label label) {
            throwsMisuse([&] { f.emit(Opcode::BrOnCast, label, I32, refTo(type)); }, "br_on_cast");
            throwsMisuse([&] { f.emit(Opcode::BrOnCastFail, label, refTo(type), I32); }, "br_on_cast_fail");
        });
    }
    SECTION("a data segment of another module")
    {
        f.emit(Opcode::ArrayNewData, type, DataRef { 0 });
        g.constI32(1);
        throwsMisuse([&] { static_cast<void>(module.finish()); }, "another module");
    }
    SECTION("an instruction with the wrong operands")
    {
        throwsMisuse([&] { f.emit(Opcode::Call); }, "call");
        throwsMisuse([&] { f.emit(Opcode::End); }, "end");
        throwsMisuse([&] { f.emit(Opcode::Else); }, "else");
        throwsMisuse([&] { f.emit(Opcode::I32Add, g.ref()); }, "i32.add");
        throwsMisuse([&] { f.emit(Opcode::LocalGet, type); }, "local.get");
        throwsMisuse([&] { f.emit(Opcode::RefCast, refOrNullTo(type)); }, "ref.cast");
        throwsMisuse([&] { f.emit(Opcode::RefNull, I32); }, "ref.null");
    }
    SECTION("a type that is no function type")
    {
        auto const cell = module.internGroup(cellGroup()).at(0);
        throwsMisuse([&] { static_cast<void>(module.addFunction(cell)); }, "function type");
        throwsMisuse([&] { static_cast<void>(module.importFunction("m", "f", cell)); }, "function type");
    }
    SECTION("the index of a function before the end")
    {
        throwsMisuse([&] { static_cast<void>(module.indexOf(f.ref())); }, "finish");
    }
    SECTION("anything after the end")
    {
        f.constI32(1);
        g.constI32(1);
        static_cast<void>(module.finish());
        throwsMisuse([&] { f.constI32(1); }, "finish");
        throwsMisuse([&] { static_cast<void>(module.addFunction(type)); }, "finish");
        throwsMisuse([&] { static_cast<void>(module.finish()); }, "finish");
    }
}

TEST_CASE("RuntimeTypes.program_runs_through_enter")
{
    auto const types = RuntimeTypes::read(endo::runtime::runtimeModule());
    INFO((types ? std::string {} : types.error()));
    REQUIRE(types.has_value());

    auto machine = Machine { eachEngine() };
    machine.load(std::string { RuntimeTypes::ModuleName }, endo::runtime::runtimeModule());

    auto module = ModuleBuilder {};
    auto const program = types->type(module, "program");
    CHECK(types->type(module, "program") == program);
    auto const failure = types->tag(module, "failure");
    auto const enter = types->function(module, "enter");
    CHECK(types->function(module, "enter") == enter);
    auto const countdown = types->global(module, "countdown");

    auto& fails = module.addFunction(program, "fails");
    fails.constI32(5);
    fails.constI32(7);
    fails.emit(Opcode::Throw, failure);

    // 1 (failure) * 100 + 5 * 10 + 7, after setting the countdown, which is mutable.
    auto& f = module.addFunction(module.internType(numbersToNumber(0)));
    module.exportAs("f", f.ref());
    auto const mark = f.temporary(I32);
    auto const number = f.temporary(I32);
    f.constI32(1000);
    f.emit(Opcode::GlobalSet, countdown);
    f.emit(Opcode::RefFunc, fails.ref());
    f.emit(Opcode::Call, enter);
    f.emit(Opcode::LocalSet, mark);
    f.emit(Opcode::LocalSet, number);
    f.constI32(100);
    f.emit(Opcode::I32Mul);
    f.emit(Opcode::LocalGet, number);
    f.constI32(10);
    f.emit(Opcode::I32Mul);
    f.emit(Opcode::I32Add);
    f.emit(Opcode::LocalGet, mark);
    f.emit(Opcode::I32Add);
    f.emit(Opcode::GlobalGet, countdown);
    f.emit(Opcode::I32Add);

    machine.load("m", module);
    CHECK(machine.call("f") == 1157);
}

TEST_CASE("RuntimeTypes.takes_whole_groups")
{
    // A stand-in for the runtime module once it has more types: a group of two that names a type before it.
    auto source = ModuleBuilder {};
    auto const number = source.internType(wasm::SubType {
        .composite = wasm::StructType { .fields = { wasm::FieldType { .storage = { .value = I32 } } } } });
    auto group = cellGroup();
    std::get<wasm::StructType>(group[1].composite)
        .fields.push_back(wasm::FieldType { .storage = { .value = refTo(number) } });
    auto const cell = source.internGroup(group).at(0);
    auto& make =
        source.addFunction(source.internType(wasm::FuncType { .params = {}, .results = { refTo(cell) } }));
    source.exportAs("make", make.ref());
    make.constI32(42);
    make.emit(Opcode::RefNull, refOrNullTo(cell));
    make.emit(Opcode::StructNew, cell);
    auto built = source.finish();
    auto names = wasm::NameSection {};
    names.direct.at(
        std::to_underlying(wasm::NameKind::Type)) = { { .index = std::to_underlying(cell), .name = "cell" } };
    built.customs = { wasm::CustomSection { .name = std::string { wasm::NameSectionName },
                                            .bytes = wasm::encodeNameSection(names) } };
    auto const bytes = wasm::encodeModule(built);

    auto const types = RuntimeTypes::read(bytes);
    REQUIRE(types.has_value());
    auto machine = Machine { eachEngine() };
    machine.load(std::string { RuntimeTypes::ModuleName }, bytes);

    auto module = ModuleBuilder {};
    auto& f = module.addFunction(module.internType(numbersToNumber(0)));
    module.exportAs("f", f.ref());
    f.emit(Opcode::Call, types->function(module, "make"));
    f.emit(Opcode::StructGet, types->type(module, "cell"), 0);
    machine.load("m", module);
    CHECK(machine.call("f") == 42);
}

TEST_CASE("RuntimeTypes.refuses_what_it_cannot_read")
{
    CHECK_FALSE(RuntimeTypes::read({}).has_value());

    auto unnamed = ModuleBuilder {};
    auto const types = RuntimeTypes::read(wasm::encodeModule(unnamed.finish()));
    REQUIRE_FALSE(types.has_value());
    CHECK_THAT(types.error(), ContainsSubstring("name section"));

    auto const runtime = RuntimeTypes::read(endo::runtime::runtimeModule());
    REQUIRE(runtime.has_value());
    auto module = ModuleBuilder {};
    CHECK_THROWS_MATCHES(static_cast<void>(runtime->type(module, "nothing")),
                         BuilderMisuse,
                         MessageMatches(ContainsSubstring("nothing")));
    // It exists, but as a function.
    CHECK_THROWS_MATCHES(static_cast<void>(runtime->global(module, "enter")),
                         BuilderMisuse,
                         MessageMatches(ContainsSubstring("enter")));
}

TEST_CASE("Builder.empty_function")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto& nothing = module.addFunction(module.internType(wasm::FuncType {}));
    nothing.leaveEmpty();
    auto& f = module.addFunction(module.internType(numbersToNumber(0)));
    module.exportAs("f", f.ref());
    f.emit(Opcode::Call, nothing.ref());
    f.constI32(3);
    machine.load("m", module);
    CHECK(machine.call("f") == 3);
}

TEST_CASE("Builder.exports_what_it_imports_and_defines")
{
    auto machine = Machine { eachEngine() };

    auto library = ModuleBuilder {};
    auto const payload = wasm::FuncType { .params = { I32 }, .results = {} };
    library.exportAs("tag", library.addTag(library.internType(payload)));
    library.exportAs("global",
                     library.addGlobal({ .type = I32 }, [](ExpressionBuilder& e) { e.constI32(1000); }));
    machine.load("library", library);

    // The imports come last, so that the index of everything defined moves after it was used.
    auto middle = ModuleBuilder {};
    auto const tagType = middle.internType(payload);
    auto const defined = middle.addTag(tagType);
    auto const own = middle.addGlobal({ .type = I32 }, [](ExpressionBuilder& e) { e.constI32(2000); });
    middle.exportAs("defined", defined);
    middle.exportAs("own", own);
    auto& caught = middle.addFunction(middle.internType(numbersToNumber(0)));
    middle.exportAs("f", caught.ref());
    caught.block(I32, [&](Label target) {
        caught.tryTable({}, { catchTag(defined, target) }, [&] {
            caught.emit(Opcode::GlobalGet, own);
            caught.emit(Opcode::Throw, defined);
        });
        caught.emit(Opcode::Unreachable);
    });
    auto const imported = middle.importTag("library", "tag", tagType);
    CHECK(middle.importTag("library", "tag", tagType) == imported);
    auto& throwImported = middle.addFunction(tagType);
    middle.exportAs("throwImported", throwImported.ref());
    throwImported.emit(Opcode::LocalGet, throwImported.parameter(0));
    throwImported.emit(Opcode::Throw, imported);
    middle.exportAs("imported", imported);
    middle.exportAs("theirs", middle.importGlobal("library", "global", { .type = I32 }));
    machine.load("middle", middle);
    CHECK(machine.call("f") == 2000);

    // Throws 1 with the tag its parameter chooses and adds the global of the same origin to it.
    auto user = ModuleBuilder {};
    auto const type = user.internType(payload);
    auto const definedTag = user.importTag("middle", "defined", type);
    auto const importedTag = user.importTag("middle", "imported", type);
    auto& f = user.addFunction(user.internType(numbersToNumber(1)));
    user.exportAs("f", f.ref());
    auto const addAndReturn = [&](std::string_view global) {
        f.emit(Opcode::GlobalGet, user.importGlobal("middle", global, { .type = I32 }));
        f.emit(Opcode::I32Add);
        f.emit(Opcode::Return);
    };
    f.block(I32, [&](Label onImported) {
        f.block(I32, [&](Label onDefined) {
            f.tryTable({}, { catchTag(definedTag, onDefined), catchTag(importedTag, onImported) }, [&] {
                f.constI32(1);
                f.emit(Opcode::LocalGet, f.parameter(0));
                f.ifElse(
                    type,
                    [&] { f.emit(Opcode::Throw, definedTag); },
                    [&] { f.emit(Opcode::Call, user.importFunction("middle", "throwImported", type)); });
            });
            f.emit(Opcode::Unreachable);
        });
        addAndReturn("own");
    });
    addAndReturn("theirs");
    machine.load("user", user);
    CHECK(machine.call("f", int32_t { 1 }) == 2001);
    CHECK(machine.call("f", int32_t { 0 }) == 1001);
}

TEST_CASE("Builder.arrays")
{
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const array = module.internType(arrayOf({ .value = I32 }));
    // Copies {10, 20, 30} from index 1 to index 0 of an array of zeros: {20, 30, 0}.
    auto& f = module.addFunction(module.internType(numbersToNumber(1)));
    module.exportAs("f", f.ref());
    auto const copy = f.local(refOrNullTo(array));
    f.constI32(3);
    f.emit(Opcode::ArrayNewDefault, array);
    f.emit(Opcode::LocalTee, copy);
    f.constI32(0);
    f.constI32(10);
    f.constI32(20);
    f.constI32(30);
    f.emit(Opcode::ArrayNewFixed, array, 3);
    f.constI32(1);
    f.constI32(2);
    f.emit(Opcode::ArrayCopy, array, array);
    f.emit(Opcode::LocalGet, copy);
    f.emit(Opcode::LocalGet, f.parameter(0));
    f.emit(Opcode::ArrayGet, array);
    machine.load("m", module);
    CHECK(machine.call("f", int32_t { 0 }) == 20);
    CHECK(machine.call("f", int32_t { 1 }) == 30);
    CHECK(machine.call("f", int32_t { 2 }) == 0);
}

TEST_CASE("Builder.array_copy_between_types")
{
    // Destination and source differ, so that they cannot be exchanged: only the first can be written to.
    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const writable = module.internType(arrayOf({ .value = I32 }));
    auto const constant = module.internType(
        wasm::SubType { .composite = wasm::ArrayType { .element = { .storage = { .value = I32 } } } });
    auto& f = module.addFunction(module.internType(numbersToNumber(0)));
    module.exportAs("f", f.ref());
    auto const copy = f.local(refOrNullTo(writable));
    f.constI32(1);
    f.emit(Opcode::ArrayNewDefault, writable);
    f.emit(Opcode::LocalTee, copy);
    f.constI32(0);
    f.constI32(8);
    f.emit(Opcode::ArrayNewFixed, constant, 1);
    f.constI32(0);
    f.constI32(1);
    f.emit(Opcode::ArrayCopy, writable, constant);
    f.emit(Opcode::LocalGet, copy);
    f.constI32(0);
    f.emit(Opcode::ArrayGet, writable);
    machine.load("m", module);
    CHECK(machine.call("f") == 8);
}

TEST_CASE("Builder.floats")
{
    static constexpr auto SingleNan = uint32_t { 0x7FC0'0123 };
    static constexpr auto DoubleNan = uint64_t { 0x7FF8'0000'0000'0456 };

    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const type = module.internType(numbersToNumber(0));
    auto const define = [&](std::string_view name, auto const& body) {
        auto& f = module.addFunction(type);
        module.exportAs(name, f.ref());
        body(f);
    };
    define("single", [](FunctionBuilder& f) {
        f.constF32(-2.5F);
        f.emit(Opcode::I32ReinterpretF32);
    });
    define("singleNan", [](FunctionBuilder& f) {
        f.constF32(std::bit_cast<float>(SingleNan));
        f.emit(Opcode::I32ReinterpretF32);
    });
    define("double", [](FunctionBuilder& f) {
        f.constF64(-1234.5);
        f.constF64(2.0);
        f.emit(Opcode::F64Mul);
        f.emit(Opcode::I32TruncF64S);
    });
    define("doubleNan", [](FunctionBuilder& f) {
        f.constF64(std::bit_cast<double>(DoubleNan));
        f.emit(Opcode::I64ReinterpretF64);
        f.constI64(std::bit_cast<int64_t>(DoubleNan));
        f.emit(Opcode::I64Eq);
    });
    machine.load("m", module);
    CHECK(machine.call("single") == std::bit_cast<int32_t>(-2.5F));
    CHECK(machine.call("singleNan") == std::bit_cast<int32_t>(SingleNan));
    CHECK(machine.call("double") == -2469);
    CHECK(machine.call("doubleNan") == 1);
}

TEST_CASE("Builder.string_constant_from_data")
{
    constexpr auto Length = 300;
    auto text = std::string {};
    for (auto const index: std::views::iota(0, Length))
        text += static_cast<char>('0' + (index % 75));

    auto machine = Machine { eachEngine() };
    auto module = ModuleBuilder {};
    auto const string = module.internType(arrayOf({ .packed = wasm::PackedType::I8 }));
    auto const other = module.addData(std::as_bytes(std::span { std::string_view { "other" } }));
    auto const constant = module.addData(std::as_bytes(std::span { text }));
    CHECK(constant != other);

    auto const type = module.internType(numbersToNumber(1));
    // The byte of the constant at an index.
    auto& byteAt = module.addFunction(type);
    module.exportAs("byteAt", byteAt.ref());
    byteAt.constI32(0);
    byteAt.constI32(Length);
    byteAt.emit(Opcode::ArrayNewData, string, constant);
    byteAt.emit(Opcode::LocalGet, byteAt.parameter(0));
    byteAt.emit(Opcode::ArrayGetU, string);

    machine.load("m", module);
    auto read = std::string {};
    for (auto const index: std::views::iota(int32_t { 0 }, int32_t { Length }))
        read += static_cast<char>(machine.call("byteAt", index));
    CHECK(read == text);
}
