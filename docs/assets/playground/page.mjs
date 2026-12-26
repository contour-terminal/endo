// SPDX-License-Identifier: Apache-2.0
//
// The page of the playground: an editor, a button to run and to stop, and the output. worker.mjs does the work.
// mkdocs.yml loads this file with every page, as the site exchanges pages without loading them anew; it does nothing
// where there is no playground.

import { Editor } from './editor.mjs';

/// A module that uses exnref, the newest of what programs of Endo need: its only function has a local of that type.
const NeedsExnref = new Uint8Array([
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, // the start of every module
    0x01, 0x04, 0x01, 0x60, 0x00, 0x00, // one type, a function without parameters and results
    0x03, 0x02, 0x01, 0x00, // one function of it
    0x0a, 0x06, 0x01, 0x04, 0x01, 0x01, 0x69, 0x0b, // its code: one local of exnref, and the end
]);

const Examples = ['hello', 'contracts', 'ownership', 'buffers', 'threads', 'locks', 'atomics', 'functions', 'matching',
    'recursion', 'pipelines', 'results'];

const SeverityNames = ['error', 'warning', 'note'];

const Loading = 'Loading …';

/// How the part of an address begins that holds a program. It stays in the browser: no server gets to see it.
const SharedPrefix = '#program=';

/// How it begins if it names one of the examples, as links of other pages do.
const ExamplePrefix = '#example=';

/// How many letters of an address are unpacked, and how many bytes a program from there can have. A few letters can stand
/// for a huge text, which would freeze the page of whoever opens the address.
const MostLetters = 100_000;
const MostBytes = 256 * 1024;

/// Sends bytes through a stream that packs or unpacks them.
const through = (bytes, stream) => new Response(new Blob([bytes]).stream().pipeThrough(stream)).arrayBuffer();

/// @return A text as a part of an address.
async function pack(text) {
    const bytes = new Uint8Array(await through(new TextEncoder().encode(text), new CompressionStream('deflate-raw')));
    const letters = Array.from(bytes, (byte) => String.fromCharCode(byte)).join('');
    return btoa(letters).replaceAll('+', '-').replaceAll('/', '_').replaceAll('=', '');
}

/// The reverse of pack(). Throws if the part is damaged or stands for too much.
async function unpack(part) {
    if (part.length > MostLetters) throw new RangeError('the program is too long');
    const letters = atob(part.replaceAll('-', '+').replaceAll('_', '/'));
    const bytes = Uint8Array.from(letters, (letter) => letter.charCodeAt(0));
    const reader = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate-raw')).getReader();
    const decoder = new TextDecoder();
    let text = '';
    let size = 0;
    while (true) {
        const { done, value } = await reader.read();
        if (done) return text + decoder.decode();
        size += value.length;
        if (size > MostBytes) {
            await reader.cancel();
            throw new RangeError('the program is too long');
        }
        text += decoder.decode(value, { stream: true });
    }
}

const element = (name, properties = {}, children = []) => {
    const made = Object.assign(document.createElement(name), properties);
    made.append(...children);
    return made;
};

class Page {
    #source = new Editor((source, number) => this.#askForColours(source, number));
    #output = element('pre', { className: 'playground-output', ariaLive: 'polite', ariaLabel: 'Output', tabIndex: 0 });
    #run = element('button', { className: 'md-button md-button--primary', type: 'button', textContent: 'Run' });
    #share = element('button', { className: 'md-button', type: 'button', textContent: 'Share' });
    #status = element('span', { className: 'playground-status', role: 'status' });
    #worker = null;
    #isReady = false;
    #isRunning = false;
    #isWaiting = false; ///< Whether to run as soon as the worker is ready.
    #example = Promise.resolve(); ///< Settled once the example that was asked for last is there.

