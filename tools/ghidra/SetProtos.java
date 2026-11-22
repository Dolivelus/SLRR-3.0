import ghidra.app.script.GhidraScript;
import ghidra.program.model.data.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.listing.Function.FunctionUpdateType;
import ghidra.program.model.symbol.*;
import java.nio.file.*;
import java.util.*;

// args: FILE of "ADDRESS CONVENTION STACKBYTES" lines (tools/protos.py):
// the convention, and for functions that pop their arguments that many
// four-byte stack parameters (Ghidra's own types kept when the count agrees).
public class SetProtos extends GhidraScript {
    public void run() throws Exception {
        int n = 0, params = 0;
        Set<Long> skip = new HashSet<>(Arrays.asList(0x5d6750L, 0x5d7260L, 0x5d7330L, 0x5d7440L));
        for (String l : Files.readAllLines(Paths.get(getScriptArgs()[0]))) {
            String[] p = l.trim().split(" ");
            if (p.length < 3) continue;
            long a = Long.parseLong(p[0], 16);
            if (skip.contains(a)) continue;
            Function f = getFunctionAt(toAddr(a));
            if (f == null) continue;
            int bytes = Integer.parseInt(p[2]);
            try {
                f.setCallingConvention(p[1]);
                n++;
                if (bytes >= 0 && !p[1].equals("__cdecl")) {
                    int want = bytes / 4;
                    List<Parameter> cur = new ArrayList<>();
                    for (Parameter q : f.getParameters()) if (!q.isAutoParameter()) cur.add(q);
                    if (cur.size() != want) {
                        List<Variable> ps = new ArrayList<>();
                        for (int i = 0; i < want; i++)
                            ps.add(i < cur.size() ? new ParameterImpl(cur.get(i).getName(), cur.get(i).getDataType(), currentProgram)
                                                  : new ParameterImpl("param_" + (i + 1), new Undefined4DataType(), currentProgram));
                        f.replaceParameters(ps, FunctionUpdateType.DYNAMIC_STORAGE_FORMAL_PARAMS, true, SourceType.USER_DEFINED);
                        params++;
                    }
                }
            } catch (Exception e) { println("failed " + p[0] + ": " + e); }
        }
        println("prototypes set " + n + ", parameter lists changed " + params);
    }
}
