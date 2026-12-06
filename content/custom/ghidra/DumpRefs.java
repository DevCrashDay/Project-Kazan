// Decompile functions referencing strings that contain any of the given substrings, plus their callees (1 level).
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.data.*;
import ghidra.program.model.symbol.*;
import ghidra.program.model.address.*;
import java.util.*;
import java.io.*;

public class DumpRefs extends GhidraScript {
  public void run() throws Exception {
    String[] keys = getScriptArgs()[0].split("[+]");
    String out = getScriptArgs()[1];
    PrintWriter pw = new PrintWriter(new FileWriter(out));
    DecompInterface di = new DecompInterface(); di.openProgram(currentProgram);
    Set<Function> funcs = new LinkedHashSet<>();
    for (Data d : currentProgram.getListing().getDefinedData(true)) {
      Object v = d.getValue();
      if (!(v instanceof String)) continue;
      String s = (String) v;
      boolean hit = false; for (String k : keys) if (s.contains(k)) hit = true;
      if (!hit) continue;
      pw.println("STRING " + d.getAddress() + " " + s);
      for (Reference r : getReferencesTo(d.getAddress())) {
        Function f = getFunctionContaining(r.getFromAddress());
        if (f != null) funcs.add(f);
      }
    }
    Set<Function> all = new LinkedHashSet<>(funcs);
    for (Function f : funcs) all.addAll(f.getCalledFunctions(monitor));
    for (Function f : all) {
      DecompileResults res = di.decompileFunction(f, 60, monitor);
      pw.println("\n//==== " + f.getName() + " @ " + f.getEntryPoint() + (funcs.contains(f) ? " [ref]" : " [callee]"));
      if (res.decompileCompleted()) pw.println(res.getDecompiledFunction().getC());
    }
    pw.close();
  }
}
