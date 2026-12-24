// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/InterruptKey.hpp>

#include <Windows.h>

namespace endo::interactive
{

struct InterruptKey::Mode
{
    DWORD input = 0;
};

InterruptKey::InterruptKey(): _before { std::make_unique<Mode>() }
{
    auto* const console = GetStdHandle(STD_INPUT_HANDLE);
    if (GetConsoleMode(console, &_before->input) == 0)
        _before.reset();
    else
        SetConsoleMode(console, _before->input | ENABLE_PROCESSED_INPUT);
}

InterruptKey::~InterruptKey()
{
    if (_before)
        SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), _before->input);
}

} // namespace endo::interactive
