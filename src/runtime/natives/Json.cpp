// SPDX-License-Identifier: Apache-2.0
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>
#include <runtime/FloatFunctions.hpp>
#include <runtime/natives/Json.hpp>

namespace endo::runtime::natives
{

namespace
{
    /// The step `.name` of a path.
    struct Field
    {
        std::string_view name;
    };

    /// The step `[]` of a path.
    struct AllElements
    {
    };

    /// The step `[2]` of a path.
    struct Element
    {
        uint64_t index = 0;
    };

    using Step = std::variant<Field, AllElements, Element>;

    /// Reads what stands between `[` and `]`.
    std::expected<Step, std::string> readElement(std::string_view text)
    {
        if (text.empty())
            return AllElements {};
        if (text.find_first_not_of("0123456789") != std::string_view::npos)
            return std::unexpected { std::format("the path has [{}], which is not a number", text) };
        auto index = uint64_t { 0 };
        auto const read = std::from_chars(text.data(), text.data() + text.size(), index);
        // No array is that long.
        if (read.ec != std::errc {})
            index = std::numeric_limits<uint64_t>::max();
        return Element { .index = index };
    }

    /// Reads a path.
    std::expected<std::vector<Step>, std::string> readPath(std::string_view path)
    {
        if (path.empty())
            return std::unexpected { std::string { "the path is empty" } };
        auto steps = std::vector<Step> {};
        while (!path.empty())
        {
            if (path.starts_with(".["))
                path.remove_prefix(1);
            if (path.starts_with('['))
            {
                auto const end = path.find(']');
                if (end == std::string_view::npos)
                    return std::unexpected { std::string { "the path has a [ without a ]" } };
                auto step = readElement(path.substr(1, end - 1));
                if (!step)
                    return std::unexpected { std::move(step).error() };
                steps.push_back(*step);
                path.remove_prefix(end + 1);
            }
            else if (path.starts_with('.'))
            {
                path.remove_prefix(1);
                auto const name = path.substr(0, path.find_first_of(".["));
                if (name.empty())
                    return std::unexpected { std::string { "the path has a . without a name" } };
                steps.emplace_back(Field { .name = name });
                path.remove_prefix(name.size());
            }
            else
            {
                return std::unexpected { std::format("the path has no . or [ in front of {}", path) };
            }
        }
        return steps;
    }

    /// What is said about a text that is not JSON; @p position counts bytes from 1.
    std::string notJson(std::size_t position)
    {
        return std::format("the text is not JSON, as byte {} shows", position);
    }

    /// Collects the values at a path while the JSON is read, without keeping anything else of it.
    class Collector final: public nlohmann::json_sax<nlohmann::json>
    {
      public:
        /// @param steps The path; must outlive this object.
        explicit Collector(std::vector<Step> const& steps): _steps { steps } {}

        /// @return The values, or why the text is wrong.
        [[nodiscard]] std::expected<std::vector<std::string>, std::string> takeResult() &&
        {
            if (!_error.empty())
                return std::unexpected { std::move(_error) };
            return std::move(_values);
        }

        bool null() override { return add("null"); }

        bool boolean(bool value) override { return add(value ? "true" : "false"); }

        bool number_integer(number_integer_t value) override
        {
            // Only a number written with a `-` gets here.
            return add(value == 0 ? "-0" : std::to_string(value));
        }

        bool number_unsigned(number_unsigned_t value) override { return add(std::to_string(value)); }

        bool number_float(number_float_t value, string_t const& written) override
        {
            // Whole numbers that do not fit an integer get here, too.
            auto const isWhole = written.find_first_not_of("-0123456789") == std::string::npos;
            return add(isWhole ? written : floatText(value));
        }

        bool string(string_t& value) override { return add(std::move(value)); }

        /// JSON has no such values.
        bool binary(binary_t& /*value*/) override { return false; }

        bool start_object(std::size_t /*size*/) override { return enter(Container::Object); }

        bool key(string_t& name) override
        {
            if (_skippedDepth > 0)
                return true;
            auto& level = _levels.back();
            level.isAtField = name == std::get<Field>(_steps[_levels.size() - 1]).name;
            // The last field with a name counts, so drop what an earlier one gave.
            if (level.isAtField)
                _values.resize(level.firstValue);
            return true;
        }

        bool end_object() override { return leave(); }

        bool start_array(std::size_t /*size*/) override { return enter(Container::Array); }

        bool end_array() override { return leave(); }

        bool parse_error(std::size_t position,
                         std::string const& /*lastToken*/,
                         nlohmann::json::exception const& error) override
        {
            // The message of `error` can end within a character, so it is not used.
            constexpr auto NumberOutOfRange = 406;
            _error = error.id == NumberOutOfRange
                         ? std::format("the text has a number too large for an f64, before byte {}", position)
                         : notJson(position);
            return false;
        }

      private:
        enum class Container : uint8_t
        {
            Object,
            Array,
        };

        /// An object or array on the path that is being read. The step for its content is the one whose index
        /// is the number of levels around it.
        struct Level
        {
            std::size_t firstValue = 0; ///< How many values there were before it.
            uint64_t nextIndex = 0;     ///< Of an array: the index of its next element.
            bool isAtField = false;     ///< Of an object: whether the current field is the one of the step.
        };

        /// Whether the value that comes next is on the path. To be called once for each value.
        bool isNextOnPath()
        {
            if (_skippedDepth > 0)
                return false;
            if (_levels.empty())
                return true;
            auto& level = _levels.back();
            auto const& step = _steps[_levels.size() - 1];
            if (std::holds_alternative<Field>(step))
                return level.isAtField;
            auto const index = level.nextIndex++;
            auto const* const element = std::get_if<Element>(&step);
            return element == nullptr || element->index == index;
        }

        /// Takes a value that is neither object nor array.
        bool add(std::string value)
        {
            if (isNextOnPath() && _levels.size() == _steps.size())
                _values.push_back(std::move(value));
            return true;
        }

        /// Starts an object or array.
        bool enter(Container container)
        {
            if (isNextOnPath() && _levels.size() < _steps.size()
                && std::holds_alternative<Field>(_steps[_levels.size()]) == (container == Container::Object))
                _levels.push_back(Level { .firstValue = _values.size() });
            else
                ++_skippedDepth;
            return true;
        }

        /// Ends an object or array.
        bool leave()
        {
            if (_skippedDepth > 0)
                --_skippedDepth;
            else
                _levels.pop_back();
            return true;
        }

        std::vector<Step> const& _steps;
        std::vector<Level> _levels;
        std::size_t _skippedDepth = 0; ///< How many objects and arrays around are not on the path.
        std::vector<std::string> _values;
        std::string _error;
    };
} // namespace

std::expected<std::vector<std::string>, std::string> jsonQuery(std::string_view path, std::string_view json)
{
    // The parser takes this character for the end of the text.
    if (auto const zero = json.find('\0'); zero != std::string_view::npos)
        return std::unexpected { notJson(zero + 1) };
    return readPath(path).and_then([json](std::vector<Step> const& steps) {
        auto collector = Collector { steps };
        // Reports a failure to the collector as well.
        static_cast<void>(nlohmann::json::sax_parse(json, &collector));
        return std::move(collector).takeResult();
    });
}

} // namespace endo::runtime::natives
