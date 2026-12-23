// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

/// Programs that the tests of the parser change, and random numbers to choose the changes.
namespace endo::frontend::syntax::testing
{

/// Numbers that look random and are the same on every platform and in every run.
struct Random
{
    uint64_t state; ///< The last number; not 0.

    /// @return The next number.
    [[nodiscard]] uint64_t next() noexcept
    {
        constexpr auto Factor = uint64_t { 48'271 };
        constexpr auto Modulus = uint64_t { 2'147'483'647 };
        state = state * Factor % Modulus;
        return state;
    }
};

/// Sources that contain every construct, without mistakes.
inline constexpr auto Programs = std::to_array<std::string_view>({
    R"(let rec fact (n: i64): i64 =
    if n <= 1 then 1
    elif n == 2 then 2
    else n * fact (n - 1)
and other x = x[0].a?.b ?| -1

print (fact 5)
)",
    R"(let classify n =
    match n, true with
    | 0, _ -> "zero"
    | Some (x, 'y'), false when x > 1 && !y ->
        let mut z = x
        z <- z ** 2
        $"a{z + 1}b{{c}}\u{e9}{f "x\u{41}"}"
    | _ -> (* a
 comment *) 'other'
)",
    R"(for (a, b) in [for x in 1..2..9 when p x -> (x, x)] do
    while a < b do
        if a == 5MB then break else continue
        r.value <- xs |> filter (_ != 0) |> map _.name
)",
    R"(let r = { base with
    a = fun x y -> { let q = x; q :: ys @ zs }
    b = 1.5h }
try seq { yield 1; yield! rest } with
| Error e -> lazy e
try f >> g << h finally close ()
let s = let t = 5 in t % 2
)",
    R"(uses fs.read, net

import Tools.Text
open Math with (square, cube)

module Shapes =
    type Shape<'a, 'n: bigint> =
        | Circle of radius: f64
        | Poly of list<(f64 where self > 0.0)> * Vec<('a, i64), ('n + 1)>
        | Empty
    type Range = { low: i64; high: i64 -> str } where self.low < 9
    let private area { low; high = Some h; _ } = h
let total = 1
)",
    R"(let rec at (xs: list<'a>) (i: i64 where i >= 0) (f: (x: 'a) -> str uses net): 'a
    uses fs.read, env
    requires i < length xs && forall (_ != "") xs
    ensures result == 'n
    decreases (xs, i)
  = match xs, i with
    | first :: _, 0 -> first
    | [_; b] as all, 1 | _ :: (b :: all), 1 ->
        assert length all > 1
        assume b > 0 because "checked"
        b
    | { x = 'a' | 'b' }, _ -> unreachable
)",
    R"(let Counter with
    get (): i64 = count
    and set (v) =
        while v > 0 do
            invariant v >= 0
            decreases v
            count <- v
let export HOME = 'x'
'text' |> print
)",
    R"cmd(let deploy (host: str) ...args =
    let log = (& git log --format='%H %s' -n 5 | (lines))?
    & { TOKEN = env "T" ?| ""; N = 1 } ./deploy.sh ...args --to=$"{host}/x {f { a = "}" }}"
    match log with
    | [] -> & echo "none" ~/x *.txt file{1,2} [a-z]? > out.txt 2>&1
    | first :: _ ->
        & grep (first) a#b http://x/y  # comment
            -v é
            | head -n 1 | "sort" (* c *) -u
    | _ -> & 7z a x.7z ...(f args) &>> log
if (& test -f x) then
    & rm (x) -- -
else & true

[(& a b); (& c)] |> each (fun x -> & echo (x))
let t = & date
    | (trim)
)cmd",
});

} // namespace endo::frontend::syntax::testing
