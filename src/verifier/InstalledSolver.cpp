// SPDX-License-Identifier: Apache-2.0
#include <core/Sha256.hpp>
#include <core/Utf8Path.hpp>
#include <core/Utils.hpp>

#include <format>
#include <string>
#include <utility>

#include <platform/InstallPaths.hpp>
#include <verifier/InstalledSolver.hpp>
#include <verifier/KeptProofs.hpp>
#include <verifier/SolverProcess.hpp>
#include <verifier/SolverWorker.hpp>
#include <verifier/WorkerSolver.hpp>
#include <verifier/Z3Library.hpp>

namespace endo::verifier
{

std::expected<std::unique_ptr<Solver>, SolverError> openInstalledSolver()
{
    auto const program = platform::executablePath();
    if (!program)
        return std::unexpected(SolverError::NotRun);
    return WorkerSolver::open(
        [path = *program] { return startSolverProcess(path, { std::string { SolverOption } }); });
}

std::expected<std::unique_ptr<Solver>, SolverError> openKeepingSolver(core::platform::FileSystem const& files,
                                                                      std::filesystem::path const& folder,
                                                                      std::filesystem::path const& program)
{
    // To ask Z3 for its version would mean to load it. Another one is another file.
    auto const library = z3File();
    auto const size = library ? files.fileSize(*library) : std::unexpected { std::string {} };
    auto const time = library ? files.lastWriteTime(*library) : std::unexpected { std::string {} };
    if (!size || !time)
        return openInstalledSolver();
    auto identity =
        std::format("{} {} {}", core::pathToUtf8(*library), *size, time->time_since_epoch().count());
    auto const name =
        core::toLowerHexString(core::Sha256::hash(core::pathToUtf8(files.weaklyCanonical(program))));
    return std::make_unique<KeptProofs>(
        openInstalledSolver,
        std::move(identity),
        std::make_unique<ProofFile>(files, folder / std::format("{}.proofs", name)));
}

} // namespace endo::verifier
