// SPDX-License-Identifier: Apache-2.0
//
// Tests of the playground's page when its examples come late: `node --test page_test.mjs`. There is no browser here, so
// this file stands in for the little that the page needs of one.

import assert from 'node:assert/strict';
import { test } from 'node:test';

const sleep = (milliseconds) => new Promise((done) => setTimeout(done, milliseconds));

/// An element of the page, as far as the page uses it.
class Element extends EventTarget {
    value = '';
    style = {};
    #children = [];
    #text = '';

    constructor(name) {
        super();
        this.name = name;
    }

    get children() { return this.#children; }
    get textContent() { return this.#text + this.#children.map((each) => each.textContent ?? each).join(''); }
    set textContent(text) {
        this.#text = text;
        this.#children = [];
    }

    append(...children) { this.#children.push(...children); }
    replaceChildren(...children) {
        this.#text = '';
        this.#children = children;
    }

    setAttribute() {}
    click() { this.dispatchEvent(new Event('click')); }
}

/// How long the examples take, in milliseconds. All others take 20.
const Late = { buffers: 60 };

/// The programs that the page has given to a worker to run.
const started = [];

const place = new Element('div');
globalThis.document = {
    createElement: (name) => new Element(name),
    createTextNode: (text) => text,
    getElementById: () => place,
};
globalThis.window = { scrollTo() {} };
globalThis.location = { hash: '', href: 'https://example.org/' };
globalThis.Worker = class {
    constructor() { setTimeout(() => this.onmessage({ data: { type: 'ready' } }), 5); }
    terminate() {}
    postMessage({ type, source }) {
        if (type === 'run') started.push(source.trim());
    }
};
globalThis.fetch = async (address) => {
    const name = /examples\/(.*)\.endo$/.exec(address)[1];
    await sleep(Late[name] ?? 20);
    return { ok: true, text: async () => `# description: a test\nprogram ${name}\n` };
};
// This version of node need not know all that the programs do, as none runs.
WebAssembly.validate = () => true;

await import(new URL('../../docs/assets/playground/page.mjs', import.meta.url));
await sleep(100);

const all = (element) => [element, ...(element.children ?? []).flatMap(all)];
const press = (text) => all(place).find((each) => each.name === 'button' && each.textContent === text).click();

/// @return What has started since the last call, once all examples are there.
async function ran() {
    await sleep(120);
    return started.splice(0);
}

test('to run right after a click on an example runs that one', async () => {
    press('Buffers');
    press('Run');
    assert.deepEqual(await ran(), ['program buffers']);
    press('Stop');
});

test('the example that was asked for last stays, also if an earlier one comes later', async () => {
    press('Buffers');
    press('Threads');
    await sleep(120);
    press('Run');
    assert.deepEqual(await ran(), ['program threads']);
    press('Stop');
});

test('nothing runs if it was stopped before the example is there', async () => {
    press('Buffers');
    press('Run');
    press('Stop');
    assert.deepEqual(await ran(), []);
});
