// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <string_view>

#include <verifier/Messages.hpp>

using endo::verifier::messageOf;
using endo::verifier::MessageReader;

TEST_CASE("verifier.messages.come_in_any_parts")
{
    auto reader = MessageReader {};
    auto texts = std::string {};
    for (auto const each: messageOf("(check-sat)\n") + messageOf("") + messageOf("12\n34"))
    {
        reader.add(std::string_view { &each, 1 });
        while (auto const text = reader.next())
            texts += "[" + *text + "]";
    }
    CHECK(texts == "[(check-sat)\n][][12\n34]");
    CHECK(!reader.isBroken());

    // All at once, too.
    reader.add(messageOf("a") + messageOf("b"));
    CHECK(reader.next() == "a");
    CHECK(reader.next() == "b");
    CHECK(!reader.next());
}

TEST_CASE("verifier.messages.other_bytes_are_none")
{
    auto const* const bytes = GENERATE("\n", "x\n", "-1\nx", "1x\nx", "a program that writes something else");
    CAPTURE(bytes);
    auto reader = MessageReader {};
    reader.add(bytes);
    CHECK(!reader.next());
    CHECK(reader.isBroken());
    reader.add(messageOf("a"));
    CHECK(!reader.next());
}
