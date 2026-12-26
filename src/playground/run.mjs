// SPDX-License-Identifier: Apache-2.0
//
// Compiles programs with endo-playground.mjs and runs them on the engine that runs this file: that of a browser, or
// of node. Every value that is not a number stays on that engine; values.wat opens it.

const encoder = new TextEncoder();
const decoder = new TextDecoder();

// The status of a call, as in Bridge.cpp.
const Done = 0;
const OutOfMemory = 1;

// The other modules of the runtime, by the names that modules import them as. Each stands behind those that it needs.
const Parts = ['memory', 'buffers', 'heap', 'counted', 'counted_buffers', 'threads', 'counted_threads'];

const NoMemoryToCompile = 'there is not enough memory to compile the program';

/// Values of the running program for the compiler module, which knows them only by numbers.
class Values {
    #opener;
    #compiler = null;
    #held = [null];

    constructor(opener) {
        this.#opener = opener;
    }

    serve(compiler) {
        this.#compiler = compiler;
    }

    /// Runs `call`; the values held meanwhile are forgotten.
    during(call) {
        const count = this.#held.length;
        try {
            return call();
        } finally {
            this.#held.length = count;
        }
    }

    hold(value) {
        return value === null ? 0n : BigInt(this.#held.push(value) - 1);
    }

    // What Natives.cpp calls.

    field(object, index) {
        const value = this.#held[Number(object)];
        return this.#opener.is_number(value) ? this.#opener.number(value) : this.hold(this.#opener.value(value, index));
    }

    textSize(text) {
        return this.#opener.length(this.#held[Number(text)]);
    }

    readText(text, to) {
        this.#compiler.HEAPU8.set(this.bytesOf(this.#held[Number(text)]), to);
    }

    // Texts and digits, by the memory of values.wat. What these return is valid until the next call.

    bytesOf(text) {
        const size = this.#opener.length(text);
        this.#opener.reserve(size);
        this.#opener.read_text(text, 0);
        return new Uint8Array(this.#opener.memory.buffer, 0, size);
    }

    textOf(text) {
        return decoder.decode(this.bytesOf(text));
    }

    digitsOf(number) {
        const size = 4 * this.#opener.length(number);
        this.#opener.reserve(size);
        this.#opener.read_digits(number, 0);
        return new Uint8Array(this.#opener.memory.buffer, 0, size);
    }

    #put(bytes) {
        this.#opener.reserve(bytes.length);
        new Uint8Array(this.#opener.memory.buffer).set(bytes);
    }

    makeText(bytes) {
        this.#put(bytes);
        return this.#opener.make_text(0, bytes.length);
    }

    makeDigits(bytes) {
        this.#put(bytes);
        return this.#opener.make_digits(0, bytes.length / 4);
    }

    fillText(text, bytes) {
        this.#put(bytes);
        this.#opener.fill_text(text, 0, bytes.length);
    }

    /// Stops the program on the spot, without its cleanup.
    stop() {
        this.#opener.stop();
    }
}

/// The compiler, and what it needs to run its programs.
export class Playground {
    #compiler;
    #values;
    #runtimeModule;
    #parts; ///< The other modules of the runtime, by name. Only programs that import from them need them.
    #forms;
    #functions; ///< The host functions, by name.
    #write = () => {};
    #threads; ///< What `Thread` works with: the module for threads, the modules by number, the works, and the locks.
    #poll = () => {};
    #file = ''; ///< The name of the program, for messages.
    #reason = ''; ///< Why a host function has stopped the program.

    /// @param createEndoCompiler What endo-playground.mjs exports.
    /// @param valuesModule The bytes of values.wasm.
    static async create(createEndoCompiler, valuesModule) {
        const values = new Values((await WebAssembly.instantiate(valuesModule)).instance.exports);
        const compiler = await createEndoCompiler({ values });
        values.serve(compiler);
        const playground = new Playground();
        playground.#compiler = compiler;
        playground.#values = values;
        const host = JSON.parse(compiler.UTF8ToString(compiler._endo_host()));
        const runtime = playground.#bytesAt(host.runtime).slice();
        playground.#runtimeModule = await WebAssembly.compile(runtime);
        playground.#parts = {};
        for (const name of Parts)
            playground.#parts[name] = await WebAssembly.compile(playground.#bytesAt(host[name]).slice());
        playground.#forms = host.forms;
        playground.#functions = playground.#makeFunctions(host);
        return playground;
    }

    /// Compiles a program.
    /// @param source Its text.
    /// @param file Its name, for messages.
    /// @return `{ modules: [{ name, bytes }], diagnostics: [{ severity, message, text, hint, file, range }] }`, with
    ///         what a terminal shows as `text`. Without modules, the program has a mistake.
    compile(source, file = 'playground.endo') {
        this.#file = file;
        const compiler = this.#compiler;
        // With its length, as a text can hold U+0000.
        const bytes = encoder.encode(source);
        const places = [compiler._malloc(bytes.length + 1), compiler.stringToNewUTF8(file)];
        try {
            if (places.includes(0)) throw new Error(NoMemoryToCompile);
            compiler.HEAPU8.set(bytes, places[0]);
            const answer = compiler._endo_compile(places[0], bytes.length, places[1]);
            if (answer === 0) throw new Error(NoMemoryToCompile);
            const result = JSON.parse(compiler.UTF8ToString(answer));
            for (const module of result.modules) module.bytes = this.#bytesAt(module.bytes).slice();
            return result;
        } finally {
            places.forEach((place) => compiler._free(place));
        }
    }

    /// Says what each word of a program is, which can have mistakes.
    /// @param source Its text.
    /// @param file Its name.
    /// @param modules The files that it can import: `{ NAME: TEXT }`.
    /// @return A list with `[line, start, length, kind, modifiers]` for each part, for colours.mjs. Lines and places
    ///         count from 0.
    colours(source, file = 'playground.endo', modules = {}) {
        const compiler = this.#compiler;
        const request = compiler.stringToNewUTF8(JSON.stringify({ source, file, modules }));
        try {
            const answer = request === 0 ? 0 : compiler._endo_colours(request);
            if (answer === 0) throw new Error(NoMemoryToCompile);
            return JSON.parse(compiler.UTF8ToString(answer));
        } finally {
            compiler._free(request);
        }
    }

    /// Runs the program that compile() has compiled last.
    /// @param modules Its modules.
    /// @param write Gets what it prints: the number of the stream, 0 for the output and 1 for errors, and a text.
    /// @param poll Called again and again while the program runs, also if it prints nothing.
    /// @return `{ code, message, stopped, unavailable }`: the exit code; what `endo` would say last, without a line end; and the
    ///         names of what the program uses and the playground does not have, `&` for commands. If there are any, it
    ///         did not run. `stopped` tells that it was ended on the spot, so that the exit code says nothing.
    async run(modules, write, poll = () => {}) {
        const compiled = await Promise.all(modules.map(({ bytes }) => WebAssembly.compile(bytes)));
        const unavailable = compiled
            .flatMap((module) => WebAssembly.Module.imports(module))
            .filter(({ module, name }) =>
                (module === 'host' && !(name in this.#functions)) || (module === 'runtime' && name === 'run_command'))
            .map(({ name }) => name === 'run_command' ? '&' : name);
        if (unavailable.length > 0)
            return { code: 1, message: '', stopped: false, unavailable: [...new Set(unavailable)] };

        this.#write = write;
        this.#poll = poll;
        this.#reason = '';
        // A runtime module of its own for each run, so nothing is left of an earlier program.
        const runtime = await this.#startRuntime();
        const instances = { runtime, host: this.#functions };
        for (const name of this.#partsFor(compiled)) {
            // There is one thread, so nothing is shared.
            const imports = name === 'memory'
                ? { host: { memory: new WebAssembly.Memory({ initial: 1, maximum: 65536 }) } }
                : instances;
            instances[name] = (await WebAssembly.instantiate(this.#parts[name], imports)).exports;
        }
        this.#threads = { copies: instances.threads, modules: [], works: [], locks: [], held: [] };
        let ending = [0, 0, 0];
        try {
            for (const [number, module] of compiled.entries()) {
                const instance = await WebAssembly.instantiate(module, { module: { number }, ...instances });
                this.#threads.modules.push(instance.exports);
                ending = runtime.enter(instance.exports.main);
                if (ending[0] !== 0) break;
                const { name } = modules[number];
                if (name !== '') instances[name] = instance.exports;
            }
        } catch (error) {
            return { code: 1, message: `${this.#file}: ${this.#describe(error)}`, stopped: true, unavailable: [] };
        }
        const words = runtime.take_last_words();
        if (words !== null) write(1, this.#values.textOf(words));
        const { UTF8ToString, _endo_ending } = this.#compiler;
        return { ...JSON.parse(UTF8ToString(_endo_ending(...ending))), unavailable: [] };
    }

    /// @return The names of the parts of the runtime that modules need, in the order in which they can start.
    #partsFor(modules) {
        const needed = new Set();
        const add = (module) => {
            for (const { module: name } of WebAssembly.Module.imports(module)) {
                if (!(name in this.#parts) || needed.has(name)) continue;
                needed.add(name);
                add(this.#parts[name]);
            }
        };
        modules.forEach(add);
        return Parts.filter((name) => needed.has(name));
    }

    async #startRuntime() {
        // What only the prompt uses is missing here; nothing calls it.
        const host = {};
        for (const { name } of WebAssembly.Module.imports(this.#runtimeModule))
            host[name] = this.#functions[name] ?? (() => this.#stop(`'${name}' is not available in the playground`));
        const { exports } = await WebAssembly.instantiate(this.#runtimeModule, { host });
        for (const { id, layout, kind, caseNumber, fields, names } of this.#forms)
            exports.define_descriptor(id, layout, kind, caseNumber, fields, this.#values.makeText(encoder.encode(names)));
        return exports;
    }

    /// @return What `endo` says if a program is stopped on the spot.
    #describe(error) {
        if (this.#reason !== '') return this.#reason;
        // Engines have no other sign of it than the kind of the error.
        if (error instanceof RangeError || error?.name === 'InternalError') return 'out of stack';
        if (/too large|allocation|memory/i.test(error?.message)) return 'out of memory';
        return `the program cannot run: ${error}`;
    }

    #stop(reason) {
        this.#reason = reason;
        this.#values.stop();
    }

    #bytesAt({ at, size }) {
        return this.#compiler.HEAPU8.subarray(at, at + size);
    }

    /// The Result of the last call, see Bridge.cpp.
    #result() {
        const [number, at, size] = new BigInt64Array(this.#compiler.HEAPU8.buffer, this.#compiler._endo_result(), 3);
        return { number, at: Number(at), size: Number(size) };
    }

    /// Checks how a call has ended.
    /// @param name The host function that it is for.
    /// @return Its result.
    #finish(name, status) {
        if (status === OutOfMemory) this.#stop('out of memory');
        const result = this.#result();
        if (status !== Done) this.#stop(`host function '${name}': ${decoder.decode(this.#bytesAt(result))}`);
        return result;
    }

    /// @return Where the compiler module has room for so many bytes.
    #space(size) {
        const at = this.#compiler._endo_space(size);
        if (at === 0) this.#stop('out of memory');
        return at;
    }

    /// Writes bigints where the compiler module can read them.
    /// @param numbers For each, whether it is negative, and its digits.
    /// @return The arguments for its functions.
    #passNumbers(...numbers) {
        const compiler = this.#compiler;
        const digits = numbers.map(([, number]) => this.#values.digitsOf(number).slice());
        let at = this.#space(digits.reduce((sum, { length }) => sum + length, 0));
        return numbers.flatMap(([negative], index) => {
            const start = at;
            compiler.HEAPU8.set(digits[index], start);
            at += digits[index].length;
            return [negative, start, digits[index].length / 4];
        });
    }

    #makeFunctions({ natives, operations }) {
        const compiler = this.#compiler;
        const values = this.#values;
        const giveText = (result) => values.makeText(this.#bytesAt(result));
        const giveNumber = ({ number, at, size }) =>
            [values.makeDigits(this.#bytesAt({ at, size: 4 * size })), Number(number)];
        const format = (name) => (value, text) => {
            const result = this.#finish(name, compiler[`_endo_${name}`](value));
            values.fillText(text, this.#bytesAt(result));
            return result.size;
        };

        // There is one thread, so whoever waits for a call makes it. The copies stay in one store.
        const threads = {
            thread_begin: (module, place, held) => {
                const { modules, works } = this.#threads;
                const [make, kinds] = [`thread#${place}`, `thread#${place}#kinds`].map((name) => modules[module][name]);
                works.push({ make: () => make(held), kinds: kinds.value, calls: [] });
                return works.length - 1;
            },
            thread_give: (work, values) => this.#threads.works[work].calls.push(values),
            thread_take: (work) => {
                const { copies, works } = this.#threads;
                const known = works[work];
                known.function ??= known.make();
                return [0, 0, 0, copies.call_copied(known.function, known.calls.shift(), known.kinds)];
            },
            // Whoever takes a lock gives it back before anybody else runs. So one that is taken is taken by its holder.
            lock_make: (content, level) => BigInt(this.#threads.locks.push({ content, level, broken: false }) - 1),
            lock_take: (number) => {
                const { locks, held } = this.#threads;
                const lock = locks[number];
                if (held.some(({ level }) => level >= lock.level)) return [2, lock.content];
                if (lock.broken) return [1, lock.content];
                held.push(lock);
                return [0, lock.content];
            },
            lock_leave: (number) => {
                const { locks, held } = this.#threads;
                if (held.at(-1) === locks[number]) held.pop();
            },
            lock_change: (number, content) => {
                this.#threads.locks[number].content = content;
                this.#threads.held.pop();
            },
            lock_break: (number) => {
                const { locks, held } = this.#threads;
                if (held.at(-1) === locks[number]) held.pop().broken = true;
            },
            // Makes all calls that wait, so none has to wait for a free thread.
            thread_wait: (work) => {
                const { copies, works } = this.#threads;
                const known = works[work];
                known.function ??= known.make();
                while (known.calls.length > 0) copies.call_copied(known.function, known.calls.shift(), known.kinds);
                return [0, 0, 0];
            },
            thread_finish: (work) => { this.#threads.works[work] = null; },
            thread_end: (work) => { this.#threads.works[work] = null; },
        };

        const functions = {
            ...threads,
            // Nobody asks the program to stop: the page ends the worker that it runs in.
            poll: () => {
                this.#poll();
                return 0;
            },
            write: (stream, text) => this.#write(stream, values.textOf(text)),
            report_failure: (module, mark) =>
                this.#write(1, compiler.UTF8ToString(compiler._endo_cleanup_failure(module, mark))),
            defined: () => {},
            prompt_shows_tables: () => 0,
            prompt_zone_offset: () => 0n,
            mod_f32: compiler._endo_mod_f32,
            mod_f64: compiler._endo_mod_f64,
            pow_f32: compiler._endo_pow_f32,
            pow_f64: compiler._endo_pow_f64,
            format_f32: format('format_f32'),
            format_f64: format('format_f64'),
            bigint_to_text: (phase, negative, digits) => {
                const status = compiler._endo_bigint_to_text(...this.#passNumbers([negative, digits]));
                return [giveText(this.#finish('bigint_to_text', status)), 0];
            },
            bigint_to_f32: (negative, digits) => compiler._endo_bigint_to_f32(...this.#passNumbers([negative, digits])),
            bigint_to_f64: (negative, digits) => compiler._endo_bigint_to_f64(...this.#passNumbers([negative, digits])),
            bigint_from_f64: (value) => giveNumber(this.#finish('bigint_from_f64', compiler._endo_bigint_from_f64(value))),
        };
        operations.forEach((name, index) => {
            functions[name] = (phase, leftNegative, left, rightNegative, right) => {
                const numbers = this.#passNumbers([leftNegative, left], [rightNegative, right]);
                return [...giveNumber(this.#finish(name, compiler._endo_bigint(index, ...numbers))), 0];
            };
        });
        natives.forEach(({ name, parameters, result }, index) => {
            functions[name] = (...given) => values.during(() => {
                const cells = given.map((value, position) =>
                    ['bool', 'integer'].includes(parameters[position]) ? BigInt(value) : values.hold(value));
                const at = this.#space(8 * cells.length);
                new BigInt64Array(compiler.HEAPU8.buffer, at, cells.length).set(cells);
                const returned = this.#finish(name, compiler._endo_call(index, at));
                switch (result) {
                    case 'nothing': return undefined;
                    case 'bool': return Number(returned.number);
                    case 'integer': return returned.number;
                    default: return giveText(returned);
                }
            });
        });
        return functions;
    }
}
