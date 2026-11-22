import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.nio.file.*;

// args: ENTRIES NAMES — make a function at every entry the translator knows,
// then name functions (and label other addresses) from the IDA database
public class ApplyNames extends GhidraScript {
    public void run() throws Exception {
        String[] a = getScriptArgs();
        int made = 0, named = 0;
        for (String l : Files.readAllLines(Paths.get(a[0]))) {
            l = l.trim();
            if (l.isEmpty()) continue;
            Address ad = toAddr(Long.parseLong(l, 16));
            if (getFunctionAt(ad) == null) {
                disassemble(ad);
                if (createFunction(ad, null) != null) made++;
            }
        }
        for (String l : Files.readAllLines(Paths.get(a[1]))) {
            String[] p = l.trim().split(" ", 2);
            if (p.length < 2) continue;
            Address ad = toAddr(Long.parseLong(p[0], 16));
            Function f = getFunctionAt(ad);
            try {
                if (f != null) { f.setName(p[1], SourceType.USER_DEFINED); named++; }
                else createLabel(ad, p[1], true, SourceType.USER_DEFINED);
            } catch (Exception e) { }
        }
        println("functions made " + made + ", named " + named);
    }
}
