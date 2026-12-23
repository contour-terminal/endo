// SPDX-License-Identifier: Apache-2.0
#include <frontend/prompt/PromptScope.hpp>

namespace endo::frontend
{

syntax::WordMeaning PromptScope::meaningOf(std::string_view /*name*/) const
{
    return {};
}

std::vector<VisibleName> PromptScope::names() const
{
    return {};
}

} // namespace endo::frontend
