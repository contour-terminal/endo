// SPDX-License-Identifier: Apache-2.0
#include <shell/output/CoreVMTable.hpp>

#include <endo-language/builtins/BuiltinImpls.hpp>

#include <CoreVM/CoreVM.hpp>
#include <CoreVM/types/TypeRegistry.hpp>
#include <CoreVM/types/TypedObject.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace endo;

namespace
{

/// @brief One FileInfo record's worth of fixture data.
struct FileFixture
{
    std::string_view name;
    int64_t size = 0;
    int64_t mode = 0644;
    bool isDir = false;
    bool isSymlink = false;
    std::string_view target;
    std::string_view path;
};

/// @brief Owns a Runner and builds FileInfo lists from fixture rows.
///
/// tableOfRecords() reads real VM records, so its test needs a live Runner. The Runner's
/// string arena and object pool also keep the allocated records alive for the test's duration.
class RecordBuilder
{
  public:
    RecordBuilder():
        _program(makeHostProgram()),
        _runner(_program.findFunction("host"),
                nullptr,
                &_globals,
                CoreVM::RuntimeConfig::defaultConfig(),
                nullptr)
    {
    }

    /// @brief Builds a cons-list of FileInfo records, in fixture order.
    [[nodiscard]] CoreVM::TypedObject* makeFileInfoList(std::span<FileFixture const> fixtures)
    {
        auto* list = _runner.makeNilList(CoreVM::LiteralType::Object);

        for (auto const& f: fixtures | std::views::reverse)
        {
            // Through the shared builder, so these fixtures exercise the same slot layout the
            // real producers write.
            auto* record = builtins::makeFileInfoRecord(&_runner,
                                                        { .name = f.name,
                                                          .path = f.path,
                                                          .symlinkTarget = f.target,
                                                          .size = f.size,
                                                          .mode = f.mode,
                                                          .mtime = 1700000000,
                                                          .isDir = f.isDir,
                                                          .isSymlink = f.isSymlink });
            // A fixture with no path is then nulled out deliberately: the builder never emits a
            // null slot, but a record built before FileInfo carried the field would read as one,
            // and the renderer has to survive it.
            if (f.path.empty())
                record->setSlot(7, uintptr_t { 0 });

            list =
                _runner.makeConsCell(reinterpret_cast<uintptr_t>(record), list, CoreVM::LiteralType::Object);
        }
        return list;
    }

    [[nodiscard]] CoreVM::Runner* runner() noexcept { return &_runner; }

  private:
    /// @brief Builds a minimal program, only so a Runner can be constructed.
    ///
    /// The Runner dereferences its function for the stack size and program pointer, so a null
    /// one is not an option. The body is never executed — this test only needs the Runner's
    /// object pool and string arena.
    [[nodiscard]] static CoreVM::Program makeHostProgram()
    {
        auto pool = CoreVM::ConstantPool {};
        pool.setFunction("host",
                         { CoreVM::makeInstruction(CoreVM::Opcode::ILOAD, 0),
                           CoreVM::makeInstruction(CoreVM::Opcode::URET) });
        return CoreVM::Program { std::move(pool) };
    }

    CoreVM::Runner::Globals _globals;
    CoreVM::Program _program;
    CoreVM::Runner _runner;
};

constexpr auto SymlinkFixture = std::array {
    FileFixture {
        .name = "cfg", .size = 3, .isSymlink = true, .target = "/etc/real.conf", .path = "/tmp/d/cfg" },
};

/// @brief The columns of a table as texts: `name:kind`, the kind as its number.
[[nodiscard]] std::vector<std::string> columnsOf(Table const& table)
{
    auto result = std::vector<std::string> {};
    for (auto const& column: table.columns)
        result.push_back(column.name + ":" + std::to_string(std::to_underlying(column.kind)));
    return result;
}

[[nodiscard]] std::string column(std::string_view name, ColumnKind kind)
{
    return std::string { name } + ":" + std::to_string(std::to_underlying(kind));
}

} // namespace

