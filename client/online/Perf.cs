// port64 performance plan (apktool handoff/PERF-PLAN.md), runtime part. Everything here is display/
// diagnostics only: nothing touches the fight engine, its inputs, timing or the 60 fps cap.
//
// tekkenoffline/perf.txt (next to player.json), one `key=value` per line, read at boot. Defaults:
//   stats=1        every report interval: fps, frame-time percentiles, long frames, GC count, scene,
//                  battle flag -> server.log ("perf:" lines)
//   profile=0      1 = per-method timing of the game's per-frame methods (TekkenPerf.Probe, wrapped
//                  by port64/scripts/perf/patch-perf.ps1), top 12 printed with each report
//   interval=10    report interval in seconds
//   stacktraces=0  1 = script stack traces for Debug.Log/LogWarning again (errors always keep theirs)
//   logs=1         0 = Unity logging off (Debug.Log* early-out); our own server.log lines stay
//   demo_off=1     disable the game's leftover demo/test components (OnGUI test panels) when a scene
//                  contains them; 0 = only report them
// C# 5 only (compile.ps1 uses the .NET Framework csc).
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using UnityEngine;
using UnityEngine.SceneManagement;

namespace TekkenOffline
{
	internal static class Perf
	{
		internal static bool Stats = true, Profile, StackTraces, Logs = true, DemoOff = true;
		internal static float Interval = 10f;
		private static bool created;

		// Leftover demo/test MonoBehaviours of the shipped Assembly-CSharp that draw IMGUI test panels.
		// None of them is part of the game: they come from bundled asset-store samples.
		private static readonly string[] DemoTypes = {
			"MyGui", "XWeaponTrailDemo", "Bandai.Shared.DebugConsole.ConsoleUILegacy", "MecanimPlayerController",
			"StandardUITester", "LiteUITester", "DemoOne", "DemoTwo", "MainTest",
		};

		internal static void Ensure()
		{
			if (created) return;
			created = true;
			try
			{
				Load();
				Application.SetStackTraceLogType(LogType.Log, StackTraces ? StackTraceLogType.ScriptOnly : StackTraceLogType.None);
				Application.SetStackTraceLogType(LogType.Warning, StackTraces ? StackTraceLogType.ScriptOnly : StackTraceLogType.None);
				TekkenPerf.Probe.On = Profile;
				Log.Write("perf: stats=" + (Stats ? 1 : 0) + " profile=" + (Profile ? 1 : 0) + " interval=" + Interval +
					" stacktraces=" + (StackTraces ? 1 : 0) + " logs=" + (Logs ? 1 : 0) + " demo_off=" + (DemoOff ? 1 : 0) +
					" probes=" + TekkenPerf.Probe.Count + " | " + SystemInfo.deviceModel + ", " + SystemInfo.graphicsDeviceVersion +
					", " + SystemInfo.processorCount + " cores, " + IntPtr.Size * 8 + "-bit");
				if (!Logs) Debug.unityLogger.logEnabled = false;
				GameObject go = new GameObject("TekkenPerf");
				UnityEngine.Object.DontDestroyOnLoad(go);
				go.AddComponent<PerfRunner>();
			}
			catch (Exception e) { Log.Write("perf: init failed: " + e.Message); }
		}

		private static void Load()
		{
			string path = Path.Combine(Server.DataDir, "perf.txt");
			if (!File.Exists(path)) return;
			foreach (string raw in File.ReadAllLines(path))
			{
				string line = raw.Trim();
				int eq = line.IndexOf('=');
				if (line.Length == 0 || line[0] == '#' || eq <= 0) continue;
				string k = line.Substring(0, eq).Trim().ToLowerInvariant(), v = line.Substring(eq + 1).Trim();
				bool on = v == "1" || v.ToLowerInvariant() == "true" || v.ToLowerInvariant() == "on";
				switch (k)
				{
					case "stats": Stats = on; break;
					case "profile": Profile = on; break;
					case "stacktraces": StackTraces = on; break;
					case "logs": Logs = on; break;
					case "demo_off": DemoOff = on; break;
					case "interval":
						float f;
						if (float.TryParse(v, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out f) && f >= 1f) Interval = f;
						break;
				}
			}
		}

		internal static void ScanDemo(string why)
		{
			for (int i = 0; i < DemoTypes.Length; i++)
			{
				Type t = Type.GetType(DemoTypes[i] + ", Assembly-CSharp");
				if (t == null) continue;
				UnityEngine.Object[] found = UnityEngine.Object.FindObjectsOfType(t);
				for (int j = 0; j < found.Length; j++)
				{
					Behaviour b = found[j] as Behaviour;
					if (b == null || !b.enabled) continue;
					if (DemoOff) b.enabled = false;
					Log.Write("perf: demo component " + DemoTypes[i] + " on '" + b.gameObject.name + "' (" + why + ")" +
						(DemoOff ? " disabled" : " left on (demo_off=0)"));
				}
			}
		}
	}

