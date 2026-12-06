// Account + cloud save UI inside the game's own Account screen (UserAccountPanelView):
//   Facebook card    -> "TEKKEN ACCOUNT" (Log in / Log out)
//   Google Play card -> "CLOUD SAVE" (Restore, info shows the sync state)
// The login form is built from clones of that screen's own InputField and green button;
// prompts and confirmations use the game's DialogModel. C# 5 only.
using System;
using System.Collections.Generic;
using System.Threading;
using Bandai.GameSystem;
using Bandai.GameSystem.UI;
using Bandai.Shared.Base;
using Bandai.Shared.Views.Components;
using UnityEngine;
using UnityEngine.UI;

namespace TekkenOffline
{
	public class AccountUi : MonoBehaviour
	{
		private const string SecurePromptKey = "TekkenSecurePromptDay";
		private static bool created;
		private static AccountUi instance;
		private static readonly Queue<Action> mainQueue = new Queue<Action>();

		private UserAccountPanelView lastView;
		private Button accountButton;   // green clone placed where the Facebook button was
		private Text accountLabel;
		private float nextCheck;
		private bool signedOutShown;
		private bool securePromptShownThisSession;

		// form
		private enum Mode { Login, Create, Reset }
		private GameObject form;
		private Mode mode;
		private InputField nameField, passField, codeField;
		private Text formTitle, formStatus, primaryLabel, switchLabel, forgotLabel;
		private Button primaryButton;
		private bool busy;

		internal static void Ensure()
		{
			if (created) return;
			created = true;
			try
			{
				GameObject go = new GameObject("TekkenAccountUi");
				DontDestroyOnLoad(go);
				go.AddComponent<AccountUi>();
			}
			catch (Exception e) { Log.Write("account ui: create failed: " + e.Message); }
		}

		internal static void Post(Action a)
		{
			lock (mainQueue) { mainQueue.Enqueue(a); }
		}

		private static void Work(Action a)
		{
			ThreadPool.QueueUserWorkItem(delegate
			{
				try { a(); }
				catch (Exception e) { Log.Write("account ui: worker error: " + e.Message); }
			});
		}

		private void Awake() { instance = this; }

		private void OnApplicationPause(bool paused)
		{
			if (paused) CloudSave.Flush();
		}

		private void Update()
		{
			while (true)
			{
				Action a = null;
				lock (mainQueue) { if (mainQueue.Count > 0) a = mainQueue.Dequeue(); }
				if (a == null) break;
				try { a(); } catch (Exception e) { Log.Write("account ui: " + e.Message); }
			}
			if (Time.realtimeSinceStartup < nextCheck) return;
			nextCheck = Time.realtimeSinceStartup + 0.5f;
			try { PatchAccountPanel(); } catch (Exception e) { Log.Write("account ui: panel patch failed: " + e.Message); }
			try { CheckPrompts(); } catch (Exception e) { Log.Write("account ui: prompt failed: " + e.Message); }
		}

		// ---- Account screen ----------------------------------------------------------

		private void PatchAccountPanel()
		{
			UserAccountPanelView view = lastView;
			if (view == null || !view.gameObject.activeInHierarchy)
			{
				view = UnityEngine.Object.FindObjectOfType<UserAccountPanelView>();
				if (view == null || !view.gameObject.activeInHierarchy) return;
			}
			bool first = view != lastView;
			lastView = view;

			// Card titles (the controller rewrites them when the panel activates, so set them every tick)
			foreach (Text t in view.GetComponentsInChildren<Text>(true))
			{
				if (t != null && t.text != null && t.text.Trim().ToUpperInvariant() == "FACEBOOK") t.text = "TEKKEN ACCOUNT";
			}
			if (view.FirstPartyTitle != null) view.FirstPartyTitle.text = "CLOUD SAVE";

			bool loggedIn = !string.IsNullOrEmpty(Online.LoginName) && !Online.SignedOut;
			if (first || accountButton == null) BuildAccountButton(view);
			if (accountLabel != null) accountLabel.text = loggedIn ? Online.LoginName : "Log in";
			if (view.FBButton != null && accountButton != null) view.FBButton.gameObject.SetActive(false);
			if (view.FirstPartyConnectLable_GP != null) { view.FirstPartyConnectLable_GP.gameObject.SetActive(true); view.FirstPartyConnectLable_GP.text = "Restore"; }
			if (view.FirstPartyConnectLable_GC != null) view.FirstPartyConnectLable_GC.gameObject.SetActive(false);
			if (view.FirstPartyConnectButton != null) view.FirstPartyConnectButton.gameObject.SetActive(true);
			if (view.FirstPartyConnectedContainer != null) view.FirstPartyConnectedContainer.SetActive(false);

			if (!first) return;
			HideIcons(view.FirstPartyConnectButton, view.FirstPartyConnectLable_GP);
			Rewire(view.FBButton, OnAccountButton);
			Rewire(view.FBInfoButton, delegate
			{
				DialogModel.ShowGenericOkDialog("TEKKEN ACCOUNT",
					"Log in with your name and password to keep your progress on the server and continue on a new phone. " +
					"Only one phone at a time can use an account.", null);
			});
			Rewire(view.FirstPartyConnectButton, OnRestoreButton);
			Rewire(view.FirstPartyInfoButton, ShowCloudInfo);
			Log.Write("account ui: account screen patched");
		}

