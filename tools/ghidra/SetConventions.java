import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.nio.file.*;
// args: FILE of "ADDRESS CONVENTION" lines
public class SetConventions extends GhidraScript {
    public void run() throws Exception {
        int n = 0;
        for (String l : Files.readAllLines(Paths.get(getScriptArgs()[0]))) {
            String[] p = l.trim().split(" ");
            if (p.length < 2) continue;
            Function f = getFunctionAt(toAddr(Long.parseLong(p[0], 16)));
            if (f == null) continue;
            try { f.setCallingConvention(p[1]); n++; } catch (Exception e) { }
        }
        println("conventions set " + n);
    }
}
