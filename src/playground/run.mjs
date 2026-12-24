// SPDX-License-Identifier: Apache-2.0
//
// Runs programs that the compiler of the playground has made, on the engine that runs this file.

/// Makes the compiler ready.
/// @param createEndoCompiler What endo-playground.mjs exports.
/// @return `compile(source)` and the bytes of the runtime module.
export async function loadCompiler(createEndoCompiler) {
    const compiler = await createEndoCompiler();
    const read = (at) => JSON.parse(compiler.UTF8ToString(at));
    // Copied, since the memory changes with the next call.
    const bytesOf = ({ at, size }) => compiler.HEAPU8.slice(at, at + size);
    return {
        runtime: bytesOf(read(compiler._endo_runtime())),
        compile(source) {
            const text = compiler.stringToNewUTF8(source);
            try {
                const result = read(compiler._endo_compile(text));
                for (const module of result.modules) module.bytes = bytesOf(module.bytes);
                return result;
            } finally {
                compiler._free(text);
            }
        },
    };
}

/// Runs a compiled program.
/// @param runtime The bytes of the runtime module.
/// @param texts The bytes of texts.wat, which copies texts.
/// @param modules What compile() gave.
/// @param write Gets the number of a stream, 0 for the output and 1 for errors, and a text.
/// @return How it ended: the three results of the runtime module's `enter`.
export async function run(runtime, texts, modules, write) {
    const copier = (await WebAssembly.instantiate(texts)).instance.exports;
    const decoder = new TextDecoder();
    const textOf = (array) => {
        const size = copier.size(array);
        copier.reserve(size);
        copier.read(array, 0);
        return decoder.decode(new Uint8Array(copier.memory.buffer, 0, size));
    };
    const host = {
        poll: () => 0,
        write: (stream, text) => write(stream, textOf(text)),
        defined: () => {},
    };
    const instances = {};
    const instantiate = async (bytes, number) => {
        const module = await WebAssembly.compile(bytes);
        const imports = { module: { number }, host: {}, ...instances };
        for (const { module: from, name } of WebAssembly.Module.imports(module))
            if (from === 'host')
                imports.host[name] = host[name] ?? (() => {
                    throw new Error(`'${name}' is not available in the playground`);
                });
        return (await WebAssembly.instantiate(module, imports)).exports;
    };
    instances.runtime = await instantiate(runtime, 0);
    let ending = [0, 0, 0];
    for (const [number, module] of modules.entries()) {
        const instance = await instantiate(module.bytes, number);
        ending = instances.runtime.enter(instance.main);
        if (ending[0] !== 0) break;
        if (module.name !== '') instances[module.name] = instance;
    }
    return ending;
}
