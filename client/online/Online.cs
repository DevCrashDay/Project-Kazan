// Add to TekkenOffline.dll with dnSpyEx: right-click the TekkenOffline namespace > Add Class (C#),
// replace the template with this whole file, Compile. Then edit Cloud.On (see Cloud.On.cs).
//
// The in-game offline server keeps answering everything. This class forwards only the
// multiplayer parts to the shared server and falls back to the offline answer on any error.
using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using UnityEngine;
using UnityEngine.EventSystems;

namespace TekkenOffline
{
	public class NewsMessage
	{
		public long Id;
		public string Kind;
		public string Title;
		public string Body;
		public string LinkUrl;
		public string LinkLabel;
	}

	public static partial class Online
	{
		// Baked-in server address. Prefer a hostname (for example a free DuckDNS name) so a new
		// IP doesn't need a rebuild. A server.txt file next to player.json overrides it.
		public const string DefaultUrl = "http://tekken.g1nt0n1c.de";
		public const int ClientBuild = 3;

		public static bool UpdateRequired;
		internal static bool UpdateAvailable;
		internal static string UpdateUrl = "";
		internal static string UpdateText = "";
		internal static int LatestBuild;
		internal static int MinBuild;
		internal static List<NewsMessage> CurrentMessages = new List<NewsMessage>();

		// Data patch state
		private static readonly object patchGate = new object();
		private static bool patchInitialized;
		private static long activePatchVersion;
		private static Dictionary<string, string> activePatchFiles;
		private static string activeCatalogHash;
		private static bool patchReadErrorLogged;
		private static int downloadingPatch;
		internal static long PendingPatchPopupVersion;

		private const int TimeoutMs = 4000;
		private static readonly object gate = new object();
		private static string url;
		private static string token;
		// Set when the server rejected the token: register again (sending the old token) instead of reusing it.
		private static bool reRegister;

		// Set once the shared server has answered anything; the Server button hides after that.
		internal static volatile bool Reached;

		// v2 state
		private static string v2Token;
		private static string deviceId;
		private static bool bootLoginQueued;
		private static bool v2ClaimAttempted;
		internal static long PlayerNo;
		internal static string Motd = "";
		internal static string DisplayedRecoveryCode;
		internal static bool ShowRecoveryCode;

		public static Func<Ctx, object> Wrap(string name, Func<Ctx, object> h)
		{
			// Wrap runs during Server.Boot on Unity's main thread, so the panel can be created here.
			ServerPanel.Ensure();
			NewsPopup.Ensure();
			Perf.Ensure();
			EnsureBootLogin();
			switch (name)
			{
				case "getPlayerInfo":
					return c => WrapGetPlayerInfo(c, h);
				case "getDailyRewards":
					return c =>
					{
						object r = h(c);
						ResetBootCount();
						return r;
					};
				// getDojo/updateDojo only run on the player's own Dojo screen, so also upload on
				// creation and on every boot (getOpponentDojos) so other players can find this dojo.
				case "getDojo":
				case "updateDojo":
				case "createDojo":
				case "getOpponentDojos":
				case "getFirstPass":
					return c => { if (name == "getFirstPass") RepairDecks(); object r = h(c); if (!UpdateRequired) PushDojo(); return r; };
				case "getDeckData":
					return c => { RepairDecks(); return h(c); };
				case "setupDojoMatchmaking":
					return c => UpdateRequired ? h(c) : SetupMatchmaking(c, h);
				case "arbitrateRoundNoPost":
					return c => UpdateRequired ? h(c) : ArbitrateRound(c, h);
				case "clearAttackers":
					return c => UpdateRequired ? h(c) : ClearAttackers(c, h);
				case "playerAiUpload":
					return c => { object r = h(c); if (!UpdateRequired) PushAi(c); return r; };
				case "playerAiDownload":
					return c => UpdateRequired ? h(c) : AiDownload(c, h);
				case "getGlobalLeaderboard":
					return c => UpdateRequired ? h(c) : Board(c, h, false);
				case "getAroundLeaderboard":
					return c => UpdateRequired ? h(c) : Board(c, h, true);
				case "getLiveEvents":
					return c => UpdateRequired ? h(c) : AddServerEvents(h(c));
				case "getTutorialState":
					return c => SkipTutorial(h(c));
				// repair first so a new deck copies a full, valid deck
				case "addDeck":
					return c => { RepairDecks(); return h(FillNewDeck(c)); };
				case "updateDecks":
					return c => { object r = h(c); RepairDecks(); return r; };
				default:
					return h;
			}
		}

		private static void EnsureBootLogin()
		{
			string dev;
			lock (gate)
			{
				if (bootLoginQueued) return;
				bootLoginQueued = true;
			}
			try
			{
				dev = GetOrComputeDeviceId();
			}
			catch (Exception e)
			{
				Log.Write("online: v2 login skipped: " + e.Message);
				return;
			}
			if (string.IsNullOrEmpty(dev)) return;

			ThreadPool.QueueUserWorkItem(_ => RunDeviceLogin(dev));
		}

		private static void RunDeviceLogin(string dev)
		{
			try
			{
				// First make sure the v1 identity exists by calling Auth() (it registers if needed),
				// waiting for State.PlayFabId with a few retries (up to 60 s, sleeping 2 s between tries).
				JObj v1Auth = null;
				for (int i = 0; i < 30; i++)
				{
					v1Auth = Auth();
					if (v1Auth != null) break;
					Thread.Sleep(2000);
				}
				if (v1Auth == null)
				{
					Log.Write("online: v1 auth unavailable (offline), skipping v2 login this boot");
					return;
				}

				DeviceLogin(dev, v1Auth.Str("playerId", null), v1Auth.Str("token", null));
			}
			catch (Exception e)
			{
				Log.Write("online: v2 boot login failed: " + e.Message);
			}
		}

		// Unity's id is an MD5 of Settings.Secure.ANDROID_ID on Android, so it has the same
		// per-device, per-signing-key behaviour. Calling Settings$Secure through AndroidJavaClass
		// ourselves aborted the app under the emulators' ARM bridge (JNI stale local reference).
		private static string ReadAndroidId()
		{
			string id = SystemInfo.deviceUniqueIdentifier;
			return id == SystemInfo.unsupportedIdentifier ? null : id;
		}

		private static string Sha256Hex(string input)
		{
			using (SHA256 sha = SHA256.Create())
			{
				byte[] bytes = Encoding.UTF8.GetBytes(input);
				byte[] hash = sha.ComputeHash(bytes);
				StringBuilder sb = new StringBuilder(hash.Length * 2);
				for (int i = 0; i < hash.Length; i++)
				{
					sb.Append(hash[i].ToString("x2"));
				}
				return sb.ToString();
			}
		}

		internal static string GetOrComputeDeviceId()
		{
			lock (gate)
			{
				if (deviceId != null) return deviceId;
			}
			try
			{
				string rawId = ReadAndroidId();
				if (string.IsNullOrEmpty(rawId))
				{
					Log.Write("online: v2 login skipped: android_id is null or empty");
					return null;
				}
				string hex = Sha256Hex(rawId).ToLowerInvariant();
				lock (gate)
				{
					deviceId = hex;
				}
				return hex;
			}
			catch (Exception e)
			{
				Log.Write("online: v2 login skipped: " + e.Message);
				return null;
			}
		}

		private static bool DeviceLogin(string dev)
		{
			return DeviceLogin(dev, null, null);
		}

		private static bool DeviceLogin(string dev, string legacyId, string legacyToken)
		{
			if (string.IsNullOrEmpty(dev)) return false;

			string tokenFile = Path.Combine(Server.DataDir, "token.txt");
			bool hasSavedToken = false;
			lock (gate)
			{
				if (!string.IsNullOrEmpty(v2Token))
				{
					hasSavedToken = true;
				}
				else if (File.Exists(tokenFile))
				{
					try
					{
						string t = File.ReadAllText(tokenFile).Trim();
						if (t.Length > 0)
						{
							v2Token = t;
							hasSavedToken = true;
						}
					}
					catch (Exception) { }
				}
			}

			bool isFirstTime = !hasSavedToken && !v2ClaimAttempted;

			JObj body = new JObj();
			body.Set("device", dev);
			body.Set("build", "c1");

			if (isFirstTime)
			{
				if (string.IsNullOrEmpty(legacyId))
				{
					// during State.Load (cloud save boot check) the state is not readable yet
					try { legacyId = State.PlayFabId; }
					catch (Exception e) { Log.Write("online: legacy id not available yet: " + e.Message); }
				}
				if (string.IsNullOrEmpty(legacyToken))
				{
					string onlineFile = Path.Combine(Server.DataDir, "online.json");
					if (File.Exists(onlineFile))
					{
						try
						{
							JObj saved = Json.ParseObj(File.ReadAllText(onlineFile));
							if (saved != null) legacyToken = saved.Str("token", null);
						}
						catch (Exception) { }
					}
				}
				if (!string.IsNullOrEmpty(legacyId) && !string.IsNullOrEmpty(legacyToken))
				{
					body.Set("legacy_id", legacyId);
					body.Set("legacy_token", legacyToken);
				}
			}

			int statusCode;
			string errorMsg;
			JObj resp = Request("POST", "/v2/auth/device", Json.Write(body), null, out statusCode, out errorMsg);
			if (statusCode > 0)
			{
				v2ClaimAttempted = true;
			}
			if (statusCode == 401 && errorMsg == "signed_out")
			{
				// This account logged in on another phone (or logged out here): password needed.
				lock (gate) { SignedOut = true; }
				Log.Write("online: this phone is signed out of its account");
				return false;
			}
			if (resp == null || statusCode != 200)
			{
				Log.Write("online: v2 auth failed: " + (errorMsg ?? ("HTTP " + statusCode)));
				return false;
			}

			string newTok = resp.Str("token", null);
			if (string.IsNullOrEmpty(newTok))
			{
				Log.Write("online: v2 auth returned no token");
				return false;
			}

			lock (gate)
			{
				v2Token = newTok;
				long pno = resp.Long("player_no", 0);
				if (pno > 0) PlayerNo = pno;
				try
				{
					File.WriteAllText(tokenFile, newTok);
				}
				catch (Exception e)
				{
					Log.Write("online: failed to save token.txt: " + e.Message);
				}
				// Known device: the server hands over the account's v1 id + token (Dojo calls).
				string v1Id = resp.Str("v1_id", null);
				string v1Tok = resp.Str("v1_token", null);
				if (!string.IsNullOrEmpty(v1Id) && !string.IsNullOrEmpty(v1Tok))
				{
					token = v1Tok;
					reRegister = false;
					try { WriteOnlineJson(Path.Combine(Server.DataDir, "online.json"), v1Tok, v1Id); }
					catch (Exception e) { Log.Write("online: failed to save online.json: " + e.Message); }
				}
			}

			string recCode = resp.Str("recovery_code", null);
			if (!string.IsNullOrEmpty(recCode))
			{
				try
				{
					File.WriteAllText(Path.Combine(Server.DataDir, "recovery.txt"), recCode);
					Log.Write("online: recovery code saved to recovery.txt");
				}
				catch (Exception e)
				{
					Log.Write("online: failed to save recovery.txt: " + e.Message);
				}
				DisplayedRecoveryCode = recCode;
				ShowRecoveryCode = true;
			}

			RefreshMe();
			FetchNews();
			return true;
		}

		internal static string GetV2Token()
		{
			lock (gate)
			{
				if (!string.IsNullOrEmpty(v2Token)) return v2Token;
				string tokenFile = Path.Combine(Server.DataDir, "token.txt");
				if (File.Exists(tokenFile))
				{
					try
					{
						string t = File.ReadAllText(tokenFile).Trim();
						if (t.Length > 0)
						{
							v2Token = t;
							return v2Token;
						}
					}
					catch (Exception) { }
				}
				return null;
			}
		}

		private static void DropV2Token()
		{
			lock (gate)
			{
				v2Token = null;
				try
				{
					string tokenFile = Path.Combine(Server.DataDir, "token.txt");
					if (File.Exists(tokenFile)) File.Delete(tokenFile);
				}
				catch (Exception) { }
			}
		}

		internal static JObj CallV2WithAuth(string method, string path, string json, out int statusCode, out string errorMsg)
		{
			return CallV2WithAuthInternal(method, path, json, out statusCode, out errorMsg, true);
		}

		private static JObj CallV2WithAuthInternal(string method, string path, string json, out int statusCode, out string errorMsg, bool retryOn401)
		{
			if (UpdateRequired)
			{
				statusCode = 426;
				errorMsg = "update_required";
				return null;
			}
			string tok = GetV2Token();
			if (string.IsNullOrEmpty(tok))
			{
				statusCode = 401;
				errorMsg = "Not connected";
				return null;
			}
			JObj res = Request(method, path, json, tok, out statusCode, out errorMsg);
			if (statusCode == 401 && retryOn401)
			{
				DropV2Token();
				string dev = GetOrComputeDeviceId();
				if (!string.IsNullOrEmpty(dev) && DeviceLogin(dev))
				{
					return CallV2WithAuthInternal(method, path, json, out statusCode, out errorMsg, false);
				}
			}
			return res;
		}

		internal static void RefreshMe()
		{
			int statusCode;
			string errorMsg;
			JObj resp = CallV2WithAuth("GET", "/v2/me", null, out statusCode, out errorMsg);
			if (resp != null && statusCode == 200)
			{
				long pno = resp.Long("player_no", 0);
				if (pno > 0) PlayerNo = pno;
				Motd = resp.Str("motd", "") ?? "";
				LoginName = resp.Has("login_name") ? resp.Str("login_name", null) : null;
				LoginKnown = true;
			}
		}

