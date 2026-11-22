import ghidra.app.script.GhidraScript;
import ghidra.app.cmd.function.CallDepthChangeInfo;
import ghidra.app.decompiler.*;
import ghidra.app.decompiler.component.DecompilerUtils;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.*;
import ghidra.program.model.pcode.*;
import ghidra.program.model.data.*;
import java.io.*;
import java.util.*;

// args: OUT — every function's decompiled C, headed by its address, name,
// calling convention and the bytes it pops on return, then one
// "//@glob NAME ADDRESS TYPE SIZE" line per global it uses (the type the
// decompiler gave it in this function). Each call in the C is preceded by
// /*@ADDRESS:DEPTH*/: the call instruction and the stack depth there
// (bytes below the entry stack pointer, arguments pushed), so a rewrite can
// make the call where the original does.
public class DumpAll extends GhidraScript {
    void globals(ClangNode n, Map<String, String> out) {
        if (n instanceof ClangVariableToken) {
            HighVariable hv = ((ClangVariableToken) n).getHighVariable();
            if (hv instanceof HighGlobal) {
                HighSymbol s = hv.getSymbol();
                if (s != null && s.getStorage() != null && s.getStorage().getMinAddress() != null) {
                    DataType dt = hv.getDataType();
                    out.put(s.getName(), s.getStorage().getMinAddress() + " " + dt.getDisplayName().replace(' ', '_') + " " + dt.getLength());
                }
            }
        }
        if (n instanceof ClangTokenGroup) {
            ClangTokenGroup g = (ClangTokenGroup) n;
            for (int i = 0; i < g.numChildren(); i++) globals(g.Child(i), out);
        }
    }
    String text(ClangTokenGroup root, CallDepthChangeInfo depth) {
        StringBuilder sb = new StringBuilder();
        Set<PcodeOp> marked = new HashSet<>();
        for (ClangLine line : DecompilerUtils.toLines(root)) {
            for (int i = 0; i < line.getIndent(); i++) sb.append(' ');
            for (ClangToken t : line.getAllTokens()) {
                PcodeOp op = t.getPcodeOp();
                if (op != null && (op.getOpcode() == PcodeOp.CALL || op.getOpcode() == PcodeOp.CALLIND) && !marked.contains(op)
                        && (t instanceof ClangFuncNameToken || op.getOpcode() == PcodeOp.CALLIND)) {
                    marked.add(op);
                    Address a = op.getSeqnum().getTarget();
                    int d = depth == null ? Integer.MIN_VALUE : depth.getDepth(a);
                    sb.append("/*@").append(a.toString()).append(':').append(d == Integer.MIN_VALUE ? "?" : Integer.toString(d)).append("*/");
                }
                sb.append(t.getText());
            }
            sb.append('\n');
        }
        return sb.toString();
    }
    public void run() throws Exception {
        String out = getScriptArgs()[0];
        DecompInterface di = new DecompInterface();
        di.setOptions(new DecompileOptions());
        di.openProgram(currentProgram);
        PrintWriter pw = new PrintWriter(new FileWriter(out));
        FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
        int n = 0, bad = 0;
        while (it.hasNext()) {
            Function f = it.next();
            DecompileResults r = di.decompileFunction(f, 120, monitor);
            pw.println("//==== " + f.getEntryPoint() + " " + f.getName() + " " + f.getCallingConventionName() + " purge=" + f.getStackPurgeSize());
            if (r != null && r.decompileCompleted()) {
                Map<String, String> g = new TreeMap<>();
                globals(r.getCCodeMarkup(), g);
                for (Map.Entry<String, String> e : g.entrySet()) pw.println("//@glob " + e.getKey() + " " + e.getValue());
                CallDepthChangeInfo depth = null;
                try { depth = new CallDepthChangeInfo(f, monitor); } catch (Exception e) { }
                pw.println(text(r.getCCodeMarkup(), depth));
            } else { pw.println("// decompile failed"); bad++; }
            n++;
        }
        pw.close();
        println("dumped " + n + ", failed " + bad);
    }
}
