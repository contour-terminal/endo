// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <format>
#include <map>
#include <string_view>
#include <utility>

#include <runtime/ModuleOrder.hpp>

namespace endo::runtime
{

std::expected<std::vector<std::size_t>, std::string> initialisationOrder(
    std::span<codegen::CompiledModule const> modules)
{
    /// How far a module is.
    enum class Progress : uint8_t
    {
        Waiting, ///< Not looked at.
        Entered, ///< What it imports is being put in order.
        Placed,  ///< It has its place.
    };

    /// A module whose imports are being put in order.
    struct Visit
    {
        std::size_t module = 0; ///< The module.
        std::size_t next = 0;   ///< The first import not looked at.
    };

    auto byName = std::map<std::string_view, std::size_t> {};
    for (auto position = std::size_t { 0 }; auto const& module: modules)
        byName.emplace(module.name, position++);

    auto order = std::vector<std::size_t> {};
    auto progress = std::vector(modules.size(), Progress::Waiting);
    // Not recursive, so that the length of a chain of imports does not matter.
    auto visits = std::vector<Visit> {};
    auto const enter = [&](std::size_t module) {
        progress[module] = Progress::Entered;
        visits.push_back({ .module = module });
    };
    for (auto root = std::size_t { 0 }; [[maybe_unused]] auto const& module: modules)
    {
        if (progress[root] == Progress::Waiting)
            enter(root);
        ++root;
        while (!visits.empty())
        {
            auto& visit = visits.back();
            auto const& importer = modules[visit.module];
            if (visit.next == importer.imports.size())
            {
                progress[visit.module] = Progress::Placed;
                order.push_back(visit.module);
                visits.pop_back();
                continue;
            }
            auto const& name = importer.imports[visit.next++];
            auto const imported = byName.find(name);
            if (imported == byName.end())
                return std::unexpected { std::format(
                    "the module '{}' is missing, which '{}' imports", name, importer.file) };
            if (progress[imported->second] == Progress::Entered)
                return std::unexpected { std::format(
                    "the module '{}' imports itself, through '{}'", name, importer.file) };
            if (progress[imported->second] == Progress::Waiting)
                enter(imported->second);
        }
    }
    return order;
}

} // namespace endo::runtime