		private void BuildAccountButton(UserAccountPanelView view)
		{
			if (view.FBButton == null || view.FirstPartyConnectButton == null) return;
			Font font = view.FBLabel != null ? view.FBLabel.font : null;
			RectTransform src = (RectTransform)view.FBButton.transform;
			GameObject g = (GameObject)UnityEngine.Object.Instantiate(view.FirstPartyConnectButton.gameObject, src.parent, false);
			g.name = "TekkenAccountButton";
			RectTransform rt = (RectTransform)g.transform;
			rt.anchorMin = src.anchorMin;
			rt.anchorMax = src.anchorMax;
			rt.pivot = src.pivot;
			rt.anchoredPosition = src.anchoredPosition;
			rt.sizeDelta = src.sizeDelta;
			rt.SetSiblingIndex(src.GetSiblingIndex());
			g.SetActive(true);
			accountButton = g.GetComponent<Button>();
			foreach (Image img in g.GetComponentsInChildren<Image>(true))
				if (img.gameObject != g && (Graphic)img != accountButton.targetGraphic && img != accountButton.image) img.enabled = false;
			Text[] texts = g.GetComponentsInChildren<Text>(false);
			if (texts.Length == 0) texts = g.GetComponentsInChildren<Text>(true);
			accountLabel = texts.Length > 0 ? texts[0] : null;
			foreach (Text t in g.GetComponentsInChildren<Text>(true)) if (t != accountLabel) t.gameObject.SetActive(false);
			if (accountLabel != null)
			{
				accountLabel.gameObject.SetActive(true);
				Stretch(accountLabel.gameObject, Vector2.zero, Vector2.one);
				accountLabel.alignment = TextAnchor.MiddleCenter;
				if (font != null && accountLabel.font == null) accountLabel.font = font;
			}
			accountButton.onClick.RemoveAllListeners();
			accountButton.onClick.AddListener(OnAccountButton);
			accountButton.interactable = true;
		}

		private static void Rewire(Button b, UnityEngine.Events.UnityAction a)
		{
			if (b == null) return;
			b.onClick.RemoveAllListeners();
			b.onClick.AddListener(a);
		}

		// The Facebook "f" and the gamepad icon sit inside the buttons: hide every image but the button's own.
		private static void HideIcons(Button b, Text keep)
		{
			if (b == null) return;
			foreach (Image img in b.GetComponentsInChildren<Image>(true))
			{
				if (img == null || img.gameObject == b.gameObject || img == b.image || (Graphic)img == b.targetGraphic) continue;
				img.enabled = false;
			}
			if (keep != null)
			{
				RectTransform rt = keep.rectTransform;
				rt.anchorMin = Vector2.zero;
				rt.anchorMax = Vector2.one;
				rt.offsetMin = Vector2.zero;
				rt.offsetMax = Vector2.zero;
				keep.alignment = TextAnchor.MiddleCenter;
			}
		}

