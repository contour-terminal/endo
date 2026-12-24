// SPDX-License-Identifier: Apache-2.0
//
// Compiles and runs programs beside the page, which can end this worker at any time.

import createEndoCompiler from './endo-playground.mjs';
import { Playground } from './run.mjs';

/// How many characters of output a program can have. A page with more would no longer react.
const MostOutput = 200_000;

/// How many characters are sent to the page at once.
const Piece = 4_000;

const loaded = (async () => {
    const response = await fetch(new URL('values.wasm', import.meta.url));
    if (!response.ok) throw new Error(`values.wasm: ${response.status}`);
    return Playground.create(createEndoCompiler, await response.arrayBuffer());
})();

loaded.then(
    () => postMessage({ type: 'ready' }),
    (error) => postMessage({ type: 'broken', message: String(error?.message ?? error) }),
);

/// Sends texts to the page in large pieces.
class Output {
    #parts = [];
    #size = 0;
    #total = 0;

    write(stream, text) {
        if (this.#total >= MostOutput) return;
        this.#total += text.length;
        this.#size += text.length;
        const last = this.#parts.at(-1);
        if (last?.stream === stream) last.text += text;
        else this.#parts.push({ stream, text });
        if (this.#total >= MostOutput) this.#parts.push({ stream: 1, text: '\n(the rest of the output is not shown)\n' });
        if (this.#size >= Piece || this.#total >= MostOutput) this.flush();
    }

    flush() {
        if (this.#parts.length > 0) postMessage({ type: 'output', parts: this.#parts });
        this.#parts = [];
        this.#size = 0;
    }
}

onmessage = async ({ data: source }) => {
    const playground = await loaded;
    const output = new Output();
    try {
        const { modules, diagnostics } = playground.compile(source);
        postMessage({ type: 'compiled', diagnostics });
        if (modules.length === 0) {
            postMessage({ type: 'done', code: 1 });
            return;
        }
        const { code, message, unavailable } = await playground.run(modules, (stream, text) => output.write(stream, text));
        for (const name of unavailable)
            output.write(1, name === '&'
                ? 'The playground has no commands: a browser cannot start programs.\n'
                : `'${name}' is not available in the playground: it needs a system that a browser does not have.\n`);
        if (message !== '') output.write(1, `${message}\n`);
        output.flush();
        postMessage({ type: 'done', code });
    } catch (error) {
        output.flush();
        postMessage({ type: 'broken', message: String(error?.message ?? error) });
    }
};
