// SPDX-License-Identifier: Apache-2.0
//
// Runs a program as the playground does, but in node:
//
//     node node.mjs [--times] FILE.endo

import { readFile } from 'node:fs/promises';
import createEndoCompiler from './endo-playground.mjs';
import { Playground } from './run.mjs';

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
const valuesModule = await readFile(new URL('values.wasm', import.meta.url));
const playground = await timed('load', () => Playground.create(createEndoCompiler, valuesModule));
const { modules, diagnostics } = await timed('compile', () => playground.compile(source, names[0]));

for (const { severity, message, hint, range } of diagnostics) {
    const kind = ['error', 'warning', 'note'][severity];
    console.error(`${names[0]}:${range.line}:${range.column}: ${kind}: ${message}${hint ? ` (${hint})` : ''}`);
}
process.exitCode = 2;
if (modules.length > 0) {
    const write = (stream, text) => (stream === 0 ? process.stdout : process.stderr).write(text);
    const { code, message, unavailable } = await timed('run', () => playground.run(modules, write));
    for (const name of unavailable) console.error(`${names[0]}: '${name}' is not available in the playground`);
    if (message !== '') console.error(message);
    process.exitCode = code;
}
if (showsTimes)
    console.error([...times, ...modules.map((each) => `${each.name || 'program'}: ${each.bytes.length} bytes`)].join('\n'));
