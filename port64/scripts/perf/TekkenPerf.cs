// port64 performance plan, phase 0: per-method frame-time probe.
// port64/scripts/perf/patch-perf.ps1 wraps every per-frame method (Update, LateUpdate, FixedUpdate,
// OnGUI) of Assembly-CSharp:
//     if (!Probe.On) { orig(); return; }   long t = Probe.Now(); orig(); Probe.Add(id, t);
// and writes the id -> "Type::Method" table to ProbeNames.cs (partial class, compiled in here).
// Off by default: one static bool test per call. The client (TekkenOnline Perf.cs) switches it on
// with `profile=1` in tekkenoffline/perf.txt and prints the top methods every 10 s.
// C# 5 / .NET 3.5 profile (Unity 2017 IL2CPP).
using System.Diagnostics;

namespace TekkenPerf
{
	public static partial class Probe
	{
		public static bool On;
		// Count and Names are generated (ProbeNames.cs). Count is a const so the arrays do not
		// depend on the field initialiser order across the partial class files.
		public static long[] Ticks = new long[Count];
		public static int[] Calls = new int[Count];

		public static long Now()
		{
			return Stopwatch.GetTimestamp();
		}

		public static void Add(int id, long t0)
		{
			long dt = Stopwatch.GetTimestamp() - t0;
			if ((uint)id < (uint)Ticks.Length)
			{
				Ticks[id] += dt;
				Calls[id]++;
			}
		}

		public static double ToMs(long ticks)
		{
			return ticks * 1000.0 / Stopwatch.Frequency;
		}

		public static void Reset()
		{
			System.Array.Clear(Ticks, 0, Ticks.Length);
			System.Array.Clear(Calls, 0, Calls.Length);
		}
	}
}
