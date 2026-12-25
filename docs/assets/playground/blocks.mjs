// SPDX-License-Identifier: Apache-2.0
//
// Colours the programs of the other pages while the site is built, with the playground's compiler; see
// docs/highlight.py. Each line of the input is `{ source, modules }` as JSON, and each line of the output the HTML for
// it as JSON, in the same order.

import { readFile } from 'node:fs/promises';
import { createInterface } from 'node:readline';
import { htmlOf } from './colours.mjs';
import createEndoCompiler from './endo-playground.mjs';
import { Playground } from './run.mjs';

const playground = await Playground.create(
    createEndoCompiler, await readFile(new URL('values.wasm', import.meta.url)));

for await (const line of createInterface({ input: process.stdin })) {
    const { source, modules } = JSON.parse(line);
    console.log(JSON.stringify(htmlOf(source, playground.colours(source, 'page.endo', modules))));
}
