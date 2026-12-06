// Keeps player.json in sync with the server (/v2/save). Hooked into TekkenOffline.State by
// hook_state.ps1: State.Load(dir) first calls BeforeLoad(dir); State.Save() first asks
// AllowSave() and calls OnSaved() after writing. Sync state lives in cloudsave.json.
// Boot rules (spec section 3): server newer + no local change -> take server; both changed ->
// stash the phone copy on the server, take server; only local changed -> upload.
// C# 5 only.
using System;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

namespace TekkenOffline
{
	public static class CloudSave
	{
		private static readonly object gate = new object();
		private static string dir;
		private static long rev;          // server revision this phone last matched
		private static string sha = "";   // sha256 of player.json at that revision
		private static bool dirty;
		private static bool blockSaves;   // a restored save is on disk: never overwrite it from memory
		private static bool stopped;      // 409/401 this session: wait for the next start
		private static Thread uploader;
		private static readonly AutoResetEvent wake = new AutoResetEvent(false);
		private const int UploadEveryMs = 15000;

		internal static DateTime LastUpload = DateTime.MinValue;
		internal static long Revision { get { lock (gate) { return rev; } } }

		private static string SaveFile { get { return Path.Combine(dir, "player.json"); } }
		private static string StateFile { get { return Path.Combine(dir, "cloudsave.json"); } }

		// ---- hooks ----------------------------------------------------------------

		public static void BeforeLoad(string loadDir)
		{
			try
			{
				lock (gate)
				{
					dir = loadDir;
					ReadState();
				}
				// main thread: the device id (SystemInfo) can't be read on the download thread, and a stale
				// token needs it to log in again
				Online.GetOrComputeDeviceId();
				SyncAtBoot();
			}
			catch (Exception e)
			{
				Log.Write("cloudsave: boot sync failed: " + e.Message);
			}
			StartUploader();
		}

		public static bool AllowSave()
		{
			lock (gate) { return !blockSaves; }
		}

		public static void OnSaved()
		{
			lock (gate)
			{
				if (dir == null) return;
				dirty = true;
				WriteState();
			}
			StartUploader();
		}

		// App going to the background: upload now.
		public static void Flush()
		{
			wake.Set();
		}

		// ---- boot sync ---------------------------------------------------------------

		private static void SyncAtBoot()
		{
			if (string.IsNullOrEmpty(Online.GetV2Token())) return;
			string local = File.Exists(SaveFile) ? File.ReadAllText(SaveFile, Encoding.UTF8) : null;
			string localSha = local == null ? "" : Sha(local);
			bool localChanged;
			lock (gate) { localChanged = dirty || (local != null && localSha != sha); }

			long srvRev;
			string srvText;
			string err;
			if (!DownloadWithin(BootWaitMs, out srvRev, out srvText, out err))
			{
				Log.Write("cloudsave: boot check skipped: " + err);
				if (localChanged) lock (gate) { dirty = true; WriteState(); }
				return;
			}
			long myRev;
			lock (gate) { myRev = rev; }
			if (srvRev < myRev)
			{
				// the server is behind this phone (its data was rolled back, or this phone synced with another
				// server): uploads would 409 forever, so start over from the server's revision
				Log.Write("cloudsave: boot: server rev " + srvRev + " is behind local rev " + myRev + ", re-uploading");
				lock (gate) { rev = srvRev; dirty = local != null; WriteState(); }
				return;
			}
			if (srvRev == 0 || srvRev == myRev)
			{
				lock (gate) { dirty = localChanged && local != null; WriteState(); }
				Log.Write("cloudsave: boot: server rev " + srvRev + ", local " + (localChanged ? "changed" : "unchanged"));
				return;
			}
			// server is newer
			if (localChanged && local != null)
			{
				string e2;
				if (!Stash(local, out e2))
				{
					// never drop the phone copy silently: keep it, retry next start
					Log.Write("cloudsave: boot: server newer but stash failed (" + e2 + "), keeping local");
					lock (gate) { dirty = true; WriteState(); }
					return;
				}
				Log.Write("cloudsave: boot: both changed, phone copy stashed on the server");
			}
			ApplyServerCopy(srvRev, srvText);
			Log.Write("cloudsave: boot: took server rev " + srvRev);
		}

		private static void ApplyServerCopy(long srvRev, string text)
		{
			lock (gate)
			{
				string prev = SaveFile + ".prev";
				try
				{
					if (File.Exists(SaveFile))
					{
						if (File.Exists(prev)) File.Delete(prev);
						File.Copy(SaveFile, prev);
					}
				}
				catch (Exception) { }
				string tmp = SaveFile + ".cloud";
				File.WriteAllText(tmp, text, new UTF8Encoding(false));
				if (File.Exists(SaveFile)) File.Delete(SaveFile);
				File.Move(tmp, SaveFile);
				try { if (File.Exists(SaveFile + ".bak")) File.Delete(SaveFile + ".bak"); } catch (Exception) { }
				rev = srvRev;
				sha = Sha(text);
				dirty = false;
				WriteState();
			}
		}

		// After a password login on this phone: put the account's save on disk.
		// Returns true when a save was restored (the game must restart to load it).
		internal static bool RestoreFromServer(out string err)
		{
			long srvRev;
			string text;
			if (!Download(out srvRev, out text, out err)) return false;
			if (srvRev == 0)
			{
				// the account has no cloud save yet: this phone's progress becomes it
				lock (gate) { rev = 0; dirty = true; stopped = false; WriteState(); }
				Flush();
				return false;
			}
			ApplyServerCopy(srvRev, text);
			lock (gate) { blockSaves = true; }
			return true;
		}

