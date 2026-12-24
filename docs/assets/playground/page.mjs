// SPDX-License-Identifier: Apache-2.0
//
// The page of the playground: an editor, a button to run and to stop, and the output. worker.mjs does the work.
// mkdocs.yml loads this file with every page, as the site exchanges pages without loading them anew; it does nothing
// where there is no playground.

/// A module that uses exnref, the newest of what programs of Endo need: its only function has a local of that type.
const NeedsExnref = new Uint8Array([
    0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, // the start of every module
    0x01, 0x04, 0x01, 0x60, 0x00, 0x00, // one type, a function without parameters and results
    0x03, 0x02, 0x01, 0x00, // one function of it
    0x0a, 0x06, 0x01, 0x04, 0x01, 0x01, 0x69, 0x0b, // its code: one local of exnref, and the end
]);

const Examples = ['hello', 'functions', 'matching', 'recursion', 'pipelines', 'results'];

const SeverityNames = ['error', 'warning', 'note'];

const element = (name, properties = {}, children = []) => {
    const made = Object.assign(document.createElement(name), properties);
    made.append(...children);
    return made;
};

class Page {
    #source = element('textarea', {
        className: 'playground-source', spellcheck: false, autocapitalize: 'off', autocomplete: 'off',
        ariaLabel: 'Program', rows: 14,
    });
    #output = element('pre', { className: 'playground-output', ariaLive: 'polite', ariaLabel: 'Output', tabIndex: 0 });
    #run = element('button', { className: 'md-button md-button--primary', type: 'button', textContent: 'Run' });
    #status = element('span', { className: 'playground-status', role: 'status' });
    #worker = null;
    #isReady = false;
    #isRunning = false;
    #isWaiting = false; ///< Whether to run as soon as the worker is ready.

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
            this.#source,
            element('div', { className: 'playground-toolbar' }, [this.#run, this.#status]),
            this.#output,
        );
        if (!WebAssembly.validate(NeedsExnref)) {
            this.#run.disabled = true;
            this.#status.textContent =
                'This browser is too old for the playground: it needs Chrome or Edge 137, Firefox 131 or Safari 18.4.';
            return;
        }
        this.#run.addEventListener('click', () => (this.#isRunning ? this.#stop() : this.#start()));
        this.#source.addEventListener('keydown', (event) => this.#key(event));
        this.#show(Examples[0]);
        this.#load();
    }

    /// Ends what is running, when the site shows another page.
    close() {
        this.#worker?.terminate();
    }

    async #show(name) {
        const response = await fetch(new URL(`examples/${name}.endo`, import.meta.url));
        if (!response.ok) return;
        // The lines at the top are for the test of the example.
        this.#source.value = (await response.text()).replace(/^(#.*\n)+/, '');
    }

    #load() {
        this.#isReady = false;
        this.#status.textContent = 'Loading …';
        this.#worker = new Worker(new URL('worker.mjs', import.meta.url), { type: 'module' });
        this.#worker.onmessage = ({ data }) => this.#receive(data);
        this.#worker.onerror = () => this.#receive({ type: 'broken', message: 'it cannot be loaded' });
    }

    #start() {
        this.#output.replaceChildren();
        this.#isRunning = true;
        this.#run.textContent = 'Stop';
        this.#isWaiting = !this.#isReady;
        if (this.#isReady) this.#send();
    }

    #send() {
        this.#status.textContent = 'Running …';
        this.#worker.postMessage(this.#source.value);
    }

    #stop() {
        this.#worker.terminate();
        this.#finish('Stopped');
        this.#load();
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
                this.#status.textContent = '';
                if (this.#isWaiting) this.#send();
                this.#isWaiting = false;
                break;
            case 'compiled':
                for (const each of message.diagnostics) this.#diagnose(each);
                break;
            case 'output':
                for (const { stream, text } of message.parts)
                    this.#print(text, stream === 0 ? '' : 'playground-error');
                break;
            case 'done':
                this.#finish(message.code === 0 ? '' : `Exit code ${message.code}`);
                break;
            case 'broken':
                this.#print(`The playground has failed: ${message.message}\n`, 'playground-error');
                this.#finish('');
                break;
        }
    }

    #print(text, className) {
        this.#output.append(element('span', { className, textContent: text }));
    }

    #diagnose({ severity, message, hint, range }) {
        const place = element('button', {
            className: 'playground-place', type: 'button', textContent: `${range.line}:${range.column}`,
        });
        place.addEventListener('click', () => this.#select(range));
        this.#output.append(place);
        const name = SeverityNames[severity] ?? 'note';
        this.#print(` ${name}: ${message}${hint === '' ? '' : ` (${hint})`}\n`, `playground-${name}`);
    }

    /// Selects a place in the source. The compiler counts from 1.
    #select({ line, column, endLine, endColumn }) {
        const lines = this.#source.value.split('\n');
        const offset = (row, position) =>
            lines.slice(0, row - 1).reduce((sum, { length }) => sum + length + 1, 0) + position - 1;
        this.#source.focus();
        this.#source.setSelectionRange(offset(line, column), offset(endLine, endColumn));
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
