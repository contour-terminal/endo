// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include <platform/EnvironmentBlock.hpp>

using namespace endo::platform;

namespace
{
bool contains(std::vector<std::string> const& v, std::string const& s)
{
    return std::ranges::find(v, s) != v.end();
}
} // namespace

TEST_CASE("mergeEnvironment adds new variable")
{
    auto const base = std::vector<std::string> { "A=1" };
    auto const result = mergeEnvironment(base, { { "B", "2" } }, EnvNameCase::Sensitive);
    CHECK(result.size() == 2);
    CHECK(contains(result, "A=1"));
    CHECK(contains(result, "B=2"));
}

TEST_CASE("mergeEnvironment overrides existing variable")
{
    auto const base = std::vector<std::string> { "A=1", "B=2" };
    auto const result = mergeEnvironment(base, { { "A", "9" } }, EnvNameCase::Sensitive);
    CHECK(result.size() == 2);
    CHECK(contains(result, "A=9"));
    CHECK(!contains(result, "A=1"));
    CHECK(contains(result, "B=2"));
}

TEST_CASE("mergeEnvironment case-insensitive override")
{
    auto const base = std::vector<std::string> { "PATH=x" };

    auto const insensitive = mergeEnvironment(base, { { "Path", "y" } }, EnvNameCase::Insensitive);
    REQUIRE(insensitive.size() == 1);
    CHECK(insensitive[0] == "Path=y");

    auto const sensitive = mergeEnvironment(base, { { "Path", "y" } }, EnvNameCase::Sensitive);
    CHECK(sensitive.size() == 2);
    CHECK(contains(sensitive, "PATH=x"));
    CHECK(contains(sensitive, "Path=y"));
}

TEST_CASE("mergeEnvironment keeps drive entries")
{
    auto const base = std::vector<std::string> { "=C:=C:\\x", "A=1" };
    auto const result = mergeEnvironment(base, { { "B", "2" } }, EnvNameCase::Insensitive);
    CHECK(contains(result, "=C:=C:\\x"));
    CHECK(result.size() == 3);
}

TEST_CASE("mergeEnvironment value verbatim")
{
    auto const result = mergeEnvironment({}, { { "X", "a=b c \xC3\xBC" } }, EnvNameCase::Sensitive);
    REQUIRE(result.size() == 1);
    CHECK(result[0] == "X=a=b c \xC3\xBC");
}

namespace
{
/// A fixed environment for the OverlayEnvironment tests.
class FixedEnvironment final: public core::Environment
{
  public:
    explicit FixedEnvironment(std::vector<std::pair<std::string, std::string>> entries):
        _entries { std::move(entries) }
    {
    }

    [[nodiscard]] std::optional<std::string> get(std::string_view name) const override
    {
        auto const it = std::ranges::find_if(_entries, [&](auto const& e) { return e.first == name; });
        return it != _entries.end() ? std::optional { it->second } : std::nullopt;
    }

  private:
    std::vector<std::pair<std::string, std::string>> _entries;
};
} // namespace

TEST_CASE("OverlayEnvironment prefers the overlay and falls back to the base")
{
    auto const base = FixedEnvironment { { { "PATH", "/usr/bin" }, { "HOME", "/home/u" } } };
    auto const overlay = EnvironmentOverlay { { "PATH", "/opt/bin" } };
    auto const view = OverlayEnvironment { base, overlay, EnvNameCase::Sensitive };
    CHECK(view.get("PATH") == "/opt/bin");
    CHECK(view.get("HOME") == "/home/u");
    CHECK_FALSE(view.get("NOPE").has_value());
}

TEST_CASE("OverlayEnvironment matches names by the given case rule")
{
    auto const base = FixedEnvironment { { { "PATH", "base" } } };
    auto const overlay = EnvironmentOverlay { { "Path", "overlay" } };
    CHECK(OverlayEnvironment { base, overlay, EnvNameCase::Insensitive }.get("PATH") == "overlay");
    CHECK(OverlayEnvironment { base, overlay, EnvNameCase::Sensitive }.get("PATH") == "base");
}

TEST_CASE("mergeEnvironment keeps the last of overlay entries with the same name")
{
    auto const overlay = EnvironmentOverlay { { "FOO", "a" }, { "Foo", "b" } };

    auto const insensitive = mergeEnvironment({}, overlay, EnvNameCase::Insensitive);
    REQUIRE(insensitive.size() == 1);
    CHECK(insensitive[0] == "Foo=b");

    auto const sensitive = mergeEnvironment({}, overlay, EnvNameCase::Sensitive);
    CHECK(sensitive.size() == 2);
    CHECK(contains(sensitive, "FOO=a"));
    CHECK(contains(sensitive, "Foo=b"));
}

TEST_CASE("OverlayEnvironment takes the last of overlay entries with the same name")
{
    auto const base = FixedEnvironment { { { "FOO", "base" } } };
    auto const overlay = EnvironmentOverlay { { "FOO", "a" }, { "Foo", "b" } };
    CHECK(OverlayEnvironment { base, overlay, EnvNameCase::Insensitive }.get("FOO") == "b");
    CHECK(OverlayEnvironment { base, overlay, EnvNameCase::Sensitive }.get("FOO") == "a");
}