		// ---- network ---------------------------------------------------------------

		private const int BootWaitMs = 6000;

		// Game start must not hang on a slow network: give up after ms and boot from the local save.
		private static bool DownloadWithin(int ms, out long srvRev, out string text, out string err)
		{
			long r = 0;
			string t = null, e = null;
			bool ok = false;
			Thread th = new Thread(() =>
			{
				try { ok = Download(out r, out t, out e); }
				catch (Exception ex) { e = ex.GetType().Name + ": " + ex.Message; Log.Write("cloudsave: boot download crashed: " + ex); }
			});
			th.IsBackground = true;
			th.Start();
			if (!th.Join(ms))
			{
				srvRev = 0;
				text = null;
				err = "timeout";
				return false;
			}
			srvRev = r;
			text = t;
			err = e;
			return ok;
		}

		private static bool Download(out long srvRev, out string text, out string err)
		{
			srvRev = 0;
			text = null;
			int st;
			JObj r = Online.CallV2WithAuth("GET", "/v2/save?plain=1", null, out st, out err);
			if (r == null || st != 200)
			{
				if (string.IsNullOrEmpty(err)) err = "HTTP " + st;
				return false;
			}
			srvRev = r.Long("rev", 0);
			if (srvRev == 0) return true;
			try
			{
				text = Encoding.UTF8.GetString(Convert.FromBase64String(r.Str("data", "")));
			}
			catch (Exception)
			{
				err = "bad data";
				return false;
			}
			if (Sha(text) != r.Str("sha256", ""))
			{
				err = "checksum mismatch";
				return false;
			}
			return true;
		}

		private static JObj Body(string text)
		{
			byte[] b = Encoding.UTF8.GetBytes(text);
			return new JObj().Set("gzip", false).Set("data", Convert.ToBase64String(b)).Set("sha256", Sha(text));
		}

		private static bool Stash(string text, out string err)
		{
			int st;
			JObj r = Online.CallV2WithAuth("POST", "/v2/save/stash", Json.Write(Body(text)), out st, out err);
			return r != null && st == 200;
		}

		private static void StartUploader()
		{
			lock (gate)
			{
				if (uploader != null) return;
				uploader = new Thread(UploadLoop);
				uploader.IsBackground = true;
				uploader.Name = "tekken-cloudsave";
				uploader.Start();
			}
		}

		private static void UploadLoop()
		{
			while (true)
			{
				wake.WaitOne(UploadEveryMs);
				try { UploadOnce(); }
				catch (Exception e) { Log.Write("cloudsave: upload error: " + e.Message); }
			}
		}

		private static void UploadOnce()
		{
			long baseRev;
			lock (gate)
			{
				if (!dirty || stopped || blockSaves || dir == null) return;
				baseRev = rev;
			}
			if (Online.SignedOut || string.IsNullOrEmpty(Online.GetV2Token())) return;
			string text = File.ReadAllText(SaveFile, Encoding.UTF8);
			string textSha = Sha(text);
			JObj body = Body(text).Set("base_rev", baseRev);
			int st;
			string err;
			JObj r = Online.CallV2WithAuth("POST", "/v2/save/put", Json.Write(body), out st, out err);
			if (r != null && st == 200)
			{
				lock (gate)
				{
					rev = r.Long("rev", baseRev);
					sha = textSha;
					// a save written while we uploaded stays dirty
					string now = File.Exists(SaveFile) ? Sha(File.ReadAllText(SaveFile, Encoding.UTF8)) : textSha;
					dirty = now != textSha;
					WriteState();
				}
				LastUpload = DateTime.Now;
				return;
			}
			if (st == 409 || st == 401 || st == 403 || st == 404 || st == 413 || st == 400)
			{
				// server has a newer copy (restore) or we lost the session: the next start sorts it out
				lock (gate) { stopped = true; }
				Log.Write("cloudsave: upload stopped this session: " + st + " " + err);
			}
		}

		// ---- local state -------------------------------------------------------------

		private static void ReadState()
		{
			rev = 0;
			sha = "";
			dirty = false;
			try
			{
				if (!File.Exists(StateFile)) return;
				JObj s = Json.ParseObj(File.ReadAllText(StateFile));
				if (s == null) return;
				rev = s.Long("rev", 0);
				sha = s.Str("sha256", "");
				dirty = s.Str("dirty", "") == "1";
			}
			catch (Exception) { }
		}

		private static void WriteState()
		{
			try
			{
				File.WriteAllText(StateFile, Json.Write(new JObj().Set("rev", rev).Set("sha256", sha).Set("dirty", dirty ? "1" : "0")));
			}
			catch (Exception e) { Log.Write("cloudsave: state write failed: " + e.Message); }
		}

		private static string Sha(string text)
		{
			using (SHA256 h = SHA256.Create())
			{
				byte[] d = h.ComputeHash(Encoding.UTF8.GetBytes(text));
				StringBuilder sb = new StringBuilder(64);
				for (int i = 0; i < d.Length; i++) sb.Append(d[i].ToString("x2"));
				return sb.ToString();
			}
		}
	}
}