    constructor(place) {
        const examples = Examples.map((name) => {
            const button = element('button', {
                className: 'playground-example-btn', type: 'button',
                textContent: name[0].toUpperCase() + name.slice(1),
            });
            button.addEventListener('click', () => this.#show(name));
            return button;
        });
        place.replaceChildren(
            element('div', { className: 'playground-toolbar' }, [
                element('span', { className: 'playground-toolbar-label', textContent: 'Examples:' }), ...examples,
            ]),
            this.#source.element,
            element('div', { className: 'playground-toolbar' }, [this.#run, this.#share, this.#status]),
            this.#output,
        );
        if (!WebAssembly.validate(NeedsExnref)) {
            this.#run.disabled = true;
            this.#status.textContent =
                'This browser is too old for the playground: it needs Chrome or Edge 137, Firefox 131 or Safari 18.4.';
            return;
        }
        this.#run.addEventListener('click', () => (this.#isRunning ? this.#stop() : this.#start()));
        this.#share.addEventListener('click', () => this.#makeAddress());
        this.#source.field.addEventListener('keydown', (event) => this.#key(event));
        this.#showFirst();
        this.#status.textContent = Loading;
        this.#load();
    }

    /// Ends what is running, when the site shows another page.
    close() {
        this.#worker?.terminate();
    }

    /// Shows the program that the address holds, or an example. It does not run by itself: somebody else wrote it.
    async #showFirst() {
        // The address names a program and no place on the page, so the theme leaves the page where the last one was.
        if (location.hash.startsWith(SharedPrefix) || location.hash.startsWith(ExamplePrefix)) window.scrollTo(0, 0);
        const example = location.hash.startsWith(ExamplePrefix) ? location.hash.slice(ExamplePrefix.length) : '';
        if (!location.hash.startsWith(SharedPrefix))
            return this.#show(Examples.includes(example) ? example : Examples[0]);
        try {
            this.#source.value = await unpack(location.hash.slice(SharedPrefix.length));
        } catch (error) {
            const reason = error instanceof RangeError ? 'too long' : 'damaged';
            this.#print(`The program in this address is ${reason}.\n`, 'playground-error');
        }
    }

    async #makeAddress() {
        const source = this.#source.value;
        const part = await pack(source);
        if (part.length > MostLetters || new TextEncoder().encode(source).length > MostBytes) {
            this.#status.textContent = 'The program is too long for an address';
            return;
        }
        const address = new URL(location.href);
        address.hash = SharedPrefix + part;
        history.replaceState(history.state, '', address);
        try {
            await navigator.clipboard.writeText(address.href);
            this.#status.textContent = 'The address is copied';
        } catch {
            this.#status.textContent = 'Copy the address of this page';
        }
    }

    #show(name) {
        const loading = this.#fetchExample(name).then((source) => {
            // Somebody can have asked for another one meanwhile.
            if (source === null || this.#example !== loading) return;
            this.#source.value = source;
            // It is what another program has printed.
            if (!this.#isRunning) this.#output.replaceChildren();
        });
        this.#example = loading;
        return loading;
    }

