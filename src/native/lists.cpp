// Intrusive linked lists and small constructors the engine uses everywhere.
#include "../x86verify.h"

namespace slrr {

namespace {
using x86::M;

// 0x4A5D00  void Node::unlink()  (thiscall): a node with prev at +4 and
// next at +8 takes itself out of its list (only when it has both).
void nodeUnlink(M& m) {
    const uint32_t n = m.ecx, next = m.r32(n + 8);
    m.edx = next;
    if (next) {
        const uint32_t prev = m.r32(n + 4);
        m.eax = prev;
        if (prev) { m.w32(prev + 8, next); m.w32(next + 4, prev); }
    }
    m.w32(n + 4, 0); m.w32(n + 8, 0);
    m.esp += 4;
}

// 0x4293B0  void MultiNode::unlink(int list)  (thiscall, ret 4): the same for
// a node that sits in several lists, prev/next pairs at +4 + 8*list.
void multiNodeUnlink(M& m) {
    const uint32_t n = m.ecx, i = m.r32(m.esp + 4);
    m.eax = i;
    const uint32_t next = m.r32(n + i * 8 + 8);
    if (next) {
        const uint32_t prev = m.r32(n + i * 8 + 4);
        m.edx = prev;
        if (prev) { m.w32(prev + i * 8 + 8, next); m.w32(next + i * 8 + 4, prev); }
    }
    m.w32(n + i * 8 + 4, 0); m.w32(n + i * 8 + 8, 0);
    m.esp += 4 + 4;
}

// 0x4290F0  void List::push(Item* it)  (thiscall, ret 4): pushes onto the
// singly linked list whose head is at this+4; the item records the list's
// owner (this - 0x44) at +0xC.
void listPush(M& m) {
    const uint32_t l = m.ecx, it = m.r32(m.esp + 4);
    const uint32_t head = m.r32(l + 4);
    if (head) m.w32(head, it);
    m.w32(it, 0);
    m.edx = m.r32(l + 4);
    m.w32(it + 4, m.edx);
    m.w32(l + 4, it);
    if (l) { m.ecx = l - 0x44; m.w32(it + 0xc, m.ecx); }
    else { m.ecx = 0; m.w32(it + 0xc, 0); }
    m.eax = it;
    m.esp += 4 + 4;
}

// 0x4E6BF0  ctor(int id)  (thiscall, ret 4)
void ctor4e6bf0(M& m) {
    const uint32_t o = m.ecx;
    m.w32(o, m.r32(m.esp + 4));
    m.w32(o + 0xc, 0xffffffffu);
    m.w32(o + 0x10, 0); m.w32(o + 4, 0);
    m.w32(o + 0x14, 0x3f800000u); m.w32(o + 0x18, 0x3f800000u);
    m.w32(o + 0x1c, 0); m.w32(o + 0x20, 0);
    m.w32(o + 8, 3);
    m.eax = 0; m.edx = 0x3f800000u;
    m.esp += 4 + 4;
}

// 0x41A650 / 0x41A680  ctor(short kind[, int data])  (thiscall): vtable
// 0x5F0974, the default word from 0x60A6B4 at +0x16.
void ctor41a650(M& m) {
    const uint32_t o = m.ecx;
    const uint16_t kind = m.r16(m.esp + 4);
    m.w32(o + 8, 0); m.w32(o + 4, 0); m.w32(o + 0xc, 0); m.w32(o + 0x10, 0);
    m.w32(o, 0x5f0974u);
    const uint16_t def = m.r16(0x60a6b4);
    m.w16(o + 0x16, def);
    m.w16(o + 0x14, kind);
    m.eax = o; m.ecx = def; m.edx = (m.edx & 0xffff0000u) | kind;
    m.esp += 4 + 4;
}
void ctor41a680(M& m) {
    const uint32_t o = m.ecx;
    const uint16_t kind = m.r16(m.esp + 4);
    m.w32(o + 8, 0); m.w32(o + 4, 0); m.w32(o + 0xc, 0); m.w32(o + 0x10, 0);
    m.w32(o, 0x5f0974u);
    m.w16(o + 0x16, m.r16(0x60a6b4));
    m.ecx = m.r32(m.esp + 8);
    m.w16(o + 0x14, kind);
    m.w32(o + 0x18, m.ecx);
    m.eax = o; m.edx = (m.edx & 0xffff0000u) | kind;
    m.esp += 4 + 8;
}

// A virtual call as the original makes it: ecx = this, `reg` = the vtable.
void vcall(M& m, uint32_t self, uint32_t off, uint32_t M::*reg) {
    const uint32_t vt = m.r32(self);
    m.*reg = vt; m.ecx = self;
    m.esp -= 4; m.icall(m.r32(vt + off));
}

// 0x514730  int Container::runAll()  (thiscall)
//
// Walks the chain from +0x18 (next at +4; it stops at a node whose next
// is 0, so the last node is not visited). For each node: if virtual +4
// says so, virtual +0x10 runs until virtual +0xC returns 0, then virtual
// +8. Returns the number of nodes visited.
void containerRunAll(M& m) {
    const uint32_t esp0 = m.esp, callerEsi = m.esi, callerEdi = m.edi;
    m.w32(esp0 - 4, callerEsi); m.w32(esp0 - 8, callerEdi);
    m.esp = esp0 - 8;
    uint32_t node = m.r32(m.ecx + 0x18);
    m.esi = node;
    m.eax = m.r32(node + 4);
    uint32_t n = 0;
    m.edi = 0;
    if (m.eax && node) {
        for (;;) {
            vcall(m, node, 4, &M::eax);
            if (m.eax) {
                do {
                    vcall(m, node, 0x10, &M::edx);
                    vcall(m, node, 0xc, &M::eax);
                } while (m.eax);
                vcall(m, node, 8, &M::edx);
            }
            node = m.r32(node + 4);
            m.esi = node;
            m.edi = ++n;
            if (!node) break;
            m.eax = m.r32(node + 4);
            if (!m.eax) break;
        }
    }
    m.eax = n;
    m.edi = callerEdi; m.esi = callerEsi;
    m.esp = esp0 + 4;
}
} // namespace

void h_nodeUnlink(x86::M& m) { x86::nativeEntry(m, 0x4a5d00, nodeUnlink, "nodeUnlink"); }
void h_multiNodeUnlink(x86::M& m) { x86::nativeEntry(m, 0x4293b0, multiNodeUnlink, "multiNodeUnlink"); }
void h_listPush(x86::M& m) { x86::nativeEntry(m, 0x4290f0, listPush, "listPush"); }
void h_ctor4e6bf0(x86::M& m) { x86::nativeEntry(m, 0x4e6bf0, ctor4e6bf0, "ctor4e6bf0"); }
void h_ctor41a650(x86::M& m) { x86::nativeEntry(m, 0x41a650, ctor41a650, "ctor41a650"); }
void h_ctor41a680(x86::M& m) { x86::nativeEntry(m, 0x41a680, ctor41a680, "ctor41a680"); }

void h_containerRunAll(x86::M& m) { x86::nativeEntry(m, 0x514730, containerRunAll, "containerRunAll"); }

} // namespace slrr