		private void OnAccountButton()
		{
			if (string.IsNullOrEmpty(Online.LoginName) || Online.SignedOut)
			{
				OpenForm(Online.SignedOut || !string.IsNullOrEmpty(Online.LoginName) ? Mode.Login : Mode.Create);
				return;
			}
			DialogModel.ShowCustomYesNoDialog("TEKKEN ACCOUNT",
				"Logged in as " + Online.LoginName + ".\nYour progress is saved to the server.", "LOG OUT", "CLOSE",
				delegate(bool yes)
				{
					if (!yes) return;
					DialogModel.ShowCustomYesNoDialog("LOG OUT",
						"This phone keeps its progress but stops saving to your account until you log in again.",
						"LOG OUT", "CANCEL", delegate(bool really)
						{
							if (!really) return;
							Work(delegate
							{
								string err;
								bool ok = Online.Logout(out err);
								Post(delegate
								{
									if (ok) DialogModel.ShowGenericOkDialog("TEKKEN ACCOUNT", "You are logged out on this phone.", null);
									else DialogModel.ShowGenericOkDialog("TEKKEN ACCOUNT", err, null);
								});
							});
						});
				});
		}

		private void OnRestoreButton()
		{
			if (string.IsNullOrEmpty(Online.LoginName) || Online.SignedOut) { OpenForm(Mode.Login); return; }
			DialogModel.ShowCustomYesNoDialog("CLOUD SAVE",
				"Replace this phone's progress with the progress saved on the server? The game closes afterwards; open it again to continue.",
				"RESTORE", "CANCEL", delegate(bool yes)
				{
					if (yes) RestoreAndRestart("Your progress was restored.");
				});
		}

		private void ShowCloudInfo()
		{
			string who = string.IsNullOrEmpty(Online.LoginName) ? "Not logged in (device account)" : ("Account: " + Online.LoginName);
			string last = CloudSave.LastUpload == DateTime.MinValue ? "not yet this session" : CloudSave.LastUpload.ToString("HH:mm");
			DialogModel.ShowGenericOkDialog("CLOUD SAVE",
				who + "\nLast upload: " + last + "\nCloud revision: " + CloudSave.Revision +
				"\n\nYour progress uploads automatically while you play.", null);
		}

		private void RestoreAndRestart(string doneText)
		{
			Work(delegate
			{
				string err;
				bool restored = CloudSave.RestoreFromServer(out err);
				Post(delegate
				{
					if (restored)
						DialogModel.ShowGenericOkDialog("TEKKEN ACCOUNT", doneText + " The game will close now; open it again to continue.",
							delegate { DialogModel.QuitGame(); });
					else if (!string.IsNullOrEmpty(err))
						DialogModel.ShowGenericOkDialog("CLOUD SAVE", Online.FriendlyError(1, err), null);
					else
						DialogModel.ShowGenericOkDialog("CLOUD SAVE", "Your account had no cloud save yet, so this phone's progress is now saved to it.", null);
				});
			});
		}

		// ---- prompts on the home screen ------------------------------------------------

		private void CheckPrompts()
		{
			if (form != null || NewsPopup.HasActivePopup || ServerPanel.IsOpen) return;
			MainMenuController home = UnityEngine.Object.FindObjectOfType<MainMenuController>();
			if (home == null || !home.gameObject.activeInHierarchy) return;
			ViewManager vm = Singleton<ViewManager>.Instance;
			if (vm == null) return;
			List<Dialog> open = vm.GetActiveDialogs();
			if (open != null && open.Count > 0) return;

			if (Online.SignedOut && !signedOutShown)
			{
				signedOutShown = true;
				DialogModel.ShowCustomYesNoDialog("TEKKEN ACCOUNT",
					"Your account was used on another phone, so this phone was signed out. Log in to continue with your account.",
					"LOG IN", "LATER", delegate(bool yes) { if (yes) OpenForm(Mode.Login); });
				return;
			}
			if (Online.LoginKnown && string.IsNullOrEmpty(Online.LoginName) && !Online.SignedOut && !securePromptShownThisSession)
			{
				string today = DateTime.Now.ToString("yyyy-MM-dd");
				if (PlayerPrefs.GetString(SecurePromptKey, "") == today) return;
				securePromptShownThisSession = true;
				PlayerPrefs.SetString(SecurePromptKey, today);
				PlayerPrefs.Save();
				DialogModel.ShowCustomYesNoDialog("SECURE YOUR ACCOUNT",
					"Choose a name and password so your progress is saved on the server and you can continue on a new phone.",
					"SET UP", "LATER", delegate(bool yes) { if (yes) OpenForm(Mode.Create); });
			}
		}

		// ---- login / create / reset form -------------------------------------------------

