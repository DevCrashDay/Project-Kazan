using System; using System.Linq; using dnlib.DotNet; using dnlib.DotNet.Emit;
class Dump { static void Main(string[] a) {
  ModuleDefMD m = ModuleDefMD.Load(a[0]);
  TypeDef t = m.GetTypes().First(x => x.FullName == a[1]);
  foreach (MethodDef md in t.Methods.Where(x => x.Name == a[2])) { Console.WriteLine(md.FullName + " virt=" + md.IsVirtual);
    foreach (Instruction i in md.Body.Instructions) Console.WriteLine("  " + i + "   [" + (i.Operand is IMethod ? ((IMethod)i.Operand).DeclaringType.FullName : "") + "]"); }
}}
