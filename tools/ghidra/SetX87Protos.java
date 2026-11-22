import ghidra.app.script.GhidraScript;
import ghidra.program.model.data.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.listing.Function.FunctionUpdateType;
import ghidra.program.model.symbol.*;
import java.util.*;

// The C runtime's x87 helpers take their operands on the FPU stack, which
// Ghidra only knows if told: without it a call shows as __ftol() and the
// value converted is lost.
public class SetX87Protos extends GhidraScript {
    Parameter st(String name, int i) throws Exception {
        return new ParameterImpl(name, new Float10DataType(), currentProgram.getRegister("ST" + i), currentProgram);
    }
    void set(long addr, String name, DataType ret, String retReg, Parameter... ps) throws Exception {
        Function f = getFunctionAt(toAddr(addr));
        if (f == null) { println("no function at " + Long.toHexString(addr)); return; }
        ReturnParameterImpl rp = retReg == null ? new ReturnParameterImpl(ret, currentProgram)
            : new ReturnParameterImpl(ret, new VariableStorage(currentProgram, currentProgram.getRegister(retReg)), currentProgram);
        f.updateFunction("__cdecl", rp, Arrays.asList(ps), FunctionUpdateType.CUSTOM_STORAGE, true, SourceType.USER_DEFINED);
        f.setName(name, SourceType.USER_DEFINED);
    }
    public void run() throws Exception {
        set(0x5d6750L, "__ftol", new LongLongDataType(), null, st("x", 0));
        set(0x5d7260L, "_CIasin", new Float10DataType(), "ST0", st("x", 0));
        set(0x5d7330L, "_CIacos", new Float10DataType(), "ST0", st("x", 0));
        set(0x5d7440L, "_CIpow", new Float10DataType(), "ST0", st("y", 0), st("x", 1));
        println("x87 prototypes set");
    }
}
