// SPDX-License-Identifier: Apache-2.0
#include <ranges>
#include <vector>

#include <runtime/natives/Library.hpp>
#include <runtime/natives/SystemText.hpp>

namespace endo::runtime::natives
{

Library::Library(Dependencies const& dependencies):
    pathStyle { dependencies.conventions.pathStyle },
    colors { dependencies.colors },
    arguments { dependencies.arguments | std::views::transform(toValidUtf8)
                | std::ranges::to<std::vector>() },
    random { dependencies.random },
    environment { dependencies.variables, dependencies.files, dependencies.conventions },
    files { { .files = dependencies.files,
              .directory = dependencies.directory,
              .entries = dependencies.entries,
              .pathStyle = dependencies.conventions.pathStyle } },
    processes { { .environment = environment,
                  .files = dependencies.files,
                  .manager = dependencies.manager,
                  .provider = dependencies.provider,
                  .control = dependencies.control,
                  .pauser = dependencies.pauser,
                  .endoProgram = dependencies.endoProgram,
                  .streams = dependencies.streams } },
    fetcher { { .downloader = dependencies.downloader,
                .files = dependencies.files,
                .directory = dependencies.directory,
                .random = random } },
    clock { dependencies.steady, dependencies.wall, dependencies.pauser },
    server { dependencies.server },
    connections { dependencies.connections }
{
}

} // namespace endo::runtime::natives
