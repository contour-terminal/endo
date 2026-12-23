// SPDX-License-Identifier: Apache-2.0
#include <frontend/check/Lowerer.hpp>
#include <frontend/check/Lowering.hpp>

namespace endo::frontend
{

std::optional<typedtree::Tree> lower(TypedFile const& file,
                                     Catalogue const& catalogue,
                                     ModuleExports const& imported,
                                     Diagnostics& diagnostics)
{
    return Lowerer { file, catalogue, imported, diagnostics }.run();
}

} // namespace endo::frontend
