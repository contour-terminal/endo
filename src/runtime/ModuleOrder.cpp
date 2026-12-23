// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <format>
#include <map>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <runtime/ModuleOrder.hpp>

namespace endo::runtime
{

namespace
{
    /// How a message names @p module. A command typed at the prompt is in no file.
    std::string nameIn(codegen::CompiledModule const& module)
    {
        return module.file.empty() ? std::string { "the command" } : std::format("'{}'", module.file);
    }
} // namespace

std::expected<std::vector<std::size_t>, std::string> initialisationOrder(
    std::span<codegen::CompiledModule const> modules, std::function<bool(std::string_view)> const& isLoaded)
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

    auto const positions = std::views::iota(std::size_t { 0 }, modules.size());
    auto byName = std::map<std::string_view, std::size_t> {};
    auto imported = std::set<std::string_view> {};
    for (auto const position: positions)
    {
        auto const& module = modules[position];
        imported.insert_range(module.imports);
        if (isLoaded(module.name))
            continue;
        // Scripts and prompt commands have no name, and nobody can import them.
        if (module.name.empty())
            continue;
        auto const [known, isNew] = byName.emplace(module.name, position);
        if (!isNew)
            return std::unexpected { std::format("there are two modules named '{}': '{}' and '{}'",
                                                 module.name,
                                                 modules[known->second].file,
                                                 module.file) };
    }

    auto order = std::vector<std::size_t> {};
    auto progress = std::vector(modules.size(), Progress::Waiting);
    // Not recursive, so that the length of a chain of imports does not matter.
    auto visits = std::vector<Visit> {};
    for (auto const position: positions)
        if (isLoaded(modules[position].name))
            progress[position] = Progress::Placed;
    auto const enter = [&](std::size_t module) {
        progress[module] = Progress::Entered;
        visits.push_back({ .module = module });
    };
    // First those that nobody imports, as only the import lines may decide about the others. What is left
    // then imports itself.
    auto roots = positions
                 | std::views::filter([&](std::size_t it) { return !imported.contains(modules[it].name); })
                 | std::ranges::to<std::vector>();
    roots.append_range(positions);
    for (auto const root: roots)
    {
        if (progress[root] == Progress::Waiting)
            enter(root);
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
            if (isLoaded(name))
                continue;
            auto const found = byName.find(name);
            if (found == byName.end())
                return std::unexpected { std::format(
                    "the module '{}' is missing, which {} imports", name, nameIn(importer)) };
            if (progress[found->second] == Progress::Entered)
                return std::unexpected { std::format(
                    "the module '{}' imports itself, through {}", name, nameIn(importer)) };
            if (progress[found->second] == Progress::Waiting)
                enter(found->second);
        }
    }
    return order;
}

} // namespace endo::runtime
