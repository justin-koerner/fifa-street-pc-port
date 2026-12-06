import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import java.io.*;
public class DumpNamed extends GhidraScript {
  public void run() throws Exception {
    String out = getScriptArgs()[0];
    try (PrintWriter w = new PrintWriter(out)) {
      for (Function f : currentProgram.getFunctionManager().getFunctions(true))
        w.println(f.getEntryPoint()+"\t"+f.getBody().getNumAddresses()+"\t"+f.getSymbol().getSource()+"\t"+f.getName());
    }
  }
}
