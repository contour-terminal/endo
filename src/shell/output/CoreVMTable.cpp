// SPDX-License-Identifier: Apache-2.0
#include "CoreVMTable.hpp"

#include <endo-language/builtins/BuiltinImpls.hpp>

#include <CoreVM/types/TypeDescriptor.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <format>
#include <iterator>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace endo
{

namespace
{
    /// Converts a single field value to a display string.
    std::string fieldValueToString(uint64_t slotVal, CoreVM::FieldInfo const& field, CoreVM::Runner* runner)
    {
        switch (field.type)
        {
            case CoreVM::LiteralType::Float: {
                auto const f = std::bit_cast<double>(slotVal);
                return std::format("{:.1f}", f);
            }
            case CoreVM::LiteralType::String: {
                auto const* str =
                    reinterpret_cast<CoreVM::CoreString const*>(static_cast<uintptr_t>(slotVal));
                return str ? std::string(*str) : "(null)";
            }
            case CoreVM::LiteralType::Boolean: return slotVal ? "true" : "false";
            case CoreVM::LiteralType::Object: {
                // Check for known nested object types (e.g., DateTime)
                if (runner && runner->isKnownObject(slotVal))
                {
                    auto* obj = reinterpret_cast<CoreVM::TypedObject*>(static_cast<uintptr_t>(slotVal));
                    if (obj->type->id == CoreVM::BuiltinTypeId::DateTime)
                    {
                        auto const year = static_cast<int>(obj->getSlot(0));
                        auto const month = static_cast<int>(obj->getSlot(1));
                        auto const day = static_cast<int>(obj->getSlot(2));
                        auto const hour = static_cast<int>(obj->getSlot(3));
                        auto const minute = static_cast<int>(obj->getSlot(4));
                        auto const second = static_cast<int>(obj->getSlot(5));
                        return std::format("{:04d}-{:02d}-{:02d} {:02d}:{:02d}:{:02d}",
                                           year,
                                           month,
                                           day,
                                           hour,
                                           minute,
                                           second);
                    }
                    if (obj->type->id == CoreVM::BuiltinTypeId::Size)
                    {
                        return builtins::formatSizeToString(static_cast<int64_t>(obj->getSlot(0)));
                    }
                    if (obj->type->id == CoreVM::BuiltinTypeId::FileMode)
                    {
                        return builtins::formatFileModeToString(static_cast<int64_t>(obj->getSlot(0)));
                    }
                }
                return std::to_string(static_cast<int64_t>(slotVal));
            }
            default: return std::to_string(static_cast<int64_t>(slotVal));
        }
    }

    /// Returns the text in a slot, which is empty if there is none.
    std::string textInSlot(CoreVM::TypedObject const& record, uint8_t slot)
    {
        auto const* const text =
            reinterpret_cast<CoreVM::CoreString const*>(static_cast<uintptr_t>(record.getSlot(slot)));
        return text != nullptr ? std::string { *text } : std::string {};
    }

    /// Returns the kind of a column, by the type of its field and the object in the first record.
    ColumnKind kindOf(CoreVM::FieldInfo const& field,
                      CoreVM::TypedObject const& firstRecord,
                      CoreVM::Runner* runner)
    {
        switch (field.type)
        {
            case CoreVM::LiteralType::Number:
            case CoreVM::LiteralType::Float: return ColumnKind::Number;
            case CoreVM::LiteralType::Boolean: return ColumnKind::Bool;
            case CoreVM::LiteralType::Object: break;
            default: return ColumnKind::Text;
        }
        auto const slotVal = firstRecord.getSlot(field.offset);
        if (runner == nullptr || !runner->isKnownObject(slotVal))
            return ColumnKind::Text;
        switch (reinterpret_cast<CoreVM::TypedObject const*>(static_cast<uintptr_t>(slotVal))->type->id)
        {
            case CoreVM::BuiltinTypeId::Size: return ColumnKind::Size;
            case CoreVM::BuiltinTypeId::FileMode: return ColumnKind::Mode;
            case CoreVM::BuiltinTypeId::DateTime: return ColumnKind::Time;
            default: return ColumnKind::Text;
        }
    }

    /// Returns the elements of a tuple as fields. The type does not name them, and says nothing about what
    /// they are: that is in the slot behind them.
    std::vector<CoreVM::FieldInfo> fieldsOfTuple(CoreVM::TypedObject const& tuple, uint8_t size)
    {
        auto const packedTags = tuple.getSlot(size);
        auto fields = std::vector<CoreVM::FieldInfo> {};
        for (auto const index: std::views::iota(uint8_t { 0 }, size))
            fields.push_back({ .name = std::to_string(index + 1),
                               .offset = index,
                               .type = CoreVM::unpackTypeTag(packedTags, index) });
        return fields;
    }

    /// Returns the fields that are shown as columns.
    ///
    /// Fields the type marks non-display (FieldInfo::display == false) stay accessible via field
    /// access/completion but are not rendered as columns. They typically drive presentation instead (e.g.
    /// FileInfo's isDir/isSymlink/target feed the folder slash, symlink icon, and "name -> target" suffix).
    std::vector<CoreVM::FieldInfo> shownFields(CoreVM::TypedObject const& record)
    {
        switch (record.type->id)
        {
            case CoreVM::BuiltinTypeId::Tuple2: return fieldsOfTuple(record, 2);
            case CoreVM::BuiltinTypeId::Tuple3: return fieldsOfTuple(record, 3);
            default: break;
        }
        auto fields = std::vector<CoreVM::FieldInfo> {};
        std::ranges::copy_if(record.type->fields, std::back_inserter(fields), &CoreVM::FieldInfo::display);
        // A type that shows nothing shows all of it.
        return fields.empty() ? record.type->fields : fields;
    }

    /// Returns what the look of a file needs from a FileInfo.
    TableFile fileOf(CoreVM::TypedObject const& record,
                     CoreVM::FieldInfo const* pathField,
                     CoreVM::Runner* runner)
    {
        auto file = TableFile { .isDirectory = record.getSlot(4) != 0, .isSymlink = record.getSlot(5) != 0 };
        if (file.isSymlink)
            file.target = textInSlot(record, 6);
        // Looked up by name rather than by slot literal: reordering FileInfo's hidden fields would otherwise
        // retarget every hyperlink to whatever landed at that slot. A record built before FileInfo carried a
        // path has none in it.
        if (pathField != nullptr)
            file.path = textInSlot(record, pathField->offset);
        if (auto const modeSlot = record.getSlot(2); runner != nullptr && runner->isKnownObject(modeSlot))
        {
            auto const* const mode =
                reinterpret_cast<CoreVM::TypedObject const*>(static_cast<uintptr_t>(modeSlot));
            if (mode->type->id == CoreVM::BuiltinTypeId::FileMode)
                file.mode = static_cast<int64_t>(mode->getSlot(0));
        }
        return file;
    }
} // namespace

bool isListOfRecords(CoreVM::TypedObject* obj, CoreVM::Runner* runner)
{
    if (!obj || obj->type->id != CoreVM::BuiltinTypeId::List)
        return false;

    // Must be non-empty (Cons, tag == 1)
    if (obj->tag != 1)
        return false;

    // Walk the list and check each element
    auto* cur = obj;
    while (cur && cur->type->id == CoreVM::BuiltinTypeId::List && cur->tag == 1)
    {
        auto const elemRaw = cur->getSlot(0);
        if (!runner->isKnownObject(elemRaw))
            return false;

        auto* elem = reinterpret_cast<CoreVM::TypedObject*>(static_cast<uintptr_t>(elemRaw));
        if (elem->type->kind != CoreVM::TypeKind::Product)
            return false;

        // Must have at least one field
        if (elem->type->fields.empty())
            return false;

        cur = reinterpret_cast<CoreVM::TypedObject*>(cur->getSlot(1));
    }
    return true;
}

Table tableOfRecords(CoreVM::TypedObject* listHead, CoreVM::Runner* runner, FilePaths filePaths)
{
    auto table = Table {};
    auto fields = std::vector<CoreVM::FieldInfo> {};
    auto const* pathField = static_cast<CoreVM::FieldInfo const*>(nullptr);
    auto areFiles = false;
    auto* cur = listHead;
    while (cur && cur->type->id == CoreVM::BuiltinTypeId::List && cur->tag == 1)
    {
        auto const& record =
            *reinterpret_cast<CoreVM::TypedObject const*>(static_cast<uintptr_t>(cur->getSlot(0)));
        if (table.rows.empty())
        {
            fields = shownFields(record);
            for (auto const& field: fields)
                table.columns.push_back({ .name = field.name, .kind = kindOf(field, record, runner) });
            areFiles = record.type->id == CoreVM::BuiltinTypeId::FileInfo;
            if (areFiles && filePaths == FilePaths::Read)
                pathField = record.type->getFieldByName("path");
        }

        auto& row = table.rows.emplace_back();
        for (auto const& field: fields)
            row.cells.push_back(fieldValueToString(record.getSlot(field.offset), field, runner));
        // A list can hold records of other types too, which have no such slots.
        if (areFiles && record.type->id == CoreVM::BuiltinTypeId::FileInfo)
            row.file = fileOf(record, pathField, runner);
        cur = reinterpret_cast<CoreVM::TypedObject*>(cur->getSlot(1));
    }
    return table;
}

} // namespace endo
