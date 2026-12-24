// SPDX-License-Identifier: Apache-2.0
//
// Runs a program as the playground does, but in node:
//
//     node node.mjs [--times] FILE.endo

import { readFile } from 'node:fs/promises';
import createEndoCompiler from './endo-playground.mjs';
import { loadCompiler, run } from './run.mjs';

const names = process.argv.slice(2);
const showsTimes = names[0] === '--times';
if (showsTimes) names.shift();
if (names.length !== 1) {
    console.error('usage: node node.mjs [--times] FILE.endo');
    process.exit(2);
}

const times = [];
const timed = async (what, action) => {
    const start = performance.now();
    const result = await action();
    times.push(`${what}: ${(performance.now() - start).toFixed(1)} ms`);
    return result;
};

const source = await readFile(names[0], 'utf8');
const texts = await readFile(new URL('texts.wasm', import.meta.url));
const compiler = await timed('load', () => loadCompiler(createEndoCompiler));
const { modules, diagnostics } = await timed('compile', () => compiler.compile(source));
if (showsTimes) await timed('compile again', () => compiler.compile(source));

for (const { severity, message, hint, range } of diagnostics) {
    const kind = ['error', 'warning', 'note'][severity];
    console.error(`${names[0]}:${range.line}:${range.column}: ${kind}: ${message}${hint ? ` (${hint})` : ''}`);
}
let ending = [2, 1, 0];
if (modules.length > 0)
    ending = await timed('run', () => run(compiler.runtime, texts, modules, (stream, text) => {
        (stream === 0 ? process.stdout : process.stderr).write(text);
    }));
if (showsTimes)
    console.error([...times, ...modules.map((each) => `${each.name || 'program'}: ${each.bytes.length} bytes`)].join('\n'));
process.exitCode = ending[0] === 0 ? 0 : ending[0] === 2 ? ending[1] : 1;
