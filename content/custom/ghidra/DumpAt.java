import ghidra.app.script.GhidraScript;
import ghidra.app.decompiler.*;
import ghidra.program.model.listing.*;
import java.io.*;
import java.util.*;
public class DumpAt extends GhidraScript {
  public void run() throws Exception {
    String[] a = getScriptArgs();
    PrintWriter pw = new PrintWriter(new FileWriter(a[1]));
    DecompInterface di = new DecompInterface(); di.openProgram(currentProgram);
    int depth = Integer.parseInt(a[2]);
    Set<Function> seen = new LinkedHashSet<>();
    Deque<Object[]> q = new ArrayDeque<>();
    for (String s : a[0].split("[+]")) {
      Function f = getFunctionContaining(toAddr(Long.parseLong(s, 16)));
      if (f != null) q.add(new Object[]{f, 0});
      else pw.println("no function at " + s);
    }
    while (!q.isEmpty()) { Object[] e = q.poll(); Function f=(Function)e[0]; int d=(Integer)e[1];
      if (!seen.add(f)) continue;
      if (d < depth) for (Function c : f.getCalledFunctions(monitor)) q.add(new Object[]{c, d+1}); }
    for (Function f : seen) {
      if (f.isThunk() || f.isExternal()) continue;
      DecompileResults r = di.decompileFunction(f, 90, monitor);
      pw.println("\n//==== " + f.getName() + " @ " + f.getEntryPoint() + " size " + f.getBody().getNumAddresses());
      if (r.decompileCompleted()) pw.println(r.getDecompiledFunction().getC());
    }
    pw.close();
  }
}
