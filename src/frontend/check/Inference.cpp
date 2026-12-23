// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/Inference.hpp>
#include <frontend/check/Inferrer.hpp>
#include <frontend/check/TypeErrors.hpp>
#include <frontend/check/TypeOutput.hpp>
#include <frontend/check/Unifier.hpp>

namespace endo::frontend
{

TypedFile infer(ResolvedFile file,
                Catalogue const& catalogue,
                ModuleExports const& /*imported*/, // Its names are not supported yet, see NotSupported.hpp.
                Diagnostics& diagnostics)
{
    auto result = TypedFile { .resolved = std::move(file) };
    auto unifier = Unifier { [&](TypeName const& type, TypeLimit limit) {
        return builtinTypeMeets(catalogue, type, limit);
    } };
    auto errors = TypeErrors { unifier };
    auto const types = Inferrer { result.resolved, catalogue, unifier, errors }.run();
    writeTypes(result, types, unifier, errors);
    std::move(errors).moveTo(diagnostics);
    return result;
}

} // namespace endo::frontend