		internal static bool Restore(string recoveryCode, out string errorMsg)
		{
			string dev = GetOrComputeDeviceId();
			if (string.IsNullOrEmpty(dev))
			{
				errorMsg = "device id unavailable";
				return false;
			}
			JObj req = new JObj();
			req.Set("recovery_code", recoveryCode);
			req.Set("device", dev);

			int statusCode;
			JObj resp = Request("POST", "/v2/auth/recover", Json.Write(req), null, out statusCode, out errorMsg);
			if (resp == null || statusCode != 200)
			{
				if (string.IsNullOrEmpty(errorMsg)) errorMsg = "HTTP " + statusCode;
				return false;
			}
			string newTok = resp.Str("token", null);
			if (string.IsNullOrEmpty(newTok))
			{
				errorMsg = "no token in response";
				return false;
			}
			lock (gate)
			{
				v2Token = newTok;
				long pno = resp.Long("player_no", 0);
				if (pno > 0) PlayerNo = pno;
				try
				{
					File.WriteAllText(Path.Combine(Server.DataDir, "token.txt"), newTok);
				}
				catch (Exception e)
				{
					Log.Write("online: failed to save token.txt: " + e.Message);
				}
				try
				{
					File.WriteAllText(Path.Combine(Server.DataDir, "recovery.txt"), recoveryCode);
				}
				catch (Exception) { }
				DisplayedRecoveryCode = recoveryCode;
			}
			RefreshMe();
			FetchNews();
			return true;
		}

		// Account and save calls carry passwords or the whole save: they must use HTTPS.
		internal static bool Secure(string path)
		{
			return path.StartsWith("/v2/account/") || path.StartsWith("/v2/save");
		}

		// LAN test servers have no TLS: a line "insecure" in server.txt lets secure calls use plain HTTP
		// (the server must then run with --allow-insecure-login).
		private static int insecureTest = -1;
		internal static bool InsecureTestMode()
		{
			if (insecureTest >= 0) return insecureTest == 1;
			int v = 0;
			try
			{
				string file = Path.Combine(Server.DataDir, "server.txt");
				if (File.Exists(file))
				{
					foreach (string line in File.ReadAllLines(file))
					{
						if (line.Trim() == "insecure") v = 1;
					}
				}
			}
			catch (Exception) { }
			insecureTest = v;
			return v == 1;
		}

		internal static string SecureUrl()
		{
			string u = Url();
			if (u.StartsWith("http://")) u = "https://" + u.Substring(7);
			return u;
		}

		private static JObj SecureRequest(string method, string path, string json, string bearer, out int statusCode, out string errorMsg)
		{
			string body;
			string err;
			JavaHttps.Send(method, SecureUrl() + path, json, bearer, out statusCode, out body, out err);
			errorMsg = null;
			if (statusCode <= 0)
			{
				errorMsg = string.IsNullOrEmpty(err) ? "no connection" : err;
				Log.Write("online: " + path + " failed: " + errorMsg);
				return null;
			}
			Reached = true;
			JObj parsed = null;
			try { parsed = Json.ParseObj(body ?? ""); } catch (Exception) { parsed = null; }
			if (statusCode != 200)
			{
				errorMsg = (parsed != null && parsed.Has("error")) ? parsed.Str("error", "") : ("HTTP " + statusCode);
				Log.Write("online: " + path + " -> " + statusCode + " " + errorMsg);
				if (statusCode == 426) HandleUpdateRequired(parsed != null ? parsed.Str("text", "") : "", parsed != null ? parsed.Str("url", "") : "");
				return parsed;
			}
			return parsed;
		}

