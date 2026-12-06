// Password accounts on top of the device login (server: /v2/account/*).
// All calls block (network) and must run on a worker thread; results go back to the UI thread
// through AccountUi.Post. C# 5 only.
using System;
using System.IO;

namespace TekkenOffline
{
	public static partial class Online
	{
		internal static string LoginName;      // null until /v2/me says the account has a login
		internal static bool LoginKnown;       // /v2/me answered at least once
		internal static bool SignedOut;        // server: this phone was signed out (other phone or log out)

		private static JObj AccountPost(string path, JObj body, bool withAuth, out int status, out string err)
		{
			body.Set("device", GetOrComputeDeviceId() ?? "");
			string tok = withAuth ? GetV2Token() : null;
			return Request("POST", path, Json.Write(body), tok, out status, out err);
		}

		// Store everything a login hands us: v2 session, v1 identity (Dojo calls), player number.
		private static void AdoptLogin(JObj resp)
		{
			lock (gate)
			{
				v2Token = resp.Str("token", null);
				long pno = resp.Long("player_no", 0);
				if (pno > 0) PlayerNo = pno;
				LoginName = resp.Str("name", null);
				LoginKnown = true;
				SignedOut = false;
				try { File.WriteAllText(Path.Combine(Server.DataDir, "token.txt"), v2Token); }
				catch (Exception e) { Log.Write("online: failed to save token.txt: " + e.Message); }
				string v1Token = resp.Str("v1_token", null);
				if (!string.IsNullOrEmpty(v1Token))
				{
					token = v1Token;
					try
					{
						WriteOnlineJson(Path.Combine(Server.DataDir, "online.json"), v1Token, resp.Str("v1_id", null));
					}
					catch (Exception e) { Log.Write("online: failed to save online.json: " + e.Message); }
				}
				string rec = resp.Str("recovery_code", null);
				if (!string.IsNullOrEmpty(rec)) SaveRecoveryCode(rec);
			}
		}

		private static void SaveRecoveryCode(string rec)
		{
			try { File.WriteAllText(Path.Combine(Server.DataDir, "recovery.txt"), rec); } catch (Exception) { }
			DisplayedRecoveryCode = rec;
		}

		internal static string FriendlyError(int status, string err)
		{
			if (status == 0) return "The server can't be reached. Check your connection and try again.";
			switch (err ?? "")
			{
				case "wrong name or password": return "Wrong name or password.";
				case "wrong name or code": return "Wrong name or recovery code.";
				case "name taken": return "That name is already taken.";
				case "bad name": return "Names are 3-16 letters, digits, _ or -.";
				case "weak password": return "Use at least 10 characters, and not a common password or your name.";
				case "try again later": return "Too many attempts. Please wait a few minutes.";
				case "https required": return "Secure connection failed. Please update the game.";
				case "account already has a login": return "This account already has a name and password.";
				case "banned": return "This account is banned.";
			}
			return "Something went wrong (" + (string.IsNullOrEmpty(err) ? ("HTTP " + status) : err) + ").";
		}

		// Log in with name + password. On success this phone becomes the account's only phone.
		internal static bool LoginWithPassword(string name, string password, out string err)
		{
			int st;
			JObj r = AccountPost("/v2/account/login", new JObj().Set("name", name).Set("password", password), false, out st, out err);
			if (r == null || st != 200) { err = FriendlyError(st, err); return false; }
			AdoptLogin(r);
			Log.Write("online: logged in as " + LoginName);
			return true;
		}

		// Give the current device account a name + password ("Create account" / "Secure your account").
		internal static bool ClaimAccount(string name, string password, out string err)
		{
			int st;
			JObj r = AccountPost("/v2/account/claim", new JObj().Set("name", name).Set("password", password), true, out st, out err);
			if (r == null || st != 200) { err = FriendlyError(st, err); return false; }
			LoginName = r.Str("name", name);
			LoginKnown = true;
			Log.Write("online: account secured as " + LoginName);
			return true;
		}

		internal static bool ResetPassword(string name, string code, string newPassword, out string err)
		{
			int st;
			JObj r = AccountPost("/v2/account/reset",
				new JObj().Set("name", name).Set("code", code).Set("new_password", newPassword), false, out st, out err);
			if (r == null || st != 200) { err = FriendlyError(st, err); return false; }
			AdoptLogin(r);
			return true;
		}

		internal static bool ChangePassword(string oldPassword, string newPassword, out string err)
		{
			int st;
			JObj r = AccountPost("/v2/account/password",
				new JObj().Set("old_password", oldPassword).Set("new_password", newPassword), true, out st, out err);
			if (r == null || st != 200) { err = FriendlyError(st, err); return false; }
			lock (gate)
			{
				v2Token = r.Str("token", v2Token);
				try { File.WriteAllText(Path.Combine(Server.DataDir, "token.txt"), v2Token); } catch (Exception) { }
			}
			return true;
		}

		internal static bool NewRecoveryCode(string password, out string code, out string err)
		{
			int st;
			code = null;
			JObj r = AccountPost("/v2/account/recovery-code", new JObj().Set("password", password), true, out st, out err);
			if (r == null || st != 200) { err = FriendlyError(st, err); return false; }
			code = r.Str("recovery_code", null);
			SaveRecoveryCode(code);
			return true;
		}

		internal static bool Logout(out string err)
		{
			int st;
			JObj r = AccountPost("/v2/account/logout", new JObj(), true, out st, out err);
			if (r == null || st != 200) { err = FriendlyError(st, err); return false; }
			lock (gate) { SignedOut = true; }
			DropV2Token();
			return true;
		}
	}
}
