// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <shell/ui/PromptConfig.hpp>

#include <core/tui/Terminal.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include <runtime/ShellProperties.hpp>

/// @file SettingsOfShell.hpp
/// The properties of the shell, such as `Prompt.layout`, over plain structs that the prompt reads.

namespace endo::engine
{

class Engine;
class PromptMessages;

/// What the properties of the shell set.
struct ShellSettings
{
    /// The look of the prompt. Its functions have the names of the properties, see PropertyFunctions.
    PromptConfig prompt;
    bool lsIcons = true;          ///< Whether `ls` shows icons.
    bool lsDirectorySlash = true; ///< Whether `ls` shows a slash behind directories.
    bool hyperlinks = true;       ///< Whether paths can be clicked, in the prompt and in what commands print.
    bool integration = true;      ///< Whether the terminal is told about prompts, commands and the directory.
    bool isInteractive = false;   ///< Whether a user types the commands.
};

/// How a property can be used.
enum class PropertyUse : uint8_t
{
    Plain,    ///< It has a value, which can be read and set.
    Function, ///< It is a function that the shell calls. The session keeps it.
    ReadOnly, ///< It has a value, which can only be read.
};

/// A property of the shell.
struct PropertyDescription
{
    std::string_view name; ///< Its name.
    std::string_view type; ///< Its type, as the front end writes it.
    PropertyUse use {};    ///< How it can be used.
};

/// @return All properties, in the order of the front end's table, which has to say the same of them.
[[nodiscard]] std::span<PropertyDescription const> describeProperties() noexcept;

/// The properties of the shell, as programs of the prompt read and set them.
class SettingsOfShell final: public runtime::ShellProperties
{
  public:
    /// Starts with the preset `EndoSignature`.
    /// @param scheme Whether the terminal is dark or light; presets have colors for both.
    /// @param isInteractive Whether a user types the commands.
    SettingsOfShell(core::tui::ColorScheme scheme, bool isInteractive);

    [[nodiscard]] runtime::PropertyChange set(std::string_view name,
                                              runtime::PropertyValue const& value) noexcept override;
    [[nodiscard]] std::optional<runtime::PropertyValue> get(std::string_view name) noexcept override;
    [[nodiscard]] std::span<std::string_view const> names() const noexcept override;

    /// @return The settings now. Stays valid, and changes, as long as this object.
    [[nodiscard]] ShellSettings const& settings() const noexcept { return _settings; }

    /// @return Whether a setting has changed since the last call, or at the first one. Then what reads the
    ///         settings has to be told, but only once no program runs any more.
    [[nodiscard]] bool takeChange() noexcept { return std::exchange(_hasChanged, false); }

    /// Follows a terminal that has become dark or light. Only the colors that the preset chooses by that
    /// change.
    /// @param scheme What it is now.
    void setColorScheme(core::tui::ColorScheme scheme);

  private:
    ShellSettings _settings;
    core::tui::ColorScheme _scheme;
    bool _hasChanged = true;
};

/// Calls the functions that programs have set as properties, for a prompt that is drawn. All functions of one
/// prompt share a budget of time.
///
/// Whatever goes wrong with one is told once, and again after another function was set.
class PropertyFunctions
{
  public:
    /// How often in a row a function may take too long. After that it is not called any more, since each
    /// prompt would wait for it. It only counts if the function had at least half of the budget: else others
    /// have used it up.
    static constexpr auto MostTimeouts = 3;

    /// How long all functions of a prompt may take together.
    static constexpr auto DefaultBudget = std::chrono::milliseconds { 2000 };

    /// @param engine Calls the functions; must outlive this object.
    /// @param messages Shows what goes wrong; must outlive this object.
    /// @param budget How long all functions of a prompt may take together.
    PropertyFunctions(Engine& engine,
                      PromptMessages& messages,
                      std::chrono::milliseconds budget = DefaultBudget) noexcept:
        _engine { &engine }, _messages { &messages }, _budget { budget }, _left { budget }
    {
    }

    /// Has to be called before each new prompt: its functions have the whole budget again.
    void startPrompt() noexcept { _left = _budget; }

    /// Asks a function for its text.
    /// @param name The property, such as `Prompt.indicator`.
    /// @return The text, or its last one if there was not enough time. Nothing if no function is set, if it
    ///         failed or was given up, or if the text is empty. Then what the preset says counts.
    [[nodiscard]] std::optional<std::string> value(std::string const& name);

  private:
    /// What is known of the function of a property.
    struct Record
    {
        std::weak_ptr<void const> function; ///< Which one.
        std::optional<std::string> last;    ///< What it gave when it was last asked, if it did.
        bool wasTold = false;               ///< Whether the user knows that it fails.
        int timeouts = 0;                   ///< How often in a row it has taken too long.
    };

    Engine* _engine;                        ///< Never null.
    PromptMessages* _messages;              ///< Never null.
    std::chrono::milliseconds _budget;      ///< Of each prompt.
    std::chrono::milliseconds _left;        ///< Of that, for the prompt that is drawn.
    std::map<std::string, Record> _records; ///< By the names of the properties.
};

} // namespace endo::engine
