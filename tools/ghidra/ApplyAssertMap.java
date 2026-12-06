import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.SourceType;
import java.io.*;
import java.nio.file.*;
import java.util.*;

/**
 * Applies the assert-string map (output of AssertMap.java) to the program.
 * Args: <assert_function_map.tsv> <applied_out.tsv>
 * Each function is renamed "<sourcefile>_<address>" and gets a plate comment with the source path.
 * Only functions still named FUN_* are renamed; a function seen under several source files is
 * left alone (ambiguous) and reported.
 */
public class ApplyAssertMap extends GhidraScript {
  public void run() throws Exception {
    String[] a = getScriptArgs();
    Map<String, List<String>> byAddr = new LinkedHashMap<>();
    for (String line : Files.readAllLines(Paths.get(a[0]))) {
      String[] c = line.split("\t");
      byAddr.computeIfAbsent(c[1].split(" ")[0], k -> new ArrayList<>()).add(c[0]);
    }
    int renamed = 0, skipped = 0;
    try (PrintWriter w = new PrintWriter(a[1])) {
      for (var e : byAddr.entrySet()) {
        Function f = getFunctionAt(toAddr(e.getKey()));
        if (f == null || !f.getName().startsWith("FUN_") || e.getValue().size() != 1) {
          println("SKIP " + e.getKey() + " " + (f == null ? "no function" : f.getName()) + " " + e.getValue());
          skipped++;
          continue;
        }
        String path = e.getValue().get(0).replace('\\', '/');
        String base = path.substring(path.lastIndexOf('/') + 1);
        String stem = base.substring(0, base.lastIndexOf('.')).replaceAll("[^A-Za-z0-9]", "_");
        String ext = base.substring(base.lastIndexOf('.') + 1);
        if (!ext.equals("cpp") && !ext.equals("c")) stem += "_" + ext; // header: probably inlined code
        String name = stem + "_" + e.getKey();
        f.setName(name, SourceType.USER_DEFINED);
        f.setComment("Source file (from assert string, " + (ext.equals("h") ? "header, inlined" : "unverified exact role") + "): " + path);
        w.println(e.getKey() + "\t" + name + "\t" + path);
        renamed++;
      }
    }
    println("renamed=" + renamed + " skipped=" + skipped);
  }
}
