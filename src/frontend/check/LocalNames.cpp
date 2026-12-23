// SPDX-License-Identifier: Apache-2.0
#include <optional>
#include <string_view>
#include <utility>

#include <frontend/check/LocalNames.hpp>

namespace endo::frontend
{

void LocalNames::leave()
{
    while (_names.size() > _scopes.back())
    {
        _locals.find(_names.back())->second.pop_back();
        _names.pop_back();
    }
    _scopes.pop_back();
}

void LocalNames::bind(std::string_view name, std::optional<Target> target)
{
    _locals[name].push_back({ .target = std::move(target) });
    _names.push_back(name);
}

LocalNames::Local const* LocalNames::find(std::string_view name) const
{
    auto const found = _locals.find(name);
    return found == _locals.end() || found->second.empty() ? nullptr : &found->second.back();
}

} // namespace endo::frontend
