// SPDX-License-Identifier: Apache-2.0
//
// Turns what Playground.colours() of run.mjs says about a program into pieces with a class for the style sheet. The
// playground uses it for its editor, and docs/highlight.py for the programs on the other pages.

/// The classes of ide::SemanticKind, in its order: those of Pygments, which colours the other languages of the site.
const Kinds = ['k', 'o', 'c1', 's', 'm', 'n', 'nf', 'na', 'kt', 'no', 'nn'];

/// The class for each bit of ide::SemanticModifier, the lowest first.
const Modifiers = ['endo-definition', 'endo-assignment', 'endo-built-in'];

/// @param kind A number of ide::SemanticKind.
/// @param modifiers A set of ide::SemanticModifier.
/// @return The classes for them, with a space in between.
export function classOf(kind, modifiers) {
    return [Kinds[kind] ?? 'n', ...Modifiers.filter((_, bit) => (modifiers >> bit) & 1)].join(' ');
}

/// Cuts a program at its parts.
/// @param lines Its lines, without their ends.
/// @param parts What Playground.colours() has returned for it.
/// @return For each line its pieces, `{ text, className }`; the class is empty for what stands between the parts.
export function piecesOf(lines, parts) {
    const pieces = lines.map(() => []);
    const ends = lines.map(() => 0);
    const add = (line, text, className) => text !== '' && pieces[line].push({ text, className });
    for (const [line, start, length, kind, modifiers] of parts) {
        if (line >= lines.length || start < ends[line]) continue;
        add(line, lines[line].slice(ends[line], start), '');
        add(line, lines[line].slice(start, start + length), classOf(kind, modifiers));
        ends[line] = start + length;
    }
    lines.forEach((text, line) => add(line, text.slice(ends[line]), ''));
    return pieces;
}

const Escapes = { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' };
const escaped = (text) => text.replace(/[&<>"]/g, (letter) => Escapes[letter]);

/// @param source A program.
/// @param parts What Playground.colours() has returned for it.
/// @return It as HTML.
export function htmlOf(source, parts) {
    return piecesOf(source.split('\n'), parts)
        .map((line) => line
            .map(({ text, className }) =>
                (className === '' ? escaped(text) : `<span class="${className}">${escaped(text)}</span>`))
            .join(''))
        .join('\n');
}