		private void OpenForm(Mode m)
		{
			if (form != null && !formStyled && StyleView() != null)
			{
				// built from the home prompt before the game's Account screen existed: rebuild in its style
				UnityEngine.Object.Destroy(form);
				form = null;
			}
			if (form == null && !BuildForm()) return;
			mode = m;
			form.SetActive(true);
			form.transform.SetAsLastSibling();
			formStatus.text = "";
			passField.text = "";
			codeField.text = "";
			busy = false;
			RefreshForm();
		}

		// The cloned button keeps the game's localizer (it also sets the game's font), which writes
		// "Sign In" back when the form is shown: put our text back after it.
		private string primaryText = "";

		private void LateUpdate()
		{
			if (form != null && primaryLabel != null && form.activeInHierarchy && primaryLabel.text != primaryText)
				primaryLabel.text = primaryText;
		}

		private void RefreshForm()
		{
			codeField.gameObject.SetActive(mode == Mode.Reset);
			switch (mode)
			{
				case Mode.Login:
					formTitle.text = "LOG IN";
					primaryText = "LOG IN"; primaryLabel.text = primaryText;
					switchLabel.text = "New here? Create an account";
					SetPlaceholder(passField, "Password");
					break;
				case Mode.Create:
					formTitle.text = "CREATE ACCOUNT";
					primaryText = "CREATE"; primaryLabel.text = primaryText;
					switchLabel.text = "I already have an account";
					SetPlaceholder(passField, "Password (10+ characters)");
					break;
				default:
					formTitle.text = "RESET PASSWORD";
					primaryText = "SET PASSWORD"; primaryLabel.text = primaryText;
					switchLabel.text = "Back to log in";
					SetPlaceholder(passField, "New password (10+ characters)");
					break;
			}
			forgotLabel.gameObject.SetActive(mode == Mode.Login);
			primaryButton.interactable = !busy;
		}

		private void CloseForm()
		{
			if (form != null) form.SetActive(false);
		}

		private void Submit()
		{
			if (busy) return;
			string name = (nameField.text ?? "").Trim();
			string pw = passField.text ?? "";
			string code = (codeField.text ?? "").Trim();
			if (name.Length == 0 || pw.Length == 0 || (mode == Mode.Reset && code.Length == 0))
			{
				formStatus.text = "Please fill in every field.";
				return;
			}
			busy = true;
			formStatus.text = "Please wait...";
			RefreshForm();
			Mode m = mode;
			Work(delegate
			{
				string err = null;
				bool ok;
				if (m == Mode.Login) ok = Online.LoginWithPassword(name, pw, out err);
				else if (m == Mode.Create) ok = Online.ClaimAccount(name, pw, out err);
				else ok = Online.ResetPassword(name, code, pw, out err);
				if (ok && m == Mode.Create)
				{
					// the device account's old code was never shown: issue a fresh one now
					string rec, e2;
					Online.NewRecoveryCode(pw, out rec, out e2);
				}
				Post(delegate { AfterSubmit(m, ok, err); });
			});
		}

		private void AfterSubmit(Mode m, bool ok, string err)
		{
			busy = false;
			if (!ok)
			{
				formStatus.text = err ?? "Something went wrong.";
				RefreshForm();
				return;
			}
			CloseForm();
			if (m == Mode.Create)
			{
				string rec = Online.DisplayedRecoveryCode;
				DialogModel.ShowGenericOkDialog("ACCOUNT CREATED",
					"Your account name is " + Online.LoginName + ". Your progress now saves to the server." +
					(string.IsNullOrEmpty(rec) ? "" : ("\n\nRecovery code (write it down, it resets your password):\n" + rec)), null);
				CloudSave.Flush();
				return;
			}
			string done = m == Mode.Reset
				? "Password changed. New recovery code: " + Online.DisplayedRecoveryCode + " (write it down)."
				: "Logged in as " + Online.LoginName + ".";
			RestoreAndRestart(done);
		}

		private bool formStyled;

		// The game's Account screen, also when it is loaded but hidden (home screen prompts):
		// its button, input field and font give the form the game's look.
		private UserAccountPanelView StyleView()
		{
			if (lastView != null) return lastView;
			UserAccountPanelView v = UnityEngine.Object.FindObjectOfType<UserAccountPanelView>();
			if (v != null) return v;
			foreach (UserAccountPanelView any in Resources.FindObjectsOfTypeAll<UserAccountPanelView>())
				if (any != null && any.FirstPartyConnectButton != null) return any;
			return null;
		}