	internal sealed class PerfRunner : MonoBehaviour
	{
		private readonly float[] frames = new float[8192];
		private int n;
		private float windowStart;
		private int gcStart;
		private float demoScanAt = 2f;

		private void Awake()
		{
			windowStart = Time.realtimeSinceStartup;
			gcStart = GC.CollectionCount(0);
			SceneManager.sceneLoaded += OnSceneLoaded;
		}

		private void OnSceneLoaded(Scene s, LoadSceneMode mode)
		{
			// scenes spawn their objects over the next frames: scan shortly after the load
			demoScanAt = Time.realtimeSinceStartup + 2f;
		}

		private void Update()
		{
			if (n < frames.Length) frames[n++] = Time.unscaledDeltaTime;
			float now = Time.realtimeSinceStartup;
			if (demoScanAt > 0f && now >= demoScanAt)
			{
				demoScanAt = 0f;
				try { Perf.ScanDemo(SceneManager.GetActiveScene().name); } catch (Exception e) { Log.Write("perf: demo scan failed: " + e.Message); }
			}
			if (now - windowStart < Perf.Interval) return;
			try { Report(now - windowStart); } catch (Exception e) { Log.Write("perf: report failed: " + e.Message); }
			windowStart = now;
			n = 0;
			gcStart = GC.CollectionCount(0);
			if (Perf.Profile) TekkenPerf.Probe.Reset();
		}

		private void Report(float secs)
		{
			if (!Perf.Stats || n == 0) return;
			float[] s = new float[n];
			Array.Copy(frames, s, n);
			Array.Sort(s);
			int over16 = 0, over33 = 0, over100 = 0;
			for (int i = 0; i < n; i++)
			{
				if (s[i] > 0.0167f) over16++;
				if (s[i] > 0.0334f) over33++;
				if (s[i] > 0.1f) over100++;
			}
			bool battle = UnityEngine.Object.FindObjectOfType<BandaiNamco.BNSFight.BattleCoreMain>() != null;
			StringBuilder sb = new StringBuilder();
			sb.Append("perf: ").Append(secs.ToString("0.0")).Append("s scene=").Append(SceneManager.GetActiveScene().name)
				.Append(" battle=").Append(battle ? 1 : 0)
				.Append(" frames=").Append(n).Append(" fps=").Append((n / secs).ToString("0.0"))
				.Append(" ms p50=").Append(Ms(s, 0.50f)).Append(" p95=").Append(Ms(s, 0.95f)).Append(" p99=").Append(Ms(s, 0.99f))
				.Append(" max=").Append((s[n - 1] * 1000f).ToString("0.0"))
				.Append(" >16.7ms=").Append((100f * over16 / n).ToString("0.0")).Append("%")
				.Append(" >33ms=").Append((100f * over33 / n).ToString("0.0")).Append("%")
				.Append(" >100ms=").Append(over100)
				.Append(" gc0=").Append(GC.CollectionCount(0) - gcStart);
			Log.Write(sb.ToString());
			if (Perf.Profile) ReportProbes();
		}

		private static string Ms(float[] sorted, float q)
		{
			int i = (int)(q * (sorted.Length - 1));
			return (sorted[i] * 1000f).ToString("0.0");
		}

		private void ReportProbes()
		{
			long[] ticks = TekkenPerf.Probe.Ticks;
			int[] calls = TekkenPerf.Probe.Calls;
			List<int> ids = new List<int>();
			long total = 0;
			for (int i = 0; i < ticks.Length; i++) { if (calls[i] > 0) { ids.Add(i); total += ticks[i]; } }
			ids.Sort(delegate (int a, int b) { return ticks[b].CompareTo(ticks[a]); });
			int frameCount = Math.Max(1, n);
			StringBuilder sb = new StringBuilder();
			sb.Append("perf: probes total ").Append((TekkenPerf.Probe.ToMs(total) / frameCount).ToString("0.000")).Append(" ms/frame over ")
				.Append(ids.Count).Append(" methods");
			for (int k = 0; k < ids.Count && k < 12; k++)
			{
				int id = ids[k];
				sb.Append("\nperf:   ").Append((TekkenPerf.Probe.ToMs(ticks[id]) / frameCount).ToString("0.000")).Append(" ms/f  ")
					.Append(((float)calls[id] / frameCount).ToString("0.0")).Append(" calls/f  ").Append(TekkenPerf.Probe.Names[id]);
			}
			Log.Write(sb.ToString());
		}
	}
}
