// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file CoreVMTable.hpp
/// @brief Turns CoreVM's lists of records into plain tables. The only file about tables that knows CoreVM; it
/// goes together with it.

#include <shell/output/TableFormatter.hpp>

#include <CoreVM/CoreVM.hpp>
#include <CoreVM/types/TypedObject.hpp>

namespace endo
{

/// Checks if a TypedObject is a non-empty list where all elements are Product-type records.
///
/// @param obj  Head of the list (must be a List-typed object)
/// @param runner  VM runner for type inspection
/// @return true if the list is non-empty and all elements are Product-type records
[[nodiscard]] bool isListOfRecords(CoreVM::TypedObject* obj, CoreVM::Runner* runner);

/// Whether a table of files is to have their paths, which only links need.
enum class FilePaths : uint8_t
{
    Skip, ///< Do not read them.
    Read, ///< Put them in the rows.
};

/// Makes a table of a list of records.
///
/// @param listHead  Head of the list (must pass isListOfRecords check); null or an empty list give an empty
/// table
/// @param runner  VM runner for value conversion
/// @param filePaths  Whether to read the paths of files
/// @return The table. It shares nothing with the list.
[[nodiscard]] Table tableOfRecords(CoreVM::TypedObject* listHead,
                                   CoreVM::Runner* runner,
                                   FilePaths filePaths = FilePaths::Read);

} // namespace endo
