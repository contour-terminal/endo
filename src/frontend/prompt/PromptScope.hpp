// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <frontend/check/NameTable.hpp>
#include <frontend/prompt/PromptTypes.hpp>
#include <frontend/syntax/WordScope.hpp>

namespace endo::frontend
{

/// A name from an earlier command, `init.endo` or a directory config.
struct VisibleName
{
    std::string name; ///< The name.
    NameKind kind {}; ///< Value, Case, Type or Module.
    std::string type; ///< As text; empty for modules and types.
    Layer layer {};   ///< Where it was defined.
};

/// The names that a typed line sees.
class PromptScope final: public syntax::WordScope
{
  public:
    [[nodiscard]] syntax::WordMeaning meaningOf(std::string_view name) const override;

    /// @return The names in scope, sorted, without those of the library.
    [[nodiscard]] std::vector<VisibleName> names() const;
};

} // namespace endo::frontend
