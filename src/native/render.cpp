// The renderer's level of detail (engine renderer object, 0x50A000-0x51FFFF).
#include "../x86verify.h"
#include <initializer_list>
#include <cstdio>
#include <cstdlib>

namespace slrr {

namespace {
using x86::M;

uint32_t bitsOf(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// 0x513CC0  void Renderer::updateDetail(Object* o, int off)  (thiscall, ret 8)
//
// Works out how much detail an object gets from its distance to the camera
// and gives it to the object's two detail setters (virtual +0x14 and +0x18),
// then stamps it with the frame number ([0x6200A4] at +0x78).
// - off: detail 0.
// - an object of kind 2 (+0x80): the renderer's base detail +0x3A4 plus the
//   maximum [0x5F08F0].
// - otherwise its radius (kind 1: the length of the extent at +0x90, kind 0:
//   +0x90 itself, else [0x5E73CC]) against the squared distance from the
//   camera (+0x248) to its centre (+0x84), scaled by the global [0x6188C4]
//   squared: sqrt(r^2 * s1^2 * s2^2 / d^2) (s1, s2 the renderer's +0x398,
//   +0x3A8), at most the maximum, plus the base. Nearer than [0x5F09D4]
//   gives the maximum.
// An object with +0x4C == 1 whose detail is exactly [0x5E73CC] has +0x6C
// cleared.
void rendererUpdateDetail(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, o = m.r32(esp0 + 4), off = m.r32(esp0 + 8);
    const uint32_t callerEsi = m.esi, callerEdi = m.edi;
    // the stack as the original leaves it (all below the final esp)
    m.w32(esp0 - 0x10, callerEsi);
    m.w32(esp0 - 0x14, callerEdi);
    float detail;
    if (off) detail = 0.0f;
    else if (m.r32(o + 0x80) == 2) detail = (float)((double)m.rf(r + 0x3a4) + (double)m.rf(0x5f08f0));
    else {
        const uint32_t c0 = m.r32(o + 0x84), c1 = m.r32(o + 0x88), c2 = m.r32(o + 0x8c);
        m.w32(esp0 - 0xc, c0); m.w32(esp0 - 8, c1); m.w32(esp0 - 4, c2);
        float fc0, fc1, fc2;
        std::memcpy(&fc0, &c0, 4); std::memcpy(&fc1, &c1, 4); std::memcpy(&fc2, &c2, 4);
        const uint32_t kind = m.r32(o + 0x80);
        double rad;
        if (kind == 1) {
            const double x = m.rf(o + 0x90), y = m.rf(o + 0x94), z = m.rf(o + 0x98);
            rad = std::sqrt(x * x + y * y + z * z);
        } else if (kind == 0) rad = m.rf(o + 0x90);
        else rad = m.rf(0x5e73cc);
        const double a = (double)m.rf(r + 0x250) - (double)fc2;
        const double b = (double)m.rf(r + 0x24c) - (double)fc1;
        const double c = (double)m.rf(r + 0x248) - (double)fc0;
        const double k = m.rf(0x6188c4);
        const double q = (c * c + b * b + a * a) * (k * (double)m.rf(0x6188c4));
        const double maxD = m.rf(0x5f08f0);
        double v;
        if (!(q >= (double)m.rf(0x5f09d4))) v = maxD;   // nearer (or NaN): the maximum
        else {
            const double s1 = m.rf(r + 0x398), s2 = m.rf(r + 0x3a8);
            v = std::sqrt(rad * rad * s1 * s1 * s2 * s2 / q);
            if (v > maxD) v = maxD;
        }
        detail = (float)(v + (double)m.rf(r + 0x3a4));
    }
    m.w32(esp0 + 8, bitsOf(detail));
    const double unit = m.rf(0x5e73cc);
    if (m.r32(o + 0x4c) == 1 && !((double)detail < unit || (double)detail > unit)) m.w32(o + 0x6c, 0);   // equal, or unordered (fcomp's C3)
    // the two setters, as the original calls them
    m.esi = o; m.edi = bitsOf(detail);
    m.esp = esp0 - 0x14;
    const uint32_t vt = m.r32(o);
    m.edx = vt;
    m.push(m.edi); m.ecx = o; m.esp -= 4; m.icall(m.r32(vt + 0x14));
    const uint32_t vt2 = m.r32(o);
    m.eax = vt2;
    m.push(m.edi); m.ecx = o; m.esp -= 4; m.icall(m.r32(vt2 + 0x18));
    m.ecx = m.r32(0x6200a4);
    m.w32(o + 0x78, m.ecx);
    m.edi = callerEdi; m.esi = callerEsi;
    m.esp = esp0 + 4 + 8;
}

// 0x4EAA90  void RenderList::flush()  (thiscall)
//
// Draws the queued entries (pairs at +0x21D8: object, kind; count at
// +0x27D8) whose kind the global render flags ([[0x6495DC]+0x310]) allow,
// through 0x4EA350(object, kind, 0), then finishes with 0x4EA130. With
// nothing queued it only runs 0x4ED2C0 on the global renderer when its mode
// +0x314 is 1, its count +0x30C positive and flag 2 set.
bool kindAllowed(uint32_t kind, uint32_t fl) {
    switch (kind) {
    case 1: case 8: case 12: case 13: return fl & 3;
    case 2: case 7: case 11: case 14: case 15: return fl & 1;
    case 3: case 4: case 5: case 6: return fl & 2;   // (6 asks [g+0x300] too, and draws either way)
    case 9: return fl & 0x18;
    case 10: return fl & 4;
    default: return true;
    }
}
void call(M& m, uint32_t fn) { m.esp -= 4; m.icall(fn); }
void renderListFlush(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp;
    const uint32_t callerEbp = m.ebp, callerEbx = m.ebx, callerEdi = m.edi, callerEsi = m.esi;
    // push ebp; mov ebp, esp; push ecx (the loop counter's slot); push ebx; push edi
    m.w32(esp0 - 4, callerEbp); m.ebp = esp0 - 4;
    m.w32(esp0 - 8, r);
    m.w32(esp0 - 0xc, callerEbx); m.w32(esp0 - 0x10, callerEdi);
    m.esp = esp0 - 0x10;
    const uint32_t n = m.r32(r + 0x27d8), g = m.r32(0x6495dc), fl = m.r32(g + 0x310);
    m.edi = r; m.ebx = fl;
    if (!n) {
        m.eax = 0; m.ecx = g;
        if (m.r32(g + 0x314) == 1) {
            m.eax = m.r32(g + 0x30c);
            if ((int32_t)m.eax > 0 && (fl & 2)) call(m, 0x4ed2c0);
        }
    } else {
        m.w32(esp0 - 8, 0);
        m.eax = n;
        if ((int32_t)n > 0) {
            m.w32(esp0 - 0x14, callerEsi); m.esp = esp0 - 0x14;
            for (uint32_t i = 0;;) {
                const uint32_t e = r + 0x21dc + 8 * i;
                m.esi = e;
                const uint32_t kind = m.r32(e);
                if (kindAllowed(kind, fl)) {
                    m.push(0); m.push(kind); m.push(m.r32(e - 4));
                    m.ecx = r; call(m, 0x4ea350);
                    m.ecx = m.r32(0x6495dc);
                }
                ++i;
                m.w32(esp0 - 8, i);
                m.eax = i; m.edx = m.r32(r + 0x27d8);
                if ((int32_t)i >= (int32_t)m.edx) break;
            }
            m.esi = callerEsi; m.esp = esp0 - 0x10;
        }
        m.ecx = r; call(m, 0x4ea130);
    }
    m.edi = callerEdi; m.ebx = callerEbx; m.ebp = callerEbp;
    m.esp = esp0 + 4;
}

// 0x4ED260  void Renderer::setTarget(int a, int b)  (thiscall, ret 8):
// stores the pair at +0x300/+0x304 and sets flag 2 in +0x310.
void rendererSetTarget(M& m) {
    const uint32_t r = m.ecx, a = m.r32(m.esp + 4), b = m.r32(m.esp + 8);
    static const int traceN = std::getenv("SLRR_PALETTE_TRACE") ? std::atoi(std::getenv("SLRR_PALETTE_TRACE")) : 0;
    static int traced = 0;
    if (traced < traceN && a) {
        // the skinning palette the humans are drawn with: 64-byte matrices, b of them
        ++traced;
        std::fprintf(stderr, "[palette] %u matrices at %08x, called at %08x, last blocks:", b, a, m.site);
        for (uint32_t k = 1, last = 0; k <= 63; ++k) {
            const uint32_t pc = (uint32_t)m.ring[(m.ringi - k) & 63];
            if (pc >= 0x4bb4b0 && pc < 0x4bb5f0) continue;   // the lights' loop
            if (pc != last) std::fprintf(stderr, " %08x", pc);
            last = pc;
        }
        std::fprintf(stderr, "\n");
        for (uint32_t k = 0; k < b && k < 4; ++k) {
            std::fprintf(stderr, "    m%u", k);
            for (int i = 0; i < 16; ++i) std::fprintf(stderr, " %.3g", m.rf(a + 64 * k + 4 * i));
            std::fprintf(stderr, "\n");
        }
    }
    m.w32(r + 0x300, a);
    m.eax = m.r32(r + 0x310) | 2;
    m.edx = b;
    m.w32(r + 0x304, b);
    m.w32(r + 0x310, m.eax);
    m.esp += 4 + 8;
}

// 0x543610  void Object::offerDetail(float d)  (thiscall, ret 4)
//
// Detail d scaled and offset by the object's +0xBC/+0xB8, clamped to
// [[0x5E73CC], [0x5F08F0]]; the object keeps the highest it is offered in a
// frame (+0x6C, the frame stamp at +0x78). Written with the machine's x87
// so that the status word left in ax is the original's too.
void objectOfferDetail(M& m) {
    const uint32_t o = m.ecx;
    auto fnstsw = [&] { x86::M::setlo16(m.eax, m.fstsw()); };
    m.fpush((double)m.rf(m.esp + 4));
    m.ST(0) = m.ST(0) * (double)m.rf(o + 0xbc);
    m.ST(0) = m.ST(0) + (double)m.rf(o + 0xb8);
    m.fcom(m.ST(0), (double)m.rf(0x5e73cc)); fnstsw();
    if (m.fsw & 0x100) { m.fpop(); m.fpush((double)m.rf(0x5e73cc)); }
    else {
        m.fcom(m.ST(0), (double)m.rf(0x5f08f0)); fnstsw();
        if (!(m.fsw & 0x4100)) { m.fpop(); m.fpush((double)m.rf(0x5f08f0)); }
    }
    m.edx = m.r32(0x6200a4);
    if (m.r32(o + 0x78) < m.edx) {
        m.wf(o + 0x6c, m.ST(0)); m.fpop();
        m.eax = m.r32(0x6200a4); m.w32(o + 0x78, m.eax);
    } else {
        m.fcom(m.ST(0), (double)m.rf(o + 0x6c)); fnstsw();
        if (!(m.fsw & 0x4100)) { m.wf(o + 0x6c, m.ST(0)); m.fpop(); m.edx = m.r32(0x6200a4); m.w32(o + 0x78, m.edx); }
        else { m.fpop(); m.w32(o + 0x78, m.edx); }
    }
    m.esp += 4 + 4;
}

// 0x4BA8E0  void Renderer::setWorld(const float* m4x4)  (thiscall, ret 4):
// SetTransform(D3DTS_WORLD) on the device ([0x6495E4]), a copy at +0x2C0,
// flags 0x12 in +0x310.
void rendererSetWorld(M& m) {
    const uint32_t r = m.ecx, esp0 = m.esp, src = m.r32(esp0 + 4);
    const uint32_t callerEbx = m.ebx, callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEbx); m.w32(esp0 - 8, callerEsi); m.w32(esp0 - 0xc, callerEdi);
    m.esp = esp0 - 0xc;
    const uint32_t dev = m.r32(0x6495e4);
    m.esi = src; m.ebx = r;
    m.push(src); m.push(0x100); m.push(dev);
    m.ecx = m.r32(dev);
    m.esp -= 4; m.icall(m.r32(m.ecx + 0xb0));
    for (int i = 0; i < 16; ++i) m.w32(r + 0x2c0 + 4 * i, m.r32(src + 4 * i));
    m.ecx = 0;
    m.eax = m.r32(r + 0x310) | 0x12;
    m.w32(r + 0x310, m.eax);
    m.edi = callerEdi; m.esi = callerEsi; m.ebx = callerEbx;
    m.esp = esp0 + 4 + 4;
}

// 0x4C4B10  int Material::passFor(int stage)  (thiscall, ret 4): records the
// stage at +0x28 and answers how many passes it takes.
void materialPassFor(M& m) {
    const uint32_t o = m.ecx, st = m.r32(m.esp + 4);
    m.w32(o + 0x28, st);
    m.esp += 4 + 4;
    if (st == 3) {
        if (!(m.r32(o + 0x10) & 0x80000000u)) { m.eax = 0; return; }
        const uint32_t t = m.r32(o + 0x1c);
        m.eax = t;
        if (m.r32(t + 0xc) != 0xffffffffu) { m.eax = 1; return; }
        m.edx = m.r32(t + 0x28);
        if (!m.edx) { m.eax = 1; return; }
        m.edx = m.r32(t + 0x4c);
        m.eax = 1;
        if (!m.edx || (m.r8(o + 8) & 1)) return;
        m.edx = m.r32(0x617908);
        m.eax = (m.edx != 2 ? 1u : 0u) + 1;
        return;
    }
    if (st == 9) { m.eax = 4; return; }
    m.eax = ((m.r32(o + 0x10) & 0x80000000u) ? 3u : 0u) + 1;
}

// 0x544AC0  Node* Node::find(int id)  (thiscall, ret 4): this node if its
// id (+0x50) matches, else a depth-first search of the children (first at
// +0x20, next at +4; as the original walks it, a child with no next is not
// searched).
uint32_t nodeFindIn(M& m, uint32_t node, uint32_t id) {
    if (id == m.r32(node + 0x50)) return node;
    uint32_t c = m.r32(node + 0x20);
    if (!m.r32(c + 4) || !c) return 0;
    for (;;) {
        if (const uint32_t r = nodeFindIn(m, c, id)) return r;
        c = m.r32(c + 4);
        if (!c || !m.r32(c + 4)) return 0;
    }
}
void nodeFind(M& m) {
    const uint32_t id = m.r32(m.esp + 4);
    m.eax = nodeFindIn(m, m.ecx, id);
    m.esp += 4 + 4;
}

// 0x4FF590  void VertexSource::fetch(unsigned i)  (thiscall, ret 4)
//
// Unpacks vertex i of a vertex stream (stride +0x60, base +8, count +4)
// into the global scratch vertex at 0x65BC68 by the stream's format
// (+0xC): position (bit 0, offset +0x1C) and up to 7 blend weights
// (bits 8-10, offsets from +0x4C) to 0x65BD10, blend indices (bit 11,
// +0x5C), normal (bit 1, +0x20), diffuse (bit 2, +0x24), specular (bit 3,
// +0x28), and up to 15 texture coordinate sets (count in bits 4-7, offsets
// from +0x2C, each 1-4 floats by two bits from bit 16) to 0x65BC90.
void vertexFetch(M& m) {
    const uint32_t v = m.ecx, esp0 = m.esp, i = m.r32(esp0 + 4);
    const uint32_t vtx = m.r32(v + 0x60) * i + m.r32(v + 8);
    m.esp += 4 + 4;
    if (i >= m.r32(v + 4)) { m.eax = i; return; }
    const uint32_t f = m.r32(v + 0xc);
    auto copy = [&](uint32_t dst, uint32_t src, int n) { for (int k = 0; k < n; ++k) m.w32(dst + 4 * k, m.r32(src + 4 * k)); };
    if (f & 1) {
        copy(0x65bc68, m.r32(v + 0x1c) + vtx, 3);
        const uint32_t nw = (f >> 8) & 7;
        for (uint32_t k = 0; k < nw; ++k) m.w32(0x65bd10 + 4 * k, m.r32(vtx + m.r32(v + 0x4c + 4 * k)));
    }
    if (f & 0x800) m.w32(0x65bd20, m.r32(m.r32(v + 0x5c) + vtx));
    if (f & 2) copy(0x65bc78, m.r32(v + 0x20) + vtx, 3);
    if (f & 4) m.w32(0x65bc88, m.r32(m.r32(v + 0x24) + vtx));
    if (f & 8) m.w32(0x65bc8c, m.r32(m.r32(v + 0x28) + vtx));
    const uint32_t nt = (f >> 4) & 0xf;
    for (uint32_t k = 0; k < nt; ++k)
        copy(0x65bc90 + 0x10 * k, vtx + m.r32(v + 0x2c + 4 * k), (int)((f >> ((16 + 2 * k) & 31)) & 3) + 1);   // (x86 takes the shift count mod 32)
    m.eax = 0;
}

// Calls as the original makes them: a C function with its arguments on the
// stack (the caller pops), and a method of the Direct3D device ([0x6495E4]).
void ccall(M& m, uint32_t fn, std::initializer_list<uint32_t> args) {
    for (auto it = args.end(); it != args.begin();) m.push(*--it);
    m.esp -= 4; m.icall(fn);
    m.esp += 4u * (uint32_t)args.size();
}
void devCall(M& m, uint32_t off, std::initializer_list<uint32_t> args) {
    for (auto it = args.end(); it != args.begin();) m.push(*--it);
    const uint32_t dev = m.r32(0x6495e4);
    m.push(dev);
    m.eax = dev; m.ecx = m.r32(dev);
    m.esp -= 4; m.icall(m.r32(m.ecx + off));
}
void setRS(M& m, uint32_t st, uint32_t v) { devCall(m, 0xe4, {st, v}); }                  // SetRenderState
void setTSS(M& m, uint32_t stage, uint32_t t, uint32_t v) { devCall(m, 0x10c, {stage, t, v}); }   // SetTextureStageState

// 0x4DFE40  int setupDetailPass(int id)  (stdcall)
//
// Binds the detail texture(s) for id (0x4E7B80; with [0x649FD4] set, two:
// 2*id to stage 0 and 2*id+1 to stage 2 blended over it) and sets the
// stage states, or without a texture puts the stages back. Returns whether
// a texture was there.
void setupDetailPass(M& m) {
    const uint32_t esp0 = m.esp, id = m.r32(esp0 + 4), callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEsi); m.w32(esp0 - 8, callerEdi);
    m.esp = esp0 - 8;
    uint32_t a = 0, b = 0;
    if (!m.r32(0x649fd4)) { ccall(m, 0x4e7b80, {id}); a = m.eax; }
    else {
        ccall(m, 0x4e7b80, {2 * id}); a = m.eax;
        ccall(m, 0x4e7b80, {2 * id + 1}); b = m.eax;
    }
    m.esi = b; m.edi = a;
    if (a) {
        ccall(m, 0x4e7a10, {1});
        setRS(m, 0xe, 0); setRS(m, 0x3c, 0xffffffffu);
        ccall(m, 0x4e8d20, {a, 0});
        if (b) {
            ccall(m, 0x4e8d20, {b, 2});
            setTSS(m, 2, 1, 2); setTSS(m, 2, 0x1c, 5); setTSS(m, 2, 4, 2);
            setTSS(m, 3, 1, 0x19); setTSS(m, 3, 3, 5); setTSS(m, 3, 5, 5); setTSS(m, 3, 4, 7);
        }
        m.eax = 1;
    } else {
        ccall(m, 0x4e7ad0, {1});
        setRS(m, 0xe, 1);
        ccall(m, 0x4e9460, {0});
        setTSS(m, 0, 1, 4); setTSS(m, 0, 4, 4);
        if (m.r32(0x649fd4) == 1) {
            ccall(m, 0x4e9460, {2});
            setTSS(m, 2, 1, 1); setTSS(m, 2, 0x1c, 1); setTSS(m, 2, 4, 1);
            setTSS(m, 3, 1, 1); setTSS(m, 3, 3, 1); setTSS(m, 3, 5, 2); setTSS(m, 3, 4, 1);
        }
        m.eax = 0;
    }
    m.edi = callerEdi; m.esi = callerEsi;
    m.esp = esp0 + 4 + 4;
}

// 0x4E9460  void resetStages(int stage)  (cdecl)
//
// Puts texture stages `stage` and `stage + 1` back to plain: lighting off,
// no texture, coordinates from their own set, no transform, wrap
// addressing, and the global renderer's filters ([0x6495DC] +0x330..0x338);
// the second stage disabled.
void resetStages(M& m) {
    const uint32_t esp0 = m.esp, st = m.r32(esp0 + 4), callerEsi = m.esi;
    m.w32(esp0 - 4, callerEsi);
    m.esp = esp0 - 4;
    m.esi = st;
    devCall(m, 0xe4, {0x89, 0});
    devCall(m, 0xd4, {0, 0});
    for (uint32_t s = st; s <= st + 1; ++s) {
        m.esi = s;
        devCall(m, 0x104, {s, 0});                // SetTexture
        devCall(m, 0x10c, {s, 0xb, s});           // TEXCOORDINDEX
        devCall(m, 0x10c, {s, 0x18, 0});          // TEXTURETRANSFORMFLAGS
        for (uint32_t k = 1; k <= 3; ++k) devCall(m, 0x114, {s, k, 1});   // ADDRESSU/V/W wrap
        const uint32_t g = m.r32(0x6495dc);
        devCall(m, 0x114, {s, 7, m.r32(g + 0x338)});
        devCall(m, 0x114, {s, 6, m.r32(m.r32(0x6495dc) + 0x330)});
        devCall(m, 0x114, {s, 5, m.r32(m.r32(0x6495dc) + 0x334)});
    }
    devCall(m, 0x10c, {st + 1, 1, 1});            // COLOROP disable
    devCall(m, 0x10c, {st + 1, 4, 1});            // ALPHAOP disable
    m.esi = callerEsi;
    m.esp = esp0 + 4;
}

// 0x50A370  void Scene::updateBounds()  (thiscall)
//
// Grows the scene's bounding volume (+0x5AC: valid flag, then two vec3 at
// +4 and +0x10) over the objects of its three lists (+0/+4, +0x1E4/+0x1E8,
// +0x3C8/+0x3CC): an object counts unless it is hidden (+0xB0) or its
// volume (+0x70) is of kind 2; the first one sets the volume, the others
// are merged in by 0x54B810. +0x6D8 says whether every object of the first
// two lists is ready (+0xB4).
void sceneUpdateBounds(M& m) {
    const uint32_t t = m.ecx, esp0 = m.esp;
    const uint32_t callerEbx = m.ebx, callerEbp = m.ebp, callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 0x10, callerEbx); m.w32(esp0 - 0x14, callerEbp); m.w32(esp0 - 0x18, callerEsi); m.w32(esp0 - 0x1c, callerEdi);
    m.esp = esp0 - 0x1c;
    m.w32(esp0 - 4, t);
    const uint8_t g = m.r8(0x65c28c);
    if (!(g & 1)) {
        m.w8(0x65c28c, g | 1);
        m.w32(0x65c2a0, 0); m.w32(0x65c2a4, 0); m.w32(0x65c2a8, 0);
        m.ebx = 0; m.edi = t; m.ebp = 1;
        ccall(m, 0x5d707d, {0x50a5c0});
    }
    m.w32(0x65c2a4, 0);
    const uint32_t b = t + 0x5ac;
    m.esi = b; m.edi = t; m.ebx = 0; m.ebp = 1;
    if (m.r32(b) == 1) { m.ecx = b + 0x10; m.esp -= 4; m.icall(0x4369b0); m.fpop(); }
    m.w32(t + 0x6d8, 1);
    bool first = true;
    struct List { uint32_t items, count; bool ready; };
    const List lists[3] = {{0, 4, true}, {0x1e4, 0x1e8, true}, {0x3c8, 0x3cc, false}};
    for (const List& l : lists) {
        const uint32_t n = m.r32(t + l.count);
        m.w32(esp0 - 8, n);
        for (uint32_t i = 0; i < n; ++i) {
            m.w32(esp0 - 0xc, i);
            const uint32_t o = m.r32(m.r32(t + l.items) + 4 * i);
            if (l.ready && !m.r32(o + 0xb4)) m.w32(t + 0x6d8, 0);
            if (m.r32(o + 0xb0) || m.r32(o + 0x70) == 2) continue;
            if (first) {
                for (int k = 0; k < 3; ++k) m.w32(b + 4 + 4 * k, m.r32(o + 0x74 + 4 * k));
                for (int k = 0; k < 3; ++k) m.w32(b + 0x10 + 4 * k, m.r32(o + 0x80 + 4 * k));
                m.w32(b, 1);
                first = false;
                m.ebp = 0;
            } else {
                m.ebx = i;
                m.push(o + 0x70); m.ecx = b; m.esp -= 4; m.icall(0x54b810);
            }
        }
    }
    m.eax = m.r32(t + 0x3cc);
    m.edi = callerEdi; m.esi = callerEsi; m.ebp = callerEbp; m.ebx = callerEbx;
    m.esp = esp0 + 4;
}

