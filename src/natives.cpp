// Host-side implementations of the engine natives the interpreter needs.
// Keyed "class.namedescriptor", with a "namedescriptor" fallback, mirroring
// the lookup behaviour the 32-bit engine appears to use.
#include "vm.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace slrr {

void installNatives(VM& vm) {
    vm.registerNative("java.lang.Math.sqrt(F)F",
        [](VM&, Value, std::vector<Value>& a) {
            float x = a.empty() ? 0.f : a[0].asF();
            return Value::ofFlt(x <= 0.f ? 0.f : std::sqrt(x));
        });
    vm.registerNative("java.lang.Math.random()F",
        [](VM&, Value, std::vector<Value>&) {
            return Value::ofFlt((float)std::rand() / (float)RAND_MAX);
        });
    vm.registerNative("java.lang.Math.randomize()V",
        [](VM&, Value, std::vector<Value>&) { return Value::nil(); });
    vm.registerNative("java.lang.Math.setrandseed(I)V",
        [](VM&, Value, std::vector<Value>& a) {
            std::srand(a.empty() ? 0u : (unsigned)a[0].asI());
            return Value::nil();
        });
    vm.registerNative("java.lang.Integer.toString(I)Ljava.lang.String;",
        [](VM& vm2, Value, std::vector<Value>& a) {
            return Value::ofStr(vm2.intern(std::to_string(a.empty() ? 0 : a[0].asI())));
        });
}

} // namespace slrr
