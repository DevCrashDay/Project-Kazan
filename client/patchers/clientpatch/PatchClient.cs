// Fills the Dojo "Choose opponent" list on first open. The game only shows the list it built at
// boot, and that one comes out empty, so ShowChallenges now refreshes it (no cost, keeps the
// current opponents) whenever it is empty, then shows it:
//   if (openGuard) openGuard = false;
//   else if (list == null || list.Count == 0) { openGuard = true; DojoService.Instance.RefreshDojoChallenges(false, ShowChallenges); return; }
// Usage: PatchClient.exe <Assembly-CSharp.dll.orig> <out Assembly-CSharp.dll>
using System;
using System.Linq;
using dnlib.DotNet;
using dnlib.DotNet.Emit;

class PatchClient
{
	static IMethod Find(CilBody b, string name)
	{
		return b.Instructions.Where(i => i.Operand is IMethod).Select(i => (IMethod)i.Operand).First(m => m.Name == name);
	}

	static int Main(string[] a)
	{
		ModuleDefMD mod = ModuleDefMD.Load(a[0]);
		TypeDef view = mod.GetTypes().First(t => t.FullName == "Bandai.GameSystem.UI.DojoChallengeSelectOpponentView");
		MethodDef show = view.Methods.Single(m => m.Name == "ShowChallenges");
		MethodDef refreshList = view.Methods.Single(m => m.Name == "RefreshDojoChallengeList");
		TypeDef svc = mod.GetTypes().First(t => t.FullName == "Bandai.GameSystem.Services.DojoService");
		MethodDef refresh = svc.Methods.Single(m => m.Name == "RefreshDojoChallenges");
		TypeDef info = mod.GetTypes().First(t => t.FullName == "Bandai.GameSystem.DojoChallengeInfo");
		MethodDef create = info.Methods.Single(m => m.Name == "CreateDojoChallenges");

		CilBody body = show.Body;
		IMethod getInstance = Find(body, "get_Instance");
		IMethod actionCtor = body.Instructions.Where(i => i.OpCode == OpCodes.Newobj).Select(i => (IMethod)i.Operand)
			.First(m => m.DeclaringType.FullName == "System.Action");
		// dojoService.DojoDataModel.DojoChallenges.Value, as RefreshDojoChallengeList's lambda reads it.
		CilBody lb = view.NestedTypes.SelectMany(t => t.Methods).Where(m => m.HasBody)
			.First(m => m.Body.Instructions.Any(i => i.Operand is IMethod && ((IMethod)i.Operand).Name == "get_DojoChallenges")).Body;
		IMethod getModel = Find(lb, "get_DojoDataModel");
		IMethod getChallenges = Find(lb, "get_DojoChallenges");
		IMethod getValue = lb.Instructions.Where(i => i.Operand is IMethod).Select(i => (IMethod)i.Operand)
			.First(m => m.Name == "get_Value" && m.DeclaringType.FullName.Contains("DojoChallengeInfo"));
		TypeSig listSig = create.MethodSig.RetType;
		IMethod getCount = new MemberRefUser(mod, "get_Count", MethodSig.CreateInstance(mod.CorLibTypes.Int32), new TypeSpecUser(listSig));

		FieldDef guard = new FieldDefUser("onlineOpenGuard", new FieldSig(mod.CorLibTypes.Boolean), FieldAttributes.Private | FieldAttributes.Static);
		view.Fields.Add(guard);
		Local list = new Local(listSig);
		body.Variables.Add(list);
		body.InitLocals = true;

		Instruction orig = body.Instructions[0];
		Instruction check = Instruction.Create(OpCodes.Call, getInstance);
		Instruction doRefresh = Instruction.Create(OpCodes.Ldc_I4_1);
		var pro = new[]
		{
			Instruction.Create(OpCodes.Ldsfld, guard),
			Instruction.Create(OpCodes.Brfalse, check),
			Instruction.Create(OpCodes.Ldc_I4_0),
			Instruction.Create(OpCodes.Stsfld, guard),
			Instruction.Create(OpCodes.Br, orig),
			check,
			Instruction.Create(OpCodes.Callvirt, getModel),
			Instruction.Create(OpCodes.Callvirt, getChallenges),
			Instruction.Create(OpCodes.Callvirt, getValue),
			Instruction.Create(OpCodes.Stloc, list),
			Instruction.Create(OpCodes.Ldloc, list),
			Instruction.Create(OpCodes.Brfalse, doRefresh),
			Instruction.Create(OpCodes.Ldloc, list),
			Instruction.Create(OpCodes.Callvirt, getCount),
			Instruction.Create(OpCodes.Brtrue, orig),
			doRefresh,
			Instruction.Create(OpCodes.Stsfld, guard),
			Instruction.Create(OpCodes.Call, getInstance),
			Instruction.Create(OpCodes.Ldc_I4_0),
			Instruction.Create(OpCodes.Ldarg_0),
			Instruction.Create(OpCodes.Ldftn, show),
			Instruction.Create(OpCodes.Newobj, actionCtor),
			Instruction.Create(OpCodes.Callvirt, refresh),
			Instruction.Create(OpCodes.Ret),
		};
		for (int i = pro.Length - 1; i >= 0; i--) body.Instructions.Insert(0, pro[i]);
		body.KeepOldMaxStack = false;

		foreach (Instruction i in body.Instructions.Take(pro.Length + 2)) Console.WriteLine("  " + i);
		mod.Write(a[1]);
		Console.WriteLine("Wrote " + a[1]);
		return 0;
	}
}
