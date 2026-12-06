import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.SourceType;
import java.io.BufferedReader;
import java.io.FileReader;

/**
 * Creates (and names) functions at the addresses of a TSV file with the columns address, name, basis
 * (a header row is skipped). Use for code Ghidra left as labels (handler tables). Run from the
 * Script Manager in the GUI; it asks for the file, e.g. symbols/pending_functions.tsv.
 * ponytail: no check that the address is really code; a stray function is undone with Ctrl+Z.
 */
public class CreateFunctionsFromTsv extends GhidraScript {
  public void run() throws Exception {
    java.io.File f = askFile("Functions TSV", "OK");
    int created = 0, named = 0;
    try (BufferedReader r = new BufferedReader(new FileReader(f))) {
      String line = r.readLine();
      while ((line = r.readLine()) != null) {
        String[] c = line.trim().split("\\s*\t\\s*"); // tolerate stray CR / spaces around the tabs
        if (c.length < 2 || c[0].isEmpty()) continue;
        Address a = toAddr(Long.parseLong(c[0].trim(), 16));
        Function fn = getFunctionAt(a);
        if (fn == null) {
          disassemble(a);
          fn = createFunction(a, c[1].trim());
          if (fn != null) created++;
        } else {
          fn.setName(c[1].trim(), SourceType.USER_DEFINED);
        }
        if (fn != null) named++;
      }
    }
    println("created=" + created + " named=" + named);
  }
}
