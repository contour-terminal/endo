// SPDX-License-Identifier: Apache-2.0
#include <frontend/check/EffectInference.hpp>
#include <frontend/check/EffectWalk.hpp>

namespace endo::frontend
{

EffectsOfFile inferEffects(TypedFile const& file,
                           Ownership const& ownership,
                           Endings const& endings,
                           Catalogue const& catalogue,
                           ModuleExports const& imported,
                           UnknownNames names)
{
    return EffectWalk { file, ownership, endings, catalogue, imported, names }.run();
}

} // namespace endo::frontend
