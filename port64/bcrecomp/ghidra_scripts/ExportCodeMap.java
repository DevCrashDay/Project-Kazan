import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.*;
import java.io.*;
import java.math.BigInteger;

public class ExportCodeMap extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] args = getScriptArgs();
        String outPath = args.length > 0 ? args[0] : "code_map.json";
        long imageBase = currentProgram.getImageBase().getOffset();
        Register tmodeReg = currentProgram.getLanguage().getRegister("TMode");
        ProgramContext ctx = currentProgram.getProgramContext();
        Listing listing = currentProgram.getListing();

        try (PrintWriter pw = new PrintWriter(new BufferedWriter(new FileWriter(outPath)))) {
            pw.println("{");
            pw.println("  \"image_base\": " + imageBase + ",");
            pw.println("  \"functions\": [");
            FunctionIterator fiter = listing.getFunctions(true);
            boolean firstF = true;
            int fnCount = 0;
            while (fiter.hasNext() && !monitor.isCancelled()) {
                Function f = fiter.next();
                Address entry = f.getEntryPoint();
                if (!entry.isMemoryAddress()) continue;
                long rva = entry.getOffset() - imageBase;
                boolean thumb = false;
                if (tmodeReg != null) {
                    BigInteger v = ctx.getValue(tmodeReg, entry, false);
                    thumb = (v != null && v.intValue() != 0);
                }
                AddressSetView body = f.getBody();
                long minRva = body.getMinAddress().getOffset() - imageBase;
                long maxRva = body.getMaxAddress().getOffset() - imageBase;
                String safeName = f.getName().replace("\\", "\\\\").replace("\"", "\\\"");
                if (!firstF) pw.println(",");
                firstF = false;
                pw.print("    [" + rva + ", \"" + safeName + "\", " + (f.isThunk() ? 1 : 0)
                        + ", " + minRva + ", " + maxRva + ", " + (thumb ? 1 : 0) + "]");
                fnCount++;
            }
            pw.println("\n  ],");

            pw.println("  \"insn_runs\": [");
            InstructionIterator iiter = listing.getInstructions(true);
            boolean firstRun = true;
            long runStart = -1;
            long runEnd = -1;
            int runThumb = -1;
            int runCount = 0;
            int totalInsns = 0;

            while (iiter.hasNext() && !monitor.isCancelled()) {
                Instruction ins = iiter.next();
                Address a = ins.getAddress();
                if (!a.isMemoryAddress()) continue;
                long rva = a.getOffset() - imageBase;
                int len = ins.getLength();
                int thumb = 0;
                if (tmodeReg != null) {
                    BigInteger v = ctx.getValue(tmodeReg, a, false);
                    thumb = (v != null && v.intValue() != 0) ? 1 : 0;
                }
                if (runStart >= 0 && rva == runEnd && thumb == runThumb) {
                    runEnd += len;
                    runCount++;
                } else {
                    if (runStart >= 0) {
                        if (!firstRun) pw.println(",");
                        firstRun = false;
                        pw.print("    [" + runStart + ", " + (runEnd - runStart) + ", " + runThumb + ", " + runCount + "]");
                    }
                    runStart = rva;
                    runEnd = rva + len;
                    runThumb = thumb;
                    runCount = 1;
                }
                totalInsns++;
            }
            if (runStart >= 0) {
                if (!firstRun) pw.println(",");
                pw.print("    [" + runStart + ", " + (runEnd - runStart) + ", " + runThumb + ", " + runCount + "]");
            }
            pw.println("\n  ],");
            pw.println("  \"total_functions\": " + fnCount + ",");
            pw.println("  \"total_instructions\": " + totalInsns);
            pw.println("}");
            println("ExportCodeMap complete: " + fnCount + " functions, " + totalInsns + " instructions -> " + outPath);
        }
    }
}
