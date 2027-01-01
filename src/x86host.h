// Host side of the translated engine code: the address space it runs in,
// calls it makes that are answered by the host, and the helpers the
// generated code uses.
#pragma once
#include "x86rt.h"
#include <cstdint>
#include <csetjmp>
#include <cstring>
#include <string>
#include <vector>

namespace slrr {

inline float x86f(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; }
inline double x86d(uint64_t bits) { double d; std::memcpy(&d, &bits, 8); return d; }

namespace x86 {
// One CPU for engine code (x86threads.cpp): held while a thread runs engine
// code, handed over where it blocks. cpuSuspend gives it up for a blocking
// call and returns what cpuResume needs to take it back.
void cpuAcquire();
void cpuRelease();
int cpuSuspend();
void cpuResume(int depth);
void cpuMaybeYield();
double cpuWaitedMs();   // how long this thread has waited for the CPU in all
void cpuSetMain();      // this thread runs the frame (longer time slices)
void cpuSetLoading(bool on);   // the engine is loading: workers get longer slices
void cpuSetLoadScreen(bool on);   // ...behind a loading screen: the main thread gives way to them at once
M* cpuOwner();                 // the engine thread running now (when the one-CPU lock is on)
extern void (*gThreadStartHook)(M*);   // called on each engine thread the engine starts, on that thread (the profiler)


// The engine's address space: 4 GB reserved, the exe's sections mapped at
// their virtual addresses, a heap from 0x10000000 and a stack below
// 0x0FF00000. One per process; the engine's globals live in it.
struct Space {
    uint8_t* base = nullptr;
    uint32_t heapNext = 0x10000000u, heapEnd = 0x40000000u;
    uint32_t stackTop = 0x0ff00000u;
    bool ready = false;
    std::string error;
    bool init(const std::string& exePath);
    uint32_t alloc(uint32_t n, uint32_t align = 16);        // never freed (the host's own objects)
    // The engine's heap (malloc/free/realloc, HeapAlloc/HeapFree): blocks
    // are reused once freed, as the original's CRT heap does.
    uint32_t heapAlloc(uint32_t n, bool zero = true);       // zero = false: the caller fills it
    void heapFree(uint32_t p);
    uint32_t heapSize(uint32_t p);                          // capacity, 0 if not a heap block
    uint32_t heapRealloc(uint32_t p, uint32_t n);
    uint64_t heapInUse = 0;
    bool commitRange(uint32_t at, uint32_t n);
    void free(uint32_t) {}
};
Space& space();
// the space's base, for code that has no machine at hand (the gh rewrites: their machine is a
// thread-local, which MinGW emulates with a call)
extern uint8_t* gSpaceBase;

// A machine on the shared space with its own stack (one per host thread
// that runs engine code).
void initMachine(M& m, uint32_t stackTop);
// The machine running on this host thread (set by initMachine): what a fault
// handler reports.
M* currentMachine();
// Every machine that ran initMachine (diagnostics: what each thread is doing).
std::vector<M*> allMachines();
// Sees every indirect call target before it is dispatched (diagnostics).
using IcallObserver = void (*)(M& m, uint32_t target);
void setIcallObserver(IcallObserver f);
// Instructions translated with lift.py --trace count here.
void traceHit(M& m, uint32_t at);   // X86_TRACE_REGS=1 also prints the registers
// Instructions listed in tools/lift_patches.txt run this first (src/steering.cpp).
void patchHit(M& m, uint32_t at);
void traceDump();
void callSitesDump();   // SLRR_CALLSITES (x86host.cpp)

// The host jump buffer paired with an engine jmp_buf address (per thread).
struct HostJmp { std::jmp_buf b; bool set = false; };
HostJmp* jmpSlot(uint32_t engineBuf);

// Call a translated function: thiscall/stdcall/cdecl arguments are pushed
// right to left, ecx carries `this`. Returns eax; a float result is left in
// ST(0) (read with m.ST(0), pop with m.fpop()).
uint32_t call(M& m, uint32_t fn, uint32_t thisp, std::initializer_list<uint32_t> args, bool cdecl_ = false);
inline uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }

// Calls into engine code that was not translated land here. The address is
// reported once; the call returns 0 with the stack as a cdecl call leaves
// it (the caller's own `add esp` balances it) unless a stub size is known.
void stub(M& m, uint32_t addr);
void setStubArgBytes(uint32_t addr, uint32_t bytes);

// A call through the import table (KERNEL32 and friends).
void import(M& m, uint32_t slot, const char* name);
uint64_t importCalls();     // Win32 calls so far (the [perf] line)
void importProfDump();      // SLRR_IMPORTPROF: per import, at exit

// The game folder Win32 file calls resolve against (x86files.cpp).
void setGameRoot(const std::string& root);
const std::string& gameRoot();
// the frame limit chosen in the options: frames a second, 0 the monitor (vsync), -1 none, -2 not set
int frameLimit();
int paintRes();          // the side of a painted part's skin (SLRR_PAINT_RES), 0: as the game has it
// A game file to read as CreateFileA would open it (with the host's stand-ins: converted sound,
// scaled skins, ...): its path on this machine, or false when there is none (x86files.cpp).
bool hostReadPath(const std::string& win, std::string& path);

// What the engine's window calls see (x86win.cpp): the client size, the
// pointer (GetCursorPos, in client pixels) and the keys GetAsyncKeyState
// reports held, by virtual-key code (1 left button, 2 right, 4 middle).
void setEngineWindowSize(uint32_t w, uint32_t h);
void setEngineFrame(uint64_t f);
bool engineThreadsIdle();   // every engine thread but the main one is blocked (x86threads.cpp)   // the frame count, for SLRR_FRAME_MS (x86win.cpp)
void setEngineCursor(int x, int y);
bool engineWantsPointer();   // the engine's ShowCursor count is not below 0 (x86win.cpp)
void setEngineAsyncKey(int vk, bool down);
// A key by DirectInput scan code, for GetKeyboardState/GetAsyncKeyState and
// the text the engine makes of it (MapVirtualKeyExA, ToAsciiEx: US layout).
void setEngineKey(int dik, bool down);
// A window message for the engine's window procedure (PeekMessageA hands
// it out, DispatchMessageA calls the procedure): WM_MOUSEMOVE and friends.
void postEngineMessage(uint32_t msg, uint32_t wparam, uint32_t lparam);

} // namespace x86

