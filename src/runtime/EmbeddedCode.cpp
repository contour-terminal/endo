// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <isoline/cache/Envelope.hpp>
#include <runtime/EmbeddedCode.hpp>

namespace endo::runtime
{

namespace api = isoline::api;

std::optional<api::Module> loadEmbedded(api::Engine const& engine, std::span<std::byte const> object)
{
    if (object.empty())
        return std::nullopt;
    // It is as trustworthy as endo itself, which holds it.
    auto const accepted = isoline::cache::acceptFromTrustedChannel({ object.begin(), object.end() }, {});
    if (!accepted)
        return std::nullopt;
    auto module = engine.loadPrecompiled(*accepted, {});
    return module ? std::optional { *std::move(module) } : std::nullopt;
}

} // namespace endo::runtime
