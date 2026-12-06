import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;

/**
 * Finds vtables (runs of >= 3 consecutive 32-bit pointers into .text, at least one of which is
 * already a function entry) in the data sections and creates functions for the targets that
 * Ghidra has not defined. Run from the Script Manager in the GUI (or headless).
 * ponytail: heuristic, no RTTI; a false positive only creates a stray function, undo with Ctrl+Z.
 */
public class CreateVtableFunctions extends GhidraScript {
  public void run() throws Exception {
    Memory mem = currentProgram.getMemory();
    MemoryBlock text = mem.getBlock(".text");
    Listing listing = currentProgram.getListing();
    int created = 0, tables = 0;
    for (MemoryBlock b : mem.getBlocks()) {
      if (b == text || !b.isInitialized() || b.getName().startsWith("$$") || b.getName().equals("headers")) continue;
      Address a = b.getStart();
      Address end = b.getEnd().subtract(3);
      while (a.compareTo(end) < 0) {
        int n = 0;
        boolean known = false;
        Address p = a;
        while (p.compareTo(end) < 0) {
          Address t = toAddr(mem.getInt(p) & 0xffffffffL);
          if (!text.contains(t)) break;
          if (listing.getFunctionAt(t) != null) known = true;
          n++;
          p = p.add(4);
        }
        if (n >= 3 && known) {
          tables++;
          for (int i = 0; i < n; i++) {
            Address t = toAddr(mem.getInt(a.add(4L * i)) & 0xffffffffL);
            if (listing.getFunctionContaining(t) == null) {
              disassemble(t);
              if (createFunction(t, null) != null) created++;
            }
          }
          a = p;
        } else {
          a = a.add(4);
        }
      }
    }
    println("vtables=" + tables + " functions created=" + created);
  }
}
