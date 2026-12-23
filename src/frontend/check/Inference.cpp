// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <frontend/check/BuiltinSchemes.hpp>
#include <frontend/check/DeclaredTypes.hpp>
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
    auto declared = DeclaredTypes {};
    auto unifier = Unifier { [&](TypeName const& type, TypeLimit limit) {
        return type.module == BuiltinModule ? builtinTypeMeets(catalogue, type, limit)
                                            : declared.meets(type, limit);
    } };
    auto errors = TypeErrors { unifier };
    auto types = Inferrer { result.resolved, catalogue, declared, unifier, errors }.run();
    writeTypes(result, types, unifier, errors);
    result.commands = std::move(types.commands);
    std::move(errors).moveTo(diagnostics);
    return result;
}

} // namespace endo::frontend
