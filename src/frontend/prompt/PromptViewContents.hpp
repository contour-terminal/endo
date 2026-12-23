// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <vector>

#include <frontend/prompt/PromptView.hpp>

namespace endo::frontend
{

/// What a view of a line has found out. Only for PromptView and for PromptFrontEnd, which makes it.
struct PromptView::Contents
{
    InputStatus status {};               ///< What can be done with the line.
    std::vector<Diagnostic> diagnostics; ///< What is wrong or suspicious.
    std::vector<Highlight> highlights;   ///< How it is shown.
};

} // namespace endo::frontend