// 0x54BC80  int Volume::sideOf(const float* plane)  (thiscall, ret 4)
//
// Which side of a plane (normal, distance) a bounding volume is on:
// 1 in front, 4 behind, 2 across, or [0x6185BC] (in front, for the box).
// Kind 0 (+0) is a sphere (centre +4, radius +0x10), kind 1 a box (centre
// +4, half extents +0x10); anything else answers 0. The arithmetic and the
// float roundings are the original's step for step; comparisons are
// written so that NaN goes the way the x87 flags send it.
void volumeSideOf(M& m) {
    const uint32_t v = m.ecx, p = m.r32(m.esp + 4);
    m.esp += 4 + 4;
    auto F = [&](uint32_t a) { return (double)m.rf(a); };
    auto rnd = [](double x) { return (double)(float)x; };
    const double zero = F(0x5e73cc);
    const uint32_t kind = m.r32(v);
    if (kind == 0) {
        const double d = ((F(p + 8) * F(v + 0xc) + F(p + 4) * F(v + 8)) + F(v + 4) * F(p)) - F(p + 0xc);
        const double r = F(v + 0x10);
        if (d > r) { m.eax = 1; return; }
        m.eax = (d >= -r) ? 2 : 4;   // NaN: 4
        return;
    }
    if (kind != 1) { m.eax = 0; return; }
    const double ex = F(v + 0x10), ey = F(v + 0x14), ez = F(v + 0x18);
    const double r2 = rnd((ex * ex + ey * ey) + ez * ez);
    const double d = ((F(v + 8) * F(p + 4) + F(v + 0xc) * F(p + 8)) + F(v + 4) * F(p)) - F(p + 0xc);
    const double df = rnd(d);
    if (d > zero && df * df > r2) { m.eax = m.r32(0x6185bc); return; }
    if (!(df >= zero) && -r2 > df * df) { m.eax = 4; return; }   // (df below zero, or NaN)
    const double sz = F(p + 8) > zero ? ez : -ez;
    const double sy = F(p + 4) > zero ? ey : -ey;
    const double sx = F(p) > zero ? ex : -ex;
    const double lox = rnd(F(v + 4) - sx), loy = rnd(F(v + 8) - sy), loz = rnd(F(v + 0xc) - sz);
    const double hix = rnd(sx + F(v + 4)), hiy = rnd(sy + F(v + 8));
    const double hiz = sz + F(v + 0xc);   // (kept on the x87 stack, not rounded)
    const double dlo = ((loz * F(p + 8) + loy * F(p + 4)) + lox * F(p)) - F(p + 0xc);
    if (dlo > zero) { m.eax = m.r32(0x6185bc); return; }
    const double dhi = ((hiz * F(p + 8) + hiy * F(p + 4)) + hix * F(p)) - F(p + 0xc);
    m.eax = (dhi >= zero) ? 2 : 4;   // NaN: 4
}
} // namespace