inline void x86stub(x86::M& m, uint32_t addr) { x86::stub(m, addr); }

// Host implementations of engine functions (declared here, defined in
// x86host.cpp or by the subsystem that owns them).
void h_malloc(x86::M& m);
void h_free(x86::M& m);
void h_ftol(x86::M& m);
void h_atexit(x86::M& m);
void h_cipow(x86::M& m);
void h_rand(x86::M& m);
void h_nop0(x86::M& m);      // cdecl, returns 0
void h_setjmp3(x86::M& m);   // _setjmp3: records the registers (the host setjmp is in the caller, see lift.py)
void h_longjmp(x86::M& m);   // longjmp: restores the registers, host-longjmps to the caller of _setjmp3
// stdcall/thiscall functions answered with 0, popping N bytes of arguments
void h_ret0_4(x86::M& m); void h_ret0_8(x86::M& m); void h_ret0_12(x86::M& m); void h_ret0_16(x86::M& m);
void h_prof(x86::M& m);      // profiler markers (cdecl, one argument)
void h_proftime(x86::M& m);
void h_realloc(x86::M& m);   // CRT realloc(p, n)
void h_asin(x86::M& m);      // _CIasin: ST(0) in, ST(0) out
void h_acos(x86::M& m);  // profiler: elapsed time in ST(0) (cdecl, one argument)

} // namespace slrr
