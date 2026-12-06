import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.*;
import java.util.*;
public class Summary extends GhidraScript {
  public void run() throws Exception {
    FunctionManager fm = currentProgram.getFunctionManager();
    int total=0, named=0; Map<String,Integer> src=new TreeMap<>();
    List<String> sample=new ArrayList<>();
    for (Function f : fm.getFunctions(true)) {
      total++;
      if (!f.getName().startsWith("FUN_")) { named++; if (sample.size()<60) sample.add(f.getEntryPoint()+" "+f.getName()); }
      src.merge(f.getSymbol().getSource().toString(),1,Integer::sum);
    }
    println("program="+currentProgram.getName()+" lang="+currentProgram.getLanguageID());
    println("functions="+total+" named="+named+" sources="+src);
    println("entry symbols="+currentProgram.getSymbolTable().getNumSymbols());
    for (String s: sample) println("  "+s);
  }
}
