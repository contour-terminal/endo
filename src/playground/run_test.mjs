// SPDX-License-Identifier: Apache-2.0
//
// Tests of run.mjs that no test of endo-test can stand for: `node --test run_test.mjs`.

import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { test } from 'node:test';
import createEndoCompiler from './endo-playground.mjs';
import { Playground } from './run.mjs';

const playground = await Playground.create(
    createEndoCompiler, await readFile(new URL('values.wasm', import.meta.url)));

/// Runs a program, which must have no mistake.
async function run(source, poll) {
    const { modules, diagnostics } = playground.compile(source, 'test.endo');
    assert.deepEqual(diagnostics.filter(({ severity }) => severity === 0), []);
    const output = ['', ''];
    const ending = await playground.run(modules, (stream, text) => (output[stream] += text), poll);
    return { ...ending, output: output[0], errors: output[1] };
}

test('a program that is ended on the spot is stopped, and the next one runs', async () => {
    const deep = await run(`uses console
let rec down (n: i64): i64 = if n == 0 then 0 else 1 + down (n - 1)
println (down 100000000)
`);
    assert.equal(deep.message, 'test.endo: out of stack');
    assert.equal(deep.stopped, true);
    const large = await run(`uses console
println (repeat 9000000000000 "x")
`);
    assert.equal(large.message, 'test.endo: out of memory');
    assert.equal(large.stopped, true);
    const next = await run('uses console\nprintln 1\n');
    assert.deepEqual([next.code, next.stopped, next.output], [0, false, '1\n']);
});

test('a failed check is the end that endo gives it', async () => {
    const { code, message, stopped } = await run(`uses console
let divide (a: i64) (b: i64): i64 = a / b
println (divide 1 0)
`);
    assert.deepEqual([code, message, stopped], [1, 'test.endo:2:37: check failed: division by zero', false]);
});

test('a program that needs a system does not start', async () => {
    const { output, unavailable } = await run('uses console, process\nprintln 1\n& echo hello\n');
    assert.deepEqual([output, unavailable], ['', ['&']]);
});

test('a program that prints nothing asks again and again', async () => {
    let count = 0;
    await run(`uses console
let rec count (n: i64): i64 = if n == 0 then 0 else count (n - 1)
println (count 100000)
`, () => (count += 1));
    assert.ok(count > 10, `${count} times`);
});

test('U+0000 does not end the source', () => {
    const { modules, diagnostics } = playground.compile('uses console\nprintln "before"\n\0println "behind"\n');
    assert.equal(modules.length, 0);
    assert.ok(diagnostics.some(({ range }) => range.line === 3));
});

test('only the first of many mistakes have their line', () => {
    const { diagnostics } = playground.compile(Array.from({ length: 300 }, (_, n) => `let a${n}: str = 1\n`).join(''));
    assert.ok(diagnostics.length >= 300);
    assert.equal(diagnostics.filter(({ text }) => text !== '').length, 100);
});

test('the words of a program are known, also with a mistake and with a module', () => {
    const [Keyword, Comment, Variable, Function, Type] = [0, 2, 5, 6, 8];
    const Definition = 1;
    const source = 'import Tools\n// 😀 note\nlet x: i64 = Tools.twice 2\nlet y = \n';
    const parts = playground.colours(source, 'test.endo', { Tools: 'let twice (n: i64): i64 = n * 2\n' });
    const kindOf = (line, word) => {
        const start = source.split('\n')[line].indexOf(word);
        return parts.find((part) => part[0] === line && part[1] === start && part[2] === word.length)?.slice(3);
    };
    assert.deepEqual(kindOf(0, 'import'), [Keyword, 0]);
    // As long as JavaScript counts it.
    assert.deepEqual(kindOf(1, '// 😀 note'), [Comment, 0]);
    assert.deepEqual(kindOf(2, 'x'), [Variable, Definition]);
    assert.equal(kindOf(2, 'i64')[0], Type);
    assert.equal(kindOf(2, 'twice')[0], Function);
    assert.deepEqual(kindOf(3, 'let'), [Keyword, 0]);
    // Without the module, nobody knows what `twice` is.
    assert.notDeepEqual(playground.colours(source, 'test.endo'), parts);
});

test('what goes to threads runs on the only one that there is', async () => {
    const { output, message } = await run(`uses console, threads
let base = 10
let list = [1; 2; 3] |> Thread.map (fun n -> [n; base] |> Thread.map (fun m -> $"{m}!"))
println list
println (Thread.both (fun () -> 1) (fun () -> "a"))
`);
    assert.deepEqual([output, message], ['[["1!"; "10!"]; ["2!"; "10!"]; ["3!"; "10!"]]\n(1, "a")\n', '']);
    const failed = await run(`uses console, threads
let share (n: i64): i64 = 6 / n
println ([1; 0] |> Thread.map share)
`);
    assert.equal(failed.message, 'test.endo:2:27: check failed: division by zero');
});