void h_rendererUpdateDetail(x86::M& m) { x86::nativeEntry(m, 0x513cc0, rendererUpdateDetail, "rendererUpdateDetail"); }

void h_renderListFlush(x86::M& m) { x86::nativeEntry(m, 0x4eaa90, renderListFlush, "renderListFlush"); }

void h_rendererSetTarget(x86::M& m) { x86::nativeEntry(m, 0x4ed260, rendererSetTarget, "rendererSetTarget"); }

void h_objectOfferDetail(x86::M& m) { x86::nativeEntry(m, 0x543610, objectOfferDetail, "objectOfferDetail"); }

void h_rendererSetWorld(x86::M& m) { x86::nativeEntry(m, 0x4ba8e0, rendererSetWorld, "rendererSetWorld"); }
void h_materialPassFor(x86::M& m) { x86::nativeEntry(m, 0x4c4b10, materialPassFor, "materialPassFor"); }
void h_nodeFind(x86::M& m) { x86::nativeEntry(m, 0x544ac0, nodeFind, "nodeFind"); }

void h_vertexFetch(x86::M& m) { x86::nativeEntry(m, 0x4ff590, vertexFetch, "vertexFetch"); }

void h_setupDetailPass(x86::M& m) { x86::nativeEntry(m, 0x4dfe40, setupDetailPass, "setupDetailPass"); }

void h_resetStages(x86::M& m) { x86::nativeEntry(m, 0x4e9460, resetStages, "resetStages"); }

void h_sceneUpdateBounds(x86::M& m) { x86::nativeEntry(m, 0x50a370, sceneUpdateBounds, "sceneUpdateBounds"); }

void h_volumeSideOf(x86::M& m) { x86::nativeEntry(m, 0x54bc80, volumeSideOf, "volumeSideOf"); }

} // namespace slrr
