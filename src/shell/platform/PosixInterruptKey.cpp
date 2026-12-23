// SPDX-License-Identifier: Apache-2.0
#include <shell/interactive/InterruptKey.hpp>

#include <termios.h>
#include <unistd.h>

namespace endo::interactive
{

struct InterruptKey::Mode
{
    termios settings {};
};

InterruptKey::InterruptKey(): _before { std::make_unique<Mode>() }
{
    if (tcgetattr(STDIN_FILENO, &_before->settings) != 0)
    {
        _before.reset();
        return;
    }
    auto settings = _before->settings;
    settings.c_lflag |= ISIG;
    settings.c_cc[VINTR] = 0x03;
    for (auto const key: {
             VQUIT,
             VSUSP,
#if defined(VDSUSP)
             VDSUSP,
#endif
         })
        settings.c_cc[key] = _POSIX_VDISABLE;
    // At once and without throwing away what was typed.
    tcsetattr(STDIN_FILENO, TCSANOW, &settings);
}

InterruptKey::~InterruptKey()
{
    if (_before)
        tcsetattr(STDIN_FILENO, TCSANOW, &_before->settings);
}

} // namespace endo::interactive
