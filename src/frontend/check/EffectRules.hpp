// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <frontend/check/FileEffects.hpp>
#include <frontend/check/Reports.hpp>
#include <frontend/check/RuleParts.hpp>

/// @file EffectRules.hpp
/// Compares what files and functions do with what they declare.

namespace endo::frontend
{

/// Whether effects and endings are checked.
enum class EffectChecks : uint8_t
{
    Off, ///< Nothing is looked at, and nothing may claim that a file has no effects.
    On,
};

/// Task 11 of plan 1.2 turns this on, and a later change removes it.
inline constexpr auto DefaultEffectChecks = EffectChecks::Off;

/// What a file has to declare. A module, whatever its place, has pure top-level code, and what it exports
/// declares its effects.
enum class EffectPlace : uint8_t
{
    File,          ///< Its top-level code declares its effects.
    LoadedSession, ///< `init.endo` or a sourced file that the prompt runs: a wrong `uses` line is a warning.
    /// A part of such a file, if that has several. Its top-level code is compared with what the file declares
    /// once all parts are known, see checkTopLevelEffects().
    SessionPart,
    TypedLine, ///< It has nothing to declare.
    Library,   ///< A library file. As a module.
};

/// Whether the modules that a file imports have no errors, with those that they import.
enum class ImportedModules : uint8_t
{
    Right,
    Faulty,     ///< What they declare can be wrong, so nothing is said about effects that seem to be unused.
    Unreadable, ///< One is no text at all, so nothing is known about what it offers, nor about who uses it.
};

/// Reports what a file and its functions do without saying so.
/// @param input The file, which has no errors.
/// @param effects Its effects.
/// @param endings What ends in it.
/// @param place What it has to declare.
/// @param modules What is known about the modules that it imports.
/// @param reports Receives errors, with notes on the way to the cause and with fixes. One mistake is reported
///                once, where it is; its fix also corrects the functions in this file that depend on it.
///                No fix takes back what somebody has promised: `uses none`, or what a type allows.
///                And none adds `diverge` where a loop or recursion is not shown to end.
void checkEffects(RuleInput const& input,
                  EffectsOfFile const& effects,
                  Endings const& endings,
                  EffectPlace place,
                  ImportedModules modules,
                  Reports& reports);

/// Reports only the names in the `uses` of functions and types that no effect has. For EffectChecks::Off,
/// where nobody else does.
void checkEffectNames(syntax::File const& file, typedtree::FileKind kind, Reports& reports);

/// Does this only for the code at the top level of a file whose parts were checked one by one.
/// @param input The whole file. Its types are not needed.
/// @param effects The effects of all parts.
/// @param endings What ends in them.
/// @param place LoadedSession.
/// @param modules Faulty also if a part is missing.
/// @param reports See checkEffects().
void checkTopLevelEffects(RuleInput const& input,
                          EffectsOfFile const& effects,
                          Endings const& endings,
                          EffectPlace place,
                          ImportedModules modules,
                          Reports& reports);

} // namespace endo::frontend
