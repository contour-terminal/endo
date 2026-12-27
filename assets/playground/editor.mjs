// SPDX-License-Identifier: Apache-2.0
//
// A text field that shows its program in colours. The field itself stays what the browser makes of it, with its keys,
// its undo and its help for people who do not see: only its letters are invisible, and the same ones stand behind it.

import { piecesOf } from './colours.mjs';

/// How many milliseconds nobody has typed before the colours are asked for.
const Pause = 60;

/// @param piece A piece of colours.mjs.
/// @return It for the page.
function shown({ text, className }) {
    if (className === '') return document.createTextNode(text);
    const span = document.createElement('span');
    span.className = className;
    span.textContent = text;
    return span;
}

export class Editor {
    #field = document.createElement('textarea');
    #behind = document.createElement('pre');
    #ask;
    #lines = [];     ///< The text of each line that is shown.
    #pieces = [];    ///< The pieces of each of them.
    #timer = null;
    #number = 0;     ///< Of the text that the colours were asked for last.

    /// @param ask Asks for the colours of a text: gets the text and a number. The answer comes by colour(). If nobody
    ///            can be asked yet, it does nothing, and askAgain() has to be called later.
    constructor(ask) {
        this.#ask = ask;
        Object.assign(this.#field, {
            className: 'playground-source', spellcheck: false, autocapitalize: 'off', autocomplete: 'off',
            ariaLabel: 'Program', rows: 14, wrap: 'off',
        });
        this.#behind.className = 'playground-colours highlight';
        this.#behind.ariaHidden = 'true';
        this.element = document.createElement('div');
        this.element.className = 'playground-editor';
        this.element.append(this.#behind, this.#field);
        this.#field.addEventListener('input', () => this.#changed());
        this.#field.addEventListener('scroll', () => this.#scroll());
    }

    get field() {
        return this.#field;
    }

    get value() {
        return this.#field.value;
    }

    set value(text) {
        this.#field.value = text;
        this.#changed();
    }

    /// Asks once more: the one who knows the colours is there, or a new one that knows of no earlier question.
    askAgain() {
        this.#request();
    }

    /// @param number The number that `ask` has got.
    /// @param parts What Playground.colours() says about that text.
    colour(number, parts) {
        // Somebody has typed on: the colours of the new text are on their way.
        if (number !== this.#number) return;
        this.#show(this.#lines, piecesOf(this.#lines, parts));
    }

    #changed() {
        // Until its colours are known, a line that was there before keeps them, and a new one has none.
        const lines = this.#field.value.split('\n');
        const same = (one, other) => lines[one] === this.#lines[other];
        let first = 0;
        while (first < Math.min(lines.length, this.#lines.length) && same(first, first)) first += 1;
        let last = 0;
        while (last < Math.min(lines.length, this.#lines.length) - first
            && same(lines.length - 1 - last, this.#lines.length - 1 - last)) last += 1;
        const plain = lines.slice(first, lines.length - last).map((text) => [{ text, className: '' }]);
        this.#show(lines, [
            ...this.#pieces.slice(0, first), ...plain, ...this.#pieces.slice(this.#pieces.length - last),
        ]);
        this.#number += 1;
        clearTimeout(this.#timer);
        this.#timer = setTimeout(() => this.#request(), Pause);
    }

    #request() {
        this.#ask(this.#field.value, this.#number);
    }

    #show(lines, pieces) {
        this.#lines = lines;
        this.#pieces = pieces;
        // The last line needs an end, or the browser gives it no height.
        this.#behind.replaceChildren(...pieces.flatMap((line) => [...line.map(shown), document.createTextNode('\n')]));
        this.#scroll();
    }

    #scroll() {
        this.#behind.scrollTop = this.#field.scrollTop;
        this.#behind.scrollLeft = this.#field.scrollLeft;
    }
}
