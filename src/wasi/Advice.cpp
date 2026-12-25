// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <format>
#include <ranges>
#include <variant>

#include <isoline/Features.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/cli/ComponentSupport.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/Decoder.hpp>
#include <wasi/Advice.hpp>

namespace endo::wasi
{

namespace
{
    using isoline::cli::VerbArguments;
    using isoline::cli::VerbOption;

    /// How a version of WASI is recognized.
    struct WasiVersion
    {
        std::string_view name; ///< What to call it.
        std::string_view
            sign; ///< What the name of an import of a module, or an export of a component, begins with.
    };

    /// Versions for modules, by what they import.
    constexpr auto ModuleVersions = std::to_array<WasiVersion>({
        { .name = "WASI 0.1 (wasip1)", .sign = "wasi_snapshot_preview1" },
        { .name = "a WASI older than 0.1", .sign = "wasi_unstable" },
    });

    /// Versions for components, by the interface that they are run with.
    constexpr auto ComponentVersions = std::to_array<WasiVersion>({
        { .name = "WASI 0.2 (wasip2)", .sign = "wasi:cli/run@0.2." },
    });

    /// Something that programs can ask for and only get if it was granted.
    struct GrantKind
    {
        std::span<std::string_view const> functions; ///< What the functions that ask for it begin with.
        std::span<VerbOption const> options;         ///< What grants it.
        std::string_view lack;                       ///< What is said of the program.
        std::string_view example;                    ///< The options to write.
    };

    constexpr auto FolderFunctions = std::to_array<std::string_view>({ "wasi:filesystem/preopens" });
    constexpr auto FolderOptions =
        std::to_array<VerbOption>({ VerbOption::Directory, VerbOption::ReadOnlyDirectory });
    constexpr auto NetworkFunctions =
        std::to_array<std::string_view>({ "wasi:sockets/", "wasi:http/client" });
    constexpr auto NetworkOptions = std::to_array<VerbOption>({ VerbOption::AllowLookup,
                                                                VerbOption::AllowConnect,
                                                                VerbOption::AllowBind,
                                                                VerbOption::AllowListen,
                                                                VerbOption::InheritNetwork });

    // Not the environment: most programs look at it without a need, so nearly each failure would come with
    // the advice.
    constexpr auto GrantKinds = std::to_array<GrantKind>({
        { .functions = FolderFunctions,
          .options = FolderOptions,
          .lack = "may not use any folder",
          .example = "--dir ." },
        { .functions = NetworkFunctions,
          .options = NetworkOptions,
          .lack = "may not use the network",
          .example = "--allow-lookup NAME --allow-connect ADDRESS:PORT" },
    });

    /// The first of @p versions whose sign is the start of one of @p names.
    [[nodiscard]] std::optional<std::string_view> findVersion(std::span<WasiVersion const> versions,
                                                              std::ranges::input_range auto&& names)
    {
        for (std::string_view const name: names)
            for (auto const& version: versions)
                if (name.starts_with(version.sign))
                    return version.name;
        return std::nullopt;
    }

    [[nodiscard]] bool isGranted(VerbArguments const& arguments, VerbOption option)
    {
        return arguments.isGiven(option) || !arguments.values(option).empty();
    }
} // namespace

std::optional<std::string_view> unsupportedWasi(std::span<std::byte const> bytes)
{
    if (auto const module = isoline::binary::decodeModule(bytes, isoline::FeatureSet::all()))
        return findVersion(ModuleVersions, module->imports | std::views::transform([&](auto const& entry) {
                                               return isoline::binary::importModuleOf(*module, entry);
                                           }));

    namespace binary = isoline::component::binary;
    auto const component = binary::decodeComponent(
        bytes, isoline::cli::componentRunFeatures(), isoline::component::ComponentLimits {});
    if (!component || component->components.empty())
        return std::nullopt;
    auto names = std::vector<std::string_view> {};
    for (auto const& definition: component->components.front().definitions)
        if (auto const* const entry = std::get_if<binary::ExportDefinition>(&definition))
            names.emplace_back(entry->name.name);
    return findVersion(ComponentVersions, names);
}

std::vector<std::string> missingGrants(VerbArguments const& arguments, std::string_view calls)
{
    auto result = std::vector<std::string> {};
    for (auto const& kind: GrantKinds)
    {
        if (std::ranges::any_of(kind.options,
                                [&](auto const option) { return isGranted(arguments, option); }))
            continue;
        auto const isAskedFor = std::ranges::any_of(calls | std::views::split('\n'), [&](auto const line) {
            return std::ranges::any_of(kind.functions, [&](std::string_view const function) {
                return std::string_view { line }.starts_with(function);
            });
        });
        if (isAskedFor)
            result.push_back(std::format("'{}' {}; to allow it, run: endo wasm run {} {}",
                                         arguments.input,
                                         kind.lack,
                                         kind.example,
                                         arguments.input));
    }
    return result;
}

} // namespace endo::wasi
