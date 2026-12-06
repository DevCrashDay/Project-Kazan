// Rewrites TekkenOffline.Cloud.On to: handlers[name] = Online.Wrap(name, h); return;
// Usage: Patch.exe <TekkenOffline.dll.orig> <TekkenOnline.dll> <out TekkenOffline.dll>
using System;
using System.Linq;
using dnlib.DotNet;
using dnlib.DotNet.Emit;

class Patch
{
	static int Main(string[] a)
	{
		ModuleDefMD mod = ModuleDefMD.Load(a[0]);
		ModuleDefMD online = ModuleDefMD.Load(a[1]);

		TypeDef cloud = mod.Find("TekkenOffline.Cloud", false);
		MethodDef on = cloud.Methods.Single(m => m.Name == "On" && m.Parameters.Count == 2);
		CilBody body = on.Body;
		Console.WriteLine("Original body:");
		foreach (Instruction i in body.Instructions) Console.WriteLine("  " + i);

		Instruction ld = body.Instructions.First(i => i.OpCode == OpCodes.Ldsfld);
		Instruction set = body.Instructions.First(i =>
			(i.OpCode == OpCodes.Callvirt || i.OpCode == OpCodes.Call) &&
			((IMethod)i.Operand).Name == "set_Item");

		// Build the Wrap reference by hand. mod.Import(wrapDef) scoped Ctx to TekkenOnline.dll,
		// which Mono can't resolve. Reuse On's own Func<Ctx,object> so Ctx stays this module's TypeDef.
		online.Find("TekkenOffline.Online", false).FindMethod("Wrap"); // sanity: it exists
		TypeSig funcSig = on.MethodSig.Params[1];
		AssemblyRef onlineAsm = new AssemblyRefUser(online.Assembly);
		TypeRef onlineType = new TypeRefUser(mod, "TekkenOffline", "Online", onlineAsm);
		IMethod wrap = new MemberRefUser(mod, "Wrap",
			MethodSig.CreateStatic(funcSig, mod.CorLibTypes.String, funcSig), onlineType);

		body.Instructions.Clear();
		body.ExceptionHandlers.Clear();
		body.Variables.Clear();
		body.Instructions.Add(Instruction.Create(OpCodes.Ldsfld, (IField)ld.Operand));
		body.Instructions.Add(Instruction.Create(OpCodes.Ldarg_0));
		body.Instructions.Add(Instruction.Create(OpCodes.Ldarg_0));
		body.Instructions.Add(Instruction.Create(OpCodes.Ldarg_1));
		body.Instructions.Add(Instruction.Create(OpCodes.Call, wrap));
		body.Instructions.Add(Instruction.Create(OpCodes.Callvirt, (IMethod)set.Operand));
		body.Instructions.Add(Instruction.Create(OpCodes.Ret));
		body.MaxStack = 4;
		body.KeepOldMaxStack = false;

		Console.WriteLine("New body:");
		foreach (Instruction i in body.Instructions) Console.WriteLine("  " + i);
		mod.Write(a[2]);
		Console.WriteLine("Wrote " + a[2]);

		// Verify: no TekkenOffline-namespace TypeRef may resolve anywhere but the TekkenOnline AssemblyRef
		// (only Online), and nothing may use a ModuleRef scope.
		ModuleDefMD check = ModuleDefMD.Load(a[2]);
		int bad = 0;
		foreach (TypeRef tr in check.GetTypeRefs())
		{
			if (tr.Namespace != "TekkenOffline") continue;
			Console.WriteLine("  TypeRef " + tr.FullName + " -> " + tr.ResolutionScope + " (" + tr.ResolutionScope.GetType().Name + ")");
			bool ok = tr.Name == "Online" && tr.ResolutionScope is AssemblyRef && ((AssemblyRef)tr.ResolutionScope).Name == "TekkenOnline";
			if (!ok) bad++;
		}
		foreach (ModuleRef mr in check.GetModuleRefs()) Console.WriteLine("  ModuleRef " + mr.Name);
		Console.WriteLine(bad == 0 ? "VERIFY OK" : "VERIFY FAILED: " + bad);
		return bad == 0 ? 0 : 1;
	}
}
