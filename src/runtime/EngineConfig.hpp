// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace endo::runtime
{

/// The CPU features that compiled code uses, whatever else the CPU has: those of every x86-64 processor since
/// about 2009 (x86-64-v2), and none beyond the base of arm64. They are fixed because the runtime module is
/// compiled when endo is built, for a CPU nobody knows then, and Isoline links only modules that were
/// compiled with the same features.
inline constexpr auto FixedCpuFeatures = [] {
    using enum isoline::compiler::machine::CpuFeature;
#if defined(__x86_64__) || defined(_M_X64)
    return isoline::compiler::machine::CpuFeatures {}.with(Ssse3).with(Sse41).with(Sse42).with(Popcnt);
#else
    return isoline::compiler::machine::CpuFeatures {};
#endif
}();

/// The configuration of an engine of kind @p engine. Its modules can use shared memories. Compiled code may
/// use FixedCpuFeatures; on a machine that lacks one of them, what that machine has.
/// @param engine The kind of engine.
/// @param debugCode Whether a debugger can stop its programs. Only the interpreter can do that, so nothing
///                  comes of it for compiled code. Such programs are much slower.
/// @return Its configuration.
[[nodiscard]] inline isoline::api::EngineConfig configFor(
    isoline::api::ExecutionEngine engine,
    isoline::api::DebugCode debugCode = isoline::api::DebugCode::Omitted)
{
    namespace api = isoline::api;
    if (engine != api::ExecutionEngine::Compiled)
        return api::EngineConfig { .features = api::EngineConfig {}.features.with(isoline::Feature::Threads),
                                   .engine = engine,
                                   .debugCode = debugCode };
    auto const available = api::HostCpuFeatureProbe {}.features();
    auto const hasFixed = FixedCpuFeatures.without(available) == isoline::compiler::machine::CpuFeatures {};
    return api::EngineConfig { .features = api::compiledFeatures().with(isoline::Feature::Threads),
                               .engine = engine,
                               .cpuFeatures = hasFixed ? FixedCpuFeatures : available };
}

} // namespace endo::runtime
