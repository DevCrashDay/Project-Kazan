using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using dnlib.DotNet;
using dnlib.DotNet.Emit;

namespace TekkenPatch
{
	class PatchCoop
	{
		static int Main(string[] args)
		{
			if (args.Length < 3)
			{
				Console.WriteLine("Usage: PatchCoop.exe <in Assembly-CSharp.dll> <TekkenOnline.dll> <out Assembly-CSharp.dll>");
				return 1;
			}

			string inPath = args[0];
			string onlinePath = args[1];
			string outPath = args[2];

			if (!File.Exists(inPath))
			{
				Console.Error.WriteLine("Error: Input assembly not found: " + inPath);
				return 1;
			}
			if (!File.Exists(onlinePath))
			{
				Console.Error.WriteLine("Error: TekkenOnline assembly not found: " + onlinePath);
				return 1;
			}

			ModuleDefMD mod = ModuleDefMD.Load(inPath);
			ModuleDefMD online = ModuleDefMD.Load(onlinePath);

			// Idempotent-safe check: refuse (exit 2, message) if input already contains a call to Coop
			bool alreadyContainsCoop = mod.GetTypeRefs().Any(tr => tr.Name == "Coop" && tr.Namespace == "TekkenOffline");
			if (alreadyContainsCoop)
			{
				Console.Error.WriteLine("Error: Input assembly already contains a call or reference to Coop (refusing to patch again).");
				Environment.ExitCode = 2;
				return 2;
			}

			// Verify TekkenOffline.Coop exists in TekkenOnline
			TypeDef coopDef = online.Find("TekkenOffline.Coop", false);
			if (coopDef == null)
			{
				Console.Error.WriteLine("Error: TekkenOffline.Coop not found in " + onlinePath);
				return 1;
			}

			// Hand-built MemberRefs with TypeRef whose ResolutionScope is an AssemblyRef to TekkenOnline
			AssemblyRef onlineAsm = new AssemblyRefUser(online.Assembly);
			TypeRef coopType = new TypeRefUser(mod, "TekkenOffline", "Coop", onlineAsm);

			IMethod onFiltersCreatedRef = new MemberRefUser(mod, "OnFiltersCreated",
				MethodSig.CreateStatic(mod.CorLibTypes.Void, mod.CorLibTypes.Object), coopType);

			IMethod getActiveRef = new MemberRefUser(mod, "get_Active",
				MethodSig.CreateStatic(mod.CorLibTypes.Boolean), coopType);

			IMethod getInputRef = new MemberRefUser(mod, "GetInput",
				MethodSig.CreateStatic(mod.CorLibTypes.UInt32, mod.CorLibTypes.Int32), coopType);

			IMethod frameDeltaRef = new MemberRefUser(mod, "FrameDelta",
				MethodSig.CreateStatic(mod.CorLibTypes.Single), coopType);

			IMethod tickRef = new MemberRefUser(mod, "Tick",
				MethodSig.CreateStatic(mod.CorLibTypes.Boolean, mod.CorLibTypes.Single, mod.CorLibTypes.Boolean), coopType);

			IMethod skipAIRef = new MemberRefUser(mod, "SkipAI",
				MethodSig.CreateStatic(mod.CorLibTypes.Boolean), coopType);

			IMethod onResultsRef = new MemberRefUser(mod, "OnResults",
				MethodSig.CreateStatic(mod.CorLibTypes.Boolean, mod.CorLibTypes.Object), coopType);

			int initialModRefCounts = mod.GetModuleRefs().Count();

			// ------------------------------------------------------------
			// H1: Bandai.GameSystem.UI.MapView.OnFiltersCreated():
			//     before EVERY `ret`, insert
			//       ldarg.0 ; call void Coop::OnFiltersCreated(object)
			// ------------------------------------------------------------
			TypeDef mapViewType = mod.Find("Bandai.GameSystem.UI.MapView", false);
			if (mapViewType == null) throw new Exception("Type Bandai.GameSystem.UI.MapView not found");
			MethodDef onFiltersCreatedMethod = mapViewType.FindMethod("OnFiltersCreated");
			if (onFiltersCreatedMethod == null) throw new Exception("Method MapView.OnFiltersCreated not found");

			CilBody h1Body = onFiltersCreatedMethod.Body;
			List<Instruction> rets = h1Body.Instructions.Where(i => i.OpCode == OpCodes.Ret).ToList();
			if (rets.Count == 0) throw new Exception("No ret found in MapView.OnFiltersCreated");
			foreach (Instruction ret in rets)
			{
				int idx = h1Body.Instructions.IndexOf(ret);
				Instruction ldarg0 = Instruction.Create(OpCodes.Ldarg_0);
				Instruction call = Instruction.Create(OpCodes.Call, onFiltersCreatedRef);
				h1Body.Instructions.Insert(idx, ldarg0);
				h1Body.Instructions.Insert(idx + 1, call);
				RedirectBranches(h1Body, ret, ldarg0);
			}
			h1Body.KeepOldMaxStack = false;

			// ------------------------------------------------------------
			// H2: BandaiNamco.BNSFight.BCInterfaceUnity.GetPlayerInput(int32) : uint32
			//     prologue:
			//       call bool Coop::get_Active() ; brfalse <original first instruction> ;
			//       ldarg.1 ; call uint32 Coop::GetInput(int32) ; ret
			// ------------------------------------------------------------
			TypeDef bcType = mod.Find("BandaiNamco.BNSFight.BCInterfaceUnity", false);
			if (bcType == null) throw new Exception("Type BandaiNamco.BNSFight.BCInterfaceUnity not found");
			MethodDef getPlayerInputMethod = bcType.FindMethod("GetPlayerInput");
			if (getPlayerInputMethod == null) throw new Exception("Method BCInterfaceUnity.GetPlayerInput not found");

			CilBody h2Body = getPlayerInputMethod.Body;
			Instruction origFirst2 = h2Body.Instructions[0];
			Instruction[] h2Prologue = new[]
			{
				Instruction.Create(OpCodes.Call, getActiveRef),
				Instruction.Create(OpCodes.Brfalse, origFirst2),
				Instruction.Create(OpCodes.Ldarg_1),
				Instruction.Create(OpCodes.Call, getInputRef),
				Instruction.Create(OpCodes.Ret)
			};
			for (int i = 0; i < h2Prologue.Length; i++)
			{
				h2Body.Instructions.Insert(i, h2Prologue[i]);
			}
			h2Body.KeepOldMaxStack = false;

			// ------------------------------------------------------------
			// H3: BandaiNamco.BNSFight.BattleCoreMain.updateBattleCore():
			//     replace the single
			//       call float32 UnityEngine.Time::get_deltaTime()   with  call float32 Coop::FrameDelta()
			//     and every
			//       call bool BandaiNamco.BattleCore.Engine::Tick(float32, bool)  with  call bool Coop::Tick(float32, bool)
			//     (only inside this method; fail loudly if counts differ from what the decompile shows: 1 and 2).
			// ------------------------------------------------------------
			TypeDef bcmType = mod.Find("BandaiNamco.BNSFight.BattleCoreMain", false);
			if (bcmType == null) throw new Exception("Type BandaiNamco.BNSFight.BattleCoreMain not found");
			MethodDef updateBattleCoreMethod = bcmType.FindMethod("updateBattleCore");
			if (updateBattleCoreMethod == null) throw new Exception("Method BattleCoreMain.updateBattleCore not found");

			CilBody h3Body = updateBattleCoreMethod.Body;
			int deltaTimeCount = 0;
			int tickCount = 0;
			for (int i = 0; i < h3Body.Instructions.Count; i++)
			{
				Instruction inst = h3Body.Instructions[i];
				if (inst.OpCode == OpCodes.Call || inst.OpCode == OpCodes.Callvirt)
				{
					IMethod target = inst.Operand as IMethod;
					if (target != null)
					{
						if (target.Name == "get_deltaTime" && target.DeclaringType.FullName == "UnityEngine.Time")
						{
							inst.OpCode = OpCodes.Call;
							inst.Operand = frameDeltaRef;
							deltaTimeCount++;
						}
						else if (target.Name == "Tick" && target.DeclaringType.FullName == "BandaiNamco.BattleCore.Engine")
						{
							inst.OpCode = OpCodes.Call;
							inst.Operand = tickRef;
							tickCount++;
						}
					}
				}
			}
			if (deltaTimeCount != 1)
			{
				throw new Exception(string.Format("Expected 1 Time.get_deltaTime call in updateBattleCore, found {0}", deltaTimeCount));
			}
			if (tickCount != 2)
			{
				throw new Exception(string.Format("Expected 2 Engine.Tick calls in updateBattleCore, found {0}", tickCount));
			}
			h3Body.KeepOldMaxStack = false;

			// ------------------------------------------------------------
			// H4: UnityAIRuntime.Update() (global namespace) prologue:
			//       call bool Coop::SkipAI() ; brfalse <original first> ; ret
			// ------------------------------------------------------------
			TypeDef aiType = mod.Find("UnityAIRuntime", false);
			if (aiType == null) throw new Exception("Type UnityAIRuntime not found");
			MethodDef updateAiMethod = aiType.FindMethod("Update");
			if (updateAiMethod == null) throw new Exception("Method UnityAIRuntime.Update not found");

			CilBody h4Body = updateAiMethod.Body;
			Instruction origFirst4 = h4Body.Instructions[0];
			Instruction[] h4Prologue = new[]
			{
				Instruction.Create(OpCodes.Call, skipAIRef),
				Instruction.Create(OpCodes.Brfalse, origFirst4),
				Instruction.Create(OpCodes.Ret)
			};
			for (int i = 0; i < h4Prologue.Length; i++)
			{
				h4Body.Instructions.Insert(i, h4Prologue[i]);
			}
			h4Body.KeepOldMaxStack = false;

			// ------------------------------------------------------------
			// H5: BandaiNamco.Common.BindingService.SetResults(BattleResults, bool) prologue:
			//       ldarg.1 ; call bool Coop::OnResults(object) ; brfalse <original first> ; ret
			// ------------------------------------------------------------
			TypeDef bsType = mod.Find("BandaiNamco.Common.BindingService", false);
			if (bsType == null) throw new Exception("Type BandaiNamco.Common.BindingService not found");
			MethodDef setResultsMethod = bsType.Methods.Single(m => m.Name == "SetResults" && m.MethodSig.Params.Count == 2);
			if (setResultsMethod == null) throw new Exception("Method BindingService.SetResults not found");

			CilBody h5Body = setResultsMethod.Body;
			Instruction origFirst5 = h5Body.Instructions[0];
			Instruction[] h5Prologue = new[]
			{
				Instruction.Create(OpCodes.Ldarg_1),
				Instruction.Create(OpCodes.Call, onResultsRef),
				Instruction.Create(OpCodes.Brfalse, origFirst5),
				Instruction.Create(OpCodes.Ret)
			};
			for (int i = 0; i < h5Prologue.Length; i++)
			{
				h5Body.Instructions.Insert(i, h5Prologue[i]);
			}
			h5Body.KeepOldMaxStack = false;

			// Print each patched method body
			Console.WriteLine("Patched method bodies:");
			PrintMethodBody(onFiltersCreatedMethod);
			PrintMethodBody(getPlayerInputMethod);
			PrintMethodBody(updateBattleCoreMethod);
			PrintMethodBody(updateAiMethod);
			PrintMethodBody(setResultsMethod);

			// Write output
			string outDir = Path.GetDirectoryName(outPath);
			if (!string.IsNullOrEmpty(outDir) && !Directory.Exists(outDir))
			{
				Directory.CreateDirectory(outDir);
			}
			mod.Write(outPath);
			Console.WriteLine("\nWrote " + outPath);

			// Verification
			ModuleDefMD check = ModuleDefMD.Load(outPath);
			int bad = 0;
			int coopTypeRefMatches = 0;
			foreach (TypeRef tr in check.GetTypeRefs())
			{
				if (tr.Name == "Coop")
				{
					coopTypeRefMatches++;
					Console.WriteLine("  TypeRef " + tr.FullName + " -> " + tr.ResolutionScope + " (" + tr.ResolutionScope.GetType().Name + ")");
					bool ok = tr.Namespace == "TekkenOffline" &&
					          tr.ResolutionScope is AssemblyRef &&
					          ((AssemblyRef)tr.ResolutionScope).Name == "TekkenOnline";
					if (!ok) bad++;
				}
				if (tr.ResolutionScope is ModuleRef)
				{
					Console.WriteLine("  BAD ModuleRef scope on TypeRef " + tr.FullName + " -> " + tr.ResolutionScope);
					bad++;
				}
			}
			if (coopTypeRefMatches == 0)
			{
				Console.WriteLine("  BAD: No TypeRef for Coop found!");
				bad++;
			}
			foreach (ModuleRef mr in check.GetModuleRefs())
			{
				Console.WriteLine("  ModuleRef " + mr.Name);
			}
			if (check.GetModuleRefs().Count() > initialModRefCounts)
			{
				Console.WriteLine("  BAD: New ModuleRef added!");
				bad++;
			}

			if (bad == 0)
			{
				Console.WriteLine("VERIFY OK");
				return 0;
			}
			else
			{
				Console.WriteLine("VERIFY FAILED: " + bad);
				return 1;
			}
		}

		static void RedirectBranches(CilBody body, Instruction from, Instruction to)
		{
			foreach (Instruction inst in body.Instructions)
			{
				if (inst.Operand == from)
				{
					inst.Operand = to;
				}
				else if (inst.Operand is Instruction[])
				{
					Instruction[] targets = (Instruction[])inst.Operand;
					for (int i = 0; i < targets.Length; i++)
					{
						if (targets[i] == from) targets[i] = to;
					}
				}
			}
		}

		static void PrintMethodBody(MethodDef m)
		{
			Console.WriteLine("\n=== " + m.DeclaringType.FullName + "::" + m.Name + " ===");
			m.Body.UpdateInstructionOffsets();
			foreach (Instruction inst in m.Body.Instructions)
			{
				Console.WriteLine("  " + inst);
			}
		}
	}
}
