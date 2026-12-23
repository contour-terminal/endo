// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>

#include <frontend/check/FileKind.hpp>

using namespace endo::frontend;
using endo::typedtree::FileKind;

TEST_CASE("FileKind: the name of a file tells how it is used", "[frontend][modules]")
{
    struct Sample
    {
        std::string_view path;
        FileKind kind;
    };

    constexpr auto Samples = std::to_array<Sample>({
        // Modules
        { .path = "SshHosts.endo", .kind = FileKind::Module },
        { .path = "/a/b/SshHosts.endo", .kind = FileKind::Module },
        { .path = "completers/SshHosts.endo", .kind = FileKind::Module },
        { .path = "M.endo", .kind = FileKind::Module },
        { .path = "Http2_x.endo", .kind = FileKind::Module },
        { .path = "M\u00F6rtel.endo", .kind = FileKind::Module },
        { .path = "Mo\u0308rtel.endo", .kind = FileKind::Module },
        // Session files
        { .path = "init.endo", .kind = FileKind::Session },
        { .path = "/home/a/.config/endo/init.endo", .kind = FileKind::Session },
        { .path = ".local-env.endo", .kind = FileKind::Session },
        { .path = "a/.local-env.endo", .kind = FileKind::Session },
        { .path = "completers/ssh.endo", .kind = FileKind::Session },
        { .path = "/a/completers/ssh-copy-id.endo", .kind = FileKind::Session },
        { .path = "a/completers/./ssh.endo", .kind = FileKind::Session },
        // Scripts
        { .path = "deploy.endo", .kind = FileKind::Script },
        { .path = "deploy", .kind = FileKind::Script },
        { .path = "Deploy", .kind = FileKind::Script },
        { .path = "Deploy.sh", .kind = FileKind::Script },
        { .path = "Deploy.ENDO", .kind = FileKind::Script },
        { .path = "Deploy.old.endo", .kind = FileKind::Script },
        { .path = "Deploy all.endo", .kind = FileKind::Script },
        { .path = "init", .kind = FileKind::Script },
        { .path = "completers/sub/ssh.endo", .kind = FileKind::Script },
        { .path = "mycompleters/ssh.endo", .kind = FileKind::Script },
        { .path = ".endo", .kind = FileKind::Script },
        { .path = "", .kind = FileKind::Script },
    });
    for (auto const& sample: Samples)
    {
        INFO(sample.path);
        CHECK(fileKindOf(core::pathFromTrustedUtf8(sample.path)) == sample.kind);
    }
}

TEST_CASE("FileKind: a completer cannot set the properties of the shell", "[frontend][modules][properties]")
{
    struct Sample
    {
        std::string_view path;
        PropertyAccess access;
    };

    constexpr auto Samples = std::to_array<Sample>({
        { .path = "/home/a/.config/endo/init.endo", .access = PropertyAccess::Full },
        { .path = "a/.local-env.endo", .access = PropertyAccess::Full },
        { .path = "completers/ssh.endo", .access = PropertyAccess::ReadOnly },
        { .path = "/a/completers/./ssh-copy-id.endo", .access = PropertyAccess::ReadOnly },
        { .path = "completers/SshHosts.endo", .access = PropertyAccess::None },
        { .path = "deploy.endo", .access = PropertyAccess::None },
        { .path = "", .access = PropertyAccess::None },
    });
    for (auto const& sample: Samples)
    {
        INFO(sample.path);
        CHECK(propertyAccessOf(core::pathFromTrustedUtf8(sample.path)) == sample.access);
    }
}
