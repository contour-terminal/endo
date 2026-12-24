// SPDX-License-Identifier: Apache-2.0
#include "CheckSignatures.hpp"

#include <algorithm>
#include <expected>
#include <format>

#include "ReplaceFile.hpp"
#include <frontend/Diagnostic.hpp>
#include <frontend/check/FileKind.hpp>
#include <frontend/check/Signatures.hpp>

namespace endo::check
{

namespace
{
    using core::platform::FileSystem;

    /// Writes one file, unless it is right already.
    /// @return Whether it was written, or why not.
    [[nodiscard]] std::expected<bool, std::string> write(FileSystem const& fs,
                                                         ModuleSignatures const& signatures)
    {
        auto const& [path, text] = signatures;
        if (!fs.exists(path))
            return fs.createNewFile(path)
                .and_then([&] { return replaceContent(fs, path, text); })
                .transform([] { return true; })
                .transform_error([&](std::string const& message) {
                    // An empty file would seem to be of somebody else.
                    if (fs.fileSize(path).value_or(1) != 0)
                        return message;
                    auto const removed = fs.remove(path);
                    return removed ? message : std::format("{}; {}", message, removed.error());
                });
        return fs.readFile(path).and_then([&](std::string const& old) -> std::expected<bool, std::string> {
            if (old == text)
                return false;
            if (!frontend::hasSignatureHeader(old))
                return std::unexpected { std::string {
                    "'endo check --signatures' has not written it; delete it first" } };
            return replaceContent(fs, path, text).transform([] { return true; });
        });
    }
} // namespace

std::filesystem::path signatureFileOf(std::filesystem::path const& module)
{
    auto path = module;
    path.replace_extension(frontend::InterfaceExtension);
    return path;
}

std::optional<ModuleSignatures> signaturesFor(frontend::Checker& checker, InputFile const& module)
{
    auto const file = checker.examine(module.source, module.path);
    if (!file.faultyModules.empty()
        || std::ranges::contains(
            file.diagnostics, frontend::Severity::Error, &frontend::Diagnostic::severity))
        return std::nullopt;
    return ModuleSignatures { .path = signatureFileOf(module.path),
                              .text = frontend::signaturesOf(file.typed, file.imported, file.source) };
}

SignatureOutcome writeSignatures(FileSystem const& fs, std::span<ModuleSignatures const> signatures)
{
    auto outcome = SignatureOutcome {};
    for (auto const& each: signatures)
    {
        auto const isWritten = write(fs, each);
        if (!isWritten)
            outcome.failures.push_back({ .path = each.path, .message = isWritten.error() });
        else if (*isWritten)
            outcome.written.push_back(each.path);
    }
    return outcome;
}

SignatureState stateOfSignatures(FileSystem const& fs, frontend::Checker& checker, InputFile const& module)
{
    auto const path = signatureFileOf(module.path);
    if (!fs.isRegularFile(path))
        return SignatureState::Current;
    auto const old = fs.readFile(path);
    if (!old || !frontend::hasSignatureHeader(*old))
        return SignatureState::Current;
    auto const now = signaturesFor(checker, module);
    if (!now)
        return SignatureState::NotKnown;
    return now->text == *old ? SignatureState::Current : SignatureState::OutOfDate;
}

} // namespace endo::check
