// Writes symbols/functions.tsv: every function of the program with its span, covered bytes, instruction
// count, section and current name. Usage (headless): ExportFunctions.java <output.tsv>
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.MemoryBlock;
import java.io.PrintWriter;

public class ExportFunctions extends GhidraScript {
  public void run() throws Exception {
    String[] args = getScriptArgs();
    try (PrintWriter out = new PrintWriter(args.length > 0 ? args[0] : askFile("Output", "Save").getPath(), "UTF-8")) {
      out.print("# All Ghidra functions of default.xbe (addresses are image VAs). cols: address, span bytes (first to last instruction), bytes covered, instruction count, section, name at export time\n");
      Listing listing = currentProgram.getListing();
      for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
        AddressSetView body = f.getBody();
        Instruction last = listing.getInstructionContaining(body.getMaxAddress());
        long end = last != null ? last.getMaxAddress().getOffset() : body.getMaxAddress().getOffset();
        int count = 0;
        for (Instruction i : listing.getInstructions(body, true)) count++;
        MemoryBlock b = currentProgram.getMemory().getBlock(f.getEntryPoint());
        String sec = b == null ? "?" : b.getName().replaceFirst("^\\.", "");
        out.printf("%08x\t%d\t%d\t%d\t%s\t%s\n", f.getEntryPoint().getOffset(),
          end - body.getMinAddress().getOffset() + 1, body.getNumAddresses(), count, sec, f.getName());
      }
    }
  }
}
