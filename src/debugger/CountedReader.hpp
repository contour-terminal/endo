// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <codegen/DebugTables.hpp>
#include <debugger/ShortText.hpp>
#include <typedtree/Types.hpp>

/// @file CountedReader.hpp
/// Reads the values of a stopped program whose values are counted. They lie in linear memory as heap.wat and
/// counted.wat describe it, and do not say what they are, so their types from the debug tables tell that.

namespace endo::debugger
{

/// Why something in linear memory cannot be read.
struct OutsideOfMemory
{
};

/// The linear memory of a program.
class IValueMemory
{
  public:
    IValueMemory() = default;
    IValueMemory(IValueMemory const&) = delete;
    IValueMemory(IValueMemory&&) = delete;
    IValueMemory& operator=(IValueMemory const&) = delete;
    IValueMemory& operator=(IValueMemory&&) = delete;
    virtual ~IValueMemory() = default;

    /// @param address Where the first byte is.
    /// @param into Gets as many bytes as it has.
    /// @return Nothing; or that the memory does not have all of them.
    [[nodiscard]] virtual std::expected<void, OutsideOfMemory> read(uint32_t address,
                                                                    std::span<std::byte> into) = 0;

    /// Writes a value of which only the program knows the type.
    /// @param description The address of the description of its type, see TypeDescriptions.hpp.
    /// @param slot What a slot with it holds.
    /// @return Its text, as CountedReader::textOf(); nothing if the program cannot tell.
    [[nodiscard]] virtual std::optional<std::string> describedText(uint32_t description, uint64_t slot) = 0;
};

/// A type, with what its type variables stand for.
struct TypeInScope
{
    codegen::DebugTables const* tables = nullptr; ///< Those of the module; never null.
    typedtree::TypeId id {};                      ///< The type in there.
    /// One type for each variable; null if nobody knows what they stand for.
    std::shared_ptr<std::vector<TypeInScope> const> variables = nullptr;
    /// Of a type variable: where the program has the description of what it stands for.
    std::optional<uint32_t> description = std::nullopt;
};

/// @return The type that a type stands for, which is no variable, unless it has a description; nothing if it
/// is a
///         variable that nobody knows.
[[nodiscard]] std::optional<TypeInScope> resolved(TypeInScope type);

/// A value, as the 8 bytes of a slot, see counted.wat.
struct CountedValue
{
    TypeInScope type;  ///< Its type.
    uint64_t slot = 0; ///< What the slot holds; without meaning for a `unit`.
};

/// A part of a value.
struct CountedPart
{
    std::string name; ///< As ShownValue::name.
    CountedValue value;
};

/// Reads values. Runs no code of the program and changes nothing. A value has to be alive.
class CountedReader
{
  public:
    /// @param memory The memory of the program. Must outlive this object.
    explicit CountedReader(IValueMemory& memory) noexcept: _memory { &memory } {}

    /// @return The type as Endo writes it, as far as it is known what its variables stand for.
    [[nodiscard]] static std::string typeOf(TypeInScope const& type);

    /// @return The value as `println` shows it, but strings in quotes, and not longer than MaxValueLength.
    [[nodiscard]] std::string textOf(CountedValue const& value);

    /// @param address Where a string is.
    /// @param most How many bytes are wanted at most.
    /// @return Its start, as it is; nothing if it cannot be read.
    [[nodiscard]] std::optional<std::string> stringAt(uint32_t address, std::size_t most);

    /// @param value A value.
    /// @param first The first part wanted, counted from 0.
    /// @param count How many at most.
    /// @return The parts; none for a value that has none, or that cannot be read.
    [[nodiscard]] std::vector<CountedPart> partsOf(CountedValue const& value, uint32_t first, uint32_t count);

  private:
    /// A value with fields: a tuple, a record, or a case.
    struct Fields
    {
        std::string caseName; ///< Empty for a tuple or record.
        bool isRecord = false;
        std::vector<CountedPart> parts; ///< A field without a name has its number as one.
    };

    [[nodiscard]] std::optional<uint32_t> word(uint32_t address);
    [[nodiscard]] std::optional<uint64_t> slotOf(uint32_t object, std::size_t slot);
    [[nodiscard]] std::optional<Fields> fieldsOf(CountedValue const& value);

    /// Goes through a list.
    /// @param visit Gets each element; says whether it wants the next one.
    /// @return Whether all of that could be read.
    [[nodiscard]] bool forEach(CountedValue const& list,
                               std::function<bool(CountedValue const&)> const& visit);

    void write(ShortText& text, CountedValue const& value, int depth);

    /// @return Whether the value could be read; so for the others.
    [[nodiscard]] bool writeResolved(ShortText& text, CountedValue const& value, int depth);
    [[nodiscard]] bool writePrimitive(ShortText& text, typedtree::Primitive primitive, uint64_t slot);
    [[nodiscard]] bool writeString(ShortText& text, uint32_t object);
    [[nodiscard]] bool writeBigint(ShortText& text, uint32_t object);
    [[nodiscard]] bool writeList(ShortText& text, CountedValue const& list, int depth);
    [[nodiscard]] bool writeFields(ShortText& text, CountedValue const& value, int depth);

    IValueMemory* _memory; ///< Never null.
};

} // namespace endo::debugger
