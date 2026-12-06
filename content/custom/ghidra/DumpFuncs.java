// Decompile functions by name or address (args[0], '+'-separated), recursing into callees to depth args[1].
import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.util.*;
import java.io.*;

public class DumpFuncs extends GhidraScript {
  public void run() throws Exception {
    String[] a = getScriptArgs();
    String[] keys = a[0].split("[+]");
    int depth = Integer.parseInt(a[1]);
    PrintWriter pw = new PrintWriter(new FileWriter(a[2]));
    DecompInterface di = new DecompInterface(); di.openProgram(currentProgram);
    List<Function> start = new ArrayList<>();
    for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
      for (String k : keys) {
        if (k.startsWith("0x")) { if (f.getEntryPoint().getOffset() == Long.parseLong(k.substring(2), 16)) start.add(f); }
        else if (f.getName().contains(k)) start.add(f);
      }
    }
    Set<Function> seen = new LinkedHashSet<>();
    Deque<Object[]> q = new ArrayDeque<>();
    for (Function f : start) q.add(new Object[]{f, 0});
    while (!q.isEmpty()) {
      Object[] e = q.poll(); Function f = (Function) e[0]; int d = (Integer) e[1];
      if (!seen.add(f)) continue;
      if (d < depth) for (Function c : f.getCalledFunctions(monitor)) q.add(new Object[]{c, d + 1});
    }
    for (Function f : seen) {
      if (f.isThunk() || f.isExternal()) continue;
      DecompileResults res = di.decompileFunction(f, 60, monitor);
      pw.println("\n//==== " + f.getName() + " @ " + f.getEntryPoint() + " size " + f.getBody().getNumAddresses());
      if (res.decompileCompleted()) pw.println(res.getDecompiledFunction().getC());
    }
    pw.close();
  }
}