TEST_CASE("CoreVMTable.files")
{
    constexpr auto Files = std::array {
        FileFixture { .name = "docs", .size = 4096, .mode = 0755, .isDir = true, .path = "/tmp/d/docs" },
        FileFixture { .name = "cfg", .size = 42, .isSymlink = true, .target = "/etc/real.conf" },
    };
    auto builder = RecordBuilder {};
    auto* const list = builder.makeFileInfoList(Files);
    REQUIRE(isListOfRecords(list, builder.runner()));
    auto const table = tableOfRecords(list, builder.runner());

    // The fields that only decide the look have no columns.
    CHECK(columnsOf(table)
          == std::vector { column("name", ColumnKind::Text),
                           column("size", ColumnKind::Size),
                           column("mode", ColumnKind::Mode),
                           column("mtime", ColumnKind::Time) });
    REQUIRE(table.rows.size() == 2);
    REQUIRE(table.hasFiles());

    auto const& directory = table.rows[0];
    CHECK(directory.cells
          == std::vector<std::string> { "docs", "4.0 KB", "rwxr-xr-x", "2023-11-14 22:13:20" });
    CHECK(directory.file->isDirectory);
    CHECK(directory.file->mode == 0755);
    CHECK(directory.file->path == "/tmp/d/docs");

    // Neither the padding of the size nor the target is part of a cell. A path that is null is none.
    auto const& link = table.rows[1];
    CHECK(link.cells[0] == "cfg");
    CHECK(link.cells[1] == "42 B");
    CHECK(link.file->isSymlink);
    CHECK(link.file->target == "/etc/real.conf");
    CHECK(link.file->path.empty());
}

TEST_CASE("CoreVMTable.tuples")
{
    auto builder = RecordBuilder {};
    auto* const runner = builder.runner();
    auto* const tuple = runner->allocObject(CoreVM::BuiltinTypeId::Tuple3);
    tuple->setSlot(0, std::bit_cast<uint64_t>(1.25));
    tuple->setSlot(1, uint64_t { 1 });
    tuple->setSlot(2, reinterpret_cast<uintptr_t>(runner->newString("text")));
    tuple->setSlot(3,
                   CoreVM::packTypeTag(CoreVM::LiteralType::Float,
                                       CoreVM::LiteralType::Boolean,
                                       CoreVM::LiteralType::String));
    auto* const list = runner->makeConsCell(reinterpret_cast<uintptr_t>(tuple),
                                            runner->makeNilList(CoreVM::LiteralType::Object),
                                            CoreVM::LiteralType::Object);
    auto const table = tableOfRecords(list, runner);

    CHECK(columnsOf(table)
          == std::vector { column("1", ColumnKind::Number),
                           column("2", ColumnKind::Bool),
                           column("3", ColumnKind::Text) });
    REQUIRE(table.rows.size() == 1);
    CHECK(table.rows[0].cells == std::vector<std::string> { "1.2", "true", "text" });
    CHECK_FALSE(table.hasFiles());
}

TEST_CASE("CoreVMTable.record_builder_fills_every_declared_field")
{
    // The guard the producers never had: nothing checked producer against registry, which is how
    // `find` shipped records whose isSymlink/target slots were never written and read back as a
    // null string. Now that one builder writes the layout, this asserts it covers all of it — add
    // a field to FileInfo without teaching the builder and this fails.
    RecordBuilder builder;
    auto* list = builder.makeFileInfoList(SymlinkFixture);
    auto* record = reinterpret_cast<CoreVM::TypedObject*>(static_cast<uintptr_t>(list->getSlot(0)));
    REQUIRE(record != nullptr);

    auto const* descriptor = CoreVM::builtinTypes().get(CoreVM::BuiltinTypeId::FileInfo);
    REQUIRE(descriptor != nullptr);
    REQUIRE_FALSE(descriptor->fields.empty());

    for (auto const& field: descriptor->fields)
    {
        INFO("field: FileInfo." << field.name);
        REQUIRE(field.offset < descriptor->slotCount);
        auto const slot = record->getSlot(field.offset);

        switch (field.type)
        {
            case CoreVM::LiteralType::String:
                // Never null: a null CoreString misbehaves on read. Empty is fine.
                CHECK(slot != 0);
                break;
            case CoreVM::LiteralType::Object: {
                REQUIRE(builder.runner()->isKnownObject(slot));
                auto const* nested =
                    reinterpret_cast<CoreVM::TypedObject const*>(static_cast<uintptr_t>(slot));
                auto const* expected = CoreVM::builtinTypes().getByName(field.nestedTypeName);
                REQUIRE(expected != nullptr);
                CHECK(nested->type->id == expected->id);
                break;
            }
            default:
                // Booleans and numbers carry no "unset" encoding to check.
                break;
        }
    }
}
