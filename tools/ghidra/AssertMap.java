import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.*;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;
public class AssertMap extends GhidraScript {
  public void run() throws Exception {
    String out = getScriptArgs()[0];
    Map<String,Set<String>> byFile = new TreeMap<>();
    int strings = 0;
    for (Data d : currentProgram.getListing().getDefinedData(true)) {
      Object v = d.getValue();
      if (!(v instanceof String)) continue;
      String s = (String) v; String l = s.toLowerCase();
      int i = l.indexOf("fifast\\");
      if (i < 0 || !(l.endsWith(".c") || l.endsWith(".cpp") || l.endsWith(".h") || l.endsWith(".cc") || l.endsWith(".inl"))) continue;
      strings++;
      String file = s.substring(i);
      for (Reference r : getReferencesTo(d.getAddress())) {
        Function f = getFunctionContaining(r.getFromAddress());
        if (f != null) byFile.computeIfAbsent(file, k -> new TreeSet<>()).add(f.getEntryPoint()+" "+f.getName());
      }
    }
    try (PrintWriter w = new PrintWriter(out)) {
      for (var e : byFile.entrySet()) for (String f : e.getValue()) w.println(e.getKey()+"\t"+f);
    }
    println("path strings="+strings+" files-with-functions="+byFile.size());
  }
}
