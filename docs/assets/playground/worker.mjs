// SPDX-License-Identifier: Apache-2.0
//
// Compiles and runs programs beside the page, which can end this worker at any time.

import createEndoCompiler from './endo-playground.mjs';
import { Playground } from './run.mjs';

/// How many characters of output a program can have. A page with more would no longer react.
const MostOutput = 200_000;

/// How many characters are sent to the page at once.
const Piece = 4_000;

/// How many milliseconds output waits at most to be sent, while the program runs.
const LongestWait = 100;

/// What a browser could give a program, but the playground does not have yet.
const Later = ['rand', 'sleep', 'time', 'DateTime.now'];

/// @param name What a program uses and the playground does not have.
/// @return What to say about it.
function describeMissing(name) {
    if (name === '&') return 'The playground has no commands: a browser cannot start programs.\n';
    return Later.includes(name)
        ? `The playground does not have '${name}' yet.\n`
        : `The playground does not have '${name}': it needs a system, and a browser gives programs none.\n`;
}

const loaded = (async () => {
    const response = await fetch(new URL('values.wasm', import.meta.url));
    if (!response.ok) throw new Error(`values.wasm: ${response.status}`);
    return Playground.create(createEndoCompiler, await response.arrayBuffer());
})();

loaded.then(
    () => postMessage({ type: 'ready' }),
    (error) => postMessage({ type: 'broken', message: String(error?.message ?? error) }),
);

/// Sends texts to the page: the first one at once, later ones in large pieces, or after a while.
class Output {
    #parts = [];
    #size = 0;
    #total = 0;
    #sent = -Infinity; ///< When the last piece went.

    write(stream, text) {
        const room = MostOutput - this.#total;
        if (room <= 0) return;
        const shown = text.slice(0, room);
        this.#total += shown.length;
        this.#size += shown.length;
        const last = this.#parts.at(-1);
        if (last?.stream === stream) last.text += shown;
        else this.#parts.push({ stream, text: shown });
        if (this.#total >= MostOutput) this.#parts.push({ stream: 1, text: '\n(the rest of the output is not shown)\n' });
        if (this.#size >= Piece || this.#total >= MostOutput) this.flush();
        else this.flushIfDue();
    }

    /// Lets the page show what a program has printed that goes on without printing more.
    flushIfDue() {
        if (this.#parts.length > 0 && performance.now() - this.#sent >= LongestWait) this.flush();
    }

    flush() {
        if (this.#parts.length === 0) return;
        postMessage({ type: 'output', parts: this.#parts });
        this.#parts = [];
        this.#size = 0;
        this.#sent = performance.now();
    }
}

/// Says something after the output, also if that was too long.
const say = (text) => postMessage({ type: 'output', parts: [{ stream: 1, text }] });

onmessage = async ({ data: { type, source, number } }) => {
    const playground = await loaded;
    if (type === 'colours') {
        // Without them, the program is only less colourful.
        let parts = [];
        try {
            parts = playground.colours(source);
        } catch (error) {
            console.warn(error);
        }
        postMessage({ type, number, parts });
        return;
    }
    const output = new Output();
    try {
        const { modules, diagnostics } = playground.compile(source);
        postMessage({ type: 'compiled', diagnostics });
        if (modules.length === 0) {
            postMessage({ type: 'done', code: 1 });
            return;
        }
        const { code, message, stopped, unavailable } = await playground.run(
            modules, (stream, text) => output.write(stream, text), () => output.flushIfDue());
        output.flush();
        for (const name of unavailable) say(describeMissing(name));
        if (message !== '') say(`${message}\n`);
        postMessage({ type: 'done', code, stopped });
    } catch (error) {
        output.flush();
        postMessage({ type: 'broken', message: String(error?.message ?? error) });
    }
};
