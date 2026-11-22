import ghidra.app.script.GhidraScript;
import ghidra.app.cmd.function.CallDepthChangeInfo;
import ghidra.program.model.listing.*;
// args: ADDRESS — Ghidra's stack depth at each instruction of the function there
public class DumpDepth extends GhidraScript {
    public void run() throws Exception {
        Function f = getFunctionAt(toAddr(Long.parseLong(getScriptArgs()[0], 16)));
        CallDepthChangeInfo info = new CallDepthChangeInfo(f, monitor);
        InstructionIterator it = currentProgram.getListing().getInstructions(f.getBody(), true);
        while (it.hasNext()) {
            Instruction i = it.next();
            println("DEPTH " + i.getAddress() + " " + info.getDepth(i.getAddress()) + " " + i);
        }
    }
}
