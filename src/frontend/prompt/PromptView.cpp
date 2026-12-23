// SPDX-License-Identifier: Apache-2.0
#include <utility>

#include <frontend/prompt/PromptViewContents.hpp>

namespace endo::frontend
{

PromptView::PromptView(std::unique_ptr<Contents> contents): _contents { std::move(contents) }
{
}

PromptView::PromptView(PromptView&& other) noexcept = default;
PromptView& PromptView::operator=(PromptView&& other) noexcept = default;
PromptView::~PromptView() = default;

InputStatus PromptView::status() const noexcept
{
    return _contents->status;
}

std::span<Diagnostic const> PromptView::diagnostics() const noexcept
{
    return _contents->diagnostics;
}

std::span<Highlight const> PromptView::highlights() const noexcept
{
    return _contents->highlights;
}

CompletionSpot PromptView::completionAt(uint32_t line, uint32_t column) const
{
    auto const cursor = SourceRange { .line = line, .column = column, .endLine = line, .endColumn = column };
    return { .place = CompletionPlace::None,
             .replaced = cursor,
             .prefix = {},
             .command = {},
             .arguments = {},
             .base = {} };
}

} // namespace endo::frontend
