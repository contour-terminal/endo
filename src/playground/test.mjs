// SPDX-License-Identifier: Apache-2.0
//
// Runs the tests of endo-test that need no system on the playground, in node: what a page prints must not differ from
// what `endo` prints.
//
//     node test.mjs TESTS-FOLDER [PART-OF-A-PATH]

import { readFile, readdir } from 'node:fs/promises';
import { join, relative, sep } from 'node:path';
import createEndoCompiler from './endo-playground.mjs';
import { Playground } from './run.mjs';

/// The directives that this runner knows; TestFileParser.cpp has all of them. A test with any other one is skipped.
const Known = new Set([
    'description', 'mode', 'expect', 'expect-exit', 'expect-error', 'expect-parse-error', 'expect-warning',
    'expect-nonempty', 'expect-follow-on-error',
]);

/// Those that make a test one for a system or for several files.
const Other = new Set([
    'skip', 'session-separator', 'mock-env', 'mock-which', 'only-on', 'mock-system', 'mock-cwd', 'mock-clipboard',
    'expect-clipboard', 'expect-clipboard-type', 'expect-clipboard-target', 'expect-env', 'expect-expr', 'needs-endo',
    'unused-detection', 'module-path', 'session-file', 'source-file', 'aux-file', 'main-file',
]);

/// The functions that programs in a browser cannot have. A test that misses any other one fails: then the playground has
/// fallen behind.
const NeedSystem = [
    '&', 'args', 'env', 'Env.set', 'which', 'exec', 'ps', 'ls', /^Process\./, 'rand', 'sleep', 'time', 'fetch', 'httpServe', /^Server\./, /^Connection\./,
    'Markdown.render', /^File\./, /^Path\./, 'DateTime.now', 'Completion.register', /^Prompt\./, /^Shell\./, /^prompt_/,
];

const needsSystem = (name) => NeedSystem.some((each) => (each instanceof RegExp ? each.test(name) : each === name));

function parse(text) {
    const test = { directives: {}, other: [], source: text.replaceAll('\r\n', '\n') };
    let inHead = true;
    for (const line of test.source.split('\n')) {
        if (line.trim() !== '' && !line.trim().startsWith('#')) inHead = false;
        const [, name, value] = /^\s*#\s*([a-z-]+):[ \t]*(.*?)[ \t]*$/.exec(line) ?? [];
        if (Other.has(name) && (inHead || name.endsWith('-file'))) test.other.push(name);
        if (inHead && Known.has(name)) (test.directives[name] ??= []).push(value);
        if (inHead && /^\s*#\s*expect-nonempty\s*$/.test(line)) test.directives['expect-nonempty'] = [''];
        if (inHead && /^\s*#\s*needs-endo\s*$/.test(line)) test.other.push('needs-endo');
    }
    return test;
}

const trimEnd = (text) => text.replace(/[\r\n]+$/, '');

/// @return `{ skipped }` with a reason, or `{ failed }` with what is wrong, or neither.
async function runTest(playground, path, text) {
    const { directives, other, source } = parse(text);
    if (other.length > 0) return { skipped: `# ${other[0]}` };
    if (directives.mode?.includes('prompt')) return { skipped: '# mode: prompt' };

    const { modules, diagnostics } = playground.compile(source, path);
    const has = ({ message, hint }, part) => message.includes(part) || hint.includes(part);
    const errors = diagnostics.filter(({ severity }) => severity === 0);
    const warnings = diagnostics.filter(({ severity }) => severity === 1);
    const lines = errors.map(({ message, range }) => `${range.line}:${range.column}: ${message}`).join('; ');
    for (const part of directives['expect-warning'] ?? [])
        if (!warnings.some((each) => has(each, part))) return { failed: `no warning "${part}"` };
    const expected = [...(directives['expect-error'] ?? []), ...(directives['expect-parse-error'] ?? [])];
    if (expected.length > 0) {
        const missing = expected.find((part) => !errors.some((each) => has(each, part)));
        if (missing !== undefined) return { failed: `no error "${missing}", but: ${lines}` };
        const parts = [...expected, ...(directives['expect-follow-on-error'] ?? [])];
        const unexpected = errors.find((each) => !parts.some((part) => has(each, part)));
        return unexpected ? { failed: `unexpected error: ${unexpected.message}` } : {};
    }
    if (errors.length > 0) return { failed: `not compiled: ${lines}` };
    if (modules.length === 0) return { failed: 'neither a program nor an error' };

    const output = ['', ''];
    const { code, message, stopped, unavailable } = await playground.run(modules, (stream, part) => (output[stream] += part));
    if (unavailable.length > 0) {
        const unknown = unavailable.filter((name) => !needsSystem(name));
        return unknown.length > 0 ? { failed: `not available: ${unknown}` } : { skipped: `needs ${unavailable[0]}` };
    }
    const details = `; errors: ${JSON.stringify(output[1] + message)}`;
    if (stopped) return { failed: `the program was stopped: ${message}${details}` };
    const expectedCode = Number(directives['expect-exit']?.[0] ?? 0);
    if (code !== expectedCode) return { failed: `exit code ${code} instead of ${expectedCode}${details}` };
    if (directives['expect-nonempty'] && output[0] === '') return { failed: `no output${details}` };
    const wanted = directives.expect?.join('\n');
    if (wanted === undefined) {
        const isSilent = expectedCode === 0 && !directives['expect-nonempty'];
        return isSilent && output[0] !== '' ? { failed: `prints ${JSON.stringify(output[0])}` } : {};
    }
    return trimEnd(output[0]) === trimEnd(wanted)
        ? {}
        : { failed: `prints ${JSON.stringify(output[0])} instead of ${JSON.stringify(wanted)}${details}` };
}

const [folder, filter = ''] = process.argv.slice(2);
if (folder === undefined) {
    console.error('usage: node test.mjs TESTS-FOLDER [PART-OF-A-PATH]');
    process.exit(2);
}
const files = (await readdir(folder, { recursive: true })).sort();
// What endo itself does not support yet: a path below the folder of the list, two spaces, and the reasons.
const notSupported = new Set();
for (const list of files.filter((file) => file.endsWith('skipped.txt')))
    for (const line of (await readFile(join(folder, list), 'utf8')).split('\n').filter(Boolean))
        notSupported.add(join(list, '..', line.split('  ')[0]));

const values = await readFile(new URL('values.wasm', import.meta.url));
const playground = await Playground.create(createEndoCompiler, values);
const skipped = new Map();
let passed = 0;
let failed = 0;
for (const file of files.filter((each) => each.endsWith('.endo') && each.includes(filter))) {
    const path = join(folder, file);
    const result = notSupported.has(file)
        ? { skipped: 'not supported yet' }
        : await runTest(playground, relative('.', path).split(sep).join('/'), await readFile(path, 'utf8'))
            .catch((error) => ({ failed: `the playground fails: ${error?.stack ?? error}` }));
    if (result.failed) {
        failed += 1;
        console.log(`FAIL ${file}: ${result.failed}`);
    } else if (result.skipped) skipped.set(result.skipped, (skipped.get(result.skipped) ?? 0) + 1);
    else passed += 1;
}
for (const [reason, count] of [...skipped].sort((left, right) => right[1] - left[1]))
    console.log(`skipped ${count}: ${reason}`);
console.log(`${passed} passed, ${failed} failed, ${[...skipped.values()].reduce((sum, each) => sum + each, 0)} skipped`);
process.exitCode = failed > 0 || passed === 0 ? 1 : 0;