		private static JObj Request(string method, string path, string json, string bearer, out int statusCode, out string errorMsg)
		{
			statusCode = 0;
			errorMsg = null;
			if (Secure(path) && Application.platform == RuntimePlatform.Android && !InsecureTestMode())
			{
				return SecureRequest(method, path, json, bearer, out statusCode, out errorMsg);
			}
			try
			{
				HttpWebRequest req = (HttpWebRequest)WebRequest.Create(Url() + path);
				req.Method = method;
				req.Timeout = TimeoutMs;
				req.ReadWriteTimeout = TimeoutMs;
				req.Proxy = null;
				req.Headers["X-Client-Build"] = ClientBuild.ToString();
				if (!string.IsNullOrEmpty(bearer))
				{
					req.Headers["Authorization"] = "Bearer " + bearer;
				}
				if (method != "GET" && method != "HEAD" && json != null)
				{
					req.ContentType = "application/json";
					byte[] data = Encoding.UTF8.GetBytes(json);
					req.ContentLength = data.Length;
					using (Stream s = req.GetRequestStream())
					{
						s.Write(data, 0, data.Length);
					}
				}
				using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
				using (StreamReader rd = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
				{
					Reached = true;
					statusCode = (int)resp.StatusCode;
					JObj parsed = Json.ParseObj(rd.ReadToEnd());
					if (statusCode == 426 && parsed != null && parsed.Str("error", "") == "update_required")
					{
						HandleUpdateRequired(parsed.Str("text", ""), parsed.Str("url", ""));
					}
					return parsed;
				}
			}
			catch (WebException e)
			{
				HttpWebResponse resp = e.Response as HttpWebResponse;
				if (resp != null)
				{
					Reached = true;
					statusCode = (int)resp.StatusCode;
					try
					{
						using (StreamReader rd = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
						{
							string rawErr = rd.ReadToEnd();
							Log.Write("online: " + path + " -> " + statusCode + " " + rawErr);
							JObj parsed = Json.ParseObj(rawErr);
							if (parsed != null && parsed.Has("error"))
							{
								errorMsg = parsed.Str("error", "");
							}
							else
							{
								errorMsg = rawErr;
							}
							if (statusCode == 426)
							{
								string err = parsed != null ? parsed.Str("error", "") : "";
								if (err == "update_required" || parsed == null)
								{
									string uText = parsed != null ? parsed.Str("text", "") : "";
									string uUrl = parsed != null ? parsed.Str("url", "") : "";
									HandleUpdateRequired(uText, uUrl);
								}
							}
						}
					}
					catch (Exception) { }
				}
				else
				{
					Log.Write("online: " + path + " failed: " + e.Message);
					errorMsg = e.Message;
				}
				return null;
			}
			catch (Exception e)
			{
				Log.Write("online: " + path + " exception: " + e.Message);
				errorMsg = e.Message;
				return null;
			}
		}

		private static int fetchingNews;
		internal static volatile bool PendingFetchEvaluate;

		internal static void HandleUpdateRequired(string text, string url)
		{
			lock (gate)
			{
				UpdateRequired = true;
				if (!string.IsNullOrEmpty(text)) UpdateText = text;
				if (!string.IsNullOrEmpty(url)) UpdateUrl = url;
			}
			PendingFetchEvaluate = true;
		}

		internal static void FetchNews()
		{
			if (Interlocked.CompareExchange(ref fetchingNews, 1, 0) != 0) return;
			try
			{
				int statusCode;
				string errorMsg;
				JObj resp = Request("GET", "/v2/news?build=" + ClientBuild, null, null, out statusCode, out errorMsg);
				if (resp == null || statusCode != 200)
				{
					if (statusCode > 0 && statusCode != 200 && errorMsg == null)
					{
						Log.Write("online: /v2/news failed: HTTP " + statusCode);
					}
					return;
				}

				List<object> msgList = resp.Arr("messages");
				List<NewsMessage> parsedMessages = new List<NewsMessage>();
				if (msgList != null)
				{
					for (int i = 0; i < msgList.Count; i++)
					{
						JObj item = msgList[i] as JObj;
						if (item == null) continue;
						NewsMessage msg = new NewsMessage();
						msg.Id = item.Long("id", 0);
						msg.Kind = item.Str("kind", "news");
						msg.Title = item.Str("title", "") ?? "";
						msg.Body = item.Str("body", "") ?? "";
						msg.LinkUrl = item.Str("link_url", null);
						msg.LinkLabel = item.Str("link_label", "Open link") ?? "Open link";
						parsedMessages.Add(msg);
					}
				}

				JObj up = resp.Obj("update");
				int latest = 0;
				int minB = 0;
				string uUrl = "";
				string uText = "";
				bool avail = false;
				bool req = false;
				if (up != null)
				{
					latest = up.Int("latest_build", 0);
					minB = up.Int("min_build", 0);
					uUrl = up.Str("url", "") ?? "";
					uText = up.Str("text", "") ?? "";
					avail = up.Bool("available", false);
					req = up.Bool("required", false);
				}

				lock (gate)
				{
					CurrentMessages = parsedMessages;
					LatestBuild = latest;
					MinBuild = minB;
					if (!string.IsNullOrEmpty(uUrl)) UpdateUrl = uUrl;
					if (!string.IsNullOrEmpty(uText)) UpdateText = uText;
					UpdateAvailable = avail;
					// Follow the server both ways, so lowering the minimum build in the admin panel unblocks this phone.
					UpdateRequired = req;
				}

				PendingFetchEvaluate = true;

				if (!UpdateRequired)
				{
					ThreadPool.QueueUserWorkItem(_ => CheckPatch());
				}
			}
			catch (Exception e)
			{
				Log.Write("online: fetch news exception: " + e.Message);
			}
			finally
			{
				fetchingNews = 0;
			}
		}

		// ---- Data patches ---------------------------------------------------------

		private static string PatchDir()
		{
			string dataDir = Server.DataDir;
			return string.IsNullOrEmpty(dataDir) ? null : Path.Combine(dataDir, "patch");
		}

		public static byte[] PatchFile(string name)
		{
			try
			{
				if (string.IsNullOrEmpty(name))
				{
					return null;
				}
				if (name.IndexOf('\\') >= 0)
				{
					name = name.Replace('\\', '/');
				}
				if (!name.StartsWith("assets/tekkenoffline/"))
				{
					return null;
				}

				string mapped;
				const string metaPrefix = "assets/tekkenoffline/meta/";
				if (name.StartsWith(metaPrefix))
				{
					mapped = name.Substring(metaPrefix.Length);
				}
				else if (name == "assets/tekkenoffline/catalog.json")
				{
					mapped = "catalog.json";
				}
				else
				{
					return null;
				}

				if (!patchInitialized)
				{
					EnsurePatchLoaded();
				}

				Dictionary<string, string> files = activePatchFiles;
				if (files == null)
				{
					return null;
				}

				string filePath;
				if (!files.TryGetValue(mapped, out filePath))
				{
					return null;
				}

				return File.ReadAllBytes(filePath);
			}
			catch (Exception e)
			{
				if (!patchReadErrorLogged)
				{
					patchReadErrorLogged = true;
					Log.Write("online: patch read error: " + e.Message);
				}
				return null;
			}
		}

		private static void EnsurePatchLoaded()
		{
			lock (patchGate)
			{
				if (patchInitialized) return;
				patchInitialized = true;
				try
				{
					string patchDir = PatchDir();
					if (patchDir == null || !Directory.Exists(patchDir)) return;

					string currentFile = Path.Combine(patchDir, "current.txt");
					if (!File.Exists(currentFile)) return;

					string curText = File.ReadAllText(currentFile).Trim();
					long version;
					if (!long.TryParse(curText, out version) || version <= 0) return;

					string versionDir = Path.Combine(patchDir, version.ToString());
					if (!Directory.Exists(versionDir)) return;

					// Active set found. Check safe mode:
					string bootCountFile = Path.Combine(patchDir, "boot_count.txt");
					int bootCount = 0;
					if (File.Exists(bootCountFile))
					{
						int.TryParse(File.ReadAllText(bootCountFile).Trim(), out bootCount);
					}

					if (bootCount >= 2)
					{
						try { File.Delete(currentFile); } catch (Exception) { }
						RecordBadVersion(patchDir, version);
						try { File.WriteAllText(bootCountFile, "0"); } catch (Exception) { }
						Log.Write("online: patch safe mode: boot_count=" + bootCount + ", disabling patch v" + version);
						return;
					}

					try
					{
						bootCount++;
						File.WriteAllText(bootCountFile, bootCount.ToString());
					}
					catch (Exception e)
					{
						Log.Write("online: failed to update boot_count.txt: " + e.Message);
					}

					Dictionary<string, string> files = new Dictionary<string, string>(StringComparer.Ordinal);
					DirectoryInfo di = new DirectoryInfo(versionDir);
					foreach (FileInfo fi in di.GetFiles())
					{
						if (fi.Name == "catalog_hash.txt") continue;
						files[fi.Name] = fi.FullName;
					}

					string catHashFile = Path.Combine(versionDir, "catalog_hash.txt");
					if (files.ContainsKey("catalog.json") && File.Exists(catHashFile))
					{
						try
						{
							string ch = File.ReadAllText(catHashFile).Trim();
							if (!string.IsNullOrEmpty(ch))
							{
								activeCatalogHash = ch;
							}
						}
						catch (Exception) { }
					}

					activePatchFiles = files;
					activePatchVersion = version;
					Log.Write("online: active data patch: v" + version + " (" + files.Count + " files)");
				}
				catch (Exception e)
				{
					Log.Write("online: error initializing patch set: " + e.Message);
				}
			}
		}

		private static object WrapGetPlayerInfo(Ctx c, Func<Ctx, object> h)
		{
			object r = h(c);
			try
			{
				if (!patchInitialized)
				{
					EnsurePatchLoaded();
				}
				string ch = activeCatalogHash;
				if (string.IsNullOrEmpty(ch)) ch = BuiltinCatalogHash();
				if (!string.IsNullOrEmpty(ch))
				{
					JObj jobj = r as JObj;
					if (jobj != null)
					{
						jobj["catalogHash"] = ch;
					}
				}
			}
			catch (Exception) { }
			return r;
		}

		// Live events the server schedules (/v2/live-events) on top of the offline weekly rotation.
		// TekkenOffline's lock/arbitrate only parse the event id "<metadataId>-<start>", so an extra
		// entry here plays and pays out like a rotated one.
		private static List<object> serverEvents;
		private static DateTime serverEventsAt = DateTime.MinValue;
		private static readonly string[] LiveModes = { "Regular", "Boss", "KnockOut" };

		private static List<object> ServerEvents()
		{
			if (serverEvents != null && (DateTime.UtcNow - serverEventsAt).TotalMinutes < 5) return serverEvents;
			int st;
			string err;
			JObj r = Request("GET", "/v2/live-events", null, null, out st, out err);
			serverEventsAt = DateTime.UtcNow;      // also after a failure: no retry storm while offline
			if (r != null && st == 200) serverEvents = r.Arr("events") ?? new List<object>();
			else Log.Write("online: live events: " + (err ?? ("HTTP " + st)));
			return serverEvents;
		}

		private static object AddServerEvents(object r)
		{
			try
			{
				JObj resp = r as JObj;
				List<object> list = resp == null ? null : resp.Arr("liveEvents");
				if (list == null) return r;
				List<object> evs = ServerEvents();
				if (evs == null || evs.Count == 0) return r;
				JObj played = resp.Obj("activePlayedEvents");
				if (played == null) { played = new JObj(); resp["activePlayedEvents"] = played; }
				HashSet<string> have = new HashSet<string>();
				foreach (object o in list) { JObj e = o as JObj; if (e != null) have.Add(e.Str("liveEventId", "")); }
				long now = Clock.Now;
				JObj live = State.Section("live");
				JObj run = live.Obj("run");
				int added = 0;
				foreach (object o in evs)
				{
					JObj e = o as JObj;
					if (e == null) continue;
					long mid = e.Long("metadataId", 0), start = e.Long("start", 0), end = e.Long("end", 0);
					if (start > now || end <= now) continue;
					JObj def = Meta.Row("LiveEvents", mid);
					if (def == null) continue;                 // this client's data doesn't have the event
					string liveId = mid + "-" + start;
					if (have.Contains(liveId)) continue;       // already listed (e.g. the running event)
					list.Insert(0, new JObj().Set("liveEventId", liveId).Set("metadataId", mid)
						.Set("start", Clock.IsoZ(start)).Set("end", Clock.IsoZ(end))
						.Set("location", e.Str("location", "featured")));
					// same shape as LiveEvents.PlayedInfo
					JObj events = live.ObjOrNew("events");
					JObj ev = events.Obj(liveId);
					if (ev == null)
					{
						ev = new JObj().Set("metadataId", mid).Set("numberPlays", 0).Set("lastPlayedMs", 0);
						events[liveId] = ev;
					}
					bool running = run != null && run.Str("liveEventId", "") == liveId;
					int mode = Math.Max(0, Array.IndexOf(LiveModes, def.Str("mode", "")));
					JObj boss = mode == 1 && ev.Long("maxHp", 0) > 0
						? new JObj().Set("damage", ev.Long("damage", 0)).Set("health", Math.Max(0, ev.Long("maxHp", 0) - ev.Long("damage", 0)))
						: null;
					JObj ko = mode == 2
						? new JObj().Set("currentProgress", running ? run.Long("koProgress", 0) : 0).Set("previousProgress", ev.Long("koBest", 0))
						: null;
					JObj info = new JObj().Set("liveEventId", liveId).Set("numberPlays", ev.Long("numberPlays", 0))
						.Set("results", running && mode == 0 ? Json.Clone(run.ArrOrNew("results")) : new List<object>())
						.Set("mode", mode).Set("bossMode", boss).Set("knockOutMode", ko)
						.Set("lastPlayed", ev.Long("lastPlayedMs", 0)).Set("isPaid", false);
					played[liveId] = info;
					if (running) resp["activeLiveEvent"] = info;
					added++;
				}
				if (added > 0) Log.Write("online: live events: +" + added + " from server");
			}
			catch (Exception ex) { Log.Write("online: live events failed: " + ex.Message); }
			return r;
		}

		// The offline server hands out a fixed catalogHash, so phones keep a cached catalog
		// (files/Fighting1.5_<hash>.json) across APK updates and never see new items (and boot
		// hangs when the save owns one). Use the md5 of the shipped catalog.json instead.
		private static string builtinCatalogHash;

		private static string BuiltinCatalogHash()
		{
			if (builtinCatalogHash == null)
			{
				string h = "";
				try
				{
					byte[] b = Apk.ReadBytes("assets/tekkenoffline/catalog.json");
					if (b != null && b.Length > 0)
					{
						using (var md5 = System.Security.Cryptography.MD5.Create())
							h = BitConverter.ToString(md5.ComputeHash(b)).Replace("-", "").ToLowerInvariant();
					}
				}
				catch (Exception e) { Log.Write("online: catalog hash failed: " + e.Message); }
				builtinCatalogHash = h;
			}
			return builtinCatalogHash;
		}

		private static void ResetBootCount()
		{
			try
			{
				string patchDir = PatchDir();
				if (patchDir == null) return;
				string bootCountFile = Path.Combine(patchDir, "boot_count.txt");
				if (File.Exists(bootCountFile))
				{
					File.WriteAllText(bootCountFile, "0");
				}
			}
			catch (Exception) { }
		}

		private static void RecordBadVersion(string patchDir, long version)
		{
			try
			{
				string badFile = Path.Combine(patchDir, "bad.txt");
				HashSet<long> bads = LoadBadVersions(badFile);
				if (!bads.Contains(version))
				{
					File.AppendAllText(badFile, version.ToString() + Environment.NewLine);
				}
			}
			catch (Exception) { }
		}

		private static HashSet<long> LoadBadVersions(string badFile)
		{
			HashSet<long> set = new HashSet<long>();
			if (File.Exists(badFile))
			{
				try
				{
					foreach (string line in File.ReadAllLines(badFile))
					{
						long v;
						if (long.TryParse(line.Trim(), out v) && v > 0)
						{
							set.Add(v);
						}
					}
				}
				catch (Exception) { }
			}
			return set;
		}

		private static string Sha256HexUpper(byte[] data)
		{
			using (SHA256 sha = SHA256.Create())
			{
				byte[] hash = sha.ComputeHash(data);
				StringBuilder sb = new StringBuilder(hash.Length * 2);
				for (int i = 0; i < hash.Length; i++)
				{
					sb.Append(hash[i].ToString("X2"));
				}
				return sb.ToString();
			}
		}

		private static byte[] DownloadBytes(string path, out int statusCode, out string xSha256, out string errorMsg)
		{
			statusCode = 0;
			xSha256 = null;
			errorMsg = null;
			try
			{
				HttpWebRequest req = (HttpWebRequest)WebRequest.Create(Url() + path);
				req.Method = "GET";
				req.Timeout = 60000;
				req.ReadWriteTimeout = 60000;
				req.Proxy = null;
				req.Headers["X-Client-Build"] = ClientBuild.ToString();
				using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
				{
					Reached = true;
					statusCode = (int)resp.StatusCode;
					xSha256 = resp.Headers["X-Sha256"];
					using (Stream s = resp.GetResponseStream())
					using (MemoryStream ms = new MemoryStream())
					{
						byte[] buffer = new byte[32768];
						int read;
						while ((read = s.Read(buffer, 0, buffer.Length)) > 0)
						{
							ms.Write(buffer, 0, read);
						}
						return ms.ToArray();
					}
				}
			}
			catch (WebException e)
			{
				HttpWebResponse resp = e.Response as HttpWebResponse;
				if (resp != null)
				{
					Reached = true;
					statusCode = (int)resp.StatusCode;
					xSha256 = resp.Headers["X-Sha256"];
				}
				errorMsg = e.Message;
				return null;
			}
			catch (Exception e)
			{
				errorMsg = e.Message;
				return null;
			}
		}

		internal static void CheckPatch()
		{
			if (UpdateRequired) return;
			if (Interlocked.CompareExchange(ref downloadingPatch, 1, 0) != 0) return;
			try
			{
				int statusCode;
				string errorMsg;
				JObj resp = Request("GET", "/v2/patch/manifest?build=" + ClientBuild, null, null, out statusCode, out errorMsg);
				if (resp == null || statusCode != 200)
				{
					if (statusCode > 0 && statusCode != 200 && errorMsg == null)
					{
						Log.Write("online: /v2/patch/manifest failed: HTTP " + statusCode);
					}
					return;
				}

				long version = resp.Long("version", 0);
				string patchDir = PatchDir();
				if (patchDir == null) return;
				string currentFile = Path.Combine(patchDir, "current.txt");

				if (version == 0)
				{
					if (activePatchVersion > 0 || File.Exists(currentFile))
					{
						try
						{
							if (File.Exists(currentFile))
							{
								File.Delete(currentFile);
								Log.Write("online: patch cleared by server (version 0)");
							}
						}
						catch (Exception e)
						{
							Log.Write("online: failed to clear current.txt: " + e.Message);
						}
					}
					return;
				}

				if (version < 0) return;

				string badFile = Path.Combine(patchDir, "bad.txt");
				HashSet<long> bads = LoadBadVersions(badFile);
				if (bads.Contains(version))
				{
					return;
				}

				long pending = GetPendingPatchVersion(patchDir);
				if (version == activePatchVersion || (pending > 0 && version == pending))
				{
					return;
				}

				if (!Directory.Exists(patchDir))
				{
					Directory.CreateDirectory(patchDir);
				}

				List<object> filesList = resp.Arr("files");
				if (filesList == null || filesList.Count == 0)
				{
					Log.Write("online: manifest version " + version + " has empty files list");
					return;
				}

				string tmpDir = Path.Combine(patchDir, version.ToString() + ".tmp");
				if (Directory.Exists(tmpDir))
				{
					try { Directory.Delete(tmpDir, true); } catch (Exception) { }
				}
				Directory.CreateDirectory(tmpDir);

				for (int i = 0; i < filesList.Count; i++)
				{
					JObj item = filesList[i] as JObj;
					if (item == null) continue;

					string name = item.Str("name", "");
					string expectedSha = item.Str("sha256", "");
					long expectedSize = item.Long("size", -1);

					if (string.IsNullOrEmpty(name)) continue;

					int dlStatus;
					string xSha;
					string dlErr;
					byte[] bytes = DownloadBytes("/v2/patch/file?v=" + version + "&name=" + Uri.EscapeDataString(name), out dlStatus, out xSha, out dlErr);

					if (bytes == null || dlStatus != 200)
					{
						Log.Write("online: failed downloading " + name + ": " + (dlErr ?? ("HTTP " + dlStatus)));
						TryDeleteDirectory(tmpDir);
						return;
					}

					string computedSha = Sha256HexUpper(bytes);
					if (!string.Equals(computedSha, expectedSha, StringComparison.OrdinalIgnoreCase))
					{
						Log.Write("online: sha256 mismatch for " + name + " vs manifest");
						TryDeleteDirectory(tmpDir);
						return;
					}

					if (string.IsNullOrEmpty(xSha) || !string.Equals(computedSha, xSha, StringComparison.OrdinalIgnoreCase))
					{
						Log.Write("online: sha256 mismatch for " + name + " vs X-Sha256 header");
						TryDeleteDirectory(tmpDir);
						return;
					}

					if (expectedSize >= 0 && bytes.Length != expectedSize)
					{
						Log.Write("online: size mismatch for " + name);
						TryDeleteDirectory(tmpDir);
						return;
					}

					File.WriteAllBytes(Path.Combine(tmpDir, name), bytes);
				}

				string catalogHash = resp.Str("catalog_hash", null);
				if (!string.IsNullOrEmpty(catalogHash))
				{
					File.WriteAllText(Path.Combine(tmpDir, "catalog_hash.txt"), catalogHash.Trim());
				}

				string versionDir = Path.Combine(patchDir, version.ToString());
				if (Directory.Exists(versionDir))
				{
					try { Directory.Delete(versionDir, true); } catch (Exception) { }
				}
				Directory.Move(tmpDir, versionDir);

				string currentTmp = Path.Combine(patchDir, "current.txt.tmp");
				File.WriteAllText(currentTmp, version.ToString() + Environment.NewLine);
				if (File.Exists(currentFile))
				{
					File.Delete(currentFile);
				}
				File.Move(currentTmp, currentFile);

				string bootCountFile = Path.Combine(patchDir, "boot_count.txt");
				try { File.WriteAllText(bootCountFile, "0"); } catch (Exception) { }

				CleanOldVersions(version, activePatchVersion);

				Interlocked.Exchange(ref PendingPatchPopupVersion, version);
				Log.Write("online: data patch v" + version + " downloaded successfully");
			}
			catch (Exception e)
			{
				Log.Write("online: check patch exception: " + e.Message);
			}
			finally
			{
				downloadingPatch = 0;
			}
		}

		private static void TryDeleteDirectory(string path)
		{
			try
			{
				if (Directory.Exists(path))
				{
					Directory.Delete(path, true);
				}
			}
			catch (Exception) { }
		}

		private static long GetPendingPatchVersion(string patchDir)
		{
			try
			{
				if (!Directory.Exists(patchDir)) return 0;
				string curFile = Path.Combine(patchDir, "current.txt");
				if (!File.Exists(curFile)) return 0;
				string txt = File.ReadAllText(curFile).Trim();
				long v;
				if (long.TryParse(txt, out v) && v > 0)
				{
					string vDir = Path.Combine(patchDir, v.ToString());
					if (Directory.Exists(vDir))
					{
						return v;
					}
				}
			}
			catch (Exception) { }
			return 0;
		}

		internal static string GetPatchStatusText()
		{
			try
			{
				if (!patchInitialized)
				{
					EnsurePatchLoaded();
				}
				long active = activePatchVersion;
				string patchDir = PatchDir();
				long pending = GetPendingPatchVersion(patchDir);

				string text = active > 0 ? ("Data patch: v" + active) : "Data patch: none";
				if (pending > 0 && pending > active)
				{
					text += " (v" + pending + " after restart)";
				}
				return text;
			}
			catch (Exception)
			{
				return "Data patch: none";
			}
		}

		private static void CleanOldVersions(long newVersion, long activeVer)
		{
			try
			{
				string patchDir = PatchDir();
				if (patchDir == null || !Directory.Exists(patchDir)) return;
				DirectoryInfo di = new DirectoryInfo(patchDir);
				List<long> versions = new List<long>();
				foreach (DirectoryInfo sub in di.GetDirectories())
				{
					if (sub.Name.EndsWith(".tmp", StringComparison.OrdinalIgnoreCase))
					{
						TryDeleteDirectory(sub.FullName);
						continue;
					}
					long v;
					if (long.TryParse(sub.Name, out v))
					{
						versions.Add(v);
					}
				}
				versions.Sort();
				for (int i = 0; i < versions.Count - 2; i++)
				{
					long oldV = versions[i];
					if (oldV == activeVer || oldV == newVersion) continue;
					string oldDir = Path.Combine(patchDir, oldV.ToString());
					TryDeleteDirectory(oldDir);
				}
			}
			catch (Exception) { }
		}

		// ---- Dojo -----------------------------------------------------------------

		private static void PushDojo()
		{
			if (UpdateRequired) return;
			try
			{
				JObj body = Auth();
				if (body == null) return;
				body.Set("dojo", Dojo.DojoJson());
				body.Set("name", PlayFab.DisplayName);
				Background("/v1/dojo", Json.Write(body));
			}
			catch (Exception e) { Log.Write("online: dojo push failed: " + e.Message); }
		}

		private static object SetupMatchmaking(Ctx c, Func<Ctx, object> h)
		{
			if (UpdateRequired) return h(c);
			PushDojo();
			string before = FirstCandidate();
			object r = h(c);
			JObj res = r as JObj;
			if (res == null || !res.Has("opponents")) return r;
			try
			{
				List<object> cands = State.Section("dojo").Arr("candidates");
				if (cands == null || cands.Count == 0) return r;
				// Merge into a fresh list, or into a kept all-CPU list that has no challenge running
				// (so a player who joined after the list was rolled still shows up).
				if (FirstCandidate() == before && !(AllCpu(cands) && !ChallengeStarted(cands))) return r;
				JObj body = Auth();
				if (body == null) return r;
				body.Set("count", cands.Count);
				JObj got = Post("/v1/opponents", Json.Write(body));
				List<object> opps = got == null ? null : got.Arr("opponents");
				if (opps == null) return r;
				for (int i = 0; i < opps.Count && i < cands.Count; i++)
				{
					Merge((JObj)cands[i], (JObj)opps[i]);
				}
				res["opponents"] = Json.Clone(cands);
				Log.Write("online: " + opps.Count + " real opponent(s) in matchmaking");
			}
			catch (Exception e) { Log.Write("online: matchmaking fell back to CPU: " + e.Message); }
			return r;
		}

		private static bool AllCpu(List<object> cands)
		{
			foreach (object o in cands)
			{
				JObj f = o as JObj;
				if (f == null || !f.Str("playerid", "").StartsWith("cpu-")) return false;
			}
			return true;
		}

		private static bool ChallengeStarted(List<object> cands)
		{
			foreach (object o in cands)
			{
				JObj f = o as JObj;
				List<object> results = f == null ? null : f.Arr("resultsAugmented");
				if (results == null) continue;
				foreach (object x in results)
				{
					JObj res = x as JObj;
					if (res != null && res.Long("result", -1) >= 0) return true;
				}
			}
			return false;
		}

		private static void Merge(JObj cand, JObj real)
		{
			string owner = real.Str("playerid", "");
			JObj dojo = real.Obj("dojo");
			if (owner.Length == 0 || dojo == null) return;
			cand["playerid"] = owner;
			cand["dojorating"] = real.Long("dojorating", 1000);
			cand["defendingMMR"] = real.Long("dojorating", 1000);
			cand["defendingWins"] = real.Long("defendingWins", 0);
			cand["currentTeamDefendingFights"] = real.Long("currentTeamDefendingFights", 0);
			cand["currentTeamDefendingDamages"] = real.Long("currentTeamDefendingDamages", 0);
			List<object> fighters = dojo.ArrOrNew("fighters");
			List<object> results = new List<object>();
			foreach (object o in fighters)
			{
				JObj f = o as JObj;
				if (f == null) continue;
				// Defenders always start a challenge at full health.
				JObj info = f.Obj("characterInfo");
				if (info != null)
				{
					JObj cached = info.Obj("cachedInfo");
					JObj health = info.Obj("health");
					if (cached != null && health != null)
					{
						health["hp"] = cached.Long("maxHp", health.Long("hp", 0));
						health["isKnockedOut"] = false;
					}
					info["boosts"] = new JObj();
				}
				results.Add(new JObj().Set("attackerId", "").Set("result", -1));
			}
			cand["dojo"] = dojo;
			cand["resultsAugmented"] = results;
		}

		// Real opponents are the candidates without a cpu- id. Read from the saved candidate list,
		// so this still works after the app restarts mid-challenge.
		private static bool IsReal(string playerId)
		{
			if (playerId.Length == 0 || playerId.StartsWith("cpu-")) return false;
			List<object> cands = State.Section("dojo").Arr("candidates");
			if (cands == null) return false;
			foreach (object o in cands)
			{
				JObj f = o as JObj;
				if (f != null && f.Str("playerid", "") == playerId) return true;
			}
			return false;
		}

		// The real player whose dojo has a fighter with this id. playerAiDownload names fighters by
		// type (FIGH-xxxx), so match productid as well as the instance ids.
		private static string OwnerOf(string fid)
		{
			if (fid.Length == 0) return null;
			List<object> cands = State.Section("dojo").Arr("candidates");
			if (cands == null) return null;
			foreach (object o in cands)
			{
				JObj cand = o as JObj;
				string owner = cand == null ? "" : cand.Str("playerid", "");
				if (owner.Length == 0 || owner.StartsWith("cpu-")) continue;
				JObj dojo = cand.Obj("dojo");
				List<object> fighters = dojo == null ? null : dojo.Arr("fighters");
				if (fighters == null) continue;
				foreach (object x in fighters)
				{
					JObj f = x as JObj;
					if (f == null) continue;
					JObj info = f.Obj("characterInfo");
					if (f.Str("productid", "") == fid || f.Str("instanceid", "") == fid
						|| (info != null && info.Str("instanceId", "") == fid)) return owner;
				}
			}
			return null;
		}

		private class FightState
		{
			public readonly string Defender;
			public readonly string Idem;
			public readonly ManualResetEvent StartEvent;

			public long FightId;
			public int NumDefenders;
			public bool StartFailed;
			public bool UseV1;
			public bool StartRequested;

			public int Rounds;
			public int Kos;
			public int Losses;
			public long TotalDamage;

			public bool Ended;

			public FightState(string defender, int defaultFighters)
			{
				Defender = defender;
				Idem = Guid.NewGuid().ToString("N");
				StartEvent = new ManualResetEvent(false);
				NumDefenders = defaultFighters > 0 ? defaultFighters : 3;
			}

			public bool IsDecided()
			{
				int need = (NumDefenders / 2) + 1;
				return Kos >= need || Losses >= need;
			}
		}

		private static readonly object fightGate = new object();
		private static readonly Dictionary<string, FightState> fights = new Dictionary<string, FightState>();
		private static volatile string currentDefender;

		private static int GetCandidateFighterCount(string playerId)
		{
			if (string.IsNullOrEmpty(playerId)) return 3;
			try
			{
				List<object> cands = State.Section("dojo").Arr("candidates");
				if (cands == null) return 3;
				foreach (object o in cands)
				{
					JObj f = o as JObj;
					if (f != null && f.Str("playerid", "") == playerId)
					{
						JObj dojo = f.Obj("dojo");
						List<object> fighters = dojo == null ? null : dojo.Arr("fighters");
						if (fighters != null && fighters.Count > 0) return fighters.Count;
					}
				}
			}
			catch (Exception) { }
			return 3;
		}

		private static FightState EnsureFightStarted(string defender)
		{
			if (UpdateRequired || string.IsNullOrEmpty(defender) || defender.StartsWith("cpu-")) return null;
			FightState fight;
			bool needStart = false;
			lock (fightGate)
			{
				if (currentDefender == defender && fights.TryGetValue(defender, out fight))
				{
					return fight;
				}
				currentDefender = defender;
				int defaultCount = GetCandidateFighterCount(defender);
				fight = new FightState(defender, defaultCount);
				fights[defender] = fight;

				string tok = GetV2Token();
				if (string.IsNullOrEmpty(tok))
				{
					fight.UseV1 = true;
					fight.StartFailed = true;
					fight.StartEvent.Set();
					return fight;
				}

				fight.StartRequested = true;
				needStart = true;
			}

			if (needStart)
			{
				ThreadPool.QueueUserWorkItem(_ => RunFightStart(fight));
			}
			return fight;
		}

		private static void RunFightStart(FightState fight)
		{
			try
			{
				JObj body = new JObj();
				body.Set("defender", fight.Defender);
				int statusCode;
				string errorMsg;
				JObj resp = CallV2WithAuth("POST", "/v2/fight/start", Json.Write(body), out statusCode, out errorMsg);
				if (resp != null && statusCode == 200)
				{
					long fid = resp.Long("fight_id", 0);
					if (fid > 0)
					{
						lock (fightGate)
						{
							if (!fight.UseV1)
							{
								fight.FightId = fid;
								JObj dojo = resp.Obj("dojo");
								if (dojo != null)
								{
									List<object> fighters = dojo.Arr("fighters");
									if (fighters != null && fighters.Count > 0)
									{
										fight.NumDefenders = fighters.Count;
									}
								}
								Log.Write("online: v2 fight start vs " + fight.Defender + " fight_id=" + fid);
								return;
							}
						}
					}
				}
				lock (fightGate)
				{
					fight.StartFailed = true;
					fight.UseV1 = true;
				}
				Log.Write("online: /v2/fight/start failed: " + (errorMsg ?? ("HTTP " + statusCode)));
			}
			catch (Exception e)
			{
				lock (fightGate)
				{
					fight.StartFailed = true;
					fight.UseV1 = true;
				}
				Log.Write("online: /v2/fight/start exception: " + e.Message);
			}
			finally
			{
				fight.StartEvent.Set();
			}
		}

		private static void EndFight(FightState fight)
		{
			if (fight == null) return;
			string idem;
			long fightId;
			int rounds;
			int kos;
			int losses;
			int numDefenders;
			long totalDamage;
			string defender;

			lock (fightGate)
			{
				if (fight.Ended || fight.FightId <= 0 || fight.UseV1 || fight.Rounds < 1) return;
				fight.Ended = true;

				fightId = fight.FightId;
				idem = fight.Idem;
				rounds = fight.Rounds;
				kos = fight.Kos;
				losses = fight.Losses;
				numDefenders = fight.NumDefenders;
				totalDamage = fight.TotalDamage;
				defender = fight.Defender;
			}

			ThreadPool.QueueUserWorkItem(_ =>
			{
				try
				{
					int need = (numDefenders / 2) + 1;
					bool win = (kos > losses) && (kos >= need);
					JObj body = new JObj();
					body.Set("fight_id", fightId);
					body.Set("win", win);
					body.Set("damage", totalDamage);
					body.Set("rounds", rounds);
					body.Set("kos", kos);
					body.Set("idem", idem);
					string json = Json.Write(body);

					int maxRetries = 3;
					for (int attempt = 0; attempt <= maxRetries; attempt++)
					{
						if (attempt > 0) Thread.Sleep(1000);
						int statusCode;
						string errorMsg;
						JObj resp = CallV2WithAuth("POST", "/v2/fight/end", json, out statusCode, out errorMsg);
						if (statusCode == 200 && resp != null)
						{
							long rBefore = resp.Long("ratingBefore", 0);
							long rAfter = resp.Long("ratingAfter", 0);
							Log.Write("online: v2 fight end vs " + defender + " win=" + win + " kos=" + kos + " damage=" + totalDamage + " rating " + rBefore + " -> " + rAfter);
							return;
						}
						if (statusCode >= 400 && statusCode < 500)
						{
							Log.Write("online: /v2/fight/end error: " + (errorMsg ?? ("HTTP " + statusCode)));
							return;
						}
						if (attempt == maxRetries)
						{
							Log.Write("online: /v2/fight/end failed after retries: " + (errorMsg ?? ("HTTP " + statusCode)));
						}
					}
				}
				catch (Exception e)
				{
					Log.Write("online: /v2/fight/end exception: " + e.Message);
				}
			});
		}

		private static object ClearAttackers(Ctx c, Func<Ctx, object> h)
		{
			if (UpdateRequired) return h(c);
			object r = h(c);
			try
			{
				string def = currentDefender;
				if (string.IsNullOrEmpty(def) && c != null && c.P != null)
				{
					def = c.P.Str("challengeId", "");
					if (string.IsNullOrEmpty(def)) def = c.P.Str("defender", "");
				}
				if (!string.IsNullOrEmpty(def))
				{
					FightState fight;
					lock (fightGate)
					{
						fights.TryGetValue(def, out fight);
						currentDefender = null;
						fights.Remove(def);
					}
					if (fight != null)
					{
						EndFight(fight);
					}
				}
			}
			catch (Exception e) { Log.Write("online: clearAttackers error: " + e.Message); }
			return r;
		}

		private static readonly object vsGate = new object();
		private static readonly HashSet<int> reportedVsMatches = new HashSet<int>();
		private static bool loggedVsArbitrateKeys;

		private static object ArbitrateRound(Ctx c, Func<Ctx, object> h)
		{
			if (UpdateRequired) return h(c);
			JObj info = c.P.Obj("ArbitrateInfo");
			JObj ch = info == null ? null : info.Obj("challenge");
			string defender = ch == null ? "" : ch.Str("challengeId", "");
			bool real = IsReal(defender);
			object r = h(c);

			if (info != null && info.Int("origin", 0) == 3)
			{
				try
				{
					HandleVsResult(info);
				}
				catch (Exception e)
				{
					Log.Write("online: vs arbitrate handling failed: " + e.Message);
				}
				return r;
			}

			if (!real || c.ErrorCode != 0) return r;
			try
			{
				int mr = info.Int("matchResult", 0);
				bool win = mr == 0; // same rule the offline server uses (0 win, 1 loss)
				JObj hp = info.Obj("health") ?? new JObj();
				long dmg = Math.Max(0L, hp.Long("opponentInitialHp", 0) - Math.Max(0L, hp.Long("opponentCurrentHp", 0)));

				FightState fight = EnsureFightStarted(defender);
				if (fight != null && !fight.UseV1 && fight.FightId == 0 && !fight.StartFailed)
				{
					fight.StartEvent.WaitOne(2000);
				}

				bool useV2 = false;
				lock (fightGate)
				{
					if (fight != null && fight.FightId > 0 && !fight.UseV1)
					{
						useV2 = true;
						if (!fight.Ended)
						{
							fight.Rounds++;
							if (win) fight.Kos++;
							else fight.Losses++;
							fight.TotalDamage += dmg;
						}
					}
					else if (fight != null)
					{
						fight.UseV1 = true;
					}
				}

				if (useV2)
				{
					if (fight.IsDecided())
					{
						EndFight(fight);
					}
				}
				else
				{
					JObj body = Auth();
					if (body != null)
					{
						body.Set("defender", defender).Set("win", win).Set("damage", dmg);
						Log.Write("online: result vs " + defender + " win=" + win + " damage=" + dmg);
						Background("/v1/result", Json.Write(body));
					}
				}
			}
			catch (Exception e) { Log.Write("online: result report failed: " + e.Message); }
			return r;
		}

		private static void HandleVsResult(JObj info)
		{
			if (UpdateRequired) return;
			try
			{
				string matchFile = Path.Combine(Server.DataDir, "vs_match.txt");
				if (!File.Exists(matchFile)) return;

				string text = File.ReadAllText(matchFile).Trim();
				int matchId;
				if (!int.TryParse(text, out matchId) || matchId <= 0) return;

				DateTime lastWrite = File.GetLastWriteTimeUtc(matchFile);
				if (DateTime.UtcNow - lastWrite > TimeSpan.FromMinutes(30)) return;

				lock (vsGate)
				{
					if (reportedVsMatches.Contains(matchId)) return;
					reportedVsMatches.Add(matchId);
				}

				int mr = info.Int("matchResult", 1);
				bool won = (mr == 0);

				JObj hp = info.Obj("health");
				if (hp == null || !hp.Has("playerCurrentHp") || !hp.Has("opponentCurrentHp") || !info.Has("matchResult"))
				{
					if (!loggedVsArbitrateKeys)
					{
						loggedVsArbitrateKeys = true;
						List<string> keys = new List<string>();
						if (info.Keys != null)
						{
							foreach (string k in info.Keys)
							{
								keys.Add(k);
							}
						}
						Log.Write("online: vs ArbitrateInfo keys: " + string.Join(", ", keys.ToArray()));
					}
				}

				int myHp = 0;
				int oppHp = 0;
				if (hp != null)
				{
					myHp = (int)Math.Max(0L, Math.Min(100000L, hp.Long("playerCurrentHp", 0)));
					oppHp = (int)Math.Max(0L, Math.Min(100000L, hp.Long("opponentCurrentHp", 0)));
				}

				int roundsWon = -1;
				int roundsLost = -1;
				if (info.Has("roundsWon") && info.Has("roundsLost"))
				{
					roundsWon = info.Int("roundsWon", -1);
					roundsLost = info.Int("roundsLost", -1);
				}
				else if (info.Has("playerRoundsWon") && info.Has("opponentRoundsWon"))
				{
					roundsWon = info.Int("playerRoundsWon", -1);
					roundsLost = info.Int("opponentRoundsWon", -1);
				}
				else if (info.Has("rounds_won") && info.Has("rounds_lost"))
				{
					roundsWon = info.Int("rounds_won", -1);
					roundsLost = info.Int("rounds_lost", -1);
				}

				if (roundsWon < 0 || roundsLost < 0)
				{
					roundsWon = won ? 2 : 0;
					roundsLost = won ? 0 : 2;
				}

				string tok = GetV2Token();
				if (string.IsNullOrEmpty(tok))
				{
					Log.Write("online: vs result match=" + matchId + " won=" + (won ? "true" : "false") + " -> no v2 token");
					return;
				}

				ThreadPool.QueueUserWorkItem(_ => RunVsReport(matchId, won, myHp, oppHp, roundsWon, roundsLost, matchFile));
			}
			catch (Exception e)
			{
				Log.Write("online: vs result handling exception: " + e.Message);
			}
		}

		private static void RunVsReport(int matchId, bool won, int myHp, int oppHp, int roundsWon, int roundsLost, string matchFile)
		{
			try
			{
				string idem = Guid.NewGuid().ToString("N");
				JObj body = new JObj();
				body.Set("match_id", matchId);
				body.Set("won", won);
				body.Set("my_hp", myHp);
				body.Set("opp_hp", oppHp);
				body.Set("rounds_won", roundsWon);
				body.Set("rounds_lost", roundsLost);
				body.Set("idem", idem);
				string json = Json.Write(body);

				int statusCode = 0;
				string errorMsg = null;
				JObj resp = null;

				for (int attempt = 0; attempt < 3; attempt++)
				{
					resp = CallV2WithAuth("POST", "/v2/vs/result", json, out statusCode, out errorMsg);
					if (statusCode > 0)
					{
						break;
					}
					if (attempt < 2)
					{
						Thread.Sleep(1000);
					}
				}

				string wonStr = won ? "true" : "false";

				if (statusCode == 200 && resp != null)
				{
					string status = resp.Str("status", "ok");
					Log.Write("online: vs result match=" + matchId + " won=" + wonStr + " -> " + status);
					TryDeleteVsMatchFile(matchFile, matchId);
				}
				else if (statusCode >= 400 && statusCode < 500)
				{
					string err = !string.IsNullOrEmpty(errorMsg) ? errorMsg : ("HTTP " + statusCode);
					Log.Write("online: vs result match=" + matchId + " won=" + wonStr + " -> " + err);
					TryDeleteVsMatchFile(matchFile, matchId);
				}
				else
				{
					string err = statusCode > 0 ? (!string.IsNullOrEmpty(errorMsg) ? errorMsg : ("HTTP " + statusCode)) : (errorMsg ?? "network error");
					Log.Write("online: vs result match=" + matchId + " won=" + wonStr + " -> " + err);
				}
			}
			catch (Exception e)
			{
				Log.Write("online: vs report error: " + e.Message);
			}
		}

		private static void TryDeleteVsMatchFile(string matchFile, int matchId)
		{
			try
			{
				if (File.Exists(matchFile))
				{
					string cur = File.ReadAllText(matchFile).Trim();
					int curId;
					if (int.TryParse(cur, out curId) && curId == matchId)
					{
						File.Delete(matchFile);
					}
				}
			}
			catch (Exception) { }
		}

		// ---- Fighter AI -------------------------------------------------------------

		private static void PushAi(Ctx c)
		{
			if (UpdateRequired) return;
			try
			{
				string fid = c.P.Str("fighterId", "");
				string ai = c.P.Str("fighterAi", "");
				if (fid.Length == 0 || ai.Length == 0 || ai.Length >= 1000000) return;
				JObj body = Auth();
				if (body == null) return;
				body.Set("fighterId", fid).Set("fighterAi", ai);
				Background("/v1/ai/put", Json.Write(body));
			}
			catch (Exception e) { Log.Write("online: AI upload failed: " + e.Message); }
		}

		private static object AiDownload(Ctx c, Func<Ctx, object> h)
		{
			if (UpdateRequired) return h(c);
			string fid = c.P.Str("fighterId", "");
			string owner = OwnerOf(fid);
			if (owner == null) return h(c);
			Log.Write("online: AI download " + fid + " from " + owner);
			try { EnsureFightStarted(owner); }
			catch (Exception e) { Log.Write("online: fight start enqueue failed: " + e.Message); }
			try
			{
				JObj body = Auth();
				if (body != null)
				{
					body.Set("owner", owner).Set("fighterId", fid);
					JObj got = Post("/v1/ai/get", Json.Write(body));
					string ai = got == null ? "" : got.Str("fighterAi", "");
					if (ai.Length > 0) return new JObj().Set("fighterAi", ai).Set("fighterHash", "");
					Log.Write("online: no AI on server for " + fid + ", using local");
				}
			}
			catch (Exception e) { Log.Write("online: AI download failed: " + e.Message); }
			return h(c);
		}

		// ---- Leaderboards -----------------------------------------------------------

		private static object Board(Ctx c, Func<Ctx, object> h, bool around)
		{
			if (UpdateRequired) return h(c);
			object r = h(c);
			JObj res = r as JObj;
			if (res == null) return r;
			try
			{
				JObj body = Auth();
				if (body == null) return r;
				body.Set("statName", c.P.Str("statName", ""))
					.Set("start", c.P.Int("startPosition", 0))
					.Set("max", c.P.Int("maxResultsCount", 100))
					.Set("around", around);
				JObj got = Post("/v1/leaderboard", Json.Write(body));
				List<object> board = got == null ? null : got.Arr("Leaderboard");
				if (board != null) res["Leaderboard"] = board;
			}
			catch (Exception e) { Log.Write("online: leaderboard fell back to offline: " + e.Message); }
			return r;
		}

		// ---- Tutorial -----------------------------------------------------------------

		// Every tutorial flag the game keeps (name|id[|propertyPath]), copied from a real save.
		private static readonly string[] TutorialVars =
		{
			"FirstGachaTutorialComplete|7ee2022c-e381-49bc-8dee-102da00b4a13",
			"FirstInGameTutorialComplete|f66cb5ad-cfa4-4c49-9c0f-d90c7cc5d986",
			"SecondGachaTutorialComplete|221ca0e7-843e-4b7b-b272-a986cb7d341c",
			"SecondInGameTutorialComplete|a5969bad-2950-4ad8-8b89-49eb96ccebb0",
			"WelcomeScreenComplete|d4da42a8-2aa9-4fd5-b9da-54938e8549ed",
			"StoryModeTutorialComplete|99026fad-db60-4080-ba8d-d33b10bfc846",
			"DojoChallengeTutorialComplete|16733c21-5d0c-4ace-9124-5f46d4d82e20",
			"StoreTutorialComplete|26a9dc5c-1772-4346-92e7-1bc55143b5da",
			"FighterTutorialComplete|a9174d05-c9f6-4c74-baeb-8842b93a4b6b",
			"ConsumableTutorialComplete|8e4f3ac3-7f4d-4a69-87a5-900224598209",
			"FinalWazaTutorialComplete|ca4b5856-d3a1-4741-8a1b-20b708027c09",
			"AdvancedWazaTutorialComplete|99ddb2c1-6a42-4410-aa14-adc7f5d4e356",
			"CraftingTutorialComplete|d3db98bc-978d-4b27-84f6-ea8069509f8b",
			"GameCompletionComplete|e055c2e3-41b7-4ba6-9fe2-8e5036149113",
			"DojoAttackTutorialComplete|3c5eb7c1-2da2-4275-a1e9-549c29b78b31",
			"DojoDefenseTutorialComplete|3d627eb1-2d6a-4bbd-bce6-0876d84a58dd",
			"DojoVaultTutorialComplete|fc060e36-f1e8-4375-9963-7e9db847c85d",
			"EventsUnlockedComplete|3e3b3428-5c98-48ba-9f46-20d1513b826d",
			"DojoUnlockedComplete|641d06e4-2e8d-424d-9ccc-8152224bac73",
			"ReviveTutorialComplete|ce90b27a-8466-4ce4-bdbe-2995bd2d02df",
			"DojoCalloutComplete|f11a2ed0-e867-4263-aa2c-71bfd09cf618",
			"SentCompletedInGameAndGacha|cec1ff78-f195-4f7c-93e4-7a75aab8020b|Bandai.GameSystem.Services.TutorialService.SentCompletedInGameAndGacha",
			"RodeoIntroCinematicComplete|9c865d0f-28b5-4bb5-8cb7-9e81ce404f89",
			"GoToMainMenuOnTutorialComplete|65340302-bf65-4add-9268-6c42d991c0c9",
			"NewFighterUnlockComplete|07a1124e-1db3-4e16-b441-194338c19fd5",
			"BountiesTutorialComplete|5a45c7db-ba8e-4cd8-a798-576934c49aef",
			"LocalVsTutorialComplete|321215c8-e1e3-40be-8ed6-2700ad104670",
			"KOModeTutorialComplete|da7b6083-4333-459d-b62a-ce444e1c0a19",
			"AwakeningTutorialComplete|a39bee47-3fad-48a8-b539-d533a37278d0",
			"RuneTutorialComplete|8650d30b-bbce-4df6-bd14-8ca1a79b7ad5",
			"AutoplayTutorialComplete|440aaebd-4f63-4291-84b3-1e04c1247276",
			"LocalVSUnlockComplete|e9929d84-f271-4dbf-be7e-e97da545a90b",
		};

		private const string BoolVarType = "NodeCanvas.Framework.Variable`1[[System.Boolean, mscorlib, Version=2.0.0.0, Culture=neutral, PublicKeyToken=b77a5c561934e089]]";

		// Reports every tutorial as done, so new and existing players go straight to the main menu.
		// GameCompletionComplete and the property-bound SentCompletedInGameAndGacha keep their own value.
		// The deck builder only SWAPS cards into existing slots (DeckBuilderSingleDeckView.CardFromInventory
		// loops over ActiveDeck.Cards), and the client sends a new deck with no cards, so an empty deck can
		// never be filled. Start a new deck as a copy of the fighter's active deck (9 cards) instead.
		private static Ctx FillNewDeck(Ctx c)
		{
			try
			{
				JObj deck = Json.TryParse(c.P.Str("Deck")) as JObj;
				if (deck == null) return c;
				List<object> cards = deck.Arr("cards");
				if (cards != null && cards.Count > 0) return c;
				List<object> decks = Game.CharDecks(deck.Str("fighter"));
				JObj src = null;
				foreach (object o in decks)
				{
					JObj d = o as JObj;
					if (d == null) continue;
					if (src == null || d.Bool("active")) src = d;
				}
				if (src == null) return c;
				deck["cards"] = new List<object>(src.ArrOrNew("cards"));
				c.P["Deck"] = Json.Write(deck);
				Log.Write("addDeck: new deck starts with " + src.ArrOrNew("cards").Count + " cards of deck " + src.Int("id"));
			}
			catch (Exception e)
			{
				Log.Write("addDeck fill failed: " + e.Message);
			}
			return c;
		}

		// A deck must hold DeckSize cards from its fighter's own card pool (Game.Pool(family)): DeckSnapshots
		// hides every other id, and the deck builder only swaps cards into existing slots, so a deck with
		// fewer cards can't be completed and an empty one can't be edited at all. Empty decks came from
		// addDeck before FillNewDeck; short decks and cards of another fighter came from save edits.
		// Drop ids that are not in the fighter's pool, top each deck up to DeckSize with cards it doesn't
		// hold yet (first from the fighter's first full deck, else its active deck, then the rest of the
		// pool) and keep exactly one deck active. Repeated cards in a full deck are left as they are.
		private const int DeckSize = 9;

		private static void RepairDecks()
		{
			try
			{
				foreach (KeyValuePair<string, object> kv in State.Decks)
				{
					List<object> decks = kv.Value as List<object>;
					if (decks == null || decks.Count == 0 || Game.Char(kv.Key) == null) continue;
					JObj pool = Game.Pool(Game.FamilyOfChar(kv.Key));
					// unknown fighter type (family lookup fails -> empty pool): never touch its decks
					if (pool.Count < DeckSize) continue;
					foreach (object o in decks)
					{
						JObj d = o as JObj;
						if (d == null) continue;
						List<object> cards = d.ArrOrNew("cards");
						List<object> kept = new List<object>();
						foreach (object c in cards)
						{
							string id = c as string;
							if (id != null && pool.Has(id)) kept.Add(id);
						}
						if (kept.Count != cards.Count)
						{
							d["cards"] = kept;
							Log.Write("deck repair: deck " + d.Int("id") + " of " + kv.Key + " dropped " + (cards.Count - kept.Count) + " cards of another fighter");
						}
					}
					JObj full = null, active = null;
					foreach (object o in decks)
					{
						JObj d = o as JObj;
						if (d == null) continue;
						if (full == null && d.ArrOrNew("cards").Count >= DeckSize) full = d;
						if (active == null && d.Bool("active")) active = d;
					}
					if (full == null) full = active;
					List<object> spare = new List<object>();
					if (full != null) spare.AddRange(full.ArrOrNew("cards"));
					foreach (KeyValuePair<string, object> p in pool) if (!spare.Contains(p.Key)) spare.Add(p.Key);
					bool seenActive = false;
					foreach (object o in decks)
					{
						JObj d = o as JObj;
						if (d == null) continue;
						List<object> cards = d.ArrOrNew("cards");
						int before = cards.Count;
						foreach (object id in spare)
						{
							if (cards.Count >= DeckSize) break;
							if (!cards.Contains(id)) cards.Add(id);
						}
						if (cards.Count != before)
						{
							d["cards"] = cards;
							Log.Write("deck repair: deck " + d.Int("id") + " of " + kv.Key + " filled from " + before + " to " + cards.Count + " cards");
						}
						if (d.Bool("active"))
						{
							if (seenActive) d["active"] = false;
							seenActive = true;
						}
					}
					if (!seenActive) ((JObj)decks[0])["active"] = true;
				}
			}
			catch (Exception e)
			{
				Log.Write("deck repair failed: " + e.Message);
			}
		}

		private static object SkipTutorial(object r)
		{
			try
			{
				JObj state = r as JObj;
				if (state == null) return r;
				JObj vars = state.ObjOrNew("_variables");
				foreach (string line in TutorialVars)
				{
					string[] p = line.Split('|');
					JObj v = vars.Obj(p[0]);
					if (v == null)
					{
						v = new JObj();
						if (p.Length > 2) v.Set("_propertyPath", p[2]);
						v.Set("_name", p[0]).Set("_id", p[1]).Set("$type", BoolVarType);
						vars[p[0]] = v;
					}
					if (p.Length > 2 || p[0] == "GameCompletionComplete") continue;
					v["_value"] = true;
				}
			}
			catch (Exception e) { Log.Write("online: tutorial skip failed: " + e.Message); }
			return r;
		}

		// ---- Plumbing -----------------------------------------------------------------

		private static string FirstCandidate()
		{
			List<object> cands = State.Section("dojo").Arr("candidates");
			if (cands == null || cands.Count == 0) return "";
			JObj f = cands[0] as JObj;
			return f == null ? "" : f.Str("playerid", "");
		}

		// Returns {playerId, token} for a request body, registering on first use. Null when offline.
		private static JObj Auth()
		{
			string pid;
			string file = Path.Combine(Server.DataDir, "online.json");
			lock (gate)
			{
				// The token belongs to the player, not the address, so a new server address keeps it.
				JObj saved = File.Exists(file) ? Json.ParseObj(File.ReadAllText(file)) : null;
				string savedToken = saved == null ? null : saved.Str("token", null);
				// A login hands over the account's v1 id with its token (Account.AdoptLogin). A save
				// restored from the cloud can carry another device's PlayFabId, which that token
				// does not belong to, so the login's id wins.
				string savedId = saved == null ? null : saved.Str("id", null);
				pid = string.IsNullOrEmpty(savedId) ? State.PlayFabId : savedId;
				if (string.IsNullOrEmpty(pid)) return null;
				if (token == null && !reRegister && !string.IsNullOrEmpty(savedToken))
				{
					token = savedToken;
					if (saved.Str("url", "") != Url())
						WriteOnlineJson(file, token, savedId);
				}
				if (token == null)
				{
					// A known id only re-registers with its own token, so send the saved one along.
					JObj req = new JObj().Set("playerId", pid).Set("name", PlayFab.DisplayName);
					if (!string.IsNullOrEmpty(savedToken)) req.Set("token", savedToken);
					JObj reg = Post("/v1/register", Json.Write(req));
					string t = reg == null ? null : reg.Str("token", null);
					if (string.IsNullOrEmpty(t)) return null;
					token = t;
					reRegister = false;
					WriteOnlineJson(file, t, savedId);
					Log.Write("online: registered with " + Url());
				}
			}
			return new JObj().Set("playerId", pid).Set("token", token);
		}

		// online.json = {url, token[, id]}; id only when a login gave us the account's v1 id.
		internal static void WriteOnlineJson(string file, string tok, string id)
		{
			JObj o = new JObj().Set("url", Url()).Set("token", tok);
			if (!string.IsNullOrEmpty(id)) o.Set("id", id);
			File.WriteAllText(file, Json.Write(o));
		}

		// Writes server.txt (or deletes it for a null address) and switches to it right away.
		// The token is kept: Auth reuses it whatever the address is.
		internal static void SetServer(string address)
		{
			string file = Path.Combine(Server.DataDir, "server.txt");
			lock (gate)
			{
				if (address == null) { if (File.Exists(file)) File.Delete(file); }
				else File.WriteAllText(file, address + "\n");
				url = null;
				Reached = false;
			}
			Log.Write("online: server set to " + Url());
		}

		internal static string Url()
		{
			if (url != null) return url;
			string u = DefaultUrl;
			try
			{
				string file = Path.Combine(Server.DataDir, "server.txt");
				if (File.Exists(file))
				{
					// Only the first non-empty line counts; some file managers append extra text.
					foreach (string line in File.ReadAllLines(file))
					{
						string s = line.Trim();
						if (s.Length == 0) continue;
						if ((s.StartsWith("http://") || s.StartsWith("https://")) && s.IndexOf(' ') < 0) u = s;
						break;
					}
				}
			}
			catch (Exception) { }
			url = u.TrimEnd('/');
			return url;
		}

		internal static bool IsValidHttpUrl(string u)
		{
			if (string.IsNullOrEmpty(u)) return false;
			u = u.Trim();
			return (u.StartsWith("http://", StringComparison.OrdinalIgnoreCase) ||
					u.StartsWith("https://", StringComparison.OrdinalIgnoreCase)) &&
				   u.IndexOf(' ') < 0;
		}

		private static void Background(string path, string json)
		{
			ThreadPool.QueueUserWorkItem(_ =>
			{
				try { Post(path, json); }
				catch (Exception e) { Log.Write("online: " + path + " failed: " + e.Message); }
			});
		}

		private static JObj Post(string path, string json)
		{
			HttpWebRequest req = (HttpWebRequest)WebRequest.Create(Url() + path);
			req.Method = "POST";
			req.ContentType = "application/json";
			req.Timeout = TimeoutMs;
			req.ReadWriteTimeout = TimeoutMs;
			req.Proxy = null;
			byte[] data = Encoding.UTF8.GetBytes(json);
			req.ContentLength = data.Length;
			using (Stream s = req.GetRequestStream()) s.Write(data, 0, data.Length);
			try
			{
				using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
				using (StreamReader rd = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
				{
					Reached = true;
					return Json.ParseObj(rd.ReadToEnd());
				}
			}
			catch (WebException e)
			{
				HttpWebResponse resp = e.Response as HttpWebResponse;
				if (resp == null) throw;
				Reached = true;
				using (StreamReader rd = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
				{
					string err = rd.ReadToEnd();
					Log.Write("online: " + path + " -> " + (int)resp.StatusCode + " " + err);
					// A token the server no longer knows: register again next time. The saved file is
					// kept, so a server that still knows this id gets its token back on register.
					if (resp.StatusCode == HttpStatusCode.Unauthorized)
					{
						lock (gate)
						{
							token = null;
							reRegister = true;
						}
					}
				}
				return null;
			}
		}
	}

	// A small "Server" button near startup that opens a panel to view, test, change or reset the
	// shared server address (stored in server.txt), so players don't need to reach Android/data.
	public class ServerPanel : MonoBehaviour
	{
		private const float ShowSeconds = 60f;
		private const float HoldSeconds = 2f;
		private const string HiddenKey = "TekkenServerButtonHidden";
		private static bool created;
		private static bool isOpen;
		internal static bool IsOpen { get { return isOpen; } }
		private bool hidden;
		private float holdStart = -1f;
		private float bootTime;
		private bool open;
		private string field = "";
		private string message = "";
		private volatile string testResult = "";
		private EventSystem paused;

		private string restoreCode = "";
		private volatile string openUrlPending;
		private Vector2 msgScroll;

		internal static void Ensure()
		{
			NewsPopup.Ensure();
			AccountUi.Ensure();
			if (created) return;
			created = true;
			try
			{
				GameObject go = new GameObject("TekkenServerPanel");
				DontDestroyOnLoad(go);
				go.AddComponent<ServerPanel>();
			}
			catch (Exception e) { Log.Write("online: server panel failed: " + e.Message); }
		}

		private void Awake()
		{
			bootTime = Time.realtimeSinceStartup;
			hidden = PlayerPrefs.GetInt(HiddenKey, 0) == 1;
		}

		// While the button is hidden, holding a finger on the left edge (where it used to be) opens the panel.
		private void CheckHiddenHold()
		{
			if (!hidden || open || NewsPopup.HasActivePopup) { holdStart = -1f; return; }
			float h = Screen.height;
			Vector3 m = Input.mousePosition;
			bool inside = Input.GetMouseButton(0) && m.x < h * 0.15f && m.y > h * 0.3f && m.y < h * 0.7f;
			if (!inside) { holdStart = -1f; return; }
			if (holdStart < 0f) { holdStart = Time.realtimeSinceStartup; return; }
			if (Time.realtimeSinceStartup - holdStart >= HoldSeconds)
			{
				holdStart = -1f;
				Open();
			}
		}

		private void SetHidden(bool value)
		{
			hidden = value;
			PlayerPrefs.SetInt(HiddenKey, value ? 1 : 0);
			PlayerPrefs.Save();
			message = value ? "Server button hidden. Hold the left edge of the screen for 2 seconds to open this panel again." : "Server button shown.";
		}

		private void Update()
		{
			CheckHiddenHold();
			string u = openUrlPending;
			if (u != null)
			{
				openUrlPending = null;
				try
				{
					if (Online.IsValidHttpUrl(u))
					{
						Application.OpenURL(u);
					}
					else
					{
						message = "Invalid URL (must be http or https)";
					}
				}
				catch (Exception e)
				{
					message = "Open URL failed: " + e.Message;
				}
			}
		}

		private void OnGUI()
		{
			GUI.depth = -1000;
			float h = Screen.height;
			int font = Mathf.RoundToInt(h * 0.028f);
			GUI.skin.button.fontSize = font;
			GUI.skin.label.fontSize = font;
			GUI.skin.textField.fontSize = font;
			GUI.skin.label.wordWrap = true;

			if (!open)
			{
				if (hidden || NewsPopup.HasActivePopup) return;
				float bh = h * 0.07f;
				bool hideMain = Time.realtimeSinceStartup - bootTime > ShowSeconds && Online.Reached;
				// When the full button hides after server was reached, keep a smaller button so it stays reachable.
				Rect btnRect = hideMain
					? new Rect(h * 0.01f, h * 0.45f, bh * 1.5f, bh * 0.6f)
					: new Rect(h * 0.02f, h * 0.45f, bh * 2.6f, bh);
				if (GUI.Button(btnRect, "Server")) Open();
				return;
			}

			float w = Mathf.Min(Screen.width * 0.92f, h * 1.5f);
			float ph = h * 0.88f;
			float row = h * 0.055f;
			float pad = h * 0.012f;
			Rect r = new Rect((Screen.width - w) / 2f, (h - ph) / 2f, w, ph);
			GUI.Box(new Rect(0, 0, Screen.width, h), "");
			GUI.Box(r, "");
			GUI.Box(r, "");
			float x = r.x + pad;
			float iw = w - pad * 2f;
			float y = r.y + pad;
			float bw4 = (iw - pad * 3f) / 4f;

			string playerText = Online.PlayerNo > 0 ? ("Player #" + Online.PlayerNo) : "Player: not connected";
			if (!string.IsNullOrEmpty(Online.Motd))
			{
				playerText += "  |  " + Online.Motd;
			}
			GUI.Label(new Rect(x, y, iw, row), playerText);
			y += row + pad;

			List<NewsMessage> msgs = Online.CurrentMessages;
			if (msgs != null && msgs.Count > 0)
			{
				if (msgs.Count > 2)
				{
					float maxListH = (row + pad) * 2.5f;
					float totalH = (row + pad) * msgs.Count;
					msgScroll = GUI.BeginScrollView(new Rect(x, y, iw, maxListH), msgScroll, new Rect(0, 0, iw - pad * 2f, totalH));
					float my = 0;
					for (int i = 0; i < msgs.Count; i++)
					{
						NewsMessage msg = msgs[i];
						if (msg == null) continue;
						float itemW = iw - pad * 2f;
						float showW = Mathf.Max(itemW * 0.2f, bw4);
						float titleW = itemW - showW - pad;
						GUI.Label(new Rect(0, my, titleW, row), msg.Title ?? "");
						if (GUI.Button(new Rect(titleW + pad, my, showW, row), "Show"))
						{
							Close();
							NewsPopup.ShowMessage(msg);
						}
						my += row + pad;
					}
					GUI.EndScrollView();
					y += maxListH + pad;
				}
				else
				{
					for (int i = 0; i < msgs.Count; i++)
					{
						NewsMessage msg = msgs[i];
						if (msg == null) continue;
						float showW = Mathf.Max(iw * 0.2f, bw4);
						float titleW = iw - showW - pad;
						GUI.Label(new Rect(x, y, titleW, row), msg.Title ?? "");
						if (GUI.Button(new Rect(x + titleW + pad, y, showW, row), "Show"))
						{
							Close();
							NewsPopup.ShowMessage(msg);
						}
						y += row + pad;
					}
				}
			}

			string buildText = "Build " + Online.ClientBuild;
			if (Online.UpdateAvailable)
			{
				float dlW = Mathf.Max(iw * 0.55f, bw4 * 2f);
				float bW = iw - dlW - pad;
				GUI.Label(new Rect(x, y, bW, row), buildText);
				if (GUI.Button(new Rect(x + bW + pad, y, dlW, row), "Update available: Download"))
				{
					if (!string.IsNullOrEmpty(Online.UpdateUrl))
					{
						openUrlPending = Online.UpdateUrl;
					}
				}
			}
			else
			{
				GUI.Label(new Rect(x, y, iw, row), buildText);
			}
			y += row + pad;

			GUI.Label(new Rect(x, y, iw, row), Online.GetPatchStatusText());
			y += row + pad;

			GUI.Label(new Rect(x, y, iw, row), "Shared server address (empty or Reset = built-in)");
			y += row;

			field = GUI.TextField(new Rect(x, y, iw, row), field);
			y += row + pad;

			if (GUI.Button(new Rect(x, y, bw4, row), "Save")) Save();
			if (GUI.Button(new Rect(x + (bw4 + pad), y, bw4, row), "Test")) Test(field.Trim());
			if (GUI.Button(new Rect(x + (bw4 + pad) * 2f, y, bw4, row), "Reset")) Reset();
			if (GUI.Button(new Rect(x + (bw4 + pad) * 3f, y, bw4, row), "Close")) Close();
			y += row + pad;

			float halfW_hide = (iw - pad) / 2f;
			if (GUI.Button(new Rect(x, y, halfW_hide, row), hidden ? "Show Server button" : "Hide Server button"))
			{
				SetHidden(!hidden);
			}
			if (GUI.Button(new Rect(x + halfW_hide + pad, y, halfW_hide, row), "Co-op"))
			{
				CoopPanel.OpenLobby();
			}
			y += row + pad;

			string currentLine = "Current: " + Online.Url();
			string t = testResult;
			if (t.Length > 0) currentLine += "  |  Test: " + t;
			GUI.Label(new Rect(x, y, iw, row), currentLine);
			y += row + pad;

			if (Online.ShowRecoveryCode)
			{
				float hideW = bw4;
				float recW = iw - hideW - pad;
				GUI.Label(new Rect(x, y, recW, row), "Recovery code: " + Online.DisplayedRecoveryCode + " - write it down");
				if (GUI.Button(new Rect(x + recW + pad, y, hideW, row), "Hide"))
				{
					Online.ShowRecoveryCode = false;
				}
				y += row + pad;

				if (GUI.Button(new Rect(x, y, iw, row), "Fight history"))
				{
					OpenFightHistory();
				}
				y += row + pad;
			}
			else
			{
				float halfW = (iw - pad) / 2f;
				if (GUI.Button(new Rect(x, y, halfW, row), "Show recovery code"))
				{
					ShowRecoveryCode();
				}
				if (GUI.Button(new Rect(x + halfW + pad, y, halfW, row), "Fight history"))
				{
					OpenFightHistory();
				}
				y += row + pad;
			}

			float btnRestoreW = Mathf.Max(iw * 0.35f, bw4);
			float txtRestoreW = iw - btnRestoreW - pad;
			restoreCode = GUI.TextField(new Rect(x, y, txtRestoreW, row), restoreCode);
			if (GUI.Button(new Rect(x + txtRestoreW + pad, y, btnRestoreW, row), "Restore account"))
			{
				DoRestore();
			}
			y += row + pad;

			if (!string.IsNullOrEmpty(message))
			{
				GUI.Label(new Rect(x, y, iw, r.yMax - y - pad), message);
			}
		}

		private void Open()
		{
			open = true;
			isOpen = true;
			field = Online.Url();
			message = "";
			testResult = "";
			// IMGUI doesn't stop touches reaching the game's own UI, so pause it while the panel is open.
			paused = EventSystem.current;
			if (paused != null) paused.enabled = false;
			ThreadPool.QueueUserWorkItem(_ => Online.RefreshMe());
			ThreadPool.QueueUserWorkItem(_ => Online.FetchNews());
			if (Online.UpdateRequired)
			{
				NewsPopup.EnqueueUpdateRequired(Online.UpdateText, Online.UpdateUrl);
			}
		}

		private void Close()
		{
			open = false;
			isOpen = false;
			if (paused != null && !NewsPopup.HasActivePopup)
			{
				paused.enabled = true;
				paused = null;
			}
			else
			{
				paused = null;
			}
		}

		private static bool Valid(string u)
		{
			return (u.StartsWith("http://") || u.StartsWith("https://")) && u.Length > 10 && u.IndexOf(' ') < 0;
		}

		private void Save()
		{
			string u = field.Trim().TrimEnd('/');
			if (u.Length == 0) { Reset(); return; }
			if (!Valid(u)) { message = "Must start with http:// or https://"; return; }
			try
			{
				Online.SetServer(u);
				message = "Saved.";
				Test(u);
			}
			catch (Exception e) { message = "Save failed: " + e.Message; }
		}

		private void Reset()
		{
			try
			{
				Online.SetServer(null);
				field = Online.Url();
				message = "Back to the built-in server.";
				Test(field);
			}
			catch (Exception e) { message = "Reset failed: " + e.Message; }
		}

		private void Test(string u)
		{
			u = u.TrimEnd('/');
			if (!Valid(u)) { testResult = "not a valid address"; return; }
			testResult = "testing...";
			ThreadPool.QueueUserWorkItem(_ =>
			{
				try
				{
					HttpWebRequest req = (HttpWebRequest)WebRequest.Create(u + "/v1/health");
					req.Timeout = 5000;
					req.ReadWriteTimeout = 5000;
					req.Proxy = null;
					using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse())
					using (StreamReader rd = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
					{
						JObj o = Json.ParseObj(rd.ReadToEnd());
						testResult = o != null && o.Bool("ok", false) ? "OK" : "answered, but not a Tekken server";
					}
				}
				catch (Exception e) { testResult = e.Message; }
			});
		}

		private void ShowRecoveryCode()
		{
			string recFile = Path.Combine(Server.DataDir, "recovery.txt");
			if (File.Exists(recFile))
			{
				try
				{
					string c = File.ReadAllText(recFile).Trim();
					if (c.Length > 0)
					{
						Online.DisplayedRecoveryCode = c;
						Online.ShowRecoveryCode = true;
						message = "";
						return;
					}
					message = "recovery.txt is empty";
				}
				catch (Exception e)
				{
					message = "Error reading recovery.txt: " + e.Message;
				}
			}
			else
			{
				message = "No recovery code saved in recovery.txt";
			}
		}

		private void OpenFightHistory()
		{
			string tok = Online.GetV2Token();
			if (string.IsNullOrEmpty(tok))
			{
				message = "Not connected";
				return;
			}
			message = "Opening fight history...";
			ThreadPool.QueueUserWorkItem(_ =>
			{
				int statusCode;
				string err;
				JObj resp = Online.CallV2WithAuth("POST", "/v2/history/token", "{}", out statusCode, out err);
				if (resp != null && resp.Bool("ok", false))
				{
					string pageTok = resp.Str("token", null);
					if (!string.IsNullOrEmpty(pageTok))
					{
						openUrlPending = Online.Url() + "/history?t=" + pageTok;
						message = "";
						return;
					}
				}
				message = "Fight history failed: " + (err ?? "unknown error");
			});
		}

		private void DoRestore()
		{
			string code = restoreCode.Trim();
			if (code.Length == 0)
			{
				message = "Enter recovery code in field";
				return;
			}
			message = "Restoring account...";
			ThreadPool.QueueUserWorkItem(_ =>
			{
				string err;
				bool ok = Online.Restore(code, out err);
				if (ok)
				{
					message = "Account restored! Player #" + Online.PlayerNo;
					restoreCode = "";
				}
				else
				{
					message = "Restore failed: " + (string.IsNullOrEmpty(err) ? "server error" : err);
				}
			});
		}
	}

	public class NewsPopup : MonoBehaviour
	{
		private const string SeenNewsKey = "TekkenSeenNews";
		private const int MaxSeenNews = 200;
		private const string UpdateNagKey = "TekkenUpdateNag";
		private const string PatchPopupKey = "TekkenPatchPopup";

		internal class PopupItem
		{
			public long MessageId;
			public string Title;
			public string Body;
			public string LinkUrl;
			public string LinkButtonText;
			public string PrimaryButtonText;
			public bool IsUpdateRequired;
			public bool IsUpdateAvailable;
		}

		private static bool created;
		private static readonly List<PopupItem> queue = new List<PopupItem>();
		private static PopupItem currentPopup;
		private static Vector2 bodyScroll;
		private static volatile string openUrlPending;
		private static float lastFetchTime = -1f;
		private EventSystem paused;

		internal static bool HasActivePopup
		{
			get { return currentPopup != null || queue.Count > 0; }
		}

		internal static void Ensure()
		{
			if (created) return;
			created = true;
			try
			{
				GameObject go = new GameObject("TekkenNewsPopup");
				DontDestroyOnLoad(go);
				go.AddComponent<NewsPopup>();
			}
			catch (Exception e) { Log.Write("online: news popup ensure failed: " + e.Message); }
		}

		private void Awake()
		{
			lastFetchTime = Time.realtimeSinceStartup;
			EvaluatePending();
		}

		private void Update()
		{
			string u = openUrlPending;
			if (u != null)
			{
				openUrlPending = null;
				try
				{
					if (Online.IsValidHttpUrl(u))
					{
						Application.OpenURL(u);
					}
				}
				catch (Exception e)
				{
					Log.Write("online: open url failed: " + e.Message);
				}
			}

			float now = Time.realtimeSinceStartup;
			if (lastFetchTime < 0f)
			{
				lastFetchTime = now;
			}
			else if (now - lastFetchTime >= 900f)
			{
				lastFetchTime = now;
				ThreadPool.QueueUserWorkItem(_ => Online.FetchNews());
			}

			if (Online.PendingFetchEvaluate)
			{
				Online.PendingFetchEvaluate = false;
				EvaluatePending();
			}

			long pendingPatchVer = Interlocked.Exchange(ref Online.PendingPatchPopupVersion, 0);
			if (pendingPatchVer > 0)
			{
				EnqueueDataPatch(pendingPatchVer);
			}

			bool shouldPause = (currentPopup != null || queue.Count > 0) && !ServerPanel.IsOpen && !UseNative();
			if (shouldPause)
			{
				if (paused == null)
				{
					paused = EventSystem.current;
					if (paused != null) paused.enabled = false;
				}
			}
			else
			{
				if (paused != null && !ServerPanel.IsOpen)
				{
					paused.enabled = true;
					paused = null;
				}
			}
		}

		private static bool nativeShowing;
		private static PopupItem nativeItem;

		private static bool UseNative()
		{
			try
			{
				return Bandai.Shared.Base.Singleton<Bandai.GameSystem.UI.ViewManager>.Instance != null
					&& UnityEngine.Object.FindObjectOfType<Bandai.GameSystem.UI.MainMenuController>() != null;
			}
			catch (Exception) { return false; }
		}

		private void ShowNative(PopupItem item)
		{
			if (nativeShowing && nativeItem == item) return;
			nativeShowing = true;
			nativeItem = item;
			string title = string.IsNullOrEmpty(item.Title) ? "NEWS" : item.Title.ToUpperInvariant();
			string body = item.Body ?? "";
			try
			{
				if (Online.IsValidHttpUrl(item.LinkUrl))
				{
					Bandai.GameSystem.DialogModel.ShowCustomYesNoDialog(title, body,
						(item.LinkButtonText ?? "Open link").ToUpperInvariant(),
						(item.PrimaryButtonText ?? "OK").ToUpperInvariant(),
						delegate(bool link) { nativeShowing = false; DismissCurrent(link); });
				}
				else
				{
					Bandai.GameSystem.DialogModel.ShowCustomOkDialog(title, body, (item.PrimaryButtonText ?? "OK").ToUpperInvariant(),
						delegate { nativeShowing = false; DismissCurrent(false); });
				}
			}
			catch (Exception e)
			{
				Log.Write("online: native news dialog failed: " + e.Message);
				nativeShowing = false;
				DismissCurrent(false);
			}
		}

		private void EvaluatePending()
		{
			if (Online.UpdateRequired)
			{
				EnqueueUpdateRequired(Online.UpdateText, Online.UpdateUrl);
			}
			else if (Online.UpdateAvailable)
			{
				if (ShouldNagUpdate(Online.LatestBuild))
				{
					EnqueueUpdateAvailable(Online.UpdateText, Online.UpdateUrl, Online.LatestBuild);
				}
			}

			List<NewsMessage> msgs = Online.CurrentMessages;
			if (msgs != null && msgs.Count > 0)
			{
				HashSet<long> seen = LoadSeenNews();
				for (int i = 0; i < msgs.Count; i++)
				{
					NewsMessage m = msgs[i];
					if (m == null || m.Id <= 0) continue;
					if (!seen.Contains(m.Id) && !HasMessagePopup(m.Id))
					{
						PopupItem item = new PopupItem();
						item.MessageId = m.Id;
						item.Title = m.Title;
						item.Body = m.Body;
						item.LinkUrl = m.LinkUrl;
						item.LinkButtonText = string.IsNullOrEmpty(m.LinkLabel) ? "Open link" : m.LinkLabel;
						item.PrimaryButtonText = "OK";
						queue.Add(item);
					}
				}
			}
		}

		private static bool HasMessagePopup(long id)
		{
			if (currentPopup != null && currentPopup.MessageId == id) return true;
			for (int i = 0; i < queue.Count; i++)
			{
				if (queue[i].MessageId == id) return true;
			}
			return false;
		}

		private static bool HasUpdateRequiredPopup()
		{
			if (currentPopup != null && currentPopup.IsUpdateRequired) return true;
			for (int i = 0; i < queue.Count; i++)
			{
				if (queue[i].IsUpdateRequired) return true;
			}
			return false;
		}

		private static bool HasUpdateAvailablePopup()
		{
			if (currentPopup != null && currentPopup.IsUpdateAvailable) return true;
			for (int i = 0; i < queue.Count; i++)
			{
				if (queue[i].IsUpdateAvailable) return true;
			}
			return false;
		}

		private static void EnqueueDataPatch(long version)
		{
			if (version <= 0) return;
			string seen = PlayerPrefs.GetString(PatchPopupKey, "");
			if (seen == version.ToString()) return;
			PlayerPrefs.SetString(PatchPopupKey, version.ToString());
			PlayerPrefs.Save();

			PopupItem item = new PopupItem();
			item.Title = "Game data updated";
			item.Body = "Restart the game to use the new data.";
			item.PrimaryButtonText = "OK";
			queue.Add(item);
		}

		internal static void EnqueueUpdateRequired(string text, string url)
		{
			if (HasUpdateRequiredPopup()) return;
			PopupItem item = new PopupItem();
			item.Title = "Update required";
			item.Body = !string.IsNullOrEmpty(text) ? text : (!string.IsNullOrEmpty(Online.UpdateText) ? Online.UpdateText : "A new version of the game is required to play online.");
			item.LinkUrl = !string.IsNullOrEmpty(url) ? url : Online.UpdateUrl;
			item.LinkButtonText = "Download";
			item.PrimaryButtonText = "Play offline";
			item.IsUpdateRequired = true;
			queue.Insert(0, item);
		}

		private static void EnqueueUpdateAvailable(string text, string url, int latestBuild)
		{
			if (HasUpdateAvailablePopup()) return;
			MarkUpdateNagged(latestBuild);
			PopupItem item = new PopupItem();
			item.Title = "Update available";
			item.Body = !string.IsNullOrEmpty(text) ? text : (!string.IsNullOrEmpty(Online.UpdateText) ? Online.UpdateText : "A new version of the game is available.");
			item.LinkUrl = !string.IsNullOrEmpty(url) ? url : Online.UpdateUrl;
			item.LinkButtonText = "Download";
			item.PrimaryButtonText = "Later";
			item.IsUpdateAvailable = true;
			queue.Add(item);
		}

		internal static void ShowMessage(NewsMessage msg)
		{
			if (msg == null) return;
			PopupItem item = new PopupItem();
			item.MessageId = msg.Id;
			item.Title = msg.Title;
			item.Body = msg.Body;
			item.LinkUrl = msg.LinkUrl;
			item.LinkButtonText = string.IsNullOrEmpty(msg.LinkLabel) ? "Open link" : msg.LinkLabel;
			item.PrimaryButtonText = "OK";

			if (currentPopup != null)
			{
				queue.Insert(0, currentPopup);
			}
			currentPopup = item;
			bodyScroll = Vector2.zero;
		}

		private static HashSet<long> LoadSeenNews()
		{
			HashSet<long> seen = new HashSet<long>();
			string raw = PlayerPrefs.GetString(SeenNewsKey, "");
			if (!string.IsNullOrEmpty(raw))
			{
				string[] parts = raw.Split(',');
				for (int i = 0; i < parts.Length; i++)
				{
					long id;
					if (long.TryParse(parts[i].Trim(), out id))
					{
						seen.Add(id);
					}
				}
			}
			return seen;
		}

		private static void MarkNewsSeen(long id)
		{
			if (id <= 0) return;
			string raw = PlayerPrefs.GetString(SeenNewsKey, "");
			List<string> ids = new List<string>();
			HashSet<long> set = new HashSet<long>();
			if (!string.IsNullOrEmpty(raw))
			{
				string[] parts = raw.Split(',');
				for (int i = 0; i < parts.Length; i++)
				{
					string s = parts[i].Trim();
					long val;
					if (long.TryParse(s, out val) && !set.Contains(val))
					{
						set.Add(val);
						ids.Add(s);
					}
				}
			}
			if (!set.Contains(id))
			{
				ids.Add(id.ToString());
				set.Add(id);
			}
			if (ids.Count > MaxSeenNews)
			{
				ids.RemoveRange(0, ids.Count - MaxSeenNews);
			}
			PlayerPrefs.SetString(SeenNewsKey, string.Join(",", ids.ToArray()));
			PlayerPrefs.Save();
		}

		private static bool ShouldNagUpdate(int latestBuild)
		{
			if (latestBuild <= 0) return false;
			string today = DateTime.UtcNow.ToString("yyyy-MM-dd");
			string expected = latestBuild.ToString() + ":" + today;
			string saved = PlayerPrefs.GetString(UpdateNagKey, "");
			return saved != expected;
		}

		private static void MarkUpdateNagged(int latestBuild)
		{
			if (latestBuild <= 0) return;
			string today = DateTime.UtcNow.ToString("yyyy-MM-dd");
			string val = latestBuild.ToString() + ":" + today;
			PlayerPrefs.SetString(UpdateNagKey, val);
			PlayerPrefs.Save();
		}

		private void DismissCurrent(bool clickedLink)
		{
			if (currentPopup != null)
			{
				if (clickedLink && Online.IsValidHttpUrl(currentPopup.LinkUrl))
				{
					openUrlPending = currentPopup.LinkUrl;
				}
				if (currentPopup.MessageId > 0)
				{
					MarkNewsSeen(currentPopup.MessageId);
				}
				currentPopup = null;
			}
			if (queue.Count > 0)
			{
				currentPopup = queue[0];
				queue.RemoveAt(0);
				bodyScroll = Vector2.zero;
			}
			else
			{
				if (paused != null && !ServerPanel.IsOpen)
				{
					paused.enabled = true;
					paused = null;
				}
			}
		}

		private void OnGUI()
		{
			if (ServerPanel.IsOpen) return;

			if (currentPopup == null)
			{
				if (queue.Count > 0)
				{
					currentPopup = queue[0];
					queue.RemoveAt(0);
					bodyScroll = Vector2.zero;
				}
				else
				{
					return;
				}
			}

			// Once the game's own dialogs exist (menus loaded), show news in them instead of IMGUI.
			if (UseNative())
			{
				ShowNative(currentPopup);
				return;
			}

			GUI.depth = -1100;
			float h = Screen.height;
			int font = Mathf.RoundToInt(h * 0.028f);
			GUI.skin.button.fontSize = font;
			GUI.skin.label.fontSize = font;
			GUI.skin.textField.fontSize = font;
			GUI.skin.label.wordWrap = true;

			float w = Mathf.Min(Screen.width * 0.85f, h * 1.25f);
			float ph = Mathf.Min(h * 0.72f, w * 0.7f);
			float pad = h * 0.02f;
			float row = h * 0.065f;
			Rect r = new Rect((Screen.width - w) / 2f, (h - ph) / 2f, w, ph);

			// Fullscreen backdrop to catch touches and dim background
			GUI.Box(new Rect(0, 0, Screen.width, h), "");
			GUI.Box(r, "");
			GUI.Box(r, "");

			float x = r.x + pad;
			float iw = w - pad * 2f;
			float y = r.y + pad;

			// Title
			GUI.Label(new Rect(x, y, iw, row), currentPopup.Title ?? "");
			y += row + pad;

			// Bottom buttons position
			float btnY = r.yMax - row - pad;
			float bodyH = btnY - y - pad;

			// Word-wrapped body
			string bodyText = currentPopup.Body ?? "";
			float neededH = GUI.skin.label.CalcHeight(new GUIContent(bodyText), iw);
			if (neededH > bodyH)
			{
				bodyScroll = GUI.BeginScrollView(new Rect(x, y, iw, bodyH), bodyScroll, new Rect(0, 0, iw - pad * 1.5f, neededH));
				GUI.Label(new Rect(0, 0, iw - pad * 1.5f, neededH), bodyText);
				GUI.EndScrollView();
			}
			else
			{
				GUI.Label(new Rect(x, y, iw, bodyH), bodyText);
			}

			// Buttons
			bool hasLink = !string.IsNullOrEmpty(currentPopup.LinkUrl) && Online.IsValidHttpUrl(currentPopup.LinkUrl);
			if (hasLink)
			{
				float bw = (iw - pad) / 2f;
				string linkLabel = !string.IsNullOrEmpty(currentPopup.LinkButtonText) ? currentPopup.LinkButtonText : "Open link";
				if (GUI.Button(new Rect(x, btnY, bw, row), linkLabel))
				{
					DismissCurrent(true);
					// DismissCurrent clears currentPopup, so stop drawing this frame.
					return;
				}
				string primaryLabel = !string.IsNullOrEmpty(currentPopup.PrimaryButtonText) ? currentPopup.PrimaryButtonText : "OK";
				if (GUI.Button(new Rect(x + bw + pad, btnY, bw, row), primaryLabel))
				{
					DismissCurrent(false);
					return;
				}
			}
			else
			{
				float bw = Mathf.Min(iw * 0.45f, row * 4f);
				float bx = r.x + (w - bw) / 2f;
				string primaryLabel = !string.IsNullOrEmpty(currentPopup.PrimaryButtonText) ? currentPopup.PrimaryButtonText : "OK";
				if (GUI.Button(new Rect(bx, btnY, bw, row), primaryLabel))
				{
					DismissCurrent(false);
					return;
				}
			}
		}
	}
}
