// Engine natives the original lets crash, made to answer instead. Each is the decompiled function
// (tools/ghidra2native.py's output, as in gh/) with a check where the original reads through a
// pointer that is not one.
//
// 0x47DDF0 GameRef.getInfo(int, int): asks a part's loaded instance (virtual +0xC) for an info
// value. In Valo City at object detail 0.02 (deterministic run, frame ~4150, the original
// translation as well) a script asks it about a part whose instance comes back as 8: the original
// then reads address 0x14 and the game is gone. It now answers 0, as it does for a part that is
// not loaded, and says so in the log.
#include "gh/gh.h"
#include <cstdio>

namespace slrr {
namespace gh {
namespace {
template <class... A> inline CallR Engine_ErrorLogMsgBox(const A&... a) {
    return call(0x5513b0u, a...);
}
template <class... A> inline CallR Engine_strcat_cap(const A&... a) {
    return call(0x551140u, a...);
}
template <class... A> inline CallR JVM_UnboxArg(const A&... a) {
    return call(0x45d910u, a...);
}
template <class... A> inline CallR JVM_vm_get_int_field(const A&... a) {
    return call(0x42ab50u, a...);
}
template <class... A> inline CallR ResHandle_PrepareLod(const Site& st, const A&... a) {
    if constexpr (sizeof...(A) == 0) return call(0x5447d0u, st);
    else return callThis(0x5447d0u, st, a...);
}
template <class S, class... A> inline CallR ResHandle_PrepareLod(const S& self, const A&... a) {
    return callThis(0x5447d0u, self, a...);
}

U4 body(uint32_t esp0, const Entry& e) {
    (void)esp0; (void)e;
    Ref<U4> param_1{esp0 + 0x4u};
    P<int32_t> piVar1{};
    int32_t iVar2{};
    uint32_t uVar3{};
    int32_t iVar4{};
    U4 uVar5{};
    Ref<U4> local_8{esp0 - 0x8u};
    Ref<U4> local_4{esp0 - 0x4u};
    Ref<U4> DAT_0062e008{0x62e008u};
    Ref<uint8_t> DAT_0062e018{0x62e018u};
    Ref<U4> DAT_00612f1c{0x612f1cu};
    P<char> s_00612f20(0x612f20u);
  
  JVM_UnboxArg(Site{-36}, param_1,&param_1,&local_4,&local_8);
  iVar2 = JVM_vm_get_int_field(Site{-44}, param_1,DAT_0062e008);
  if (iVar2 == 0) {
    Engine_strcat_cap(Site{-32}, &DAT_0062e018,&DAT_00612f1c,0x100);
    Engine_strcat_cap(Site{-44}, &DAT_0062e018,s_00612f20,0x100);
    Engine_ErrorLogMsgBox(Site{-24}, &DAT_0062e018);
    DAT_0062e018 = 0;
    return 0;
  }
  if (*(P<int32_t>)(iVar2 + 8) == 0) {
    return 0;
  }
  piVar1 = *(P<P<int32_t>>)(iVar2 + 0xc);
  if (piVar1 != (P<int32_t>)0x0) {
    if (piVar1[0x13] != 1) {
      vcall(piVar1, 0x14, Site{-24})(0x3f800000);
    }
    uVar3 = ResHandle_PrepareLod(Site{-32}, piVar1,0x80000000,0,0);
    if ((((uVar3 & 0x80000000) == 0) &&
        (iVar2 = vcall(piVar1, 0xc, Site{-24})(0x3f800000), iVar2 != 0)) &&
       (*(P<int32_t>)(iVar2 + 0x4c) != 0)) {
      piVar1 = *(P<P<int32_t>>)(iVar2 + 0x44);
      if (piVar1 == (P<int32_t>)0x0) {
        return 0;
      }
      if (piVar1[0x13] != 1) {
        vcall(piVar1, 0x14, Site{-24})(0x3f800000);
      }
      uVar3 = ResHandle_PrepareLod(Site{-32}, piVar1,0x80000000,0,0);
      if ((uVar3 & 0x80000000) != 0) {
        return 0;
      }
      iVar4 = vcall(piVar1, 0xc, Site{-24})(0x3f800000);
      if (iVar4 == 0) {
        return 0;
      }
      // the guard: an instance that is not one (a part dropped by the resource collector while a
      // script still asks about it) - the original reads address 0x14 here and the game dies
      if ((uint32_t)iVar4 < 0x10000u || (uint32_t)*(P<U4>)(iVar4 + 0xc) < 0x10000u) {
        static int told = 0;
        if (told++ < 5) std::fprintf(stderr, "[guard] GameRef.getInfo: part %08x gave instance %08x (its +0xC %08x): answered 0 instead of crashing\n",
                                     (uint32_t)iVar2, (uint32_t)iVar4, (uint32_t)iVar4 < 0x10000u ? 0u : (uint32_t)*(P<U4>)(iVar4 + 0xc));
        return 0;
      }
      uVar5 = vcall(*(P<P<int32_t>>)(iVar4 + 0xc), 0x3c, Site{-32})(*(P<U4>)(iVar2 + 0x4c), local_4, local_8);
      return uVar5;
    }
  }
  return 0;
}
} // namespace
} // namespace gh

void h_gameRefGetInfo(x86::M& m) {
    x86::nativeEntryF(m, 0x47ddf0u, [](x86::M& m) {
        using namespace gh;
        const uint32_t esp0 = m.esp;
        Frame frame(m, esp0);
        const Entry e{m.eax, m.ecx, m.edx, m.ebx, m.esi, m.edi, m.ebp, m.fsbase};
        store<uint32_t>(esp0 - 0xcu, e.ebp);
        store<uint32_t>(esp0 - 0x10u, e.esi);
        store<uint32_t>(esp0 - 0x14u, e.edi);
        m.esp = esp0 - 0x24u;
        m.eax = bits(body(esp0, e));
        m.esp = esp0 + 4 + 0u;
    }, "gameRefGetInfo", x86::kStack);
}
} // namespace slrr