		private bool BuildForm()
		{
			UserAccountPanelView view = StyleView();
			formStyled = view != null;
			Canvas canvas = (view != null && view.gameObject.activeInHierarchy) ? view.GetComponentInParent<Canvas>() : UnityEngine.Object.FindObjectOfType<Canvas>();
			if (canvas == null) { Log.Write("account ui: no canvas for the form"); return false; }
			canvas = canvas.rootCanvas;
			Font font = (view != null && view.FBLabel != null) ? view.FBLabel.font : Resources.GetBuiltinResource<Font>("Arial.ttf");

			form = new GameObject("TekkenAccountForm", typeof(RectTransform));
			form.transform.SetParent(canvas.transform, false);
			Stretch(form, Vector2.zero, Vector2.one);
			Image dim = form.AddComponent<Image>();
			dim.color = new Color(0f, 0f, 0f, 0.75f);

			GameObject win = Panel(form, new Vector2(0.22f, 0.1f), new Vector2(0.78f, 0.9f), new Color(0.07f, 0.07f, 0.09f, 0.97f));
			GameObject header = Panel(win, new Vector2(0f, 0.86f), new Vector2(1f, 1f), Color.white);
			formTitle = Label(header, font, "", 44, new Color(0.25f, 0.25f, 0.28f), TextAnchor.MiddleCenter, FontStyle.Bold);

			nameField = Field(view, win, font, 0.68f, "Account name", InputField.ContentType.Standard, 16);
			passField = Field(view, win, font, 0.52f, "Password", InputField.ContentType.Password, 128);
			codeField = Field(view, win, font, 0.36f, "Recovery or reset code", InputField.ContentType.Standard, 64);

			GameObject statusGo = Panel(win, new Vector2(0.05f, 0.27f), new Vector2(0.95f, 0.35f), new Color(0, 0, 0, 0));
			formStatus = Label(statusGo, font, "", 26, new Color(1f, 0.45f, 0.4f), TextAnchor.MiddleCenter, FontStyle.Normal);

			primaryButton = GreenButton(view, win, font, new Vector2(0.25f, 0.14f), new Vector2(0.75f, 0.26f), out primaryLabel);
			primaryButton.onClick.AddListener(Submit);

			switchLabel = LinkButton(win, font, new Vector2(0.03f, 0.02f), new Vector2(0.48f, 0.12f), delegate
			{
				mode = mode == Mode.Login ? Mode.Create : Mode.Login;
				formStatus.text = "";
				RefreshForm();
			});
			forgotLabel = LinkButton(win, font, new Vector2(0.48f, 0.02f), new Vector2(0.78f, 0.12f), delegate
			{
				mode = Mode.Reset;
				formStatus.text = "";
				RefreshForm();
			});
			forgotLabel.text = "Forgot password?";
			Text close = LinkButton(win, font, new Vector2(0.78f, 0.02f), new Vector2(0.97f, 0.12f), CloseForm);
			close.text = "Close";
			form.SetActive(false);
			return true;
		}

		// ---- small uGUI builders ----------------------------------------------------------

		private static void Stretch(GameObject go, Vector2 min, Vector2 max)
		{
			RectTransform rt = (RectTransform)go.transform;
			rt.anchorMin = min;
			rt.anchorMax = max;
			rt.offsetMin = Vector2.zero;
			rt.offsetMax = Vector2.zero;
			rt.localScale = Vector3.one;
		}

		private static GameObject Panel(GameObject parent, Vector2 min, Vector2 max, Color c)
		{
			GameObject go = new GameObject("Panel", typeof(RectTransform));
			go.transform.SetParent(parent.transform, false);
			Stretch(go, min, max);
			Image img = go.AddComponent<Image>();
			img.color = c;
			img.raycastTarget = c.a > 0f;
			return go;
		}

		private static Text Label(GameObject parent, Font font, string s, int size, Color c, TextAnchor a, FontStyle style)
		{
			GameObject go = new GameObject("Text", typeof(RectTransform));
			go.transform.SetParent(parent.transform, false);
			Stretch(go, Vector2.zero, Vector2.one);
			Text t = go.AddComponent<Text>();
			t.font = font;
			t.text = s;
			t.fontSize = size;
			t.color = c;
			t.alignment = a;
			t.fontStyle = style;
			t.raycastTarget = false;
			t.horizontalOverflow = HorizontalWrapMode.Wrap;
			return t;
		}

