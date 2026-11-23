import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.data.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.pcode.HighFunctionDBUtil;
import java.nio.file.*;

// args: FILE of "SITE CONVENTION STACKPARAMS RETURNSFLOAT" lines: a signature
// override at each indirect call site, from what the translated game saw
// the callee pop (and leave on the x87 stack). Without it Ghidra guesses
// how much a call through a pointer pops and its stack tracking drifts.
public class SetCallSites extends GhidraScript {
    public void run() throws Exception {
        int n = 0, bad = 0;
        DataTypeManager dtm = currentProgram.getDataTypeManager();
        for (String l : Files.readAllLines(Paths.get(getScriptArgs()[0]))) {
            String[] p = l.trim().split(" ");
            if (p.length < 4) continue;
            Address site = toAddr(Long.parseLong(p[0], 16));
            Function f = getFunctionContaining(site);
            if (f == null) { bad++; continue; }
            int np = Integer.parseInt(p[2]);
            FunctionDefinitionDataType sig = new FunctionDefinitionDataType("site_" + p[0], dtm);
            sig.setReturnType(p[3].equals("1") ? new Float10DataType() : new Undefined4DataType());
            // in a function definition a __thiscall's first parameter is this itself
            boolean th = p[1].equals("__thiscall");
            ParameterDefinition[] ps = new ParameterDefinition[np + (th ? 1 : 0)];
            int k = 0;
            if (th) ps[k++] = new ParameterDefinitionImpl("this", new PointerDataType(), null);
            for (int i = 0; i < np; i++) ps[k++] = new ParameterDefinitionImpl("a" + (i + 1), new Undefined4DataType(), null);
            sig.setArguments(ps);
            try {
                sig.setCallingConvention(p[1]);
                HighFunctionDBUtil.writeOverride(f, site, sig);
                n++;
            } catch (Exception e) { bad++; if (bad < 5) println("failed " + p[0] + ": " + e); }
        }
        println("call sites " + n + ", failed " + bad);
    }
}
