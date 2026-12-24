// SPDX-License-Identifier: Apache-2.0
#include <codegen/Countdown.hpp>
#include <codegen/Lowering.hpp>

namespace endo::codegen
{

using enum wasm::Opcode;

void Countdown::count()
{
    auto const scope = _code.adding();
    auto const ask = [&] {
        _code.emit(Call, _module.runtimeFunction("check"));
    };
    if (_place == Place::Local)
    {
        _code.emit(LocalGet, *_local);
        _code.constI32(1);
        _code.emit(I32Sub);
        _code.emit(LocalTee, *_local);
        _code.emit(I32Eqz);
        _code.ifThen([&] {
            // Not written back: `check` starts anew.
            ask();
            load();
        });
        return;
    }
    auto const countdown = _module.runtimeGlobal("countdown");
    auto const rest = _code.temporary(wasm::I32);
    _code.emit(GlobalGet, countdown);
    _code.constI32(1);
    _code.emit(I32Sub);
    _code.emit(LocalTee, rest);
    _code.emit(GlobalSet, countdown);
    _code.emit(LocalGet, rest);
    _code.emit(I32Eqz);
    _code.ifThen(ask);
}

void Countdown::load(Place place)
{
    _place = place;
    if (place == Place::Global)
        return;
    auto const scope = _code.adding();
    if (!_local)
        _local = _code.local(wasm::I32);
    _code.emit(GlobalGet, _module.runtimeGlobal("countdown"));
    _code.emit(LocalSet, *_local);
}

void Countdown::writeBack()
{
    if (_place == Place::Global)
        return;
    auto const scope = _code.adding();
    _code.emit(LocalGet, *_local);
    _code.emit(GlobalSet, _module.runtimeGlobal("countdown"));
}

} // namespace endo::codegen
