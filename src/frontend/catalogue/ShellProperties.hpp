// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include <frontend/syntax/Table.hpp>
#include <typedtree/Effects.hpp>

namespace endo::frontend
{

/// How a property of the shell can be used.
enum class PropertyForm : uint8_t
{
    Plain,    ///< It has a value, which can be read and set: `Prompt.get` and `Prompt.set` in the tree.
    Function, ///< The shell calls the function that is assigned to it: `Prompt.setFunction`, and no reading.
    ReadOnly, ///< It can only be read: `Prompt.get`.
};

/// What a file can do with the properties of the shell.
enum class PropertyAccess : uint8_t
{
    None,     ///< Nothing: a script or module.
    ReadOnly, ///< Only read them: a completer, since it runs while a line is typed.
    Full,     ///< Read and set them: `init.endo`, a directory config, a sourced file and the prompt.
};

/// A property of the shell, such as `Prompt.layout`. See PropertyAccess for the files that have them.
struct ShellProperty
{
    std::string_view name;        ///< Its name, which is also the text that the runtime gets.
    std::string_view type;        ///< Its type as it is written in Natives.endoi.
    PropertyForm form {};         ///< How it can be used.
    std::string_view before;      ///< Its name before the language became strict, for error messages.
    std::string_view description; ///< What it is, for completion and help.
};

/// What reading or setting a property of the shell does. The lowering makes calls of `Prompt.get`,
/// `Prompt.set` and `Prompt.setFunction` of it, whose effects these are.
inline constexpr auto ShellPropertyEffects = typedtree::EffectSet { typedtree::Effect::State };

/// All properties of the shell. The resolver, the checker, the lowering and completion read this table.
///
/// The shell implements it. It gets the value of a union such as `Prompt.Layout` as the number of the case,
/// so the order of the cases in Natives.endoi is a part of the agreement with it. A new case goes to the end.
inline constexpr auto ShellProperties = std::to_array<ShellProperty>({
    { .name = "Prompt.preset",
      .type = "Prompt.Preset",
      .form = PropertyForm::Plain,
      .before = "shell_prompt_preset",
      .description = "The look of the prompt as a whole. Sets all other properties of the prompt." },
    { .name = "Prompt.indicator",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_indicator",
      .description = "Gives the text in front of the input, with the blank behind it." },
    { .name = "Prompt.layout",
      .type = "Prompt.Layout",
      .form = PropertyForm::Plain,
      .before = "shell_prompt_layout",
      .description = "How the parts of the prompt are arranged." },
    { .name = "Prompt.separator",
      .type = "Prompt.Separator",
      .form = PropertyForm::Plain,
      .before = "shell_prompt_separator",
      .description = "What stands between the parts of the prompt." },
    { .name = "Prompt.transient",
      .type = "Prompt.Transient",
      .form = PropertyForm::Plain,
      .before = "shell_prompt_transient",
      .description = "What remains of the prompt once a command runs." },
    { .name = "Prompt.durationThreshold",
      .type = "i64",
      .form = PropertyForm::Plain,
      .before = "shell_prompt_duration_threshold",
      .description = "How many milliseconds a command must run for the prompt to show its duration." },
    { .name = "Prompt.spacing",
      .type = "i64",
      .form = PropertyForm::Plain,
      .before = "shell_prompt_spacing",
      .description = "The number of empty lines above and below the prompt, 0 or 1." },
    { .name = "Shell.exitConfirmTimeout",
      .type = "i64",
      .form = PropertyForm::Plain,
      .before = "shell_exit_confirm_timeout",
      .description = "Within how many milliseconds a second Ctrl-D ends the shell; 0 ends it at the first." },
    { .name = "Shell.lsIcons",
      .type = "bool",
      .form = PropertyForm::Plain,
      .before = "shell_ls_icons",
      .description = "Whether 'ls' shows icons." },
    { .name = "Shell.lsDirectorySlash",
      .type = "bool",
      .form = PropertyForm::Plain,
      .before = "shell_ls_directory_slash",
      .description = "Whether 'ls' shows a slash behind the names of directories." },
    { .name = "Shell.hyperlinks",
      .type = "bool",
      .form = PropertyForm::Plain,
      .before = "shell_hyperlinks",
      .description = "Whether paths in the prompt and in the output of commands can be clicked." },
    { .name = "Shell.integration",
      .type = "bool",
      .form = PropertyForm::Plain,
      .before = "shell_integration",
      .description = "Whether the shell tells the terminal about prompts, commands and the directory." },
    { .name = "Shell.isInteractive",
      .type = "bool",
      .form = PropertyForm::ReadOnly,
      .before = "shell_is_interactive",
      .description = "Whether the shell reads its commands from a user." },
    { .name = "Prompt.colorBackground",
      .type = "str",
      .form = PropertyForm::Plain,
      .before = "shell_prompt_color_background",
      .description = "The color behind the prompt, 'transparent', or 'theme' for that of the preset." },
    { .name = "Prompt.colorPath",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_path",
      .description = "Gives the color of the working directory." },
    { .name = "Prompt.colorGitClean",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_git_clean",
      .description = "Gives the color of a git branch without changes." },
    { .name = "Prompt.colorGitDirty",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_git_dirty",
      .description = "Gives the color of a git branch with changes." },
    { .name = "Prompt.colorGitStaged",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_git_staged",
      .description = "Gives the color of a git branch with staged changes." },
    { .name = "Prompt.colorIndicator",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_indicator",
      .description = "Gives the color of the indicator." },
    { .name = "Prompt.colorIndicatorError",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_indicator_error",
      .description = "Gives the color of the indicator after a command that failed." },
    { .name = "Prompt.colorExitCode",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_exit_code",
      .description = "Gives the color of the exit code of a command that failed." },
    { .name = "Prompt.colorDuration",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_duration",
      .description = "Gives the color of the duration of the last command." },
    { .name = "Prompt.colorHostname",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_hostname",
      .description = "Gives the color of the name of the machine." },
    { .name = "Prompt.colorUsername",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_username",
      .description = "Gives the color of the name of the user." },
    { .name = "Prompt.colorSeparator",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_separator",
      .description = "Gives the color of what stands between the parts of the prompt." },
    { .name = "Prompt.colorBadge",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_badge",
      .description = "Gives the color behind the text of a badge." },
    { .name = "Prompt.colorBadgeText",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_badge_text",
      .description = "Gives the color of the text of a badge." },
    { .name = "Prompt.colorClock",
      .type = "unit -> str",
      .form = PropertyForm::Function,
      .before = "shell_prompt_color_clock",
      .description = "Gives the color of the time of day." },
});

/// The functions of Natives.endoi that change the session of the user, so only files with
/// PropertyAccess::Full have them. `Shell.setUserVariable` is none of them: it only writes to the terminal,
/// as scripts do.
inline constexpr auto SessionFunctions = std::to_array<std::string_view>(
    { "Shell.bind", "Shell.loadEnvironment", "Shell.resetBindings", "Shell.unbind" });

/// @param name A name, as in `Prompt.layout`.
/// @return The property with it, or null if there is none.
[[nodiscard]] constexpr ShellProperty const* findShellProperty(std::string_view name) noexcept
{
    return syntax::findRow(ShellProperties, name, &ShellProperty::name);
}

} // namespace endo::frontend
