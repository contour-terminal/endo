// SPDX-License-Identifier: Apache-2.0
#include "Validator.hpp"

#include "ValidatorParts.hpp"

namespace endo::typedtree
{

std::vector<ValidationError> validate(Tree const& tree)
{
    if (auto errors = validation::checkStructure(tree); !errors.empty())
        return errors;

    auto facts = validation::Facts { tree };
    validation::checkDeclarations(facts);
    validation::checkBodies(facts);
    return facts.takeErrors();
}

} // namespace endo::typedtree