    /// @return The text of an example, or null if it cannot be loaded.
    async #fetchExample(name) {
        try {
            const response = await fetch(new URL(`examples/${name}.endo`, import.meta.url));
            // The lines at the top are for the test of the example.
            return response.ok ? (await response.text()).replace(/^(#.*\n)+/, '') : null;
        } catch {
            return null;
        }
    }

    /// Starts a worker in place of the one before.
    #load() {
        this.#worker?.terminate();
        this.#isReady = false;
        const worker = new Worker(new URL('worker.mjs', import.meta.url), { type: 'module' });
        this.#worker = worker;
        // What an earlier worker had sent can still arrive.
        const receive = (message) => {
            if (this.#worker === worker) this.#receive(message);
        };
        worker.onmessage = ({ data }) => receive(data);
        worker.onerror = () => receive({ type: 'broken', message: 'it cannot be loaded' });
    }

    #start() {
        this.#output.replaceChildren();
        this.#isRunning = true;
        this.#run.textContent = 'Stop';
        if (this.#worker === null) this.#load();
        this.#isWaiting = !this.#isReady;
        if (this.#isReady) this.#send();
        else this.#status.textContent = Loading;
    }

    /// Runs what the editor shows, with an example that is still on its way.
    async #send() {
        this.#status.textContent = 'Running …';
        const worker = this.#worker;
        await this.#example;
        // Stopped meanwhile: then there is a new worker.
        if (this.#worker !== worker) return;
        worker.postMessage({ type: 'run', source: this.#source.value });
    }

    /// Asks the worker what the words of the program are. While a program runs, the answer comes when that has ended.
    #askForColours(source, number) {
        if (this.#isReady) this.#worker.postMessage({ type: 'colours', source, number });
    }

    #stop() {
        this.#load();
        this.#finish('Stopped');
    }

    #finish(status) {
        this.#isRunning = false;
        this.#isWaiting = false;
        this.#run.textContent = 'Run';
        this.#status.textContent = status;
    }

    #receive(message) {
        switch (message.type) {
            case 'ready':
                this.#isReady = true;
                this.#source.askAgain();
                if (this.#status.textContent === Loading) this.#status.textContent = '';
                if (this.#isWaiting) this.#send();
                this.#isWaiting = false;
                break;
            case 'colours':
                this.#source.colour(message.number, message.parts);
                break;
            case 'compiled':
                this.#diagnoseAll(message.diagnostics);
                break;
            case 'output':
                for (const { stream, text } of message.parts)
                    this.#print(text, stream === 0 ? '' : 'playground-error');
                break;
            case 'done':
                // What a stopped program leaves in the memory of the compiler is not known.
                if (message.stopped) this.#load();
                this.#finish(message.code === 0 ? '' : `Exit code ${message.code}`);
                break;
            case 'broken':
                this.#print(`The playground has failed: ${message.message}\n`, 'playground-error');
                // The next run tries it again with a new one.
                this.#worker.terminate();
                this.#worker = null;
                this.#finish('');
                break;
        }
    }

    #print(text, className) {
        this.#output.append(element('span', { className, textContent: text }));
    }

    #diagnoseAll(diagnostics) {
        const shown = diagnostics.filter(({ text }) => text !== '');
        for (const each of shown) this.#diagnose(each);
        const rest = diagnostics.length - shown.length;
        if (rest > 0) this.#print(`(${rest} more are not shown)\n`, 'playground-note');
    }

    /// Shows a mistake as the terminal does, with its line. A click selects it in the source.
    #diagnose({ severity, text, range }) {
        const name = SeverityNames[severity] ?? 'note';
        const mistake = element('button', { className: `playground-mistake playground-${name}`, type: 'button', textContent: text });
        mistake.addEventListener('click', () => this.#select(range));
        this.#output.append(mistake);
    }

    /// Selects a place in the source. The compiler counts from 1.
    #select({ line, column, endLine, endColumn }) {
        const lines = this.#source.value.split('\n');
        // Columns count characters; JavaScript counts some of them twice.
        const offset = (row, position) =>
            lines.slice(0, row - 1).reduce((sum, { length }) => sum + length + 1, 0)
            + [...(lines[row - 1] ?? '')].slice(0, position - 1).join('').length;
        this.#source.field.focus();
        this.#source.field.setSelectionRange(offset(line, column), offset(endLine, endColumn));
    }

    #key(event) {
        if (event.key === 'Enter' && (event.ctrlKey || event.metaKey)) {
            event.preventDefault();
            if (!this.#isRunning) this.#start();
        }
    }
}

let page = null;

function show() {
    page?.close();
    const place = document.getElementById('endo-playground');
    page = place === null ? null : new Page(place);
}

// `document$` is the theme's; it tells each page that the site shows, the first one included.
if (window.document$) window.document$.subscribe(show);
else show();
