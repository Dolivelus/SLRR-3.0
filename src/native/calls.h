// Calling engine code from a native rewrite the way the original calls it:
// the arguments pushed right to left, a return-address slot, and the
// registers the original sets up before the call (some callees, and the
// verification, see them).
#pragma once
#include "../x86verify.h"
#include <initializer_list>

namespace slrr {
namespace native {
using x86::M;

inline void pushArgs(M& m, std::initializer_list<uint32_t> args) {
    for (auto it = args.end(); it != args.begin();) m.push(*--it);
}
// a C function (the caller pops)
inline void ccall(M& m, uint32_t fn, std::initializer_list<uint32_t> args) {
    pushArgs(m, args);
    m.site = 0;
    m.esp -= 4; m.icall(fn);
    m.esp += 4u * (uint32_t)args.size();
}
// a method by its vtable offset; `reg` gets the vtable, as the original loads it
inline void vcall(M& m, uint32_t self, uint32_t off, uint32_t M::*reg, std::initializer_list<uint32_t> args = {}) {
    pushArgs(m, args);
    const uint32_t vt = m.r32(self);
    m.*reg = vt; m.ecx = self;
    m.site = 0;
    m.esp -= 4; m.icall(m.r32(vt + off));
}
// a direct thiscall/stdcall of an engine function (the callee pops)
inline void call(M& m, uint32_t fn, uint32_t self, std::initializer_list<uint32_t> args = {}) {
    pushArgs(m, args);
    m.ecx = self;
    m.site = 0;
    m.esp -= 4; m.icall(fn);
}
// a method of the Direct3D device ([0x6495E4])
inline void devCall(M& m, uint32_t off, std::initializer_list<uint32_t> args) {
    pushArgs(m, args);
    const uint32_t dev = m.r32(0x6495e4);
    m.push(dev);
    m.eax = dev; m.ecx = m.r32(dev);
    m.site = 0;
    m.esp -= 4; m.icall(m.r32(m.ecx + off));
}
inline void setRS(M& m, uint32_t st, uint32_t v) { devCall(m, 0xe4, {st, v}); }                         // SetRenderState
inline void setTSS(M& m, uint32_t stage, uint32_t t, uint32_t v) { devCall(m, 0x10c, {stage, t, v}); }   // SetTextureStageState
inline void setSS(M& m, uint32_t stage, uint32_t t, uint32_t v) { devCall(m, 0x114, {stage, t, v}); }    // SetSamplerState
inline void fnstsw(M& m) { x86::M::setlo16(m.eax, m.fstsw()); }

} // namespace native
} // namespace slrr