		private static InputField Field(UserAccountPanelView view, GameObject win, Font font, float y, string hint, InputField.ContentType type, int limit)
		{
			InputField f;
			GameObject go;
			// plain styled field (cloning the Account screen InputField drags its level badge and pencil along)
			go = new GameObject("Field", typeof(RectTransform));
			go.transform.SetParent(win.transform, false);
			go.AddComponent<Image>().color = new Color(0.15f, 0.15f, 0.18f);
			f = go.AddComponent<InputField>();
			Text t = Label(go, font, "", 34, Color.white, TextAnchor.MiddleLeft, FontStyle.Normal);
			f.textComponent = t;
			go.name = "Field " + hint;
			Stretch(go, new Vector2(0.08f, y), new Vector2(0.92f, y + 0.13f));
			f.text = "";
			f.readOnly = false;
			f.interactable = true;
			f.contentType = type;
			f.characterLimit = limit;
			if (f.textComponent != null)
			{
				f.textComponent.alignment = TextAnchor.MiddleLeft;
				RectTransform tr = f.textComponent.rectTransform;
				if (tr.offsetMin.x < 16f) tr.offsetMin = new Vector2(24f, tr.offsetMin.y);
			}
			Text ph = f.placeholder as Text;
			if (ph == null)
			{
				ph = Label(go, f.textComponent != null ? f.textComponent.font : font, hint, 30,
					new Color(1f, 1f, 1f, 0.45f), TextAnchor.MiddleLeft, FontStyle.Italic);
				RectTransform rt = ph.rectTransform;
				rt.offsetMin = new Vector2(24f, 0f);
				f.placeholder = ph;
			}
			ph.text = hint;
			ph.gameObject.SetActive(true);
			f.ForceLabelUpdate();
			return f;
		}

		private static void SetPlaceholder(InputField f, string hint)
		{
			Text ph = f.placeholder as Text;
			if (ph != null) ph.text = hint;
		}

		private static Button GreenButton(UserAccountPanelView view, GameObject win, Font font, Vector2 min, Vector2 max, out Text label)
		{
			GameObject go;
			if (view != null && view.FirstPartyConnectButton != null)
			{
				go = (GameObject)UnityEngine.Object.Instantiate(view.FirstPartyConnectButton.gameObject, win.transform, false);
				Button src = go.GetComponent<Button>();
				foreach (Image img in go.GetComponentsInChildren<Image>(true))
					if (img.gameObject != go && (src == null || ((Graphic)img != src.targetGraphic && img != src.image))) img.enabled = false;
				Text[] texts = go.GetComponentsInChildren<Text>(false);
				if (texts.Length == 0) texts = go.GetComponentsInChildren<Text>(true);
				label = texts.Length > 0 ? texts[0] : Label(go, font, "", 36, Color.white, TextAnchor.MiddleCenter, FontStyle.Bold);
				foreach (Text t in go.GetComponentsInChildren<Text>(true)) if (t != label) t.gameObject.SetActive(false);
				label.gameObject.SetActive(true);
				Stretch(label.gameObject, Vector2.zero, Vector2.one);
				label.alignment = TextAnchor.MiddleCenter;
			}
			else
			{
				go = new GameObject("Button", typeof(RectTransform));
				go.transform.SetParent(win.transform, false);
				go.AddComponent<Image>().color = new Color(0.1f, 0.65f, 0.15f);
				go.AddComponent<Button>();
				label = Label(go, font, "", 36, Color.white, TextAnchor.MiddleCenter, FontStyle.Bold);
			}
			go.name = "Primary";
			go.SetActive(true);
			Stretch(go, min, max);
			Button b = go.GetComponent<Button>();
			b.onClick.RemoveAllListeners();
			b.interactable = true;
			return b;
		}

		private static Text LinkButton(GameObject win, Font font, Vector2 min, Vector2 max, UnityEngine.Events.UnityAction a)
		{
			GameObject go = new GameObject("Link", typeof(RectTransform));
			go.transform.SetParent(win.transform, false);
			Stretch(go, min, max);
			Image hit = go.AddComponent<Image>();
			hit.color = new Color(0, 0, 0, 0);
			Button b = go.AddComponent<Button>();
			b.targetGraphic = hit;
			b.onClick.AddListener(a);
			return Label(go, font, "", 26, new Color(0.55f, 0.8f, 1f), TextAnchor.MiddleCenter, FontStyle.Normal);
		}
	}
}
