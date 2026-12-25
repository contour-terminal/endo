// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#include <frontend/check/RuleParts.hpp>

namespace endo::frontend
{

/// The types that a file and its modules declare with `own type`.
class OwnTypes
{
  public:
    /// @param input The file and its modules.
    explicit OwnTypes(RuleInput const& input);

    /// @return Whether there is one.
    [[nodiscard]] bool hasSome() const noexcept { return !_names.empty(); }

    /// @param type A type of the file.
    /// @return Whether it is one of them. What it holds does not count.
    [[nodiscard]] bool operator()(typedtree::Type const& type) const;

  private:
    void add(std::span<syntax::StmtPtr const> statements, std::string const& prefix);

    std::set<std::pair<std::string, std::string>> _names; ///< Module and name.
};

/// The fields that are declared with `mut`, in a file and its modules.
class ChangingFields
{
  public:
    /// @param input The file and its modules.
    explicit ChangingFields(RuleInput const& input);

    /// @param record A type of the file.
    /// @param field The name of one of its fields.
    [[nodiscard]] bool canChange(typedtree::NamedType const& record, std::string const& field) const;

  private:
    void add(std::span<syntax::StmtPtr const> statements, std::string const& prefix);

    std::set<std::tuple<std::string, std::string, std::string>> _fields; ///< Module, type and field.
};

} // namespace endo::frontend
