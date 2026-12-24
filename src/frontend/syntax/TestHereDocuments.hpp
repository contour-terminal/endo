// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <frontend/syntax/HereDocument.hpp>

namespace endo::frontend::testing
{

/// @return Whether a test of here-documents has nothing to test, since the prompt refuses them, see
///         syntax::HereDocuments. Catch2's SKIP throws, which AddressSanitizer on macOS takes for an error.
[[nodiscard]] inline bool hasNoHereDocuments() noexcept
{
    return syntax::HereDocuments == syntax::HereDocumentSupport::Refused;
}

} // namespace endo::frontend::testing
