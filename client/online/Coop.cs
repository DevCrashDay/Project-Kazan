using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Net.Security;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using Bandai.GameSystem;
using Bandai.GameSystem.DataAccess;
using Bandai.GameSystem.Definitions;
using Bandai.GameSystem.Model;
using Bandai.GameSystem.Services;
using Bandai.GameSystem.UI;
using Bandai.Shared.Base;
using Bandai.Shared.Views.Components;
using BandaiNamco.BattleCore;
using BandaiNamco.BattleCore.CharacterInput;
using BandaiNamco.BNSFight;
using BandaiNamco.Common;
using UnityEngine;
using UnityEngine.EventSystems;

namespace TekkenOffline
{
	public class CoopRun
	{
		public int RunId;
		public long Seed;
		public int Delay;
		public string Role;
		public string Stage;
		public string Tier;
		public JObj Host;
		public JObj Guest;
		public List<object> CpuFighters;
		public JObj Rules;
		public JObj Raw;
	}

	public static class Coop
	{
		internal static CoopSocket Socket;
		public static CoopRun Current;

		private static bool active;
		public static bool Active
		{
			get { return active; }
			internal set { active = value; }
		}

		internal static CoopRunner runnerInstance;
		private static int runFrameCount;
		private static readonly HashSet<byte> loggedFrameTypes = new HashSet<byte>();

		public static long MsSinceLastFrame
		{
			get { return Socket != null ? Socket.MsSinceLastFrame : -1; }
		}

		public static uint GetInput(int slot)
		{
			try
			{
				if (!Active) return 0;
				return CoopBattle.GetInput(slot);
			}
			catch (Exception e)
			{
				Log.Write("coop: GetInput failed: " + e.Message);
				return 0;
			}
		}

		private static bool frameDeltaErrLogged;
		public static float FrameDelta()
		{
			try
			{
				if (!Active)
				{
					return Time.deltaTime;
				}
				return CoopBattle.GetFrameDelta();
			}
			catch (Exception e)
			{
				if (!frameDeltaErrLogged)
				{
					frameDeltaErrLogged = true;
					Log.Write("coop: FrameDelta failed: " + e.Message);
				}
				return Time.deltaTime;
			}
		}

		private static bool tickErrLogged;
		public static bool Tick(float dt, bool multi)
		{
			if (Current != null)
			{
				CoopBattle.EnsureManualCardDealMode();
			}
			if (!Active)
			{
				return Engine.Tick(dt, multi);
			}
			try
			{
				return CoopBattle.DoTick(dt, multi);
			}
			catch (Exception e)
			{
				if (!tickErrLogged)
				{
					tickErrLogged = true;
					Log.Write("coop: Tick failed: " + e.Message);
				}
				return false;
			}
		}

		private static bool skipAiErrLogged;
		public static bool SkipAI()
		{
			try
			{
				if (!Active) return false;
				return CoopBattle.SkipAI();
			}
			catch (Exception e)
			{
				if (!skipAiErrLogged)
				{
					skipAiErrLogged = true;
					Log.Write("coop: SkipAI failed: " + e.Message);
				}
				return false;
			}
		}

		private static bool onResultsErrLogged;
		public static bool OnResults(object battleResults)
		{
			try
			{
				if (Current != null && (Active || CoopBattle.InSegmentTransition || CoopBattle.ShowResults))
				{
					return true;
				}
				return false;
			}
			catch (Exception e)
			{
				if (!onResultsErrLogged)
				{
					onResultsErrLogged = true;
					Log.Write("coop: OnResults failed: " + e.Message);
				}
				return false;
			}
		}

		public static void CloseServerPanel()
		{
			try
			{
				ServerPanel sp = UnityEngine.Object.FindObjectOfType<ServerPanel>();
				if (sp != null)
				{
					System.Reflection.MethodInfo m = typeof(ServerPanel).GetMethod("Close",
						System.Reflection.BindingFlags.Instance | System.Reflection.BindingFlags.NonPublic | System.Reflection.BindingFlags.Public);
					if (m != null)
					{
						m.Invoke(sp, null);
					}
					else
					{
						sp.SendMessage("Close", SendMessageOptions.DontRequireReceiver);
					}
				}
			}
			catch (Exception e)
			{
				Log.Write("coop: CloseServerPanel failed: " + e.Message);
			}
		}

		private static UI_Battle cachedUIBattle;

		public static void ClearCachedUIBattle()
		{
			cachedUIBattle = null;
		}

		public static void DisablePauseButton()
		{
			try
			{
				if (cachedUIBattle == null)
				{
					cachedUIBattle = UnityEngine.Object.FindObjectOfType<UI_Battle>();
				}
				if (cachedUIBattle != null)
				{
					cachedUIBattle.EnablePause(false);
					if (cachedUIBattle.PauseButton != null)
					{
						cachedUIBattle.PauseButton.gameObject.SetActive(false);
						cachedUIBattle.PauseButton.interactable = false;
					}
				}
			}
			catch { }
		}

		private static bool tileLogged;
		private static bool tileErrLogged;
		private static bool hierarchyLogged;
		internal static MapView lastMapView;
		internal static MapViewFilter lastTile;
		internal static GameObject lastCloneObj;
		private static bool cloneArtLogged;

		private static void LogHierarchy(UnityEngine.Transform start)
		{
			if (hierarchyLogged || start == null) return;
			hierarchyLogged = true;

			try
			{
				UnityEngine.Transform curr = start;
				for (int depth = 0; depth <= 5 && curr != null; depth++)
				{
					Component[] comps = curr.GetComponents<Component>();
					List<string> compNames = new List<string>();
					bool hasLayout = false;
					bool hasScrollRect = false;
					bool hasMask = false;
					for (int i = 0; i < comps.Length; i++)
					{
						if (comps[i] == null) continue;
						string cname = comps[i].GetType().Name;
						compNames.Add(cname);
						if (cname.IndexOf("LayoutGroup", StringComparison.OrdinalIgnoreCase) >= 0) hasLayout = true;
						if (cname == "ScrollRect") hasScrollRect = true;
						if (cname == "Mask" || cname == "RectMask2D") hasMask = true;
					}
					RectTransform rt = curr as RectTransform;
					string rectStr = (rt != null) ? string.Format("rect=({0:0.0},{1:0.0},{2:0.0},{3:0.0})", rt.rect.x, rt.rect.y, rt.rect.width, rt.rect.height) : "no-rect";
					string anchorStr = (rt != null) ? string.Format("min=({0:0.0},{1:0.0}) max=({2:0.0},{3:0.0}) piv=({4:0.0},{5:0.0}) pos=({6:0.0},{7:0.0}) size=({8:0.0},{9:0.0})",
						rt.anchorMin.x, rt.anchorMin.y, rt.anchorMax.x, rt.anchorMax.y, rt.pivot.x, rt.pivot.y, rt.anchoredPosition.x, rt.anchoredPosition.y, rt.sizeDelta.x, rt.sizeDelta.y) : "no-anchor";
					Log.Write(string.Format("coop: hierarchy d={0} name='{1}' comps=[{2}] {3} {4} layout={5} scroll={6} mask={7}",
						depth, curr.name, string.Join(",", compNames.ToArray()), rectStr, anchorStr, hasLayout, hasScrollRect, hasMask));
					curr = curr.parent;
				}
			}
			catch (Exception e)
			{
				Log.Write("coop: LogHierarchy error: " + e.Message);
			}
		}

		internal static void EnsureTileLayout(MapView view, MapViewFilter tile)
		{
			if (view == null || tile == null) return;
			try
			{
				UnityEngine.Transform parent = tile.transform.parent;
				if (parent == null) return;

				// 1. Log hierarchy from LocalVS tile up 5 parents once
				LogHierarchy(tile.transform);

				// 2. Use tile list container as ScrollRect content ONLY if a ScrollRect whose content is that container already exists
				UnityEngine.UI.ScrollRect existingSr = null;
				UnityEngine.UI.ScrollRect[] srs = view.GetComponentsInChildren<UnityEngine.UI.ScrollRect>(true);
				if (srs != null)
				{
					for (int i = 0; i < srs.Length; i++)
					{
						if (srs[i] != null && srs[i].content == (parent as RectTransform))
						{
							existingSr = srs[i];
							break;
						}
					}
				}

				if (existingSr != null)
				{
					existingSr.enabled = true;
					existingSr.vertical = true;
					existingSr.horizontal = false;
					return;
				}

				// 3. Otherwise make 5 tiles fit so that 5 tiles + spacing == container's current height
				RectTransform parentRt = parent as RectTransform;
				float containerH = (parentRt != null) ? parentRt.rect.height : 0f;
				if (containerH <= 0f && parentRt != null) containerH = parentRt.sizeDelta.y;
				if (containerH <= 0f && parent.parent != null && parent.parent is RectTransform)
				{
					containerH = ((RectTransform)parent.parent).rect.height;
				}
				if (containerH <= 0f) containerH = 1076.5f;

				float spacing = 10f;
				float padTop = 0f;
				float padBottom = 0f;
				UnityEngine.UI.VerticalLayoutGroup vlg = parent.GetComponent<UnityEngine.UI.VerticalLayoutGroup>();
				UnityEngine.UI.GridLayoutGroup glg = parent.GetComponent<UnityEngine.UI.GridLayoutGroup>();
				if (vlg != null)
				{
					spacing = vlg.spacing;
					padTop = vlg.padding.top;
					padBottom = vlg.padding.bottom;
				}
				else if (glg != null)
				{
					spacing = glg.spacing.y;
					padTop = glg.padding.top;
					padBottom = glg.padding.bottom;
				}

				float availableH = containerH - padTop - padBottom - (4f * spacing);
				float targetTileH = availableH / 5f;
				if (targetTileH < 30f) targetTileH = 150f;

				if (glg != null)
				{
					glg.cellSize = new Vector2(glg.cellSize.x, targetTileH);
				}

				for (int i = 0; i < parent.childCount; i++)
				{
					UnityEngine.Transform child = parent.GetChild(i);
					if (child == null || !child.gameObject.activeSelf) continue;

					UnityEngine.UI.LayoutElement le = child.GetComponent<UnityEngine.UI.LayoutElement>();
					if (le == null)
					{
						le = child.gameObject.AddComponent<UnityEngine.UI.LayoutElement>();
					}
					le.preferredHeight = targetTileH;
					le.minHeight = targetTileH;
					le.flexibleHeight = 0f;

					RectTransform crt = child as RectTransform;
					if (crt != null)
					{
						crt.sizeDelta = new Vector2(crt.sizeDelta.x, targetTileH);
					}

					// Keep titles visible: title text is anchored to the tile bottom (move nothing else)
					MapViewFilter filter = child.GetComponent<MapViewFilter>();
					if (filter != null && filter.ModeName != null)
					{
						RectTransform textRt = filter.ModeName.rectTransform;
						if (textRt != null)
						{
							float textH = textRt.rect.height > 0f ? textRt.rect.height : 30f;
							if (textRt.anchorMin.y <= 0.1f && textRt.anchoredPosition.y < (textH * textRt.pivot.y + 6f))
							{
								textRt.anchoredPosition = new Vector2(textRt.anchoredPosition.x, textH * textRt.pivot.y + 6f);
							}
						}
					}
				}

				// 4. Right-hand description rows must line up with the tiles (apply same height, or log if not found)
				UnityEngine.Transform descColumn = null;
				UnityEngine.Transform gridParent = parent.parent;
				if (gridParent != null)
				{
					for (int i = 0; i < gridParent.childCount; i++)
					{
						UnityEngine.Transform sib = gridParent.GetChild(i);
						if (sib != parent && sib.gameObject.activeSelf && sib.childCount >= 4)
						{
							descColumn = sib;
							break;
						}
					}
				}
				if (descColumn == null && view.FiltersParent != null)
				{
					UnityEngine.Transform fp = view.FiltersParent.transform;
					for (int i = 0; i < fp.childCount; i++)
					{
						UnityEngine.Transform c = fp.GetChild(i);
						if (c != parent && c != gridParent && c.gameObject.activeSelf && c.childCount >= 4)
						{
							descColumn = c;
							break;
						}
					}
				}

				if (descColumn != null)
				{
					UnityEngine.UI.GridLayoutGroup dglg = descColumn.GetComponent<UnityEngine.UI.GridLayoutGroup>();
					if (dglg != null)
					{
						dglg.cellSize = new Vector2(dglg.cellSize.x, targetTileH);
					}
					for (int i = 0; i < descColumn.childCount; i++)
					{
						UnityEngine.Transform dchild = descColumn.GetChild(i);
						if (dchild == null || !dchild.gameObject.activeSelf) continue;
						UnityEngine.UI.LayoutElement dle = dchild.GetComponent<UnityEngine.UI.LayoutElement>();
						if (dle == null) dle = dchild.gameObject.AddComponent<UnityEngine.UI.LayoutElement>();
						dle.preferredHeight = targetTileH;
						dle.minHeight = targetTileH;
						dle.flexibleHeight = 0f;
						RectTransform dcrt = dchild as RectTransform;
						if (dcrt != null) dcrt.sizeDelta = new Vector2(dcrt.sizeDelta.x, targetTileH);
					}
					Log.Write(string.Format("coop: aligned description column '{0}' with targetHeight={1:0.0}", descColumn.name, targetTileH));
				}
				else
				{
					List<string> candList = new List<string>();
					if (gridParent != null)
					{
						for (int i = 0; i < gridParent.childCount; i++)
						{
							candList.Add(gridParent.GetChild(i).name);
						}
					}
					Log.Write(string.Format("coop: right-hand description column not found; gridParent children=[{0}]", string.Join(",", candList.ToArray())));
				}
			}
			catch (Exception e)
			{
				Log.Write("coop: EnsureTileLayout error: " + e.Message);
			}
		}

		public static void OnFiltersCreated(object mapView)
		{
			try
			{
				MapView view = mapView as MapView;
				if (view == null || view.ViewFilterGrid == null || view.ViewFilterGrid.GridItems == null) return;

				int localVsIndex = (int)BattleContext.FightOrigin.LocalVS;
				if (localVsIndex < 0 || localVsIndex >= view.ViewFilterGrid.GridItems.Count) return;

				MapViewFilter tile = view.ViewFilterGrid.GridItems[localVsIndex];
				if (tile == null || tile.gameObject == null || tile.transform == null || tile.transform.parent == null) return;

				UnityEngine.Transform parent = tile.transform.parent;
				if (parent == null) return;

				lastMapView = view;
				lastTile = tile;

				UnityEngine.Transform existing = parent.Find("CoopFilter");
				GameObject cloneObj = (existing != null) ? existing.gameObject : null;
				if (cloneObj == null)
				{
					cloneObj = (GameObject)UnityEngine.Object.Instantiate(tile.gameObject, parent, false);
					cloneObj.name = "CoopFilter";
				}
				lastCloneObj = cloneObj;

				// Place CO-OP tile directly below LOCAL VS at normal size
				int localVsSiblingIndex = tile.transform.GetSiblingIndex();
				cloneObj.transform.SetSiblingIndex(localVsSiblingIndex + 1);
				cloneObj.SetActive(true);

				MapViewFilter cloneFilter = cloneObj.GetComponent<MapViewFilter>();
				if (cloneFilter != null)
				{
					if (cloneFilter.ModeName != null)
					{
						cloneFilter.ModeName.text = "CO-OP";
						if (cloneFilter.ModeName.gameObject != null) cloneFilter.ModeName.gameObject.SetActive(true);
					}
					if (cloneFilter.ModeDescription != null)
					{
						cloneFilter.ModeDescription.text = "Team up with a friend against a CPU team";
						if (cloneFilter.ModeDescription.gameObject != null) cloneFilter.ModeDescription.gameObject.SetActive(true);
					}
					if (cloneFilter.TeamDescription != null)
					{
						cloneFilter.TeamDescription.text = "1 fighter each";
						if (cloneFilter.TeamDescription.gameObject != null) cloneFilter.TeamDescription.gameObject.SetActive(true);
					}
					if (cloneFilter.ComingSoonBanner != null) cloneFilter.ComingSoonBanner.SetActive(false);
					if (cloneFilter.LevelLock != null)
					{
						cloneFilter.LevelLock.gameObject.SetActive(true);
						cloneFilter.LevelLock.Unlock();
						cloneFilter.LevelLock.enabled = false;
						if (cloneFilter.LevelLock.LockButton != null) cloneFilter.LevelLock.LockButton.gameObject.SetActive(false);
						if (cloneFilter.LevelLock.FeatureAccessor != null) cloneFilter.LevelLock.FeatureAccessor.SetActive(true);
					}
					if (cloneFilter.LockedFightersPlaceholder != null) cloneFilter.LockedFightersPlaceholder.SetActive(false);
					if (cloneFilter.AbandonLevelLock != null) cloneFilter.AbandonLevelLock.gameObject.SetActive(false);
					if (cloneFilter.AbandonTimer != null) cloneFilter.AbandonTimer.gameObject.SetActive(false);

					cloneFilter.OnFilterClicked = delegate { CoopPanel.OpenLobby(); };

					if (cloneFilter.SelectItemButton != null)
					{
						cloneFilter.SelectItemButton.onClick.RemoveAllListeners();
						cloneFilter.SelectItemButton.onClick.AddListener(delegate { CoopPanel.OpenLobby(); });
						cloneFilter.SelectItemButton.interactable = true;
					}
				}

				EnsureTileLayout(view, tile);
				ApplyTileArt(view, tile, cloneObj);

				EnsureRunner();
				if (runnerInstance != null)
				{
					runnerInstance.StartCoroutine(ApplyCoopTileArtCoroutine(view, tile, cloneObj));
				}

				if (!tileLogged)
				{
					tileLogged = true;
					Log.Write("coop: tile added");
				}
			}
			catch (Exception e)
			{
				if (!tileErrLogged)
				{
					tileErrLogged = true;
					Log.Write("coop: OnFiltersCreated failed: " + e.Message);
				}
			}
		}

		internal static System.Collections.IEnumerator ApplyCoopTileArtCoroutine(MapView view, MapViewFilter tile, GameObject cloneObj)
		{
			yield return null;
			ApplyTileArt(view, tile, cloneObj);
			EnsureTileLayout(view, tile);
			SyncTileAnimatingContainer();
			yield return new WaitForSeconds(0.2f);
			ApplyTileArt(view, tile, cloneObj);
			EnsureTileLayout(view, tile);
			SyncTileAnimatingContainer();
		}

		internal static void ApplyTileArt(MapView view, MapViewFilter tile, GameObject cloneObj)
		{
			if (cloneObj == null) return;
			try
			{
				int localVsIndex = (int)BattleContext.FightOrigin.LocalVS;
				Sprite vsIcon = (view != null && view.ModeFilterIcons != null && localVsIndex < view.ModeFilterIcons.Length)
					? view.ModeFilterIcons[localVsIndex] : null;
				Material vsMat = (view != null && view.ModeFilterMaterials != null && localVsIndex < view.ModeFilterMaterials.Length)
					? view.ModeFilterMaterials[localVsIndex] : null;

				if (tile != null)
				{
					if (vsMat == null) vsMat = GetImageProperty(tile, "BackgroundImage", "material") as Material;
					if (vsIcon == null) vsIcon = GetImageProperty(tile, "ModeIcon", "sprite") as Sprite;
				}

				MapViewFilter cloneFilter = cloneObj.GetComponent<MapViewFilter>();

				// Build path map of components in LocalVS tile
				Dictionary<string, UnityEngine.Transform> srcMap = new Dictionary<string, UnityEngine.Transform>();
				if (tile != null)
				{
					UnityEngine.Transform[] sTransforms = tile.GetComponentsInChildren<UnityEngine.Transform>(true);
					for (int i = 0; i < sTransforms.Length; i++)
					{
						UnityEngine.Transform st = sTransforms[i];
						if (st != null)
						{
							string p = GetHierarchyPath(st, tile.transform);
							srcMap[p] = st;
						}
					}
				}

				// Walk all child transforms of cloneObj
				UnityEngine.Transform[] dTransforms = cloneObj.GetComponentsInChildren<UnityEngine.Transform>(true);
				for (int i = 0; i < dTransforms.Length; i++)
				{
					UnityEngine.Transform dt = dTransforms[i];
					if (dt == null) continue;
					string path = GetHierarchyPath(dt, cloneObj.transform);
					UnityEngine.Transform st = null;
					srcMap.TryGetValue(path, out st);

					// Compare with LocalVS row and copy active/enabled flags (skip root cloneObj)
					if (st != null && dt != cloneObj.transform)
					{
						dt.gameObject.SetActive(st.gameObject.activeSelf);
					}

					Component dstImg = GetComponentByName(dt.gameObject, "UnityEngine.UI.Image");
					Component srcImg = (st != null) ? GetComponentByName(st.gameObject, "UnityEngine.UI.Image") : null;
					if (srcImg != null && dstImg != null)
					{
						SetProp(dstImg, "enabled", GetProp(srcImg, "enabled"));
						object sp = GetProp(srcImg, "sprite");
						if (sp != null) SetProp(dstImg, "sprite", sp);
						Material sm = GetProp(srcImg, "material") as Material;
						if (sm != null && !sm.name.StartsWith("Default")) SetProp(dstImg, "material", sm);
						SetProp(dstImg, "color", GetProp(srcImg, "color"));
						SetProp(dstImg, "raycastTarget", true);
					}
					else if (dstImg != null)
					{
						SetProp(dstImg, "enabled", true);
						SetProp(dstImg, "raycastTarget", true);
					}

					Component dstRaw = GetComponentByName(dt.gameObject, "UnityEngine.UI.RawImage");
					Component srcRaw = (st != null) ? GetComponentByName(st.gameObject, "UnityEngine.UI.RawImage") : null;
					if (srcRaw != null && dstRaw != null)
					{
						SetProp(dstRaw, "enabled", GetProp(srcRaw, "enabled"));
						object tx = GetProp(srcRaw, "texture");
						if (tx != null) SetProp(dstRaw, "texture", tx);
						Material sm = GetProp(srcRaw, "material") as Material;
						if (sm != null && !sm.name.StartsWith("Default")) SetProp(dstRaw, "material", sm);
						SetProp(dstRaw, "color", GetProp(srcRaw, "color"));
						SetProp(dstRaw, "raycastTarget", true);
					}

					Component dstBtn = GetComponentByName(dt.gameObject, "UnityEngine.UI.Button");
					Component srcBtn = (st != null) ? GetComponentByName(st.gameObject, "UnityEngine.UI.Button") : null;
					if (dstBtn != null)
					{
						if (srcBtn != null) SetProp(dstBtn, "enabled", GetProp(srcBtn, "enabled"));
						SetProp(dstBtn, "interactable", true);
						object tg = GetProp(dstBtn, "targetGraphic");
						if (tg != null) SetProp(tg, "raycastTarget", true);
						object img = GetProp(dstBtn, "image");
						if (img != null) SetProp(img, "raycastTarget", true);
						object onClick = GetProp(dstBtn, "onClick");
						if (onClick is UnityEngine.Events.UnityEvent)
						{
							((UnityEngine.Events.UnityEvent)onClick).RemoveAllListeners();
							((UnityEngine.Events.UnityEvent)onClick).AddListener(delegate { CoopPanel.OpenLobby(); });
						}
					}

					if (!cloneArtLogged)
					{
						string imgInfo = "no-img";
						if (dstImg != null)
						{
							bool en = (bool)(GetProp(dstImg, "enabled") ?? false);
							object col = GetProp(dstImg, "color");
							float a = 1f;
							if (col is UnityEngine.Color) a = ((UnityEngine.Color)col).a;
							bool rc = (bool)(GetProp(dstImg, "raycastTarget") ?? false);
							Sprite sp = GetProp(dstImg, "sprite") as Sprite;
							Material mat = GetProp(dstImg, "material") as Material;
							imgInfo = string.Format("Img[en={0}, a={1:0.##}, rc={2}, sp={3}, mat={4}]",
								en, a, rc, (sp != null ? sp.name : "null"), (mat != null ? mat.name : "null"));
						}

						string rawInfo = "no-raw";
						if (dstRaw != null)
						{
							bool en = (bool)(GetProp(dstRaw, "enabled") ?? false);
							object col = GetProp(dstRaw, "color");
							float a = 1f;
							if (col is UnityEngine.Color) a = ((UnityEngine.Color)col).a;
							bool rc = (bool)(GetProp(dstRaw, "raycastTarget") ?? false);
							Texture tx = GetProp(dstRaw, "texture") as Texture;
							Material mat = GetProp(dstRaw, "material") as Material;
							rawInfo = string.Format("Raw[en={0}, a={1:0.##}, rc={2}, tex={3}, mat={4}]",
								en, a, rc, (tx != null ? tx.name : "null"), (mat != null ? mat.name : "null"));
						}

						string btnInfo = "no-btn";
						if (dstBtn != null)
						{
							bool en = (bool)(GetProp(dstBtn, "enabled") ?? false);
							bool inter = (bool)(GetProp(dstBtn, "interactable") ?? false);
							object tg = GetProp(dstBtn, "targetGraphic");
							bool tgRc = tg != null ? (bool)(GetProp(tg, "raycastTarget") ?? false) : false;
							btnInfo = string.Format("Btn[en={0}, inter={1}, tgRc={2}]", en, inter, tgRc);
						}

						string srcInfo = (st != null)
							? string.Format("src[actSelf={0}, actHier={1}]", st.gameObject.activeSelf, st.gameObject.activeInHierarchy)
							: "no-src";

						Log.Write(string.Format("coop: tile child '{0}' actSelf={1} actHier={2} {3} {4} {5} vs {6}",
							path, dt.gameObject.activeSelf, dt.gameObject.activeInHierarchy, imgInfo, rawInfo, btnInfo, srcInfo));
					}
				}
				cloneArtLogged = true;

				// Make sure banners and locks are disabled on CO-OP tile
				if (cloneFilter != null)
				{
					if (cloneFilter.ComingSoonBanner != null) cloneFilter.ComingSoonBanner.SetActive(false);
					if (cloneFilter.LevelLock != null)
					{
						cloneFilter.LevelLock.gameObject.SetActive(true);
						cloneFilter.LevelLock.Unlock();
						cloneFilter.LevelLock.enabled = false;
						if (cloneFilter.LevelLock.LockButton != null) cloneFilter.LevelLock.LockButton.gameObject.SetActive(false);
						if (cloneFilter.LevelLock.FeatureAccessor != null) cloneFilter.LevelLock.FeatureAccessor.SetActive(true);
					}
					if (cloneFilter.LockedFightersPlaceholder != null) cloneFilter.LockedFightersPlaceholder.SetActive(false);
					if (cloneFilter.AbandonLevelLock != null) cloneFilter.AbandonLevelLock.gameObject.SetActive(false);
					if (cloneFilter.AbandonTimer != null) cloneFilter.AbandonTimer.gameObject.SetActive(false);
					if (cloneFilter.AbandonButtonContainer != null) cloneFilter.AbandonButtonContainer.SetActive(false);

					// Art & Icon via reflection
					object cloneIcon = GetField(cloneFilter, "ModeIcon");
					if (cloneIcon != null)
					{
						SetProp(cloneIcon, "enabled", true);
						if (vsIcon != null) SetProp(cloneIcon, "sprite", vsIcon);
						else if (tile != null)
						{
							object tIconSp = GetImageProperty(tile, "ModeIcon", "sprite");
							if (tIconSp != null) SetProp(cloneIcon, "sprite", tIconSp);
						}
						if (tile != null)
						{
							object tIconMat = GetImageProperty(tile, "ModeIcon", "material");
							if (tIconMat != null) SetProp(cloneIcon, "material", tIconMat);
						}
						object col = GetProp(cloneIcon, "color");
						if (col is UnityEngine.Color)
						{
							UnityEngine.Color c = (UnityEngine.Color)col;
							if (c.a < 0.1f) { c.a = 1f; SetProp(cloneIcon, "color", c); }
						}
						SetProp(cloneIcon, "raycastTarget", true);
					}

					object cloneBg = GetField(cloneFilter, "BackgroundImage");
					if (cloneBg != null)
					{
						SetProp(cloneBg, "enabled", true);
						if (vsMat != null) SetProp(cloneBg, "material", vsMat);
						if (tile != null)
						{
							object tBgSp = GetImageProperty(tile, "BackgroundImage", "sprite");
							if (tBgSp != null) SetProp(cloneBg, "sprite", tBgSp);
						}
						object col = GetProp(cloneBg, "color");
						if (col is UnityEngine.Color)
						{
							UnityEngine.Color c = (UnityEngine.Color)col;
							if (c.a < 0.1f) { c.a = 1f; SetProp(cloneBg, "color", c); }
						}
						SetProp(cloneBg, "raycastTarget", true);
					}

					// Button & Interaction via reflection
					object cloneSib = GetField(cloneFilter, "SelectItemButton");
					if (cloneSib != null)
					{
						SetProp(cloneSib, "enabled", true);
						SetProp(cloneSib, "interactable", true);
						object tg = GetProp(cloneSib, "targetGraphic");
						if (tg != null) SetProp(tg, "raycastTarget", true);
						object img = GetProp(cloneSib, "image");
						if (img != null) SetProp(img, "raycastTarget", true);
						object onClick = GetProp(cloneSib, "onClick");
						if (onClick is UnityEngine.Events.UnityEvent)
						{
							((UnityEngine.Events.UnityEvent)onClick).RemoveAllListeners();
							((UnityEngine.Events.UnityEvent)onClick).AddListener(delegate { CoopPanel.OpenLobby(); });
						}
					}

					cloneFilter.OnFilterClicked = delegate { CoopPanel.OpenLobby(); };
				}

				// Ensure row button on cloneObj is interactable
				Component rowBtn = GetComponentByName(cloneObj, "UnityEngine.UI.Button");
				if (rowBtn != null)
				{
					SetProp(rowBtn, "enabled", true);
					SetProp(rowBtn, "interactable", true);
					object tg = GetProp(rowBtn, "targetGraphic");
					if (tg != null) SetProp(tg, "raycastTarget", true);
					object img = GetProp(rowBtn, "image");
					if (img != null) SetProp(img, "raycastTarget", true);
					object onClick = GetProp(rowBtn, "onClick");
					if (onClick is UnityEngine.Events.UnityEvent)
					{
						((UnityEngine.Events.UnityEvent)onClick).RemoveAllListeners();
						((UnityEngine.Events.UnityEvent)onClick).AddListener(delegate { CoopPanel.OpenLobby(); });
					}
				}

				SyncTileAnimatingContainer();
			}
			catch (Exception ex)
			{
				Log.Write("coop: ApplyTileArt failed: " + ex.Message);
			}
		}

		private static bool menuOpenLogged = false;
		private static float menuOpenTimer = 0f;
		private static System.Reflection.MethodInfo worldToScreenPointMethod = null;
		private static bool worldToScreenPointLookedUp = false;

		private static Vector2 CallWorldToScreenPoint(Camera cam, Vector3 point)
		{
			if (!worldToScreenPointLookedUp)
			{
				worldToScreenPointLookedUp = true;
				Type rtu = Type.GetType("UnityEngine.RectTransformUtility, UnityEngine.UIModule")
					?? Type.GetType("UnityEngine.RectTransformUtility, UnityEngine")
					?? Type.GetType("UnityEngine.RectTransformUtility");
				if (rtu != null)
				{
					worldToScreenPointMethod = rtu.GetMethod("WorldToScreenPoint", new Type[] { typeof(Camera), typeof(Vector3) });
				}
			}
			if (worldToScreenPointMethod != null)
			{
				try
				{
					object res = worldToScreenPointMethod.Invoke(null, new object[] { cam, point });
					if (res is Vector2) return (Vector2)res;
				}
				catch { }
			}
			return new Vector2(point.x, point.y);
		}

		private static Camera GetCanvasCamera(RectTransform rt)
		{
			if (rt == null) return null;
			try
			{
				Type canvasType = Type.GetType("UnityEngine.Canvas, UnityEngine.UIModule")
					?? Type.GetType("UnityEngine.Canvas, UnityEngine")
					?? Type.GetType("UnityEngine.Canvas");
				if (canvasType != null)
				{
					Component canvas = rt.GetComponentInParent(canvasType);
					if (canvas != null)
					{
						object rm = GetProp(canvas, "renderMode");
						int rmInt = (rm != null) ? Convert.ToInt32(rm) : 0;
						if (rmInt != 0)
						{
							Camera cam = GetProp(canvas, "worldCamera") as Camera;
							return cam != null ? cam : Camera.main;
						}
					}
				}
			}
			catch { }
			return null;
		}

		private static Rect GetScreenRect(RectTransform rt)
		{
			if (rt == null) return new Rect(0, 0, 0, 0);
			Vector3[] corners = new Vector3[4];
			rt.GetWorldCorners(corners);
			Camera cam = GetCanvasCamera(rt);
			Vector2 min = CallWorldToScreenPoint(cam, corners[0]);
			Vector2 max = min;
			for (int i = 1; i < 4; i++)
			{
				Vector2 sp = CallWorldToScreenPoint(cam, corners[i]);
				min = Vector2.Min(min, sp);
				max = Vector2.Max(max, sp);
			}
			return new Rect(min.x, min.y, max.x - min.x, max.y - min.y);
		}

		private static string FormatRect(Rect r)
		{
			return string.Format("({0:0.#},{1:0.#},{2:0.#}x{3:0.#})", r.x, r.y, r.width, r.height);
		}

		private static string FormatPos(Vector3 v)
		{
			return string.Format("({0:0.#},{1:0.#},{2:0.#})", v.x, v.y, v.z);
		}

		private static Component GetCanvasGroup(GameObject go)
		{
			if (go == null) return null;
			return GetComponentByName(go, "UnityEngine.CanvasGroup");
		}

		private static Component GetOrAddCanvasGroup(GameObject go)
		{
			if (go == null) return null;
			Component cg = GetCanvasGroup(go);
			if (cg != null) return cg;
			try
			{
				Type cgType = Type.GetType("UnityEngine.CanvasGroup, UnityEngine.UIModule")
					?? Type.GetType("UnityEngine.CanvasGroup, UnityEngine")
					?? Type.GetType("UnityEngine.CanvasGroup");
				if (cgType != null)
				{
					return go.AddComponent(cgType);
				}
			}
			catch { }
			return null;
		}

		private static string FormatCg(Component cg)
		{
			if (cg == null) return "CG[none]";
			object a = GetProp(cg, "alpha");
			object inter = GetProp(cg, "interactable");
			object blk = GetProp(cg, "blocksRaycasts");
			float aVal = (a != null) ? Convert.ToSingle(a) : 1f;
			return string.Format("CG[alpha={0:0.##},inter={1},blocks={2}]", aVal, inter ?? false, blk ?? false);
		}

		private static UnityEngine.Transform FindChildRecursive(UnityEngine.Transform parent, string name)
		{
			if (parent == null) return null;
			UnityEngine.Transform direct = parent.Find(name);
			if (direct != null) return direct;
			for (int i = 0; i < parent.childCount; i++)
			{
				UnityEngine.Transform ch = parent.GetChild(i);
				if (ch.name == name) return ch;
				UnityEngine.Transform found = FindChildRecursive(ch, name);
				if (found != null) return found;
			}
			return null;
		}

		internal static void SyncTileAnimatingContainer()
		{
			if (lastTile == null || lastCloneObj == null) return;
			try
			{
				UnityEngine.Transform vsTr = lastTile.transform;
				UnityEngine.Transform cloneTr = lastCloneObj.transform;
				if (vsTr == null || cloneTr == null) return;

				UnityEngine.Transform vsAnimTr = FindChildRecursive(vsTr, "AnimatingContainer");
				UnityEngine.Transform cloneAnimTr = FindChildRecursive(cloneTr, "AnimatingContainer");
				if (vsAnimTr == null || cloneAnimTr == null) return;

				bool vsOpen = vsAnimTr.gameObject.activeInHierarchy;
				if (!vsOpen)
				{
					menuOpenTimer = 0f;
					return;
				}

				menuOpenTimer += Time.unscaledDeltaTime;

				// 1. Ensure cloneObj and clone's AnimatingContainer are active
				if (!lastCloneObj.activeSelf) lastCloneObj.SetActive(true);
				if (!cloneAnimTr.gameObject.activeSelf) cloneAnimTr.gameObject.SetActive(true);

				// Cancel any LeanTween on cloneAnimTr so it doesn't fight our copy
				LeanTween.cancel(cloneAnimTr.gameObject);

				// Disable AnimatablePanel component on clone so it doesn't fight us
				AnimatablePanel cloneAp = cloneAnimTr.GetComponent<AnimatablePanel>();
				if (cloneAp != null && cloneAp.enabled) cloneAp.enabled = false;

				// 2. Copy RectTransform properties (positions RELATIVE to row)
				RectTransform vsAnimRt = vsAnimTr as RectTransform ?? vsAnimTr.GetComponent<RectTransform>();
				RectTransform cloneAnimRt = cloneAnimTr as RectTransform ?? cloneAnimTr.GetComponent<RectTransform>();

				if (vsAnimRt != null && cloneAnimRt != null)
				{
					cloneAnimRt.anchorMin = vsAnimRt.anchorMin;
					cloneAnimRt.anchorMax = vsAnimRt.anchorMax;
					cloneAnimRt.pivot = vsAnimRt.pivot;
					cloneAnimRt.sizeDelta = vsAnimRt.sizeDelta;
					cloneAnimRt.anchoredPosition = vsAnimRt.anchoredPosition;
					cloneAnimRt.localPosition = vsAnimRt.localPosition;
					cloneAnimRt.localScale = vsAnimRt.localScale;
					cloneAnimRt.localRotation = vsAnimRt.localRotation;
				}

				// 3. Copy / ensure CanvasGroup
				Component vsCg = GetCanvasGroup(vsAnimTr.gameObject);
				Component cloneCg = GetOrAddCanvasGroup(cloneAnimTr.gameObject);

				if (vsCg != null && cloneCg != null)
				{
					SetProp(cloneCg, "alpha", GetProp(vsCg, "alpha"));
					SetProp(cloneCg, "interactable", GetProp(vsCg, "interactable"));
					SetProp(cloneCg, "blocksRaycasts", GetProp(vsCg, "blocksRaycasts"));
					SetProp(cloneCg, "ignoreParentGroups", GetProp(vsCg, "ignoreParentGroups"));
				}
				else if (cloneCg != null)
				{
					SetProp(cloneCg, "alpha", 1f);
					SetProp(cloneCg, "interactable", true);
					SetProp(cloneCg, "blocksRaycasts", true);
				}

				// 4. Ensure LevelLock on clone is unlocked and active
				MapViewFilter cloneFilter = lastCloneObj.GetComponent<MapViewFilter>();
				if (cloneFilter != null)
				{
					if (cloneFilter.LevelLock != null)
					{
						if (!cloneFilter.LevelLock.gameObject.activeSelf)
						{
							cloneFilter.LevelLock.gameObject.SetActive(true);
						}
						cloneFilter.LevelLock.Unlock();
						cloneFilter.LevelLock.enabled = false;
						if (cloneFilter.LevelLock.LockButton != null && cloneFilter.LevelLock.LockButton.gameObject.activeSelf)
						{
							cloneFilter.LevelLock.LockButton.gameObject.SetActive(false);
						}
						if (cloneFilter.LevelLock.FeatureAccessor != null && !cloneFilter.LevelLock.FeatureAccessor.activeSelf)
						{
							cloneFilter.LevelLock.FeatureAccessor.SetActive(true);
						}
					}

					if (cloneFilter.SelectItemButton != null)
					{
						cloneFilter.SelectItemButton.interactable = true;
					}
				}

				// 5. Check if menu finished opening and log once
				float vsAlpha = 1f;
				if (vsCg != null)
				{
					object aObj = GetProp(vsCg, "alpha");
					if (aObj != null) vsAlpha = Convert.ToSingle(aObj);
				}
				bool animFinished = (vsCg != null && vsAlpha >= 0.99f && menuOpenTimer >= 0.4f) || (menuOpenTimer >= 1.2f);
				if (animFinished && !menuOpenLogged)
				{
					menuOpenLogged = true;

					Rect vsRowRect = GetScreenRect(vsTr as RectTransform);
					Rect cloneRowRect = GetScreenRect(cloneTr as RectTransform);

					Vector3 vsPos = (vsAnimRt != null) ? vsAnimRt.localPosition : Vector3.zero;
					Vector3 clonePos = (cloneAnimRt != null) ? cloneAnimRt.localPosition : Vector3.zero;

					bool vsActHier = vsAnimTr.gameObject.activeInHierarchy;
					bool cloneActHier = cloneAnimTr.gameObject.activeInHierarchy;

					RectTransform vsBtnRt = (lastTile != null && lastTile.SelectItemButton != null)
						? lastTile.SelectItemButton.GetComponent<RectTransform>() : null;
					RectTransform cloneBtnRt = (cloneFilter != null && cloneFilter.SelectItemButton != null)
						? cloneFilter.SelectItemButton.GetComponent<RectTransform>() : null;

					Rect vsBtnRect = GetScreenRect(vsBtnRt);
					Rect cloneBtnRect = GetScreenRect(cloneBtnRt);

					string vsCgStr = FormatCg(vsCg);
					string cloneCgStr = FormatCg(cloneCg);

					Log.Write(string.Format("coop: menu open vsRow={0} vsAnimPos={1} vsActHier={2} vsBtn={3} {4} | cloneRow={5} cloneAnimPos={6} cloneActHier={7} cloneBtn={8} {9}",
						FormatRect(vsRowRect), FormatPos(vsPos), vsActHier, FormatRect(vsBtnRect), vsCgStr,
						FormatRect(cloneRowRect), FormatPos(clonePos), cloneActHier, FormatRect(cloneBtnRect), cloneCgStr));
				}
			}
			catch (Exception ex)
			{
				Log.Write("coop: SyncTileAnimatingContainer error: " + ex.Message);
			}
		}

		private static string GetHierarchyPath(UnityEngine.Transform t, UnityEngine.Transform root)
		{
			if (t == null) return "";
			if (t == root) return root.name;
			string path = t.name;
			UnityEngine.Transform cur = t.parent;
			while (cur != null && cur != root)
			{
				path = cur.name + "/" + path;
				cur = cur.parent;
			}
			return path;
		}

		private static Component GetComponentByName(GameObject go, string typeName)
		{
			if (go == null) return null;
			Component[] comps = go.GetComponents<Component>();
			for (int i = 0; i < comps.Length; i++)
			{
				if (comps[i] != null && comps[i].GetType().FullName == typeName)
				{
					return comps[i];
				}
			}
			return null;
		}

		private static object GetField(object obj, string fieldName)
		{
			if (obj == null) return null;
			try
			{
				System.Reflection.FieldInfo fi = obj.GetType().GetField(fieldName);
				if (fi != null) return fi.GetValue(obj);
			}
			catch (Exception) { }
			return null;
		}

		private static object GetProp(object obj, string prop)
		{
			if (obj == null) return null;
			try
			{
				System.Reflection.PropertyInfo pi = obj.GetType().GetProperty(prop);
				if (pi != null) return pi.GetValue(obj, null);
			}
			catch (Exception) { }
			return null;
		}

		private static void SetProp(object obj, string prop, object val)
		{
			if (obj == null) return;
			try
			{
				System.Reflection.PropertyInfo pi = obj.GetType().GetProperty(prop);
				if (pi != null) pi.SetValue(obj, val, null);
			}
			catch (Exception) { }
		}

		private static void SetImageProperty(object target, string fieldName, string propName, object val)
		{
			if (target == null || val == null) return;
			try
			{
				System.Reflection.FieldInfo fi = target.GetType().GetField(fieldName);
				if (fi != null)
				{
					object img = fi.GetValue(target);
					if (img != null)
					{
						System.Reflection.PropertyInfo pi = img.GetType().GetProperty(propName);
						if (pi != null)
						{
							pi.SetValue(img, val, null);
						}
					}
				}
			}
			catch (Exception ex)
			{
				Log.Write("coop: SetImageProperty failed: " + ex.Message);
			}
		}

		internal static object GetImageProperty(object target, string fieldName, string propName)
		{
			if (target == null) return null;
			try
			{
				System.Reflection.FieldInfo fi = target.GetType().GetField(fieldName);
				if (fi != null)
				{
					object img = fi.GetValue(target);
					if (img != null)
					{
						System.Reflection.PropertyInfo pi = img.GetType().GetProperty(propName);
						if (pi != null)
						{
							return pi.GetValue(img, null);
						}
					}
				}
			}
			catch (Exception) { }
			return null;
		}

		public static void EnsureRunner()
		{
			if (runnerInstance != null) return;
			try
			{
				GameObject go = new GameObject("TekkenCoopRunner");
				UnityEngine.Object.DontDestroyOnLoad(go);
				runnerInstance = go.AddComponent<CoopRunner>();
			}
			catch (Exception e)
			{
				Log.Write("coop: runner create failed: " + e.Message);
			}
		}

		public static void OnRunStart()
		{
			runFrameCount = 0;
			loggedFrameTypes.Clear();
			Log.Write("coop: run started");
			CoopPanel.Close();
			CloseServerPanel();
			CoopBattle.InitRun(Current);
		}

		public static void OnRunFrame(byte[] msg)
		{
			if (msg == null || msg.Length == 0) return;
			runFrameCount++;
			byte type = msg[0];
			if (!loggedFrameTypes.Contains(type))
			{
				loggedFrameTypes.Add(type);
				Log.Write(string.Format("coop: first frame of type '{0}' ({1} bytes, total={2})", (char)type, msg.Length, runFrameCount));
			}
			CoopBattle.OnRunFrame(msg);
		}
	}

	internal sealed class CoopRunner : MonoBehaviour
	{
		private void Awake()
		{
			DontDestroyOnLoad(gameObject);
		}

		private void Update()
		{
			if (Coop.Socket != null)
			{
				Coop.Socket.Update();
				List<byte[]> frames = Coop.Socket.DrainQueue();
				if (frames != null && frames.Count > 0)
				{
					for (int i = 0; i < frames.Count; i++)
					{
						byte[] msg = frames[i];
						if (msg == null || msg.Length == 0) continue;

						if (CoopPanel.IsOpen && Coop.Current == null)
						{
							CoopPanel.HandleFrameStatic(msg);
						}
						else if (Coop.Current != null)
						{
							Coop.OnRunFrame(msg);
						}
					}
				}
			}
			if (Coop.lastCloneObj != null && Coop.lastCloneObj.activeInHierarchy)
			{
				MapViewFilter cf = Coop.lastCloneObj.GetComponent<MapViewFilter>();
				if (cf != null)
				{
					Material curMat = Coop.GetImageProperty(cf, "BackgroundImage", "material") as Material;
					if (curMat == null || curMat.name.StartsWith("Default"))
					{
						Coop.ApplyTileArt(Coop.lastMapView, Coop.lastTile, Coop.lastCloneObj);
					}
				}
			}

			Coop.SyncTileAnimatingContainer();

			CoopBattle.Update();
		}

		private void OnGUI()
		{
			CoopBattle.OnGUI();
		}
	}

	// =========================================================================
	// Lockstep F frame wire format:
	//   [0]       'F' (0x46)
	//   [1..4]    frame number (u32, big-endian)
	//   [5..6]    segment number (u16, big-endian)
	//   [7]       slot_mask (u8): bit 0 = key0 present, bit 1 = key1 present
	//   [8..11]   key0 (u32, big-endian) if (slot_mask & 1) != 0
	//   [..]      key1 (u32, big-endian) if (slot_mask & 2) != 0
	//   [..]      n_ev (u8): count of host events
	//   [..]      events: n_ev * (ev:u8, arg:u32 big-endian)
	//             ev: 1=TAG_AT, 2=SPOTTER, 3=HYPE, 4=SEG_END_KO, 5=RESYNC, 6=CPU_ATTACK
	// =========================================================================

	public struct SlotFrame
	{
		public bool HasKey0;
		public bool HasKey1;
		public uint Key0;
		public uint Key1;
	}

	public struct HostEvent
	{
		public byte Type;
		public uint Arg;
		public HostEvent(byte type, uint arg)
		{
			Type = type;
			Arg = arg;
		}
	}

	public static class Crc32
	{
		private static readonly uint[] Table;

		static Crc32()
		{
			Table = new uint[256];
			for (uint i = 0; i < 256; i++)
			{
				uint entry = i;
				for (int j = 0; j < 8; j++)
				{
					if ((entry & 1) == 1)
						entry = (entry >> 1) ^ 0xEDB88320u;
					else
						entry = entry >> 1;
				}
				Table[i] = entry;
			}
		}

		public static uint Compute(byte[] bytes, int offset, int length)
		{
			uint crc = 0xFFFFFFFFu;
			for (int i = 0; i < length; i++)
			{
				byte b = bytes[offset + i];
				crc = (crc >> 8) ^ Table[(crc & 0xFF) ^ b];
			}
			return ~crc;
		}
	}

	internal static class CoopBattle
	{
		public const byte EV_TAG_AT = 1;
		public const byte EV_SPOTTER = 2;
		public const byte EV_HYPE = 3;
		public const byte EV_SEG_END_KO = 4;
		public const byte EV_RESYNC = 5;
		public const byte EV_CPU_ATTACK = 6;
		public const byte EV_HOST_HP = 7;
		public const byte EV_SET_HAND = 8;
		public const byte EV_DEAL = 9;

		private static System.Random dealRng0;
		private static System.Random dealRng1;
		private static readonly List<int> deckCards0 = new List<int>();
		private static readonly List<int> deckCards1 = new List<int>();
		private static uint prevKey0 = 0;
		private static uint prevKey1 = 0;

		internal static void EnsureManualCardDealMode()
		{
			try
			{
				EngineEvent.SetCardDealMode(0, 1);
				EngineEvent.SetCardDealMode(1, 1);
			}
			catch { }
		}

		public static string MyRole = "host";
		public static string ActiveRole = "host";
		public static int CurrentSeg = 0;
		public static int CurrentFrame = 0;
		private static int lastSampledFrame = -1;
		public static int Delay = 4;

		public static int HostHp = 0;
		public static int HostMaxHp = 0;
		public static int GuestHp = 0;
		public static int GuestMaxHp = 0;
		public static int CpuHp = 0;
		public static int CpuMaxHp = 0;
		public static int CpuIndex = 0;

		public static bool hasAuthoritativeHp = false;
		public static int authoritativeHumanHp = 0;
		public static int authoritativeCpuHp = 0;
		public static int segEndFrame = -1;

		private static string traceFilePath = null;
		private static StreamWriter traceWriter = null;
		private static int traceLineCount = 0;
		private const int MAX_TRACE_LINES = 20000;
		private static int[] lastSlotCids0 = new int[5];
		private static int[] lastSlotCids1 = new int[5];

		private static int[] lastAppliedHand0 = new int[5];
		private static int lastAppliedCount0 = 0;
		private static int[] lastAppliedHand1 = new int[5];
		private static int lastAppliedCount1 = 0;

		private static int[] lastQueuedHand0 = new int[5];
		private static int lastQueuedCount0 = 0;
		private static int[] lastQueuedHand1 = new int[5];
		private static int lastQueuedCount1 = 0;

		private static int[] pendingHandP0 = new int[5];
		private static int pendingHandCountP0 = 0;
		private static int[] pendingHandP1 = new int[5];
		private static int pendingHandCountP1 = 0;

		private static bool handSyncPending = false;
		private static int handSyncExecuteFrame = -1;

		public static int SegmentStartCpuHp = 0;
		public static int HostTotalDamage = 0;
		public static int GuestTotalDamage = 0;
		public static int TagsCount = 0;
		public static int SpotterCount = 0;
		public static int HypeCount = 0;
		public static int TotalFrames = 0;
		public static int DesyncCount = 0;
		public static uint LastCrc = 0;

		public static bool SegmentRunning = false;
		public static bool PeerSegmentStarted = false;
		public static bool InSegmentTransition = false;
		public static bool ShowResults = false;
		public static string RunOutcome = "win";
		public static string ResultsRewardText = "";
		public static string AbortReason = "";

		public static bool localArmed = false;
		public static bool peerArmed = false;
		public static int localLoadTicks = 0;
		public static int peerArmedTicks = 0;
		public static bool epochStarted = false;

		public static bool segmentLoaded = false;
		public static int expectedStartHp0 = 0;
		public static int expectedStartHp1 = 0;
		private static float lastHpMismatchLogTime = -999f;

		private class PendingDeal
		{
			public int Player;
			public int Cid;
			public int Tries;

			public PendingDeal(int player, int cid)
			{
				Player = player;
				Cid = cid;
				Tries = 0;
			}
		}

		private static readonly List<PendingDeal> pendingDeals0 = new List<PendingDeal>();
		private static readonly List<PendingDeal> pendingDeals1 = new List<PendingDeal>();
		private const uint CARD_KEY_MASK = (uint)(KeyValueEnum.KEY_S1 | KeyValueEnum.KEY_S2 | KeyValueEnum.KEY_S3 |
			KeyValueEnum.KEY_S4 | KeyValueEnum.KEY_S5 | KeyValueEnum.KEY_SP);

		public static float StallStartTime = 0f;
		public static bool IsReconnecting = false;
		public static float ReconnectStartTime = 0f;
		private static float lastReconnectAttemptTime = 0f;
		public static uint LastReceivedPeerFrame = 0;

		private static void CloseTrace()
		{
			if (traceWriter != null)
			{
				try
				{
					traceWriter.Flush();
					traceWriter.Close();
				}
				catch { }
				traceWriter = null;
			}
		}

		private static void InitTrace(int seg)
		{
			CloseTrace();
			traceLineCount = 0;
			for (int i = 0; i < lastSlotCids0.Length; i++) lastSlotCids0[i] = 0;
			for (int i = 0; i < lastSlotCids1.Length; i++) lastSlotCids1[i] = 0;

			try
			{
				long runId = (Coop.Current != null) ? Coop.Current.RunId : 0;
				string dataDir = Server.DataDir;
				if (string.IsNullOrEmpty(dataDir))
				{
					dataDir = Path.Combine(Application.persistentDataPath, "tekkenoffline");
				}
				if (!Directory.Exists(dataDir))
				{
					Directory.CreateDirectory(dataDir);
				}
				traceFilePath = Path.Combine(dataDir, string.Format("coop_trace_{0}_{1}.txt", runId, seg));
				traceWriter = new StreamWriter(new FileStream(traceFilePath, FileMode.Create, FileAccess.Write, FileShare.ReadWrite), Encoding.UTF8);
				traceWriter.AutoFlush = false;
			}
			catch (Exception e)
			{
				traceWriter = null;
				Log.Write("coop: InitTrace error: " + e.Message);
			}
		}

		private static void WriteTraceLine(string line)
		{
			if (traceWriter == null || traceLineCount >= MAX_TRACE_LINES) return;
			try
			{
				traceWriter.WriteLine(line);
				traceLineCount++;
				if (traceLineCount % 60 == 0)
				{
					traceWriter.Flush();
				}
			}
			catch { }
		}

		private static void OnCardPlayedForTrace(DeckInfo deck, CardInfo card, BandaiNamco.BattleCore.CharacterInput.KeyValueEnum slotInput)
		{
			if (!epochStarted) return;
			int slot = 0;
			if ((slotInput & BandaiNamco.BattleCore.CharacterInput.KeyValueEnum.KEY_S1) != 0) slot = 0;
			else if ((slotInput & BandaiNamco.BattleCore.CharacterInput.KeyValueEnum.KEY_S2) != 0) slot = 1;
			else if ((slotInput & BandaiNamco.BattleCore.CharacterInput.KeyValueEnum.KEY_S3) != 0) slot = 2;
			else if ((slotInput & BandaiNamco.BattleCore.CharacterInput.KeyValueEnum.KEY_S4) != 0) slot = 3;
			else if ((slotInput & BandaiNamco.BattleCore.CharacterInput.KeyValueEnum.KEY_S5) != 0) slot = 4;
			int cid = 0;
			if (card != null)
			{
				if (card.CardDefinition != null) cid = card.CardDefinition.InGameId;
				else cid = card.CardId;
			}
			WriteTraceLine(string.Format("PLAY {0} p=0 slot={1} cid={2}", CurrentFrame, slot, cid));
		}

		private static int ComputeSeed(long baseSeed, int seg, int fighterIndex)
		{
			unchecked
			{
				int h = (int)(baseSeed ^ (baseSeed >> 32));
				h = (h * 397) ^ (seg * 1009);
				h = (h * 397) ^ (fighterIndex * 91763);
				return h;
			}
		}

		private static void SeedRng(int seed)
		{
			try
			{
				UnityEngine.Random.InitState(seed);
				if (ServiceBase<RandomService>.HasInstance && ServiceBase<RandomService>.Instance != null)
				{
					ServiceBase<RandomService>.Instance.Seed = seed;
				}
			}
			catch { }
		}

		private static bool HasQueuedEndEvent()
		{
			for (int i = 0; i < pendingHostEvents.Count; i++)
			{
				byte t = pendingHostEvents[i].Type;
				if (t == EV_TAG_AT || t == EV_SEG_END_KO) return true;
			}
			foreach (KeyValuePair<int, List<HostEvent>> kvp in eventBuffer)
			{
				List<HostEvent> evs = kvp.Value;
				if (evs != null)
				{
					for (int i = 0; i < evs.Count; i++)
					{
						byte t = evs[i].Type;
						if (t == EV_TAG_AT || t == EV_SEG_END_KO) return true;
					}
				}
			}
			return false;
		}

		private struct ChecksumSnapshot
		{
			public uint Crc;
			public int Life0;
			public int Life1;
			public float BattleTime;
			public ChecksumSnapshot(uint crc, int life0, int life1, float battleTime)
			{
				Crc = crc;
				Life0 = life0;
				Life1 = life1;
				BattleTime = battleTime;
			}
		}

		private static readonly SlotFrame[] slotBuffer = new SlotFrame[65536];
		private static readonly Dictionary<int, List<HostEvent>> eventBuffer = new Dictionary<int, List<HostEvent>>();
		private static readonly List<HostEvent> pendingHostEvents = new List<HostEvent>();
		private static readonly Queue<byte[]> nextSegPacketQueue = new Queue<byte[]>();
		private static readonly Queue<byte[]> preEpochPacketQueue = new Queue<byte[]>();
		private static readonly Dictionary<int, uint> localCrcs = new Dictionary<int, uint>();
		private static readonly Dictionary<int, ChecksumSnapshot> localSnapshots = new Dictionary<int, ChecksumSnapshot>();
		private static bool segEndPending = false;

		public static float TagCooldownRemaining = 0f;
		public static float TagReadyPromptRemaining = 0f;
		public static float BenchEnterTime = 0f;

		public static float HostLastSpotterTime = -100f;
		public static float HostLastHypeTime = -100f;
		public static int HostCpuAttackFrame = -100;
		public static int SpotterPromptFrames = 0;
		public static float SwipeStartY = 0f;
		public static bool SwipeTracking = false;
		public static int HypeHits = 0;
		public static float LastHypeActionTime = -100f;

		public static string TransitionBannerText = "";
		public static float TransitionBannerRemaining = 0f;
		public static string SupportBannerText = "";
		public static float SupportBannerRemaining = 0f;

		public static bool IsHost()
		{
			return MyRole == "host";
		}

		public static bool IsActiveHuman()
		{
			return MyRole == ActiveRole;
		}

		public static void WriteUInt32BE(byte[] buf, int offset, uint val)
		{
			buf[offset] = (byte)((val >> 24) & 0xFF);
			buf[offset + 1] = (byte)((val >> 16) & 0xFF);
			buf[offset + 2] = (byte)((val >> 8) & 0xFF);
			buf[offset + 3] = (byte)(val & 0xFF);
		}

		public static uint ReadUInt32BE(byte[] buf, int offset)
		{
			return ((uint)buf[offset] << 24) |
				   ((uint)buf[offset + 1] << 16) |
				   ((uint)buf[offset + 2] << 8) |
				   (uint)buf[offset + 3];
		}

		public static int ReadInt32BE(byte[] buf, int offset)
		{
			return (int)(((uint)buf[offset] << 24) |
				   ((uint)buf[offset + 1] << 16) |
				   ((uint)buf[offset + 2] << 8) |
				   (uint)buf[offset + 3]);
		}

		public static void WriteInt32BE(byte[] buf, int offset, int val)
		{
			buf[offset] = (byte)((val >> 24) & 0xFF);
			buf[offset + 1] = (byte)((val >> 16) & 0xFF);
			buf[offset + 2] = (byte)((val >> 8) & 0xFF);
			buf[offset + 3] = (byte)(val & 0xFF);
		}

		public static void WriteUInt16BE(byte[] buf, int offset, ushort val)
		{
			buf[offset] = (byte)((val >> 8) & 0xFF);
			buf[offset + 1] = (byte)(val & 0xFF);
		}

		public static ushort ReadUInt16BE(byte[] buf, int offset)
		{
			return (ushort)(((int)buf[offset] << 8) | (int)buf[offset + 1]);
		}

		public static void InitRun(CoopRun run)
		{
			if (run == null) return;
			CoopPanel.Close();
			Coop.CloseServerPanel();
			MyRole = run.Role;
			ActiveRole = "host";
			CurrentSeg = 0;
			CurrentFrame = 0;
			Delay = Math.Max(3, Math.Min(8, run.Delay));
			CpuIndex = 0;
			TotalFrames = 0;
			DesyncCount = 0;
			HostTotalDamage = 0;
			GuestTotalDamage = 0;
			TagsCount = 0;
			SpotterCount = 0;
			HypeCount = 0;
			ShowResults = false;
			ResultsRewardText = "";
			AbortReason = "";
			IsReconnecting = false;
			StallStartTime = 0f;
			LastReceivedPeerFrame = 0;
			lastReconnectAttemptTime = 0f;
			localCrcs.Clear();
			localSnapshots.Clear();
			for (int i = 0; i < 5; i++)
			{
				lastAppliedHand0[i] = 0;
				lastAppliedHand1[i] = 0;
				lastQueuedHand0[i] = 0;
				lastQueuedHand1[i] = 0;
				pendingHandP0[i] = 0;
				pendingHandP1[i] = 0;
				lastSlotCids0[i] = 0;
				lastSlotCids1[i] = 0;
			}
			prevKey0 = 0;
			prevKey1 = 0;
			deckCards0.Clear();
			deckCards1.Clear();
			dealRng0 = null;
			dealRng1 = null;
			lastAppliedCount0 = 0;
			lastAppliedCount1 = 0;
			lastQueuedCount0 = 0;
			lastQueuedCount1 = 0;
			pendingHandCountP0 = 0;
			pendingHandCountP1 = 0;
			handSyncPending = false;
			handSyncExecuteFrame = -1;
			nextSegPacketQueue.Clear();
			preEpochPacketQueue.Clear();
			localArmed = false;
			peerArmed = false;
			localLoadTicks = 0;
			peerArmedTicks = 0;
			epochStarted = false;
			segmentLoaded = false;
			expectedStartHp0 = 0;
			expectedStartHp1 = 0;
			lastHpMismatchLogTime = -999f;
			pendingDeals0.Clear();
			pendingDeals1.Clear();

			JObj hFighter = run.Host != null ? run.Host.Obj("fighter") : null;
			JObj gFighter = run.Guest != null ? run.Guest.Obj("fighter") : null;

			HostHp = (hFighter != null) ? hFighter.Int("hp", 2000) : 2000;
			HostMaxHp = (hFighter != null) ? hFighter.Int("hp_max", HostHp) : 2000;

			GuestHp = (gFighter != null) ? gFighter.Int("hp", 2000) : 2000;
			GuestMaxHp = (gFighter != null) ? gFighter.Int("hp_max", GuestHp) : 2000;

			CpuHp = 0;
			CpuMaxHp = 0;

			BenchEnterTime = Time.time;
			TagCooldownRemaining = 8.0f;
			TagReadyPromptRemaining = 0f;
			SpotterPromptFrames = 0;
			HostLastSpotterTime = -100f;
			HostLastHypeTime = -100f;
			HostCpuAttackFrame = -100;

			bool noCpu = false;
			JObj cpu = run.Raw != null ? run.Raw.Obj("cpu") : null;
			string source = (cpu != null) ? cpu.Str("source", "") : "";
			if (source == "none")
			{
				noCpu = true;
			}
			else if (run.Tier == "story" && (run.CpuFighters == null || run.CpuFighters.Count == 0))
			{
				noCpu = true;
			}
			else if (run.CpuFighters == null || run.CpuFighters.Count == 0)
			{
				noCpu = true;
			}

			if (noCpu)
			{
				AbortReason = "No CPU team available";
				ShowResultsScreen("abort");
				return;
			}

			StartSegment(0);
		}

		private static bool TryParseDefensiveId(object val, out int result)
		{
			result = 0;
			if (val == null) return false;
			if (val is int) { result = (int)val; return true; }
			if (val is long) { result = (int)(long)val; return true; }
			if (val is double) { result = (int)(double)val; return true; }
			if (val is float) { result = (int)(float)val; return true; }
			if (val is short) { result = (int)(short)val; return true; }
			if (val is byte) { result = (int)(byte)val; return true; }
			string s = val.ToString();
			if (string.IsNullOrEmpty(s)) return false;
			if (int.TryParse(s, out result)) return true;
			int lastDash = s.LastIndexOf('-');
			if (lastDash >= 0 && lastDash + 1 < s.Length)
			{
				string part = s.Substring(lastDash + 1);
				if (int.TryParse(part, out result)) return true;
			}
			return false;
		}

		private static FighterInfo BuildFighter(JObj pick, int carriedHp, bool isCpu, float hpScale)
		{
			int id = 1001;
			if (pick != null && pick.Has("id"))
			{
				int parsedId;
				if (TryParseDefensiveId(pick["id"], out parsedId))
				{
					id = parsedId;
				}
			}
			int level = (pick != null) ? pick.Int("level", 1) : 1;
			int maxHp = (pick != null) ? pick.Int("hp_max", pick.Int("hp", carriedHp)) : carriedHp;

			FighterDefinition def = null;
			if (GameDataStore.Instance != null && GameDataStore.Instance.FighterMap != null)
			{
				GameDataStore.Instance.FighterMap.TryGetValue(id, out def);
				if (def == null)
				{
					foreach (FighterDefinition fd in GameDataStore.Instance.FighterMap.Values)
					{
						def = fd;
						break;
					}
				}
			}

			int deckTemplate = (pick != null) ? pick.Int("deck_template", -1) : -1;
			List<object> cards = (pick != null) ? (pick.Arr("cards") ?? pick.Arr("deck")) : null;

			FighterInfo fighter;
			if (isCpu && deckTemplate > 0)
			{
				fighter = FighterInfo.CreateFighterAI(def, deckTemplate, -1, 0, level);
			}
			else
			{
				fighter = FighterInfo.CreateFighterAI(def, -1, -1, 0, level);
				DeckInfo deck = new DeckInfo();
				deck.IsActive = true;
				List<CardInfo> cardInfos = new List<CardInfo>();
				if (cards != null && GameDataStore.Instance != null && GameDataStore.Instance.CardMap != null)
				{
					for (int i = 0; i < cards.Count; i++)
					{
						int cid;
						if (!TryParseDefensiveId(cards[i], out cid)) continue;
						CardDefinition cDef;
						if (GameDataStore.Instance.CardMap.TryGetValue(cid, out cDef))
						{
							cardInfos.Add(new CardInfo(cDef, null));
						}
					}
				}
				if (cardInfos.Count == 0 && def != null && GameDataStore.Instance != null && GameDataStore.Instance.CardMap != null)
				{
					int maxCards = 8;
					if (GameDataStore.Instance.ConstantsFloatMap != null && GameDataStore.Instance.ConstantsFloatMap.ContainsKey("MAX_NUM_CARDS_IN_DECK"))
					{
						maxCards = (int)GameDataStore.Instance.ConstantsFloatMap["MAX_NUM_CARDS_IN_DECK"].Value;
					}
					foreach (CardDefinition cDef in GameDataStore.Instance.CardMap.Values)
					{
						if (cDef.FighterId == def.Id)
						{
							cardInfos.Add(new CardInfo(cDef, null));
							if (cardInfos.Count >= maxCards) break;
						}
					}
				}
				deck.AddCards(cardInfos);
				if (fighter.Decks == null)
				{
					fighter.Decks = new List<DeckInfo>();
				}
				else
				{
					fighter.Decks.Clear();
				}
				fighter.Decks.Add(deck);
			}

			fighter.FighterHPMax = maxHp;
			fighter.FighterHPCurrent = carriedHp;
			return fighter;
		}

		private static int CalculateBenchRegen(int currentHp, int maxHp, float benchDuration)
		{
			float regenPctPerS = 1.0f;
			float regenCapPct = 30.0f;
			if (Coop.Current != null && Coop.Current.Rules != null)
			{
				regenPctPerS = (float)Coop.Current.Rules.Num("bench_regen_pct_per_s", 1.0);
				regenCapPct = (float)Coop.Current.Rules.Num("bench_regen_cap_pct", 30.0);
			}
			float pct = Mathf.Min(regenCapPct, benchDuration * regenPctPerS);
			int regenAmount = (int)Math.Round(maxHp * (pct / 100.0f));
			return Mathf.Min(maxHp, currentHp + regenAmount);
		}

		private static int FindDefensiveCard(List<object> cards)
		{
			if (cards == null || cards.Count == 0) return 0;
			if (GameDataStore.Instance != null && GameDataStore.Instance.CardMap != null)
			{
				for (int i = 0; i < cards.Count; i++)
				{
					int cid;
					if (!TryParseDefensiveId(cards[i], out cid)) continue;
					CardDefinition def;
					if (GameDataStore.Instance.CardMap.TryGetValue(cid, out def))
					{
						if (def.Category == CardDefinition.CardCategory.Reversal)
						{
							return def.InGameId;
						}
					}
				}
				for (int i = 0; i < cards.Count; i++)
				{
					int cid;
					if (!TryParseDefensiveId(cards[i], out cid)) continue;
					CardDefinition firstDef;
					if (GameDataStore.Instance.CardMap.TryGetValue(cid, out firstDef))
					{
						return firstDef.InGameId;
					}
					return cid;
				}
			}
			int fallbackCid;
			if (cards.Count > 0 && TryParseDefensiveId(cards[0], out fallbackCid)) return fallbackCid;
			return 0;
		}

		private static int FindHighestDamageCard(List<object> cards)
		{
			if (cards == null || cards.Count == 0) return 0;
			int bestInGameId = 0;
			int maxDmg = int.MinValue;
			if (GameDataStore.Instance != null && GameDataStore.Instance.CardMap != null)
			{
				for (int i = 0; i < cards.Count; i++)
				{
					int cid;
					if (!TryParseDefensiveId(cards[i], out cid)) continue;
					if (bestInGameId == 0) bestInGameId = cid;
					CardDefinition def;
					if (GameDataStore.Instance.CardMap.TryGetValue(cid, out def))
					{
						if (def.Damage > maxDmg)
						{
							maxDmg = def.Damage;
							bestInGameId = def.InGameId;
						}
					}
				}
			}
			if (bestInGameId == 0 && cards.Count > 0)
			{
				int fallbackCid;
				if (TryParseDefensiveId(cards[0], out fallbackCid)) bestInGameId = fallbackCid;
			}
			return bestInGameId;
		}

		public static void StartSegment(int seg)
		{
			EnsureManualCardDealMode();
			CurrentSeg = seg;
			CurrentFrame = 0;
			LastReceivedPeerFrame = 0;
			lastSampledFrame = -1;
			PeerSegmentStarted = false;
			InSegmentTransition = false;
			SegmentRunning = false;
			Coop.Active = true;
			Array.Clear(slotBuffer, 0, slotBuffer.Length);
			eventBuffer.Clear();
			pendingHostEvents.Clear();
			segEndPending = false;
			segEndFrame = -1;
			hasAuthoritativeHp = false;
			localCrcs.Clear();
			localSnapshots.Clear();
			for (int i = 0; i < 5; i++)
			{
				lastAppliedHand0[i] = 0;
				lastAppliedHand1[i] = 0;
				lastQueuedHand0[i] = 0;
				lastQueuedHand1[i] = 0;
				pendingHandP0[i] = 0;
				pendingHandP1[i] = 0;
				lastSlotCids0[i] = 0;
				lastSlotCids1[i] = 0;
			}
			prevKey0 = 0;
			prevKey1 = 0;
			dealRng0 = null;
			dealRng1 = null;
			lastAppliedCount0 = 0;
			lastAppliedCount1 = 0;
			lastQueuedCount0 = 0;
			lastQueuedCount1 = 0;
			pendingHandCountP0 = 0;
			pendingHandCountP1 = 0;
			handSyncPending = false;
			handSyncExecuteFrame = -1;
			preEpochPacketQueue.Clear();
			localArmed = false;
			peerArmed = false;
			localLoadTicks = 0;
			peerArmedTicks = 0;
			epochStarted = false;
			segmentLoaded = false;
			expectedStartHp0 = 0;
			expectedStartHp1 = 0;
			lastHpMismatchLogTime = -999f;
			pendingDeals0.Clear();
			pendingDeals1.Clear();
			TagCooldownRemaining = 8.0f;
			TagReadyPromptRemaining = 0f;
			SpotterPromptFrames = 0;
			SwipeTracking = false;

			Coop.ClearCachedUIBattle();

			InitTrace(seg);

			if (seg == 0)
			{
				CoopPanel.Close();
				Coop.CloseServerPanel();
			}

			while (nextSegPacketQueue.Count > 0)
			{
				byte[] pkt = nextSegPacketQueue.Dequeue();
				if (pkt != null && pkt.Length > 0)
				{
					if (pkt[0] == (byte)'A' && pkt.Length >= 2 && pkt[1] == 10)
					{
						OnSupportActionPacket(pkt);
					}
					else if (pkt[0] == (byte)'F' || pkt[0] == (byte)'K')
					{
						preEpochPacketQueue.Enqueue(pkt);
					}
				}
			}
			nextSegPacketQueue.Clear();

			if (Coop.Current == null) return;

			JObj humanPick = (ActiveRole == "host") ? Coop.Current.Host.Obj("fighter") : Coop.Current.Guest.Obj("fighter");
			int humanHp = (ActiveRole == "host") ? HostHp : GuestHp;
			SeedRng(ComputeSeed(Coop.Current.Seed, seg, 0));
			FighterInfo humanFighter = BuildFighter(humanPick, humanHp, false, 1.0f);

			JObj cpuObj = (Coop.Current.CpuFighters != null && CpuIndex < Coop.Current.CpuFighters.Count)
				? Coop.Current.CpuFighters[CpuIndex] as JObj : null;

			float hpScale = 1.6f;
			if (Coop.Current.Raw != null && Coop.Current.Raw.Has("cpu"))
			{
				JObj cpuMeta = Coop.Current.Raw.Obj("cpu");
				if (cpuMeta != null && cpuMeta.Has("hp_scale"))
				{
					hpScale = (float)cpuMeta.Num("hp_scale", 1.6);
				}
			}
			else if (Coop.Current.Raw != null && Coop.Current.Raw.Has("hp_scale"))
			{
				hpScale = (float)Coop.Current.Raw.Num("hp_scale", 1.6);
			}

			if (CpuHp <= 0)
			{
				CpuHp = (cpuObj != null) ? cpuObj.Int("hp", 2000) : 2000;
			}
			CpuMaxHp = (cpuObj != null) ? cpuObj.Int("hp_max", CpuHp) : 2000;
			SegmentStartCpuHp = CpuHp;
			SeedRng(ComputeSeed(Coop.Current.Seed, seg, 1));
			FighterInfo cpuFighter = BuildFighter(cpuObj, CpuHp, true, hpScale);

			BattleContext ctx = new BattleContext();
			ctx.BattleType = BattleContext.FightType.Regular;
			ctx.Origin = (int)BattleContext.FightOrigin.Story;
			ctx.StageName = !string.IsNullOrEmpty(Coop.Current.Stage) ? Coop.Current.Stage : "s01";
			float roundDuration = 99f;
			if (Coop.Current.Rules != null && Coop.Current.Rules.Has("round_time_s"))
			{
				roundDuration = (float)Coop.Current.Rules.Num("round_time_s", 99.0);
			}
			ctx.RuleContext.RoundDuration = roundDuration;

			FighterContext fc0 = new FighterContext { Fighter = humanFighter };
			FighterContext fc1 = new FighterContext { Fighter = cpuFighter };
			ctx.Fighters.Add(fc0);
			ctx.Fighters.Add(fc1);
			fc0.Opponent = fc1;
			fc1.Opponent = fc0;
			fc0.FighterIndex = 0;
			fc1.FighterIndex = 1;
			fc0.DeckContext.SetDeck(humanFighter.ActiveDeck);
			fc1.DeckContext.SetDeck(cpuFighter.ActiveDeck);
			fc0.Initialize(null);
			fc1.Initialize(null);

			deckCards0.Clear();
			if (humanFighter != null && humanFighter.ActiveDeck != null && humanFighter.ActiveDeck.Cards != null)
			{
				for (int i = 0; i < humanFighter.ActiveDeck.Cards.Count; i++)
				{
					var c = humanFighter.ActiveDeck.Cards[i];
					if (c != null)
					{
						int cid = (c.CardDefinition != null) ? c.CardDefinition.InGameId : c.CardId;
						if (cid > 0) deckCards0.Add(cid);
					}
				}
			}

			deckCards1.Clear();
			if (cpuFighter != null && cpuFighter.ActiveDeck != null && cpuFighter.ActiveDeck.Cards != null)
			{
				for (int i = 0; i < cpuFighter.ActiveDeck.Cards.Count; i++)
				{
					var c = cpuFighter.ActiveDeck.Cards[i];
					if (c != null)
					{
						int cid = (c.CardDefinition != null) ? c.CardDefinition.InGameId : c.CardId;
						if (cid > 0) deckCards1.Add(cid);
					}
				}
			}

			Log.Write(string.Format("coop: deckCards p=0 count={0} [{1}]", deckCards0.Count, string.Join(",", Array.ConvertAll(deckCards0.ToArray(), delegate(int x) { return x.ToString(); }))));
			Log.Write(string.Format("coop: deckCards p=1 count={0} [{1}]", deckCards1.Count, string.Join(",", Array.ConvertAll(deckCards1.ToArray(), delegate(int x) { return x.ToString(); }))));
			ctx.SetManualCardDealMode();

			fc0.AIManagementOverride = 0;
			fc0.AIActionOverride = 0;

			int aiAction = 29;
			int aiManage = 15;
			if (cpuObj != null)
			{
				if (cpuObj.Has("ai_action")) aiAction = cpuObj.Int("ai_action", 29);
				else if (cpuObj.Has("action_override")) aiAction = cpuObj.Int("action_override", 29);

				if (cpuObj.Has("ai_manage")) aiManage = cpuObj.Int("ai_manage", 15);
				else if (cpuObj.Has("management_override")) aiManage = cpuObj.Int("management_override", 15);
			}
			fc1.AIActionOverride = aiAction;
			fc1.AIManagementOverride = aiManage;

			if (MonoBehaviorServiceBase<BindingService>.Instance != null)
			{
				MonoBehaviorServiceBase<BindingService>.Instance.Context = ctx;
			}

			if (Singleton<ViewManager>.Instance != null)
			{
				Singleton<ViewManager>.Instance.ShowPanel(PanelConstants.ePanelType.pLoadingScreen, true, delegate(PanelInfo p)
				{
					if (p != null)
					{
						LoadingScreenController ctrl = p.GetComponent<LoadingScreenController>();
						if (ctrl != null)
						{
							ctrl.SetParameters(new LoadingScreenModel
							{
								StageName = ctx.StageName,
								Fighter1 = humanFighter,
								Fighter2 = cpuFighter
							});
						}
					}
				});
			}

			if (UICanvas.Instance != null)
			{
				UICanvas.Instance.DestroyBG(EffectCanvas.eBackgroundType.Boot);
			}

			if (MonoBehaviorServiceBase<BindingService>.Instance != null)
			{
				MonoBehaviorServiceBase<BindingService>.Instance.LoadFightScene(delegate
				{
					ctx.SetManualCardDealMode();
					ctx.SetAutoRecoverHealthMode(true, true);
					EnsureManualCardDealMode();
					OnSegmentBattleLoaded(humanFighter, cpuFighter);
				}, false, null);
			}
		}

		private static void OnSegmentBattleLoaded(FighterInfo humanFighter, FighterInfo cpuFighter)
		{
			Coop.Active = true;
			SegmentRunning = true;
			segmentLoaded = true;
			expectedStartHp0 = (humanFighter != null) ? humanFighter.FighterHPCurrent : 0;
			expectedStartHp1 = (cpuFighter != null) ? cpuFighter.FighterHPCurrent : 0;
			lastHpMismatchLogTime = -999f;
			PeerSegmentStarted = false;
			StallStartTime = 0f;

			BCInterfaceUnity.FighterActionOccured += OnFighterActionOccurred;
			DeckContext.CardPlayedEvent += OnCardPlayedForTrace;
			Coop.DisablePauseButton();

			Log.Write(string.Format("coop: seg start seg={0} active={1} cpu={2} hp0={3} hp1={4}",
				CurrentSeg, ActiveRole, CpuIndex, expectedStartHp0, expectedStartHp1));
		}

		public static float GetFrameDelta()
		{
			if (!Coop.Active || !SegmentRunning) return Time.deltaTime;

			Coop.DisablePauseButton();

			BattleContext ctx = MonoBehaviorServiceBase<BindingService>.Instance != null ?
				MonoBehaviorServiceBase<BindingService>.Instance.Context : null;
			if (ctx != null)
			{
				ctx.PauseInGame = false;
			}

			if (!epochStarted)
			{
				if (!localArmed)
				{
					return Time.deltaTime;
				}
				if (StallStartTime == 0f) StallStartTime = Time.realtimeSinceStartup;
				return 0f;
			}

			int confirmedCount = 0;
			while (confirmedCount < 2)
			{
				int f = CurrentFrame + confirmedCount;
				if (f >= 65536) break;
				if (!slotBuffer[f].HasKey0 || !slotBuffer[f].HasKey1) break;
				confirmedCount++;
			}

			if (confirmedCount == 0)
			{
				if (StallStartTime == 0f) StallStartTime = Time.realtimeSinceStartup;
				return 0f;
			}

			StallStartTime = 0f;
			return confirmedCount * (1f / 60f);
		}

		public static bool DoTick(float dt, bool multi)
		{
			try
			{
				EnsureManualCardDealMode();

				if (!epochStarted)
				{
					if (!segmentLoaded)
					{
						return false;
					}
					if (!localArmed)
					{
						bool loadRet = Engine.Tick(dt, multi);
						localLoadTicks++;
						CheckArming();
						return loadRet;
					}
					return false;
				}

				if (CurrentFrame < 0 || CurrentFrame >= 65536) return false;
				if (!slotBuffer[CurrentFrame].HasKey0 || !slotBuffer[CurrentFrame].HasKey1)
				{
					return false;
				}

				if (lastSampledFrame != CurrentFrame)
				{
					lastSampledFrame = CurrentFrame;
					SampleAndSendInputs(CurrentFrame);
				}

				if (CurrentFrame % 30 == 0)
				{
					Coop.DisablePauseButton();
				}

				uint k0 = slotBuffer[CurrentFrame].Key0;
				uint k1 = slotBuffer[CurrentFrame].Key1;
				if (pendingDeals0.Count > 0) k0 &= ~CARD_KEY_MASK;
				if (pendingDeals1.Count > 0) k1 &= ~CARD_KEY_MASK;

				bool ret = Engine.Tick(1f / 60f, multi);
				PostTick();

				if (IsHost() && epochStarted && BattleCoreMain.instance != null && SegmentRunning && !segEndPending && !HasQueuedEndEvent())
				{
					if ((k0 & (uint)KeyValueEnum.KEY_S1) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S1) == 0) OnPlayerPlayedCard(0, 0);
					if ((k0 & (uint)KeyValueEnum.KEY_S2) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S2) == 0) OnPlayerPlayedCard(0, 1);
					if ((k0 & (uint)KeyValueEnum.KEY_S3) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S3) == 0) OnPlayerPlayedCard(0, 2);
					if ((k0 & (uint)KeyValueEnum.KEY_S4) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S4) == 0) OnPlayerPlayedCard(0, 3);
					if ((k0 & (uint)KeyValueEnum.KEY_S5) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S5) == 0) OnPlayerPlayedCard(0, 4);

					if ((k1 & (uint)KeyValueEnum.KEY_S1) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S1) == 0) OnPlayerPlayedCard(1, 0);
					if ((k1 & (uint)KeyValueEnum.KEY_S2) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S2) == 0) OnPlayerPlayedCard(1, 1);
					if ((k1 & (uint)KeyValueEnum.KEY_S3) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S3) == 0) OnPlayerPlayedCard(1, 2);
					if ((k1 & (uint)KeyValueEnum.KEY_S4) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S4) == 0) OnPlayerPlayedCard(1, 3);
					if ((k1 & (uint)KeyValueEnum.KEY_S5) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S5) == 0) OnPlayerPlayedCard(1, 4);
				}

				int l0 = 0;
				int l1 = 0;
				if (BattleCoreMain.instance != null)
				{
					var p0 = BattleCoreMain.instance.getPlayerInterface(0);
					var p1 = BattleCoreMain.instance.getPlayerInterface(1);
					if (p0 != null)
					{
						l0 = (int)p0.getLife();
						int n0 = p0.getWazaCardNum();
						for (int s = 0; s < n0 && s < lastSlotCids0.Length; s++)
						{
							var wc = p0.getWazaCardInfo(s);
							int cid = (wc != null) ? (int)wc.id : 0;
							if (cid != lastSlotCids0[s])
							{
								if (cid != 0)
								{
									WriteTraceLine(string.Format("DEAL {0} p=0 slot={1} cid={2}", CurrentFrame, s, cid));
								}
								lastSlotCids0[s] = cid;
							}
						}
					}
					if (p1 != null)
					{
						l1 = (int)p1.getLife();
						int n1 = p1.getWazaCardNum();
						for (int s = 0; s < n1 && s < lastSlotCids1.Length; s++)
						{
							var wc = p1.getWazaCardInfo(s);
							int cid = (wc != null) ? (int)wc.id : 0;
							if (cid != lastSlotCids1[s])
							{
								if (cid != 0)
								{
									WriteTraceLine(string.Format("DEAL {0} p=1 slot={1} cid={2}", CurrentFrame, s, cid));
								}
								lastSlotCids1[s] = cid;
							}
						}
					}
				}
				float bt = GameInfoInterface.GetBattleTime();

				if ((k0 & (uint)KeyValueEnum.KEY_S1) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S1) == 0) WriteTraceLine(string.Format("PLAY {0} p=0 slot=0 cid={1}", CurrentFrame, lastSlotCids0[0]));
				if ((k0 & (uint)KeyValueEnum.KEY_S2) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S2) == 0) WriteTraceLine(string.Format("PLAY {0} p=0 slot=1 cid={1}", CurrentFrame, lastSlotCids0[1]));
				if ((k0 & (uint)KeyValueEnum.KEY_S3) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S3) == 0) WriteTraceLine(string.Format("PLAY {0} p=0 slot=2 cid={1}", CurrentFrame, lastSlotCids0[2]));
				if ((k0 & (uint)KeyValueEnum.KEY_S4) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S4) == 0) WriteTraceLine(string.Format("PLAY {0} p=0 slot=3 cid={1}", CurrentFrame, lastSlotCids0[3]));
				if ((k0 & (uint)KeyValueEnum.KEY_S5) != 0 && (prevKey0 & (uint)KeyValueEnum.KEY_S5) == 0) WriteTraceLine(string.Format("PLAY {0} p=0 slot=4 cid={1}", CurrentFrame, lastSlotCids0[4]));

				if ((k1 & (uint)KeyValueEnum.KEY_S1) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S1) == 0) WriteTraceLine(string.Format("PLAY {0} p=1 slot=0 cid={1}", CurrentFrame, lastSlotCids1[0]));
				if ((k1 & (uint)KeyValueEnum.KEY_S2) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S2) == 0) WriteTraceLine(string.Format("PLAY {0} p=1 slot=1 cid={1}", CurrentFrame, lastSlotCids1[1]));
				if ((k1 & (uint)KeyValueEnum.KEY_S3) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S3) == 0) WriteTraceLine(string.Format("PLAY {0} p=1 slot=2 cid={1}", CurrentFrame, lastSlotCids1[2]));
				if ((k1 & (uint)KeyValueEnum.KEY_S4) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S4) == 0) WriteTraceLine(string.Format("PLAY {0} p=1 slot=3 cid={1}", CurrentFrame, lastSlotCids1[3]));
				if ((k1 & (uint)KeyValueEnum.KEY_S5) != 0 && (prevKey1 & (uint)KeyValueEnum.KEY_S5) == 0) WriteTraceLine(string.Format("PLAY {0} p=1 slot=4 cid={1}", CurrentFrame, lastSlotCids1[4]));

				prevKey0 = k0;
				prevKey1 = k1;

				WriteTraceLine(string.Format("F {0} k0={1} k1={2} hp0={3} hp1={4} t={5:0.00}", CurrentFrame, k0, k1, l0, l1, bt));

				CurrentFrame++;
				return ret;
			}
			catch (Exception e)
			{
				Log.Write("coop: DoTick error: " + e.Message);
				return false;
			}
		}

		private static void CheckArming()
		{
			if (localArmed) return;
			if (!segmentLoaded || !SegmentRunning || !Coop.Active) return;

			int life0 = 0;
			int life1 = 0;
			if (BattleCoreMain.instance != null)
			{
				var p0 = BattleCoreMain.instance.getPlayerInterface(0);
				var p1 = BattleCoreMain.instance.getPlayerInterface(1);
				if (p0 != null) life0 = (int)p0.getLife();
				if (p1 != null) life1 = (int)p1.getLife();
			}

			if (life0 == expectedStartHp0 && life1 == expectedStartHp1 && life0 > 0 && life1 > 0)
			{
				localArmed = true;
				Log.Write(string.Format("coop: local armed seg={0} ticks={1} life0={2} life1={3}", CurrentSeg, localLoadTicks, life0, life1));
				SendArmed();
				if (peerArmed && !epochStarted)
				{
					StartEpoch();
				}
			}
			else
			{
				float now = Time.realtimeSinceStartup;
				if (now - lastHpMismatchLogTime >= 1.0f)
				{
					lastHpMismatchLogTime = now;
					Log.Write(string.Format("coop: arming waiting for HP match seg={0} want={1}/{2} got={3}/{4} ticks={5}",
						CurrentSeg, expectedStartHp0, expectedStartHp1, life0, life1, localLoadTicks));
				}
			}
		}

		private static void SendArmed()
		{
			byte[] pkt = new byte[7];
			pkt[0] = (byte)'A';
			pkt[1] = 10;
			WriteUInt32BE(pkt, 2, (uint)localLoadTicks);
			pkt[6] = (byte)CurrentSeg;
			if (Coop.Socket != null && Coop.Socket.IsConnected)
			{
				Coop.Socket.SendRawBinary(pkt);
			}
		}

		private static void StartEpoch()
		{
			if (epochStarted) return;
			epochStarted = true;
			SeedRng(ComputeSeed(Coop.Current != null ? Coop.Current.Seed : 0, CurrentSeg, 0));
			WriteTraceLine(string.Format("START seg={0} local_load_ticks={1} peer_ticks={2}",
				CurrentSeg, localLoadTicks, peerArmedTicks > 0 ? peerArmedTicks.ToString() : (peerArmed ? "true" : "false")));
			StallStartTime = 0f;
			PeerSegmentStarted = true;
			CurrentFrame = 0;
			lastSampledFrame = -1;
			Array.Clear(slotBuffer, 0, slotBuffer.Length);
			eventBuffer.Clear();
			pendingHostEvents.Clear();
			pendingDeals0.Clear();
			pendingDeals1.Clear();
			localCrcs.Clear();
			localSnapshots.Clear();
			for (int i = 0; i < 5; i++)
			{
				lastAppliedHand0[i] = 0;
				lastAppliedHand1[i] = 0;
				lastQueuedHand0[i] = 0;
				lastQueuedHand1[i] = 0;
				pendingHandP0[i] = 0;
				pendingHandP1[i] = 0;
				lastSlotCids0[i] = 0;
				lastSlotCids1[i] = 0;
			}
			prevKey0 = 0;
			prevKey1 = 0;
			lastAppliedCount0 = 0;
			lastAppliedCount1 = 0;
			lastQueuedCount0 = 0;
			lastQueuedCount1 = 0;
			pendingHandCountP0 = 0;
			pendingHandCountP1 = 0;
			handSyncPending = false;
			handSyncExecuteFrame = -1;

			long seedVal = (Coop.Current != null) ? (long)Coop.Current.Seed : 0L;
			dealRng0 = new System.Random(unchecked((int)(seedVal ^ (long)CurrentSeg ^ 0L)));
			dealRng1 = new System.Random(unchecked((int)(seedVal ^ (long)CurrentSeg ^ 1L)));

			try
			{
				EngineEvent.ResetCard(0);
				EngineEvent.ResetCard(1);
			}
			catch (Exception ex)
			{
				Log.Write("coop: ResetCard at epoch start error: " + ex.Message);
			}

			EnsureDeckCards();

			if (IsHost())
			{
				QueueOpeningHand(0);
				QueueOpeningHand(1);
			}

			for (int f = 0; f < Delay; f++)
			{
				slotBuffer[f].HasKey0 = true;
				slotBuffer[f].Key0 = 0;
				slotBuffer[f].HasKey1 = true;
				slotBuffer[f].Key1 = 0;
			}

			Log.Write(string.Format("coop: epoch start seg={0} local_load_ticks={1} peer_armed={2}",
				CurrentSeg, localLoadTicks, peerArmedTicks > 0 ? peerArmedTicks.ToString() : (peerArmed ? "true" : "false")));

			while (preEpochPacketQueue.Count > 0)
			{
				byte[] pkt = preEpochPacketQueue.Dequeue();
				if (pkt != null && pkt.Length > 0)
				{
					if (pkt[0] == (byte)'F')
					{
						OnFramePacket(pkt);
					}
					else if (pkt[0] == (byte)'K')
					{
						OnChecksumPacket(pkt);
					}
				}
			}
		}

		public static uint GetInput(int slot)
		{
			if (!epochStarted) return 0;
			int f = CurrentFrame;
			if (f >= 0 && f < 65536)
			{
				uint key = (slot == 0 ? slotBuffer[f].Key0 : slotBuffer[f].Key1);
				var pending = (slot == 0 ? pendingDeals0 : pendingDeals1);
				if (pending.Count > 0)
				{
					key &= ~CARD_KEY_MASK;
				}
				return key;
			}
			return 0;
		}

		private static void SampleAndSendInputs(int frame)
		{
			uint key0 = 0;
			uint key1 = 0;
			byte slotMask = 0;

			if (IsActiveHuman())
			{
				if (BCInterfaceUnity.GetInstance() != null && BCInterfaceUnity.GetInstance().InputManager != null)
				{
					key0 = BCInterfaceUnity.GetInstance().InputManager.GetKeyLevel(0);
				}
				slotMask |= 1;
			}

			if (IsHost())
			{
				if (BCInterfaceUnity.GetInstance() != null && BCInterfaceUnity.GetInstance().InputManager != null)
				{
					key1 = BCInterfaceUnity.GetInstance().InputManager.GetKeyLevel(1);
				}
				slotMask |= 2;
			}

			if (pendingDeals0.Count > 0)
			{
				key0 &= ~CARD_KEY_MASK;
			}
			if (pendingDeals1.Count > 0)
			{
				key1 &= ~CARD_KEY_MASK;
			}

			if (IsHost() && handSyncPending)
			{
				key0 &= ~CARD_KEY_MASK;
				key1 &= ~CARD_KEY_MASK;
			}

			int targetFrame = frame + Delay;
			if (targetFrame < 65536)
			{
				if ((slotMask & 1) != 0)
				{
					slotBuffer[targetFrame].Key0 = key0;
					slotBuffer[targetFrame].HasKey0 = true;
				}
				if ((slotMask & 2) != 0)
				{
					slotBuffer[targetFrame].Key1 = key1;
					slotBuffer[targetFrame].HasKey1 = true;
				}
			}

			List<HostEvent> evs = null;
			if (IsHost() && pendingHostEvents.Count > 0)
			{
				evs = new List<HostEvent>(pendingHostEvents);
				pendingHostEvents.Clear();
				List<HostEvent> list;
				if (!eventBuffer.TryGetValue(targetFrame, out list))
				{
					list = new List<HostEvent>();
					eventBuffer[targetFrame] = list;
				}
				list.AddRange(evs);

				for (int i = 0; i < evs.Count; i++)
				{
					if (evs[i].Type == EV_TAG_AT)
					{
						string nextRole = (ActiveRole == "host") ? "guest" : "host";
						Log.Write(string.Format("coop: tag seg={0} frame={1} active={2} hp={3}", CurrentSeg, targetFrame, nextRole, evs[i].Arg));
					}
				}
			}

			SendFPacket((uint)targetFrame, (ushort)CurrentSeg, slotMask, key0, key1, evs);

			if (frame % 30 == 0 && !segEndPending && !HasQueuedEndEvent() && (segEndFrame < 0 || frame < segEndFrame))
			{
				SendChecksum(frame);
			}
		}

		private static void SendFPacket(uint frame, ushort seg, byte slotMask, uint k0, uint k1, List<HostEvent> evs)
		{
			int nEv = (evs != null) ? evs.Count : 0;
			int size = 1 + 4 + 2 + 1;
			if ((slotMask & 1) != 0) size += 4;
			if ((slotMask & 2) != 0) size += 4;
			size += 1 + (nEv * 5);

			byte[] packet = new byte[size];
			packet[0] = (byte)'F';
			WriteUInt32BE(packet, 1, frame);
			WriteUInt16BE(packet, 5, seg);
			packet[7] = slotMask;

			int offset = 8;
			if ((slotMask & 1) != 0)
			{
				WriteUInt32BE(packet, offset, k0);
				offset += 4;
			}
			if ((slotMask & 2) != 0)
			{
				WriteUInt32BE(packet, offset, k1);
				offset += 4;
			}

			packet[offset++] = (byte)nEv;
			if (evs != null)
			{
				for (int i = 0; i < evs.Count; i++)
				{
					packet[offset++] = evs[i].Type;
					WriteUInt32BE(packet, offset, evs[i].Arg);
					offset += 4;
				}
			}

			if (Coop.Socket != null && Coop.Socket.IsConnected)
			{
				Coop.Socket.SendRawBinary(packet);
			}
		}

		private static void PostTick()
		{
			TotalFrames++;

			List<HostEvent> evs;
			if (eventBuffer.TryGetValue(CurrentFrame, out evs) && evs != null)
			{
				for (int i = 0; i < evs.Count; i++)
				{
					ExecuteHostEvent(evs[i]);
				}
				eventBuffer.Remove(CurrentFrame);
			}

			TryPendingDeals();

			if (!SegmentRunning) return;

			int life0 = 0;
			int life1 = 0;
			if (BattleCoreMain.instance != null)
			{
				var p0 = BattleCoreMain.instance.getPlayerInterface(0);
				var p1 = BattleCoreMain.instance.getPlayerInterface(1);
				if (p0 != null) life0 = (int)p0.getLife();
				if (p1 != null) life1 = (int)p1.getLife();
			}

			if (IsHost() && !segEndPending)
			{
				float battleTime = GameInfoInterface.GetBattleTime();
				bool isKo = (life0 <= 0 || life1 <= 0);
				bool isTimeout = (battleTime <= 0f);

				if (isKo || isTimeout)
				{
					uint loserSide = 0;
					if (life1 <= 0)
					{
						loserSide = 1; // CPU lost by KO
					}
					else if (life0 <= 0)
					{
						loserSide = 0; // Human lost by KO
					}
					else
					{
						int humanMax = Math.Max(1, (ActiveRole == "host") ? HostMaxHp : GuestMaxHp);
						int cpuMax = Math.Max(1, CpuMaxHp);
						double humanPct = (double)life0 / (double)humanMax;
						double cpuPct = (double)life1 / (double)cpuMax;

						if (humanPct < cpuPct)
						{
							loserSide = 0; // Human lower HP%
						}
						else
						{
							loserSide = 1; // CPU lower HP% (or exact tie)
						}
						Log.Write(string.Format("coop: timeout seg={0} frame={1} hp0={2}/{3}({4:P1}) hp1={5}/{6}({7:P1}) loser={8}",
							CurrentSeg, CurrentFrame, life0, humanMax, humanPct, life1, cpuMax, cpuPct, loserSide == 1 ? "cpu" : "human"));
					}

					segEndPending = true;
					segEndFrame = CurrentFrame;
					int auth0 = Math.Max(0, life0);
					int auth1 = Math.Max(0, life1);
					uint packedHp = ((uint)(auth0 & 0xFFFF) << 16) | (uint)(auth1 & 0xFFFF);
					QueueHostEvent(new HostEvent(EV_HOST_HP, packedHp));
					HostEvent ev = new HostEvent(EV_SEG_END_KO, loserSide);
					QueueHostEvent(ev);
				}
			}
		}

		private static void QueueHostEvent(HostEvent ev)
		{
			pendingHostEvents.Add(ev);
		}

		private static uint MakeHandArg(int player, int part, int count, int c0, int c1, int c2)
		{
			return ((uint)(player & 1) << 31) |
				((uint)(part & 1) << 30) |
				((uint)(count & 7) << 27) |
				((uint)(c0 & 0x1FF) << 18) |
				((uint)(c1 & 0x1FF) << 9) |
				(uint)(c2 & 0x1FF);
		}

		private static void ApplyHand(int player, int[] cardIds, int count)
		{
			try
			{
				EngineEvent.ResetCard(player);
				List<string> idsList = new List<string>();
				for (int i = 0; i < count && i < cardIds.Length; i++)
				{
					int cid = cardIds[i];
					if (cid > 0)
					{
						EngineEvent.DealCard(player, cid, true);
						idsList.Add(cid.ToString());
					}
				}

				if (player == 0)
				{
					for (int i = 0; i < 5; i++) lastAppliedHand0[i] = (i < count) ? cardIds[i] : 0;
					lastAppliedCount0 = count;
					for (int i = 0; i < 5; i++) lastQueuedHand0[i] = lastAppliedHand0[i];
					lastQueuedCount0 = count;
				}
				else
				{
					for (int i = 0; i < 5; i++) lastAppliedHand1[i] = (i < count) ? cardIds[i] : 0;
					lastAppliedCount1 = count;
					for (int i = 0; i < 5; i++) lastQueuedHand1[i] = lastAppliedHand1[i];
					lastQueuedCount1 = count;
				}

				string idsStr = string.Join(",", idsList.ToArray());
				Log.Write(string.Format("coop: hand seg={0} frame={1} p={2} ids={3}", CurrentSeg, CurrentFrame, player, idsStr));
				WriteTraceLine(string.Format("HAND {0} p={1} ids={2}", CurrentFrame, player, idsStr));

				CheckHandVerification(player, cardIds, count);
			}
			catch (Exception e)
			{
				Log.Write(string.Format("coop: ApplyHand error p={0}: {1}", player, e.Message));
			}
		}

		private static void CheckHandVerification(int player, int[] wantCids, int count)
		{
			if (BattleCoreMain.instance == null) return;
			var pInf = BattleCoreMain.instance.getPlayerInterface(player);
			if (pInf == null) return;

			int numSlots = pInf.getWazaCardNum();
			if (numSlots <= 0) numSlots = (wantCids != null) ? count : 2;
			if (numSlots > 5) numSlots = 5;

			List<string> wantList = new List<string>();
			List<string> gotList = new List<string>();
			bool mismatch = false;
			for (int s = 0; s < numSlots; s++)
			{
				int wantCid = (wantCids != null && s < count && s < wantCids.Length) ? wantCids[s] : 0;
				wantList.Add(wantCid.ToString());

				var wc = pInf.getWazaCardInfo(s);
				int gotCid = (wc != null) ? (int)wc.id : 0;
				gotList.Add(gotCid.ToString());

				if (wantCid != 0 && wantCid != gotCid)
				{
					mismatch = true;
				}
			}

			string wantStr = string.Join(",", wantList.ToArray());
			string gotStr = string.Join(",", gotList.ToArray());
			Log.Write(string.Format("coop: hand check seg={0} frame={1} p={2} want={3} got={4}",
				CurrentSeg, CurrentFrame, player, wantStr, gotStr));
			if (mismatch || wantStr != gotStr)
			{
				Log.Write(string.Format("coop: HAND NOT APPLIED (engine deal rejected or slots full) seg={0} frame={1} p={2} want={3} got={4}",
					CurrentSeg, CurrentFrame, player, wantStr, gotStr));
			}
		}

		private static void EnsureDeckCards()
		{
			if (deckCards0.Count > 0 && deckCards1.Count > 0) return;
			try
			{
				BattleContext ctx = (MonoBehaviorServiceBase<BindingService>.Instance != null)
					? MonoBehaviorServiceBase<BindingService>.Instance.Context
					: null;
				if (ctx != null && ctx.Fighters != null)
				{
					if (deckCards0.Count == 0 && ctx.Fighters.Count > 0 && ctx.Fighters[0] != null)
					{
						PopulateDeckCardsFromFighterContext(ctx.Fighters[0], deckCards0);
					}
					if (deckCards1.Count == 0 && ctx.Fighters.Count > 1 && ctx.Fighters[1] != null)
					{
						PopulateDeckCardsFromFighterContext(ctx.Fighters[1], deckCards1);
					}
				}
			}
			catch (Exception ex)
			{
				Log.Write("coop: EnsureDeckCards error: " + ex.Message);
			}

			if (deckCards0.Count == 0) deckCards0.Add(10100);
			if (deckCards1.Count == 0) deckCards1.Add(10100);
		}

		private static void PopulateDeckCardsFromFighterContext(FighterContext fc, List<int> outList)
		{
			if (fc == null || outList == null) return;
			if (fc.Fighter != null && fc.Fighter.ActiveDeck != null && fc.Fighter.ActiveDeck.Cards != null)
			{
				for (int i = 0; i < fc.Fighter.ActiveDeck.Cards.Count; i++)
				{
					var c = fc.Fighter.ActiveDeck.Cards[i];
					if (c != null)
					{
						int cid = (c.CardDefinition != null) ? c.CardDefinition.InGameId : c.CardId;
						if (cid > 0) outList.Add(cid);
					}
				}
			}
			else if (fc.DeckContext != null && fc.DeckContext.Deck != null && fc.DeckContext.Deck.Cards != null)
			{
				for (int i = 0; i < fc.DeckContext.Deck.Cards.Count; i++)
				{
					var c = fc.DeckContext.Deck.Cards[i];
					if (c != null)
					{
						int cid = (c.CardDefinition != null) ? c.CardDefinition.InGameId : c.CardId;
						if (cid > 0) outList.Add(cid);
					}
				}
			}
		}

		private static void QueueOpeningHand(int player)
		{
			EnsureDeckCards();
			List<int> deck = (player == 0) ? deckCards0 : deckCards1;
			if (deck == null || deck.Count == 0)
			{
				Log.Write(string.Format("coop: QueueOpeningHand p={0} deck empty", player));
				return;
			}

			int handSize = 2;
			if (BattleCoreMain.instance != null)
			{
				var p = BattleCoreMain.instance.getPlayerInterface(player);
				if (p != null)
				{
					handSize = p.getWazaCardNum();
				}
			}
			if (handSize <= 0) handSize = 2;
			if (handSize > 5) handSize = 5;

			System.Random rng = (player == 0) ? dealRng0 : dealRng1;
			if (rng == null)
			{
				long seedVal = (Coop.Current != null) ? (long)Coop.Current.Seed : 0L;
				rng = new System.Random(unchecked((int)(seedVal ^ (long)CurrentSeg ^ (long)player)));
				if (player == 0) dealRng0 = rng; else dealRng1 = rng;
			}

			List<string> cidsStr = new List<string>();
			for (int i = 0; i < handSize; i++)
			{
				int cid = deck[rng.Next(deck.Count)];
				cidsStr.Add(cid.ToString());
				uint arg = ((uint)(player & 1) << 31) | (uint)(cid & 0x7FFFFFFF);
				QueueHostEvent(new HostEvent(EV_DEAL, arg));
			}

			Log.Write(string.Format("coop: queued opening hand p={0} count={1} ids={2}", player, handSize, string.Join(",", cidsStr.ToArray())));
		}

		private static void OnPlayerPlayedCard(int player, int slot)
		{
			try
			{
				EnsureDeckCards();
				List<int> deck = (player == 0) ? deckCards0 : deckCards1;
				if (deck == null || deck.Count == 0) return;

				System.Random rng = (player == 0) ? dealRng0 : dealRng1;
				if (rng == null)
				{
					long seedVal = (Coop.Current != null) ? (long)Coop.Current.Seed : 0L;
					int s = unchecked((int)(seedVal ^ (long)CurrentSeg ^ (long)player));
					rng = new System.Random(s);
					if (player == 0) dealRng0 = rng; else dealRng1 = rng;
				}

				int cid = deck[rng.Next(deck.Count)];
				uint arg = ((uint)(player & 1) << 31) | (uint)(cid & 0x7FFFFFFF);
				QueueHostEvent(new HostEvent(EV_DEAL, arg));
				Log.Write(string.Format("coop: queued deal p={0} slot={1} cid={2} at frame={3}", player, slot, cid, CurrentFrame));
			}
			catch (Exception ex)
			{
				Log.Write("coop: OnPlayerPlayedCard error: " + ex.Message);
			}
		}

		private static void ExecuteHostEvent(HostEvent ev)
		{
			if (ev.Type == EV_HOST_HP)
			{
				authoritativeHumanHp = (int)((ev.Arg >> 16) & 0xFFFF);
				authoritativeCpuHp = (int)(ev.Arg & 0xFFFF);
				hasAuthoritativeHp = true;
			}
			else if (ev.Type == EV_TAG_AT)
			{
				EndSegment(false, (int)ev.Arg, true);
			}
			else if (ev.Type == EV_SEG_END_KO)
			{
				EndSegment(true, (int)ev.Arg, false);
			}
			else if (ev.Type == EV_SPOTTER)
			{
				EngineEvent.DealCard(0, (int)ev.Arg, true);
				WriteTraceLine(string.Format("DEAL {0} p=0 slot=-1 cid={1}", CurrentFrame, ev.Arg));
				ShowSupportBanner("SPOTTED!");
				SpotterCount++;
				Log.Write(string.Format("coop: support action kind=1 frame={0} card={1}", CurrentFrame, ev.Arg));
			}
			else if (ev.Type == EV_HYPE)
			{
				EngineEvent.DealCard(0, (int)ev.Arg, true);
				WriteTraceLine(string.Format("DEAL {0} p=0 slot=-1 cid={1}", CurrentFrame, ev.Arg));
				ShowSupportBanner("HYPE!");
				HypeCount++;
				Log.Write(string.Format("coop: support action kind=2 frame={0} card={1}", CurrentFrame, ev.Arg));
			}
			else if (ev.Type == EV_CPU_ATTACK)
			{
				if (!IsActiveHuman())
				{
					SpotterPromptFrames = 30;
				}
			}
			else if (ev.Type == EV_SET_HAND)
			{
				uint arg = ev.Arg;
				int p = (int)((arg >> 31) & 1);
				int part = (int)((arg >> 30) & 1);
				int count = (int)((arg >> 27) & 7);
				int c0 = (int)((arg >> 18) & 0x1FF);
				int c1 = (int)((arg >> 9) & 0x1FF);
				int c2 = (int)(arg & 0x1FF);

				if (count <= 3)
				{
					ApplyHand(p, new int[] { c0, c1, c2 }, count);
				}
				else
				{
					int[] pending = (p == 0) ? pendingHandP0 : pendingHandP1;
					if (part == 0)
					{
						pending[0] = c0;
						pending[1] = c1;
						pending[2] = c2;
						if (p == 0) pendingHandCountP0 = count;
						else pendingHandCountP1 = count;
					}
					else
					{
						int totalCount = (p == 0) ? pendingHandCountP0 : pendingHandCountP1;
						if (totalCount <= 0) totalCount = count;
						ApplyHand(p, new int[] { pending[0], pending[1], pending[2], c0, c1 }, totalCount);
					}
				}

				if (CurrentFrame >= handSyncExecuteFrame)
				{
					handSyncPending = false;
				}
			}
			else if (ev.Type == EV_DEAL)
			{
				uint arg = ev.Arg;
				int p = (int)((arg >> 31) & 1);
				int cid = (int)(arg & 0x7FFFFFFF);
				var list = (p == 0) ? pendingDeals0 : pendingDeals1;
				list.Add(new PendingDeal(p, cid));
			}
		}

		private static void TryPendingDeals()
		{
			TryPendingDealsForPlayer(0);
			TryPendingDealsForPlayer(1);
		}

		private static void TryPendingDealsForPlayer(int p)
		{
			List<PendingDeal> pending = (p == 0) ? pendingDeals0 : pendingDeals1;
			if (pending == null || pending.Count == 0) return;
			if (BattleCoreMain.instance == null) return;

			var pInf = BattleCoreMain.instance.getPlayerInterface(p);
			if (pInf == null) return;

			int numSlots = pInf.getWazaCardNum();
			if (numSlots <= 0) numSlots = 2;
			if (numSlots > 5) numSlots = 5;

			List<int> currentSlots = new List<int>();
			for (int s = 0; s < numSlots; s++)
			{
				var wc = pInf.getWazaCardInfo(s);
				int gotCid = (wc != null) ? (int)wc.id : 0;
				if (gotCid > 0) currentSlots.Add(gotCid);
			}

			List<int> unmatchedSlots = new List<int>(currentSlots);

			int idx = 0;
			while (idx < pending.Count)
			{
				PendingDeal pd = pending[idx];

				// 1. Never re-deal a card the readback already shows
				if (unmatchedSlots.Contains(pd.Cid))
				{
					unmatchedSlots.Remove(pd.Cid);
					pending.RemoveAt(idx);
					Log.Write(string.Format("coop: deal applied seg={0} frame={1} p={2} cid={3} tries={4}",
						CurrentSeg, CurrentFrame, p, pd.Cid, pd.Tries));
					continue;
				}

				// 2. Count how many copies of pd.Cid currently exist in currentSlots
				int countBefore = 0;
				for (int i = 0; i < currentSlots.Count; i++)
				{
					if (currentSlots[i] == pd.Cid) countBefore++;
				}

				// Attempt deal
				pd.Tries++;
				EngineEvent.DealCard(p, pd.Cid, true);

				// 3. Read back
				currentSlots.Clear();
				for (int s = 0; s < numSlots; s++)
				{
					var wc = pInf.getWazaCardInfo(s);
					int gotCid = (wc != null) ? (int)wc.id : 0;
					if (gotCid > 0) currentSlots.Add(gotCid);
				}

				int countAfter = 0;
				for (int i = 0; i < currentSlots.Count; i++)
				{
					if (currentSlots[i] == pd.Cid) countAfter++;
				}

				// 4. Drop the entry only when the readback shows it
				if (countAfter > countBefore)
				{
					Log.Write(string.Format("coop: deal applied seg={0} frame={1} p={2} cid={3} tries={4}",
						CurrentSeg, CurrentFrame, p, pd.Cid, pd.Tries));
					pending.RemoveAt(idx);
					continue;
				}
				else
				{
					// Engine rejected the deal or slots full. Stop trying this frame.
					break;
				}
			}
		}

		private static void EndSegment(bool isKoOrTimeout, int loserSideOrNewHp, bool isTag)
		{
			Coop.ClearCachedUIBattle();
			handSyncPending = false;
			SegmentRunning = false;
			segmentLoaded = false;
			expectedStartHp0 = 0;
			expectedStartHp1 = 0;
			pendingDeals0.Clear();
			pendingDeals1.Clear();
			Coop.Active = false;
			InSegmentTransition = true;
			prevKey0 = 0;
			prevKey1 = 0;
			deckCards0.Clear();
			deckCards1.Clear();
			dealRng0 = null;
			dealRng1 = null;

			BCInterfaceUnity.FighterActionOccured -= OnFighterActionOccurred;
			DeckContext.CardPlayedEvent -= OnCardPlayedForTrace;

			int life0 = 0;
			int life1 = 0;
			if (hasAuthoritativeHp)
			{
				life0 = authoritativeHumanHp;
				life1 = authoritativeCpuHp;
			}
			else if (BattleCoreMain.instance != null)
			{
				var p0 = BattleCoreMain.instance.getPlayerInterface(0);
				var p1 = BattleCoreMain.instance.getPlayerInterface(1);
				if (p0 != null) life0 = (int)Math.Max(0f, p0.getLife());
				if (p1 != null) life1 = (int)Math.Max(0f, p1.getLife());
			}

			if (ActiveRole == "host")
			{
				HostHp = life0;
			}
			else
			{
				GuestHp = life0;
			}
			CpuHp = life1;

			if (isTag)
			{
				if (ActiveRole == "host") GuestHp = loserSideOrNewHp;
				else HostHp = loserSideOrNewHp;
			}

			int damageDone = Math.Max(0, SegmentStartCpuHp - life1);
			if (ActiveRole == "host") HostTotalDamage += damageDone;
			else GuestTotalDamage += damageDone;

			WriteTraceLine(string.Format("END seg={0} frame={1} hp0={2} hp1={3} auth={4}",
				CurrentSeg, CurrentFrame, life0, life1, hasAuthoritativeHp));
			CloseTrace();

			Log.Write(string.Format("coop: seg end seg={0} active={1} cpu={2} hp0={3} hp1={4} auth={5} frames={6} desyncs={7} loser={8}",
				CurrentSeg, ActiveRole, CpuIndex, life0, life1, hasAuthoritativeHp, CurrentFrame, DesyncCount, isKoOrTimeout ? loserSideOrNewHp.ToString() : "tag"));

			if (!isKoOrTimeout || (life0 > 0 && life1 > 0))
			{
				try
				{
					if (MonoBehaviorServiceBase<BindingService>.Instance != null)
					{
						MonoBehaviorServiceBase<BindingService>.Instance.ForceQuitBattle(false);
					}
				}
				catch (Exception ex)
				{
					Log.Write("coop: ForceQuitBattle error: " + ex.Message);
				}
			}

			string banner = "K.O.";
			if (isTag)
			{
				banner = "TAG!";
				TagsCount++;
				Log.Write(string.Format("coop: tag seg={0} active={1} benched_hp={2}", CurrentSeg, ActiveRole, loserSideOrNewHp));
			}
			else if (life0 > 0 && life1 > 0)
			{
				banner = "TIME OUT";
			}
			ShowTransitionBanner(banner, 1.5f);

			bool runOver = false;
			string outcome = "";

			bool cpuLost = isKoOrTimeout && (loserSideOrNewHp == 1);
			bool humanLost = isKoOrTimeout && (loserSideOrNewHp == 0);

			if (cpuLost)
			{
				CpuHp = 0;
				CpuIndex++;
				int totalCpu = (Coop.Current != null && Coop.Current.CpuFighters != null) ? Coop.Current.CpuFighters.Count : 3;
				if (CpuIndex >= 3 || CpuIndex >= totalCpu)
				{
					runOver = true;
					outcome = "win";
				}
			}
			else if (humanLost)
			{
				if (ActiveRole == "host") HostHp = 0;
				else GuestHp = 0;

				int partnerHp = (ActiveRole == "host") ? GuestHp : HostHp;
				if (partnerHp <= 0)
				{
					runOver = true;
					outcome = "loss";
				}
				else
				{
					ActiveRole = (ActiveRole == "host") ? "guest" : "host";
					BenchEnterTime = Time.time;
				}
			}
			else if (isTag)
			{
				ActiveRole = (ActiveRole == "host") ? "guest" : "host";
				BenchEnterTime = Time.time;
			}

			if (runOver)
			{
				StartCoroutineHelper(WaitAndLeaveFight(1.5f, outcome));
			}
			else
			{
				try
				{
					if (MonoBehaviorServiceBase<BindingService>.Instance != null)
					{
						MonoBehaviorServiceBase<BindingService>.Instance.BattleTeardown(null);
					}
				}
				catch (Exception ex)
				{
					Log.Write("coop: BattleTeardown error: " + ex.Message);
				}
				StartCoroutineHelper(WaitAndStartNextSegment(1.5f, CurrentSeg + 1));
			}
		}

		private static void StartCoroutineHelper(System.Collections.IEnumerator routine)
		{
			if (Coop.runnerInstance != null)
			{
				Coop.runnerInstance.StartCoroutine(routine);
			}
		}

		private static System.Collections.IEnumerator WaitAndStartNextSegment(float delay, int nextSeg)
		{
			yield return new WaitForSeconds(delay);
			StartSegment(nextSeg);
		}

		private static System.Collections.IEnumerator WaitAndLeaveFight(float delay, string outcome)
		{
			yield return new WaitForSeconds(delay);
			LeaveFightToMenu(delegate
			{
				ShowResultsScreen(outcome);
			});
		}

		public static void LeaveFightToMenu(Action onComplete)
		{
			CloseTrace();
			try
			{
				if (ServiceBase<UIResourceService>.Instance != null)
				{
					ServiceBase<UIResourceService>.Instance.ReloadOutgameAssets(delegate
					{
						try
						{
							if (CameraService.Instance != null)
							{
								CameraService.Instance.EnableCamerasFromMask(CameraService.OutGameCameraMask, true);
							}
							if (Singleton<ViewManager>.Instance != null)
							{
								Singleton<ViewManager>.Instance.ShowPanel(PanelConstants.ePanelType.pLoadingScreen, true, delegate(PanelInfo p)
								{
									if (p != null)
									{
										LoadingScreenController ctrl = p.GetComponent<LoadingScreenController>();
										if (ctrl != null)
										{
											LoadingScreenModel model = new LoadingScreenModel();
											model.DisplayToolTip = true;
											model.OnFadeComplete = delegate
											{
												if (MonoBehaviorServiceBase<BindingService>.Instance != null)
												{
													MonoBehaviorServiceBase<BindingService>.Instance.FinishUnloadFightScene(delegate
													{
														if (onComplete != null) onComplete();
													});
												}
												else
												{
													if (onComplete != null) onComplete();
												}
											};
											ctrl.SetParameters(model);
											return;
										}
									}
									if (MonoBehaviorServiceBase<BindingService>.Instance != null)
									{
										MonoBehaviorServiceBase<BindingService>.Instance.FinishUnloadFightScene(delegate
										{
											if (onComplete != null) onComplete();
										});
									}
									else if (onComplete != null)
									{
										onComplete();
									}
								});
							}
							else
							{
								if (MonoBehaviorServiceBase<BindingService>.Instance != null)
								{
									MonoBehaviorServiceBase<BindingService>.Instance.FinishUnloadFightScene(delegate
									{
										if (onComplete != null) onComplete();
									});
								}
								else if (onComplete != null)
								{
									onComplete();
								}
							}
						}
						catch (Exception ex)
						{
							Log.Write("coop: LeaveFightToMenu inner error: " + ex.Message);
							if (onComplete != null) onComplete();
						}
					});
				}
				else
				{
					if (onComplete != null) onComplete();
				}
			}
			catch (Exception e)
			{
				Log.Write("coop: LeaveFightToMenu error: " + e.Message);
				if (onComplete != null) onComplete();
			}
		}

		public static void ShowResultsScreen(string outcome)
		{
			CloseTrace();
			InSegmentTransition = false;
			SegmentRunning = false;
			Coop.Active = false;
			ShowResults = true;
			RunOutcome = outcome;

			if (IsHost() && Coop.Socket != null && Coop.Socket.IsConnected)
			{
				JObj eMsg = new JObj();
				eMsg.Set("outcome", outcome);
				eMsg.Set("cpu_kos", Math.Min(3, CpuIndex));
				Coop.Socket.SendJson((byte)'E', Json.Write(eMsg));
			}

			try
			{
				if (MonoBehaviorServiceBase<BindingService>.Instance != null)
				{
					MonoBehaviorServiceBase<BindingService>.Instance.State = BindingService.States.MainMenu;
				}
				if (Singleton<ViewManager>.Instance != null)
				{
					Singleton<ViewManager>.Instance.ShowPanel(PanelConstants.ePanelType.pMap, true, null);
				}
			}
			catch (Exception ex)
			{
				Log.Write("coop: return to menu error: " + ex.Message);
			}

			int myHp = (MyRole == "host") ? HostHp : GuestHp;
			PostResultsAndClaim(outcome, Math.Min(3, CpuIndex), myHp, TotalFrames, DesyncCount, LastCrc);
		}

		private static void PostResultsAndClaim(string outcome, int cpuKos, int myHpLeft, int frames, int desyncs, uint crc)
		{
			ThreadPool.QueueUserWorkItem(delegate
			{
				try
				{
					int runId = (Coop.Current != null) ? Coop.Current.RunId : 0;
					JObj body = new JObj();
					body.Set("run_id", runId);
					body.Set("outcome", outcome);
					body.Set("cpu_kos", cpuKos);
					body.Set("hp_left", myHpLeft);
					body.Set("frames", frames);
					body.Set("desyncs", desyncs);
					body.Set("crc", crc);

					int sc;
					string err;
					Online.CallV2WithAuth("POST", "/v2/coop/result", Json.Write(body), out sc, out err);
					Log.Write(string.Format("coop: result posted run={0} outcome={1} status={2}", runId, outcome, sc));

					if (runId <= 0) return;

					int elapsed = 0;
					while (elapsed < 60)
					{
						Thread.Sleep(2000);
						elapsed += 2;

						int getSc;
						string getErr;
						JObj runResp = Online.CallV2WithAuth("GET", "/v2/coop/run/" + runId, null, out getSc, out getErr);
						if (runResp != null && getSc == 200)
						{
							string status = runResp.Str("status", "");
							if (status != "running" && (runResp.Bool("final", false) || status == "done" || status == "abort"))
							{
								ClaimReward(runId, runResp);
								break;
							}
						}
					}
				}
				catch (Exception ex)
				{
					Log.Write("coop: result post/claim thread failed: " + ex.Message);
				}
			});
		}

		private static void ClaimReward(int runId, JObj runResp)
		{
			try
			{
				string serverUrl = (Online.Url() ?? "").Trim().TrimEnd('/');
				string claimKey = serverUrl + "|" + runId;

				string dataDir = Server.DataDir;
				if (string.IsNullOrEmpty(dataDir))
				{
					dataDir = Path.Combine(Application.persistentDataPath, "tekkenoffline");
				}
				string claimedFile = Path.Combine(dataDir, "coop_claimed.txt");
				HashSet<string> claimedKeys = new HashSet<string>();
				if (File.Exists(claimedFile))
				{
					string[] lines = File.ReadAllLines(claimedFile);
					for (int i = 0; i < lines.Length; i++)
					{
						string tr = lines[i].Trim();
						if (!string.IsNullOrEmpty(tr)) claimedKeys.Add(tr);
					}
				}

				string role = (Coop.Current != null) ? Coop.Current.Role : "host";
				JObj rew = null;
				if (runResp != null)
				{
					if (runResp.Has("reward"))
					{
						rew = runResp.Obj("reward");
					}
					else if (role == "host" && runResp.Has("reward_host"))
					{
						rew = runResp.Obj("reward_host");
					}
					else if (role == "guest" && runResp.Has("reward_guest"))
					{
						rew = runResp.Obj("reward_guest");
					}
				}

				long coins = 0;
				long xc = 0;
				if (rew != null)
				{
					coins = rew.Long("coins", rew.Long("SC", 0));
					xc = rew.Long("xc", rew.Long("XC", 0));
				}

				bool alreadyClaimed = claimedKeys.Contains(claimKey) || claimedKeys.Contains(runId.ToString());
				if (alreadyClaimed)
				{
					Log.Write(string.Format("coop: run {0} reward already claimed for {1}", runId, serverUrl));
					ResultsRewardText = string.Format("+{0} Coins, +{1} XC (already claimed)", coins, xc);
					return;
				}

				if (coins > 0)
				{
					string coinBundle = Grants.NearestBundle("coinbundle_", coins);
					if (!string.IsNullOrEmpty(coinBundle))
					{
						Grants.Grant(coinBundle, 1);
					}
					else
					{
						Game.Credit("SC", coins);
					}
				}

				if (xc > 0)
				{
					string xpBundle = Grants.NearestBundle("xpbundle_", xc);
					if (!string.IsNullOrEmpty(xpBundle))
					{
						Grants.Grant(xpBundle, 1);
					}
					else
					{
						Game.Credit("XC", xc);
					}
				}

				File.AppendAllText(claimedFile, claimKey + Environment.NewLine);
				ResultsRewardText = string.Format("+{0} Coins, +{1} XC", coins, xc);
				Log.Write(string.Format("coop: reward claimed run={0} coins={1} xc={2}", runId, coins, xc));
			}
			catch (Exception ex)
			{
				Log.Write("coop: ClaimReward failed: " + ex.Message);
			}
		}

		private static void SendChecksum(int frame)
		{
			if (!epochStarted) return;

			int life0 = 0;
			int life1 = 0;
			if (BattleCoreMain.instance != null)
			{
				var p0 = BattleCoreMain.instance.getPlayerInterface(0);
				var p1 = BattleCoreMain.instance.getPlayerInterface(1);
				if (p0 != null) life0 = (int)p0.getLife();
				if (p1 != null) life1 = (int)p1.getLife();
			}
			float battleTime = GameInfoInterface.GetBattleTime();

			byte[] buf = new byte[16];
			WriteInt32BE(buf, 0, life0);
			WriteInt32BE(buf, 4, life1);
			byte[] fBytes = BitConverter.GetBytes(battleTime);
			if (BitConverter.IsLittleEndian) Array.Reverse(fBytes);
			Buffer.BlockCopy(fBytes, 0, buf, 8, 4);
			WriteUInt32BE(buf, 12, (uint)frame);

			uint crc = Crc32.Compute(buf, 0, 16);
			LastCrc = crc;
			localCrcs[frame] = crc;
			localSnapshots[frame] = new ChecksumSnapshot(crc, life0, life1, battleTime);

			byte[] kPacket = new byte[23];
			kPacket[0] = (byte)'K';
			WriteUInt32BE(kPacket, 1, (uint)frame);
			WriteUInt16BE(kPacket, 5, (ushort)CurrentSeg);
			WriteUInt32BE(kPacket, 7, crc);
			WriteInt32BE(kPacket, 11, life0);
			WriteInt32BE(kPacket, 15, life1);
			Buffer.BlockCopy(fBytes, 0, kPacket, 19, 4);

			if (Coop.Socket != null && Coop.Socket.IsConnected)
			{
				Coop.Socket.SendRawBinary(kPacket);
			}
		}

		public static void OnRunFrame(byte[] msg)
		{
			if (msg == null || msg.Length == 0) return;
			if (ShowResults) return;

			byte type = msg[0];
			if (type == (byte)'F')
			{
				if (msg.Length < 8) return;
				ushort seg = ReadUInt16BE(msg, 5);
				if (seg < CurrentSeg) return;
				if (seg == CurrentSeg + 1)
				{
					if (nextSegPacketQueue.Count < 600) nextSegPacketQueue.Enqueue(msg);
					return;
				}
				if (seg > CurrentSeg + 1) return;

				if (!epochStarted)
				{
					if (preEpochPacketQueue.Count < 600) preEpochPacketQueue.Enqueue(msg);
					return;
				}
				OnFramePacket(msg);
			}
			else if (type == (byte)'K')
			{
				if (msg.Length < 9) return;
				ushort seg = (msg.Length >= 11) ? ReadUInt16BE(msg, 5) : (ushort)CurrentSeg;
				if (seg < CurrentSeg) return;
				if (seg == CurrentSeg + 1)
				{
					if (nextSegPacketQueue.Count < 600) nextSegPacketQueue.Enqueue(msg);
					return;
				}
				if (seg > CurrentSeg + 1) return;

				if (!epochStarted)
				{
					if (preEpochPacketQueue.Count < 600) preEpochPacketQueue.Enqueue(msg);
					return;
				}
				OnChecksumPacket(msg);
			}
			else if (type == (byte)'Q')
			{
				OnTagRequestPacket(msg);
			}
			else if (type == (byte)'q')
			{
				OnTagReadyPacket(msg);
			}
			else if (type == (byte)'W')
			{
				OnCpuAttackWarningPacket(msg);
			}
			else if (type == (byte)'A')
			{
				if (msg.Length >= 2 && msg[1] == 10)
				{
					ushort seg = (msg.Length >= 7) ? (ushort)msg[6] : (ushort)CurrentSeg;
					if (seg < CurrentSeg) return;
					if (seg == CurrentSeg + 1)
					{
						if (nextSegPacketQueue.Count < 600) nextSegPacketQueue.Enqueue(msg);
						return;
					}
					if (seg > CurrentSeg + 1) return;
				}
				OnSupportActionPacket(msg);
			}
			else if (type == (byte)'X')
			{
				OnPeerLeftPacket(msg);
			}
			else if (type == (byte)'w')
			{
				OnPeerDroppedPacket(msg);
			}
			else if (type == (byte)'r')
			{
				OnPeerReconnectedPacket(msg);
			}
			else if (type == (byte)'y')
			{
				OnReconnectResponsePacket(msg);
			}
		}

		public static void OnFramePacket(byte[] msg)
		{
			if (msg == null || msg.Length < 8) return;
			uint frame = ReadUInt32BE(msg, 1);
			ushort seg = ReadUInt16BE(msg, 5);
			byte slotMask = msg[7];

			if (seg != CurrentSeg) return;

			PeerSegmentStarted = true;
			LastReceivedPeerFrame = frame;

			int offset = 8;
			uint k0 = 0;
			uint k1 = 0;
			if ((slotMask & 1) != 0 && offset + 4 <= msg.Length)
			{
				k0 = ReadUInt32BE(msg, offset);
				offset += 4;
			}
			if ((slotMask & 2) != 0 && offset + 4 <= msg.Length)
			{
				k1 = ReadUInt32BE(msg, offset);
				offset += 4;
			}

			if (frame < 65536)
			{
				if (pendingDeals0.Count > 0)
				{
					k0 &= ~CARD_KEY_MASK;
				}
				if (pendingDeals1.Count > 0)
				{
					k1 &= ~CARD_KEY_MASK;
				}

				if (IsHost() && handSyncPending && frame <= handSyncExecuteFrame)
				{
					k0 &= ~CARD_KEY_MASK;
					k1 &= ~CARD_KEY_MASK;
				}

				if ((slotMask & 1) != 0)
				{
					slotBuffer[frame].Key0 = k0;
					slotBuffer[frame].HasKey0 = true;
				}
				if ((slotMask & 2) != 0)
				{
					slotBuffer[frame].Key1 = k1;
					slotBuffer[frame].HasKey1 = true;
				}
			}

			if (offset < msg.Length)
			{
				byte nEv = msg[offset++];
				for (int i = 0; i < nEv && offset + 5 <= msg.Length; i++)
				{
					byte evType = msg[offset++];
					uint evArg = ReadUInt32BE(msg, offset);
					offset += 4;

					List<HostEvent> list;
					if (!eventBuffer.TryGetValue((int)frame, out list))
					{
						list = new List<HostEvent>();
						eventBuffer[(int)frame] = list;
					}
					list.Add(new HostEvent(evType, evArg));
				}
			}
		}

		public static void OnChecksumPacket(byte[] msg)
		{
			if (msg == null || msg.Length < 9) return;
			uint frame = ReadUInt32BE(msg, 1);
			ushort seg = (msg.Length >= 11) ? ReadUInt16BE(msg, 5) : (ushort)CurrentSeg;
			uint peerCrc = (msg.Length >= 11) ? ReadUInt32BE(msg, 7) : ReadUInt32BE(msg, 5);

			if (seg != CurrentSeg) return;
			if (segEndPending || HasQueuedEndEvent() || (segEndFrame >= 0 && frame >= segEndFrame)) return;

			if (IsHost())
			{
				uint myCrc;
				if (localCrcs.TryGetValue((int)frame, out myCrc))
				{
					if (myCrc != peerCrc)
					{
						DesyncCount++;
						int peerLife0 = (msg.Length >= 23) ? ReadInt32BE(msg, 11) : -1;
						int peerLife1 = (msg.Length >= 23) ? ReadInt32BE(msg, 15) : -1;
						float peerTime = 0f;
						if (msg.Length >= 23)
						{
							byte[] tb = new byte[4];
							Buffer.BlockCopy(msg, 19, tb, 0, 4);
							if (BitConverter.IsLittleEndian) Array.Reverse(tb);
							peerTime = BitConverter.ToSingle(tb, 0);
						}

						ChecksumSnapshot snap;
						if (localSnapshots.TryGetValue((int)frame, out snap))
						{
							Log.Write(string.Format("coop: desync seg {0} frame {1} local_crc={2:X8}(hp0={3},hp1={4},time={5:F1}) peer_crc={6:X8}(hp0={7},hp1={8},time={9:F1})",
								CurrentSeg, frame, snap.Crc, snap.Life0, snap.Life1, snap.BattleTime,
								peerCrc, peerLife0, peerLife1, peerTime));
						}
						else
						{
							Log.Write(string.Format("coop: desync seg {0} frame {1} local_crc={2:X8} peer_crc={3:X8}(hp0={4},hp1={5},time={6:F1})",
								CurrentSeg, frame, myCrc, peerCrc, peerLife0, peerLife1, peerTime));
						}
					}
				}
			}
		}

		public static void OnTagRequestPacket(byte[] msg)
		{
			if (IsActiveHuman()) return;
			TagReadyPromptRemaining = 3.0f;
		}

		public static void OnTagReadyPacket(byte[] msg)
		{
			if (!IsHost()) return;
			if (msg.Length < 2 || msg[1] != 1) return;
			TriggerTagAtHost();
		}

		public static void TriggerTagAtHost()
		{
			if (segEndPending) return;

			int benchedHp = (ActiveRole == "host") ? GuestHp : HostHp;
			if (benchedHp <= 0) return;

			segEndPending = true;
			segEndFrame = CurrentFrame;

			int benchedMaxHp = (ActiveRole == "host") ? GuestMaxHp : HostMaxHp;
			float stay = Time.time - BenchEnterTime;
			int newHp = CalculateBenchRegen(benchedHp, benchedMaxHp, stay);

			int life0 = 0;
			int life1 = 0;
			if (BattleCoreMain.instance != null)
			{
				var p0 = BattleCoreMain.instance.getPlayerInterface(0);
				var p1 = BattleCoreMain.instance.getPlayerInterface(1);
				if (p0 != null) life0 = (int)p0.getLife();
				if (p1 != null) life1 = (int)p1.getLife();
			}
			int auth0 = Math.Max(0, life0);
			int auth1 = Math.Max(0, life1);
			uint packedHp = ((uint)(auth0 & 0xFFFF) << 16) | (uint)(auth1 & 0xFFFF);

			QueueHostEvent(new HostEvent(EV_HOST_HP, packedHp));
			HostEvent ev = new HostEvent(EV_TAG_AT, (uint)newHp);
			QueueHostEvent(ev);
		}

		public static void OnTagButtonClicked()
		{
			if (!IsActiveHuman() || TagCooldownRemaining > 0f) return;
			int partnerHp = (ActiveRole == "host") ? GuestHp : HostHp;
			if (partnerHp <= 0) return;
			TagCooldownRemaining = 8.0f;

			byte[] qPacket = new byte[5];
			qPacket[0] = (byte)'Q';
			WriteUInt32BE(qPacket, 1, (uint)CurrentFrame);

			if (Coop.Socket != null && Coop.Socket.IsConnected)
			{
				Coop.Socket.SendRawBinary(qPacket);
			}
		}

		public static void OnTagReadyClicked()
		{
			TagReadyPromptRemaining = 0f;
			int myHp = (ActiveRole == "host") ? HostHp : GuestHp;
			if (myHp <= 0) return;

			if (IsHost())
			{
				TriggerTagAtHost();
			}
			else
			{
				byte[] qAns = new byte[2];
				qAns[0] = (byte)'q';
				qAns[1] = 1;
				if (Coop.Socket != null && Coop.Socket.IsConnected)
				{
					Coop.Socket.SendRawBinary(qAns);
				}
			}
		}

		public static void OnFighterActionOccurred(string mothead, bool isStart, int playerNo)
		{
			if (!Coop.Active || !SegmentRunning) return;
			if (isStart && playerNo == 1)
			{
				if (IsHost())
				{
					float spotterCooldown = 15.0f;
					if (Coop.Current != null && Coop.Current.Rules != null)
					{
						spotterCooldown = (float)Coop.Current.Rules.Num("spotter_cooldown_s", 15.0);
					}

					if (Time.time >= HostLastSpotterTime + spotterCooldown)
					{
						HostCpuAttackFrame = CurrentFrame;
						if (ActiveRole == "host")
						{
							byte[] wPacket = new byte[5];
							wPacket[0] = (byte)'W';
							WriteUInt32BE(wPacket, 1, (uint)CurrentFrame);
							if (Coop.Socket != null && Coop.Socket.IsConnected)
							{
								Coop.Socket.SendRawBinary(wPacket);
							}
							HostEvent ev = new HostEvent(EV_CPU_ATTACK, (uint)CurrentFrame);
							QueueHostEvent(ev);
						}
						else
						{
							SpotterPromptFrames = 30;
						}
					}
				}
			}
		}

		public static void OnCpuAttackWarningPacket(byte[] msg)
		{
			if (IsActiveHuman()) return;
			SpotterPromptFrames = 30;
		}

		public static void OnSupportActionPacket(byte[] msg)
		{
			if (msg == null || msg.Length < 2) return;
			byte kind = msg[1];

			if (kind == 10)
			{
				byte seg = (msg.Length >= 7) ? msg[6] : (byte)CurrentSeg;
				if (seg == (byte)CurrentSeg)
				{
					peerArmed = true;
					peerArmedTicks = (msg.Length >= 6) ? (int)ReadUInt32BE(msg, 2) : 0;
					Log.Write(string.Format("coop: peer armed received seg={0} peer_ticks={1}", CurrentSeg, peerArmedTicks));
					if (localArmed && !epochStarted)
					{
						StartEpoch();
					}
				}
				return;
			}

			if (!IsHost()) return;
			if (msg.Length < 6) return;
			uint frame = ReadUInt32BE(msg, 2);

			JObj activePick = (ActiveRole == "host") ? Coop.Current.Host.Obj("fighter") : Coop.Current.Guest.Obj("fighter");
			List<object> cards = activePick != null ? (activePick.Arr("cards") ?? activePick.Arr("deck")) : null;

			if (kind == 1)
			{
				float spotterCooldown = 15.0f;
				if (Coop.Current != null && Coop.Current.Rules != null)
				{
					spotterCooldown = (float)Coop.Current.Rules.Num("spotter_cooldown_s", 15.0);
				}

				if (Time.time >= HostLastSpotterTime + spotterCooldown && (CurrentFrame - HostCpuAttackFrame) <= 35)
				{
					HostLastSpotterTime = Time.time;
					int defCardId = FindDefensiveCard(cards);
					HostEvent ev = new HostEvent(EV_SPOTTER, (uint)defCardId);
					QueueHostEvent(ev);
				}
			}
			else if (kind == 2)
			{
				float hypeCooldown = 20.0f;
				if (Coop.Current != null && Coop.Current.Rules != null)
				{
					hypeCooldown = (float)Coop.Current.Rules.Num("hype_cooldown_s", 20.0);
				}

				if (Time.time >= HostLastHypeTime + hypeCooldown && (Time.time - LastHypeActionTime >= 7.5f))
				{
					HostLastHypeTime = Time.time;
					LastHypeActionTime = Time.time;
					int dmgCardId = FindHighestDamageCard(cards);
					HostEvent ev = new HostEvent(EV_HYPE, (uint)dmgCardId);
					QueueHostEvent(ev);
				}
			}
		}

		public static void SendSupportAction(byte kind)
		{
			if (IsHost())
			{
				byte[] aPacket = new byte[6];
				aPacket[0] = (byte)'A';
				aPacket[1] = kind;
				WriteUInt32BE(aPacket, 2, (uint)CurrentFrame);
				OnSupportActionPacket(aPacket);
			}
			else
			{
				byte[] aPacket = new byte[6];
				aPacket[0] = (byte)'A';
				aPacket[1] = kind;
				WriteUInt32BE(aPacket, 2, (uint)CurrentFrame);
				if (Coop.Socket != null && Coop.Socket.IsConnected)
				{
					Coop.Socket.SendRawBinary(aPacket);
				}
			}
		}

		public static void Update()
		{
			if (TagCooldownRemaining > 0f)
			{
				TagCooldownRemaining -= Time.deltaTime;
				if (TagCooldownRemaining < 0f) TagCooldownRemaining = 0f;
			}

			if (TagReadyPromptRemaining > 0f)
			{
				TagReadyPromptRemaining -= Time.deltaTime;
				if (TagReadyPromptRemaining < 0f) TagReadyPromptRemaining = 0f;
			}

			if (SpotterPromptFrames > 0)
			{
				SpotterPromptFrames--;
			}

			if (TransitionBannerRemaining > 0f)
			{
				TransitionBannerRemaining -= Time.deltaTime;
				if (TransitionBannerRemaining < 0f) TransitionBannerRemaining = 0f;
			}

			if (SupportBannerRemaining > 0f)
			{
				SupportBannerRemaining -= Time.deltaTime;
				if (SupportBannerRemaining < 0f) SupportBannerRemaining = 0f;
			}

			if (Coop.Active && !IsActiveHuman())
			{
				UpdateBenchTouch();
			}

			if (Coop.Current != null && !ShowResults)
			{
				if (Coop.Socket == null || !Coop.Socket.IsConnected)
				{
					if (!IsReconnecting)
					{
						IsReconnecting = true;
						ReconnectStartTime = Time.realtimeSinceStartup;
						lastReconnectAttemptTime = 0f;
					}

					float el = Time.realtimeSinceStartup - ReconnectStartTime;
					if (el > 15.0f)
					{
						IsReconnecting = false;
						EndRunAbort(IsHost() ? "partner_left" : "host_left");
					}
					else if (Time.realtimeSinceStartup - lastReconnectAttemptTime >= 2.0f)
					{
						lastReconnectAttemptTime = Time.realtimeSinceStartup;
						if (Coop.Socket != null)
						{
							Coop.Socket.Reconnect(Coop.Current.RunId, (int)LastReceivedPeerFrame);
						}
					}
				}
				else
				{
					IsReconnecting = false;
				}
			}
		}

		private static void UpdateBenchTouch()
		{
			if (Input.GetMouseButtonDown(0))
			{
				SwipeStartY = Input.mousePosition.y;
				SwipeTracking = true;
			}
			else if (Input.GetMouseButton(0) && SwipeTracking)
			{
				float dy = Mathf.Abs(Input.mousePosition.y - SwipeStartY);
				if (dy > Screen.height * 0.10f)
				{
					SwipeTracking = false;
					if (SpotterPromptFrames > 0)
					{
						SpotterPromptFrames = 0;
						SendSupportAction(1);
					}
				}
			}
			if (Input.GetMouseButtonUp(0))
			{
				if (SwipeTracking)
				{
					SwipeTracking = false;
					float period = 0.75f;
					float phase = Time.time % period;
					float dist = Mathf.Min(phase, period - phase);
					if (dist <= 0.120f)
					{
						HypeHits++;
						if (HypeHits >= 10)
						{
							HypeHits = 0;
							SendSupportAction(2);
						}
					}
				}
			}
		}

		public static void EndRunAbort(string reason)
		{
			Log.Write("coop: run aborted: " + reason);
			AbortReason = reason;
			CloseTrace();
			EndSegment(true, 0, false);
			LeaveFightToMenu(delegate
			{
				ShowResultsScreen("abort");
			});
		}

		public static void OnPeerLeftPacket(byte[] msg)
		{
			string why = "partner_left";
			try
			{
				string json = Encoding.UTF8.GetString(msg, 1, msg.Length - 1);
				JObj obj = Json.ParseObj(json);
				if (obj != null) why = obj.Str("why", why);
			}
			catch (Exception) { }

			Log.Write("coop: peer left: " + why);
			if (Coop.Active || SegmentRunning)
			{
				EndRunAbort(why);
			}
		}

		public static void OnPeerDroppedPacket(byte[] msg)
		{
			IsReconnecting = true;
			ReconnectStartTime = Time.realtimeSinceStartup;
		}

		public static void OnPeerReconnectedPacket(byte[] msg)
		{
			IsReconnecting = false;
		}

		public static void OnReconnectResponsePacket(byte[] msg)
		{
			try
			{
				string json = Encoding.UTF8.GetString(msg, 1, msg.Length - 1);
				JObj obj = Json.ParseObj(json);
				if (obj != null && obj.Bool("ok", false))
				{
					IsReconnecting = false;
					Log.Write("coop: reconnected successfully");
				}
			}
			catch (Exception) { }
		}

		public static void ShowTransitionBanner(string text, float duration)
		{
			TransitionBannerText = text;
			TransitionBannerRemaining = duration;
		}

		public static void ShowSupportBanner(string text)
		{
			SupportBannerText = text;
			SupportBannerRemaining = 1.5f;
		}

		public static bool SkipAI()
		{
			if (Coop.Current == null) return false;
			return Coop.Current.Role == "guest";
		}

		private static void DrawResultsUI()
		{
			GUI.depth = -1002;
			float h = Screen.height;
			int font = Mathf.RoundToInt(h * 0.030f);
			GUI.skin.button.fontSize = font;
			GUI.skin.label.fontSize = font;

			float w = Mathf.Min(Screen.width * 0.85f, h * 1.4f);
			float ph = h * 0.85f;
			float pad = h * 0.02f;
			float row = h * 0.055f;
			Rect r = new Rect((Screen.width - w) / 2f, (h - ph) / 2f, w, ph);

			GUI.Box(new Rect(0, 0, Screen.width, h), "");
			GUI.Box(r, "");
			GUI.Box(r, "");

			float x = r.x + pad;
			float iw = w - pad * 2f;
			float y = r.y + pad;

			string title = "VICTORY!";
			if (RunOutcome == "loss") title = "DEFEAT";
			else if (RunOutcome == "abort") title = "RUN ABORTED";

			GUI.Label(new Rect(x, y, iw, row * 1.3f), title);
			y += row * 1.3f + pad;

			if (!string.IsNullOrEmpty(AbortReason))
			{
				GUI.Label(new Rect(x, y, iw, row), AbortReason);
				y += row;
			}

			GUI.Label(new Rect(x, y, iw, row), string.Format("CPU Fighters Defeated: {0} / 3", Math.Min(3, CpuIndex)));
			y += row;

			GUI.Label(new Rect(x, y, iw, row), "Damage Dealt:");
			y += row;
			GUI.Label(new Rect(x + pad, y, iw - pad, row), string.Format("Host: {0} dmg    Guest: {1} dmg", HostTotalDamage, GuestTotalDamage));
			y += row;

			GUI.Label(new Rect(x, y, iw, row), string.Format("Tags Used: {0}", TagsCount));
			y += row;

			GUI.Label(new Rect(x, y, iw, row), string.Format("Support Actions: Spotter: {0}    Hype: {1}", SpotterCount, HypeCount));
			y += row;

			GUI.Label(new Rect(x, y, iw, row), string.Format("Desyncs Detected: {0}", DesyncCount));
			y += row + pad;

			string rewStr = string.IsNullOrEmpty(ResultsRewardText) ? "Rewards: contacting server..." : ("Rewards: " + ResultsRewardText);
			GUI.Label(new Rect(x, y, iw, row * 1.2f), rewStr);
			y += row * 1.2f + pad * 2f;

			float btnW = (iw - pad) / 2f;
			if (GUI.Button(new Rect(x, r.yMax - row - pad, btnW, row), "Again"))
			{
				ShowResults = false;
				Coop.Current = null;
				Coop.Active = false;
				if (MyRole == "host")
				{
					CoopPanel.OpenLobby();
					if (Coop.Socket != null && Coop.Socket.IsConnected)
					{
						JObj cMsg = new JObj();
						cMsg.Set("tier", "dojo");
						Coop.Socket.SendJson((byte)'C', Json.Write(cMsg));
					}
				}
				else
				{
					CoopPanel.OpenJoin("");
				}
			}

			if (GUI.Button(new Rect(x + btnW + pad, r.yMax - row - pad, btnW, row), "Leave"))
			{
				ShowResults = false;
				Coop.Current = null;
				Coop.Active = false;
				if (Coop.Socket != null && Coop.Socket.IsConnected)
				{
					Coop.Socket.Send((byte)'X', new byte[0]);
					Coop.Socket.Close();
				}
			}
		}

		public static void OnGUI()
		{
			if (ShowResults)
			{
				DrawResultsUI();
				return;
			}

			if (!Coop.Active && !InSegmentTransition && !IsReconnecting) return;

			GUI.depth = -1001;
			float h = Screen.height;
			float w = Screen.width;
			int font = Mathf.RoundToInt(h * 0.035f);
			GUI.skin.button.fontSize = font;
			GUI.skin.label.fontSize = font;

			if (TransitionBannerRemaining > 0f)
			{
				GUI.Box(new Rect(0, h * 0.35f, w, h * 0.25f), "");
				GUI.Label(new Rect(0, h * 0.40f, w, h * 0.15f), TransitionBannerText);
			}

			if (SupportBannerRemaining > 0f)
			{
				GUI.Box(new Rect(w * 0.2f, h * 0.12f, w * 0.6f, h * 0.12f), "");
				GUI.Label(new Rect(w * 0.2f, h * 0.14f, w * 0.6f, h * 0.08f), SupportBannerText);
			}

			if (IsReconnecting)
			{
				float el = Time.realtimeSinceStartup - ReconnectStartTime;
				int rem = Mathf.Max(0, (int)Math.Ceiling(15.0f - el));
				GUI.Box(new Rect(w * 0.2f, h * 0.02f, w * 0.6f, h * 0.08f), "");
				GUI.Label(new Rect(w * 0.2f, h * 0.03f, w * 0.6f, h * 0.06f), string.Format("Waiting for partner... ({0}s)", rem));
			}
			else if (Coop.Active && StallStartTime > 0f && (Time.realtimeSinceStartup - StallStartTime > 0.5f))
			{
				GUI.Box(new Rect(w * 0.25f, h * 0.02f, w * 0.5f, h * 0.08f), "");
				GUI.Label(new Rect(w * 0.25f, h * 0.03f, w * 0.5f, h * 0.06f), "Waiting for partner…");
			}

			if (Coop.Active && epochStarted && IsActiveHuman())
			{
				int partnerHp = (ActiveRole == "host") ? GuestHp : HostHp;
				if (partnerHp > 0)
				{
					float btnW = Mathf.Max(w * 0.20f, 160f);
					float btnH = Mathf.Max(h * 0.10f, 60f);
					Rect tagRect = new Rect(w - btnW - 20f, h * 0.45f, btnW, btnH);

					if (TagCooldownRemaining > 0f)
					{
						GUI.enabled = false;
						GUI.Button(tagRect, string.Format("TAG ({0:0.0}s)", TagCooldownRemaining));
						GUI.enabled = true;
					}
					else
					{
						if (GUI.Button(tagRect, "TAG"))
						{
							OnTagButtonClicked();
						}
					}
				}
			}

			if (Coop.Active && epochStarted && !IsActiveHuman())
			{
				if (TagReadyPromptRemaining > 0f)
				{
					float pw = Mathf.Min(w * 0.60f, 400f);
					float ph = Mathf.Min(h * 0.25f, 160f);
					Rect pRect = new Rect((w - pw) / 2f, (h - ph) / 2f, pw, ph);
					if (GUI.Button(pRect, string.Format("PARTNER REQUESTS TAG!\n\nTAP TO READY ({0:0.0}s)", TagReadyPromptRemaining)))
					{
						OnTagReadyClicked();
					}
				}

				if (SpotterPromptFrames > 0)
				{
					GUI.Box(new Rect(w * 0.2f, h * 0.28f, w * 0.6f, h * 0.15f), "");
					GUI.Label(new Rect(w * 0.2f, h * 0.31f, w * 0.6f, h * 0.10f), "SWIPE!");
				}

				float beatPeriod = 0.75f;
				float phase = Time.time % beatPeriod;
				float dist = Mathf.Min(phase, beatPeriod - phase);
				bool onBeat = dist <= 0.120f;
				string beatIcon = onBeat ? "[ BEAT! ]" : "( . )";

				float mw = Mathf.Min(w * 0.50f, 320f);
				float mh = h * 0.10f;
				Rect mRect = new Rect(20f, h - mh - 20f, mw, mh);
				GUI.Box(mRect, "");
				string meterStr = string.Format("HYPE: [{0}/10]  {1}", HypeHits, beatIcon);
				GUI.Label(new Rect(mRect.x + 10f, mRect.y + 10f, mw - 20f, mh - 20f), meterStr);
			}
		}
	}

	internal sealed class CoopSocket
	{
		public enum SocketState
		{
			Disconnected,
			Connecting,
			Connected,
			Closed
		}

		private TcpClient tcp;
		private Stream stream;
		private Thread readerThread;
		private volatile bool connected;
		private readonly object sendLock = new object();
		private readonly object queueLock = new object();
		private readonly Queue<byte[]> receiveQueue = new Queue<byte[]>();
		private readonly Queue<byte[]> outgoingPending = new Queue<byte[]>();

		private int connectGen;
		private Stopwatch connectWatch;
		private long lastPingTime;
		private uint latestRtt;
		private long lastFrameMs;

		public SocketState State { get; private set; }
		public string LastError { get; private set; }
		public bool IsConnected { get { return State == SocketState.Connected; } }

		public long MsSinceLastFrame
		{
			get
			{
				if (connectWatch == null) return -1;
				return connectWatch.ElapsedMilliseconds - Interlocked.Read(ref lastFrameMs);
			}
		}

		public CoopSocket()
		{
			State = SocketState.Disconnected;
		}

		public void Connect()
		{
			Close();
			lock (sendLock)
			{
				outgoingPending.Clear();
			}
			State = SocketState.Connecting;
			LastError = null;
			int gen = Interlocked.Increment(ref connectGen);

			Thread t = new Thread(new ParameterizedThreadStart(ConnectWorker));
			t.IsBackground = true;
			t.Start(gen);
		}

		private void ConnectWorker(object arg)
		{
			int gen = (int)arg;
			TcpClient client = null;
			Stream netStream = null;

			try
			{
				string serverUrl = Online.Url();
				Uri uri = new Uri(serverUrl);
				string host = uri.Host;
				bool isHttps = uri.Scheme.Equals("https", StringComparison.OrdinalIgnoreCase);
				int defaultPort = isHttps ? 443 : 80;
				int port = uri.Port > 0 ? uri.Port : defaultPort;

				client = new TcpClient();
				client.NoDelay = true;
				client.SendTimeout = 4000;
				client.ReceiveTimeout = 4000;

				IAsyncResult ar = client.BeginConnect(host, port, null, null);
				bool success = ar.AsyncWaitHandle.WaitOne(4000);
				if (!success)
				{
					client.Close();
					throw new IOException("Connection timed out to " + host + ":" + port);
				}
				client.EndConnect(ar);

				if (gen != connectGen)
				{
					client.Close();
					return;
				}

				netStream = client.GetStream();
				if (isHttps)
				{
					try
					{
						SslStream ssl = new SslStream(netStream, false);
						ssl.AuthenticateAsClient(host);
						netStream = ssl;
						Log.Write("coop: tls on");
					}
					catch (Exception ex)
					{
						Log.Write("coop: tls failed: " + ex.Message);
						throw;
					}
				}

				if (gen != connectGen)
				{
					netStream.Close();
					client.Close();
					return;
				}

				byte[] nonce = new byte[16];
				RNGCryptoServiceProvider rng = new RNGCryptoServiceProvider();
				rng.GetBytes(nonce);
				string secKey = Convert.ToBase64String(nonce);

				StringBuilder req = new StringBuilder();
				req.Append("GET /v2/coop/ws HTTP/1.1\r\n");
				req.Append("Host: ").Append(host);
				if ((isHttps && port != 443) || (!isHttps && port != 80))
				{
					req.Append(":").Append(port);
				}
				req.Append("\r\n");
				req.Append("Upgrade: websocket\r\n");
				req.Append("Connection: Upgrade\r\n");
				req.Append("Sec-WebSocket-Key: ").Append(secKey).Append("\r\n");
				req.Append("Sec-WebSocket-Version: 13\r\n");
				string tok = Online.GetV2Token();
				if (!string.IsNullOrEmpty(tok))
				{
					req.Append("Authorization: Bearer ").Append(tok).Append("\r\n");
				}
				req.Append("\r\n");

				byte[] reqBytes = Encoding.UTF8.GetBytes(req.ToString());
				netStream.Write(reqBytes, 0, reqBytes.Length);
				netStream.Flush();

				byte[] buf = new byte[4096];
				int count = 0;
				while (count < buf.Length)
				{
					int b = netStream.ReadByte();
					if (b < 0) throw new IOException("Closed during WebSocket handshake");
					buf[count++] = (byte)b;
					if (count >= 4 &&
						buf[count - 4] == (byte)'\r' && buf[count - 3] == (byte)'\n' &&
						buf[count - 2] == (byte)'\r' && buf[count - 1] == (byte)'\n')
					{
						break;
					}
				}

				string headStr = Encoding.UTF8.GetString(buf, 0, count);
				string firstLine = headStr.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries)[0];
				if (!firstLine.Contains("101"))
				{
					throw new IOException("Handshake failed: " + firstLine);
				}

				if (gen != connectGen)
				{
					netStream.Close();
					client.Close();
					return;
				}

				client.ReceiveTimeout = 0; // Infinite for reader thread

				lock (sendLock)
				{
					tcp = client;
					stream = netStream;
					connected = true;
					State = SocketState.Connected;
					connectWatch = Stopwatch.StartNew();
					lastPingTime = 0;
					latestRtt = 0;
					Interlocked.Exchange(ref lastFrameMs, 0);

					while (outgoingPending.Count > 0)
					{
						byte[] p = outgoingPending.Dequeue();
						WriteFrameUnderLock(p);
					}
				}

				readerThread = new Thread(ReaderLoop);
				readerThread.IsBackground = true;
				readerThread.Start();
			}
			catch (Exception e)
			{
				if (gen == connectGen)
				{
					lock (sendLock)
					{
						outgoingPending.Clear();
					}
					SetError(e.Message);
					Close();
				}
				else
				{
					if (netStream != null) try { netStream.Close(); } catch (Exception) { }
					if (client != null) try { client.Close(); } catch (Exception) { }
				}
			}
		}

		private static void ReadExact(Stream s, byte[] buffer, int offset, int size)
		{
			int read = 0;
			while (read < size)
			{
				int n = s.Read(buffer, offset + read, size - read);
				if (n <= 0) throw new IOException("Unexpected end of stream");
				read += n;
			}
		}

		private void ReaderLoop()
		{
			byte[] head = new byte[2];
			try
			{
				while (connected && stream != null)
				{
					ReadExact(stream, head, 0, 2);
					byte b0 = head[0];
					byte b1 = head[1];
					int op = b0 & 0x0F;
					int len = b1 & 0x7F;
					bool masked = (b1 & 0x80) != 0;

					long payloadLen = len;
					if (len == 126)
					{
						byte[] ext = new byte[2];
						ReadExact(stream, ext, 0, 2);
						payloadLen = ((int)ext[0] << 8) | (int)ext[1];
					}
					else if (len == 127)
					{
						byte[] ext = new byte[8];
						ReadExact(stream, ext, 0, 8);
						payloadLen = 0;
						for (int i = 0; i < 8; i++)
						{
							payloadLen = (payloadLen << 8) | ext[i];
						}
					}

					byte[] maskKey = null;
					if (masked)
					{
						maskKey = new byte[4];
						ReadExact(stream, maskKey, 0, 4);
					}

					if (payloadLen > 65536)
					{
						throw new IOException("Frame too large: " + payloadLen);
					}

					byte[] payload = new byte[(int)payloadLen];
					if (payloadLen > 0)
					{
						ReadExact(stream, payload, 0, (int)payloadLen);
						if (masked)
						{
							for (int i = 0; i < payload.Length; i++)
							{
								payload[i] ^= maskKey[i % 4];
							}
						}
					}

					if (connectWatch != null)
					{
						Interlocked.Exchange(ref lastFrameMs, connectWatch.ElapsedMilliseconds);
					}

					if (op == 8) // Close
					{
						SendClose();
						break;
					}
					else if (op == 9) // Ping
					{
						SendPong(payload);
					}
					else if (op == 1 || op == 2) // Text or Binary
					{
						if (payload.Length > 0)
						{
							if (payload[0] == (byte)'g' && payload.Length >= 5)
							{
								uint sentMs = ((uint)payload[1] << 24) | ((uint)payload[2] << 16) | ((uint)payload[3] << 8) | (uint)payload[4];
								long nowMs = connectWatch != null ? connectWatch.ElapsedMilliseconds : 0;
								if (nowMs >= sentMs)
								{
									latestRtt = (uint)(nowMs - sentMs);
								}
							}
							lock (queueLock)
							{
								receiveQueue.Enqueue(payload);
							}
						}
					}
				}
			}
			catch (Exception e)
			{
				if (connected && string.IsNullOrEmpty(LastError))
				{
					SetError(e.Message);
				}
			}
			finally
			{
				Close();
			}
		}

		private void SendPong(byte[] data)
		{
			lock (sendLock)
			{
				if (stream == null || !connected) return;
				try
				{
					int n = data != null ? Math.Min(data.Length, 125) : 0;
					byte[] frame = new byte[6 + n];
					frame[0] = 0x8A;
					frame[1] = (byte)(0x80 | n);
					if (n > 0)
					{
						Buffer.BlockCopy(data, 0, frame, 6, n);
					}
					stream.Write(frame, 0, frame.Length);
					stream.Flush();
				}
				catch (Exception) { }
			}
		}

		private void SendClose()
		{
			lock (sendLock)
			{
				if (stream == null) return;
				try
				{
					byte[] frame = new byte[] { 0x88, 0x80, 0, 0, 0, 0 };
					stream.Write(frame, 0, frame.Length);
					stream.Flush();
				}
				catch (Exception) { }
			}
		}

		public void Send(byte type, byte[] body)
		{
			int bodyLen = body != null ? body.Length : 0;
			byte[] full = new byte[1 + bodyLen];
			full[0] = type;
			if (bodyLen > 0)
			{
				Buffer.BlockCopy(body, 0, full, 1, bodyLen);
			}
			SendRawBinary(full);
		}

		public void SendJson(byte type, string json)
		{
			byte[] utf8 = string.IsNullOrEmpty(json) ? new byte[0] : Encoding.UTF8.GetBytes(json);
			Send(type, utf8);
		}

		private void WriteFrameUnderLock(byte[] payload)
		{
			if (stream == null || !connected) return;
			try
			{
				int n = payload.Length;
				if (n < 126)
				{
					byte[] head = new byte[6];
					head[0] = 0x82;
					head[1] = (byte)(0x80 | n);
					stream.Write(head, 0, 6);
				}
				else if (n <= 0xFFFF)
				{
					byte[] head = new byte[8];
					head[0] = 0x82;
					head[1] = 0xFE;
					head[2] = (byte)((n >> 8) & 0xFF);
					head[3] = (byte)(n & 0xFF);
					stream.Write(head, 0, 8);
				}
				else
				{
					byte[] head = new byte[14];
					head[0] = 0x82;
					head[1] = 0xFF;
					head[6] = (byte)((n >> 24) & 0xFF);
					head[7] = (byte)((n >> 16) & 0xFF);
					head[8] = (byte)((n >> 8) & 0xFF);
					head[9] = (byte)(n & 0xFF);
					stream.Write(head, 0, 14);
				}
				stream.Write(payload, 0, n);
				stream.Flush();
			}
			catch (Exception e)
			{
				SetError("Send failed: " + e.Message);
				Close();
			}
		}

		internal void SendRawBinary(byte[] payload)
		{
			lock (sendLock)
			{
				if (State == SocketState.Connecting)
				{
					outgoingPending.Enqueue(payload);
					return;
				}
				if (stream == null || !connected) return;
				WriteFrameUnderLock(payload);
			}
		}

		public void Update()
		{
			if (State != SocketState.Connected || stream == null) return;

			if (MsSinceLastFrame >= 8000)
			{
				SetError("Connection lost");
				Close();
				return;
			}

			long now = connectWatch != null ? connectWatch.ElapsedMilliseconds : 0;
			if (now - lastPingTime >= 2000)
			{
				lastPingTime = now;
				uint t = (uint)now;
				uint rtt = latestRtt;
				byte[] p = new byte[8];
				p[0] = (byte)((t >> 24) & 0xFF);
				p[1] = (byte)((t >> 16) & 0xFF);
				p[2] = (byte)((t >> 8) & 0xFF);
				p[3] = (byte)(t & 0xFF);
				p[4] = (byte)((rtt >> 24) & 0xFF);
				p[5] = (byte)((rtt >> 16) & 0xFF);
				p[6] = (byte)((rtt >> 8) & 0xFF);
				p[7] = (byte)(rtt & 0xFF);
				Send((byte)'G', p);
			}
		}

		public List<byte[]> DrainQueue()
		{
			List<byte[]> list = null;
			lock (queueLock)
			{
				if (receiveQueue.Count > 0)
				{
					list = new List<byte[]>(receiveQueue);
					receiveQueue.Clear();
				}
			}
			return list;
		}

		public void Reconnect(int runId, int resumeFrame)
		{
			Connect();
			JObj y = new JObj();
			y.Set("run_id", runId);
			y.Set("resume_from", resumeFrame);
			SendJson((byte)'Y', Json.Write(y));
		}

		private void SetError(string err)
		{
			LastError = err;
		}

		public void Close()
		{
			connected = false;
			State = SocketState.Closed;
			lock (sendLock)
			{
				if (stream != null)
				{
					try { stream.Close(); } catch (Exception) { }
					stream = null;
				}
				if (tcp != null)
				{
					try { tcp.Close(); } catch (Exception) { }
					tcp = null;
				}
			}
		}
	}

	public class CoopPanel : MonoBehaviour
	{
		private enum ScreenState
		{
			HostOrJoin,
			Lobby
		}

		private static CoopPanel instance;
		private static bool open;
		private EventSystem paused;

		private ScreenState currentScreen = ScreenState.HostOrJoin;

		// Screen 1: HostOrJoin
		private string joinCode = "";
		private string tier = "dojo";
		private string statusText = "";

		// Screen 2: Lobby
		private string roomCode = "";
		private int runId;
		private string myRole = ""; // "host" or "guest"
		private string hostName = "Host";
		private string guestName = "Waiting for partner...";
		private JObj hostFighter;
		private JObj guestFighter;
		private bool hostReady;
		private bool guestReady;
		private int hostPing;
		private int guestPing;
		private string lobbyError = "";

		private List<FighterInfo> roster = new List<FighterInfo>();
		private Vector2 rosterScroll = Vector2.zero;
		private int selectedFighterIndex = -1;

		public static bool IsOpen
		{
			get { return open; }
		}

		public static void OpenLobby()
		{
			Ensure();
			open = true;
			if (instance != null)
			{
				instance.OnOpen();
			}
		}

		public static void OpenJoin(string code)
		{
			Ensure();
			open = true;
			if (instance != null)
			{
				instance.OnOpen();
				instance.joinCode = code ?? "";
			}
		}

		public static void Close()
		{
			open = false;
			if (instance != null)
			{
				instance.OnClose();
			}
		}

		internal static void Ensure()
		{
			Coop.EnsureRunner();
			if (instance != null) return;
			try
			{
				GameObject go = new GameObject("TekkenCoopPanel");
				DontDestroyOnLoad(go);
				instance = go.AddComponent<CoopPanel>();
			}
			catch (Exception e)
			{
				Log.Write("coop: panel create failed: " + e.Message);
			}
		}

		internal static void HandleFrameStatic(byte[] msg)
		{
			if (instance != null)
			{
				instance.HandleFrame(msg);
			}
		}

		private void Awake()
		{
			Coop.EnsureRunner();
		}

		private void OnOpen()
		{
			paused = EventSystem.current;
			if (paused != null) paused.enabled = false;
			statusText = "";
			lobbyError = "";
			currentScreen = ScreenState.HostOrJoin;
			joinCode = "";
			roomCode = "";
			RefreshRoster();
		}

		private void OnClose()
		{
			if (paused != null) paused.enabled = true;
			paused = null;
			if (Coop.Current == null && Coop.Socket != null)
			{
				Coop.Socket.Close();
			}
		}

		private void RefreshRoster()
		{
			roster.Clear();
			try
			{
				if (ServiceBase<FightingService>.Instance != null &&
					ServiceBase<FightingService>.Instance.PlayerInfo != null)
				{
					List<FighterInfo> avail = ServiceBase<FightingService>.Instance.PlayerInfo.GetAvailableFighters();
					if (avail != null)
					{
						roster.AddRange(avail);
					}
				}
			}
			catch (Exception e)
			{
				Log.Write("coop: roster load failed: " + e.Message);
			}
		}

		private JObj BuildFighterPick(FighterInfo f)
		{
			JObj pick = new JObj();
			pick.Set("id", f.FighterId);
			string name = (f.FighterDefinition != null && !string.IsNullOrEmpty(f.FighterDefinition.DisplayNameLong))
				? f.FighterDefinition.DisplayNameLong
				: ("Fighter #" + f.FighterId);
			pick.Set("name", name);
			pick.Set("level", f.FighterLevel);
			pick.Set("hp", f.FighterHPCurrent);
			pick.Set("hp_max", f.FighterHPMax);
			string elem = (f.FighterDefinition != null)
				? f.FighterDefinition.Element.ToString().ToLowerInvariant()
				: "neutral";
			pick.Set("element", elem);

			List<object> cardIds = new List<object>();
			DeckInfo deck = f.ActiveDeck;
			if (deck != null && deck.Cards != null)
			{
				for (int i = 0; i < deck.Cards.Count; i++)
				{
					CardInfo c = deck.Cards[i];
					if (c != null)
					{
						cardIds.Add((long)c.CardId);
					}
				}
			}
			pick.Set("cards", cardIds);
			pick.Set("deck", cardIds);
			return pick;
		}

		private JObj BuildFallbackPick()
		{
			JObj pick = new JObj();
			pick.Set("id", 1001);
			pick.Set("name", "Default Fighter");
			pick.Set("level", 1);
			pick.Set("hp", 2000);
			pick.Set("hp_max", 2000);
			pick.Set("element", "fire");
			pick.Set("cards", new List<object>());
			pick.Set("deck", new List<object>());
			return pick;
		}

		private void ConnectSocket()
		{
			Coop.EnsureRunner();
			if (Coop.Socket == null)
			{
				Coop.Socket = new CoopSocket();
			}
			if (!Coop.Socket.IsConnected && Coop.Socket.State != CoopSocket.SocketState.Connecting)
			{
				Coop.Socket.Connect();
			}
		}

		private void Update()
		{
			if (!open) return;
			if (Coop.Socket != null && !Coop.Socket.IsConnected && !string.IsNullOrEmpty(Coop.Socket.LastError))
			{
				if (currentScreen == ScreenState.Lobby)
				{
					lobbyError = Coop.Socket.LastError;
				}
				else
				{
					statusText = Coop.Socket.LastError;
				}
			}
		}

		private void HandleFrame(byte[] msg)
		{
			if (msg == null || msg.Length == 0) return;
			char t = (char)msg[0];
			string jsonStr = msg.Length > 1 ? Encoding.UTF8.GetString(msg, 1, msg.Length - 1) : "";

			if (t == 'c')
			{
				JObj data = Json.ParseObj(jsonStr);
				if (data != null)
				{
					roomCode = data.Str("code", "");
					runId = data.Int("run_id", 0);
					myRole = "host";
					currentScreen = ScreenState.Lobby;
					lobbyError = "";
					statusText = "";
					AutoSendInitialPick();
				}
			}
			else if (t == 'j')
			{
				JObj data = Json.ParseObj(jsonStr);
				if (data != null)
				{
					if (data.Has("code")) roomCode = data.Str("code", "");
					else if (!string.IsNullOrEmpty(joinCode)) roomCode = joinCode;
					runId = data.Int("run_id", 0);
					myRole = data.Str("role", myRole);
					currentScreen = ScreenState.Lobby;
					lobbyError = "";
					statusText = "";
					AutoSendInitialPick();
				}
			}
			else if (t == 'L')
			{
				JObj data = Json.ParseObj(jsonStr);
				if (data != null)
				{
					JObj hAcc = data.Obj("host");
					JObj gAcc = data.Obj("guest");
					hostName = (hAcc != null && hAcc.Has("name")) ? hAcc.Str("name", "Host") : "Host";
					guestName = (gAcc != null && gAcc.Has("name")) ? gAcc.Str("name", "Guest") : "Waiting for partner...";

					JObj readyObj = data.Obj("ready");
					if (readyObj != null)
					{
						hostReady = readyObj.Bool("host", false);
						guestReady = readyObj.Bool("guest", false);
					}

					JObj picksObj = data.Obj("picks");
					if (picksObj != null)
					{
						hostFighter = picksObj.Obj("host");
						guestFighter = picksObj.Obj("guest");
					}

					JObj pingObj = data.Obj("ping");
					if (pingObj != null)
					{
						hostPing = pingObj.Int("host", 0);
						guestPing = pingObj.Int("guest", 0);
					}
				}
			}
			else if (t == 'e')
			{
				JObj data = Json.ParseObj(jsonStr);
				string err = data != null ? data.Str("error", "error") : "error";
				string plain = FriendlyError(err);
				if (currentScreen == ScreenState.Lobby)
				{
					lobbyError = plain;
				}
				else
				{
					statusText = plain;
				}
			}
			else if (t == 'X')
			{
				JObj data = Json.ParseObj(jsonStr);
				string why = data != null ? data.Str("why", "closed") : "closed";
				string plain = FriendlyLeave(why);
				currentScreen = ScreenState.HostOrJoin;
				statusText = plain;
				if (Coop.Socket != null) Coop.Socket.Close();
			}
			else if (t == 'S')
			{
				JObj setup = Json.ParseObj(jsonStr);
				if (setup != null)
				{
					if (setup.Has("code")) roomCode = setup.Str("code", roomCode);
					CoopRun run = new CoopRun();
					run.RunId = setup.Int("run_id", 0);
					run.Seed = setup.Long("seed", 0);
					run.Delay = setup.Int("delay", 4);
					run.Role = myRole;
					run.Stage = setup.Str("stage", "s01");
					run.Tier = setup.Str("tier", "dojo");
					run.Host = setup.Obj("host");
					run.Guest = setup.Obj("guest");
					JObj cpu = setup.Obj("cpu");
					run.CpuFighters = cpu != null ? cpu.Arr("fighters") : new List<object>();
					run.Rules = setup.Obj("rules");
					run.Raw = setup;

					Coop.Current = run;
					Close();
					Log.Write("coop: run " + run.RunId + " setup received");
					Coop.OnRunStart();
				}
			}
		}

		private void AutoSendInitialPick()
		{
			RefreshRoster();
			JObj pick = null;
			if (roster.Count > 0)
			{
				selectedFighterIndex = 0;
				pick = BuildFighterPick(roster[0]);
			}
			else
			{
				pick = BuildFallbackPick();
			}
			JObj body = new JObj();
			body.Set("fighter", pick);
			if (Coop.Socket != null)
			{
				Coop.Socket.SendJson((byte)'T', Json.Write(body));
			}
		}

		private static string FriendlyError(string err)
		{
			if (err == "no_room") return "No room with that code";
			if (err == "full") return "Room is full";
			if (err == "self") return "Cannot join your own room";
			if (err == "login") return "Log in on the Server panel first";
			if (err == "not_ready") return "Both players must be ready with fighters selected";
			if (err == "expired") return "Room expired";
			if (err == "busy") return "Already in a room";
			return "Error: " + err;
		}

		private static string FriendlyLeave(string why)
		{
			if (why == "host_left") return "Host left the room";
			if (why == "guest_left") return "Guest left the room";
			if (why == "expired") return "Room expired";
			return "Room closed: " + why;
		}

		private static string FormatFighterSummary(JObj f)
		{
			if (f == null) return "None";
			string name = f.Str("name", "Fighter");
			long lvl = f.Long("level", 1);
			long hp = f.Long("hp", 0);
			long maxHp = f.Long("hp_max", hp);
			string elem = f.Str("element", "");
			return string.Format("{0} Lv.{1} ({2}/{3} HP{4})", name, lvl, hp, maxHp, string.IsNullOrEmpty(elem) ? "" : (", " + elem));
		}

		private void OnGUI()
		{
			if (!open) return;

			GUI.depth = -1001;
			float h = Screen.height;
			int font = Mathf.RoundToInt(h * 0.028f);
			GUI.skin.button.fontSize = font;
			GUI.skin.label.fontSize = font;
			GUI.skin.textField.fontSize = font;
			GUI.skin.label.wordWrap = true;

			float w = Mathf.Min(Screen.width * 0.94f, h * 1.6f);
			float ph = h * 0.90f;
			float row = h * 0.065f;
			float pad = h * 0.015f;
			Rect r = new Rect((Screen.width - w) / 2f, (h - ph) / 2f, w, ph);

			// Dim background
			GUI.Box(new Rect(0, 0, Screen.width, h), "");
			GUI.Box(r, "");
			GUI.Box(r, "");

			float x = r.x + pad;
			float iw = w - pad * 2f;
			float y = r.y + pad;

			if (currentScreen == ScreenState.HostOrJoin)
			{
				DrawHostOrJoin(x, y, iw, row, pad, r);
			}
			else
			{
				DrawLobby(x, y, iw, row, pad, r);
			}
		}

		private void DrawHostOrJoin(float x, float y, float iw, float row, float pad, Rect r)
		{
			bool isConnecting = Coop.Socket != null && Coop.Socket.State == CoopSocket.SocketState.Connecting;

			GUI.Label(new Rect(x, y, iw, row), "CO-OP TAG BATTLES");
			y += row + pad;

			// Tier toggle
			string tierText = "CPU Opponent Tier: " + (tier == "dojo" ? "Dojo Raid" : "Story");
			if (GUI.Button(new Rect(x, y, iw, row), tierText))
			{
				tier = (tier == "dojo") ? "story" : "dojo";
			}
			y += row + pad;

			// HOST button
			GUI.enabled = !isConnecting;
			if (GUI.Button(new Rect(x, y, iw, row), "HOST NEW ROOM"))
			{
				try
				{
					statusText = "Creating room...";
					ConnectSocket();
					JObj cMsg = new JObj();
					cMsg.Set("tier", tier);
					Coop.Socket.SendJson((byte)'C', Json.Write(cMsg));
				}
				catch (Exception e)
				{
					statusText = "Host error: " + e.Message;
				}
			}
			GUI.enabled = true;
			y += row + pad * 2f;

			GUI.Label(new Rect(x, y, iw, row), "Or join with a 6-letter room code:");
			y += row;

			float btnJoinW = Mathf.Max(iw * 0.35f, iw * 0.3f);
			float txtCodeW = iw - btnJoinW - pad;
			joinCode = GUI.TextField(new Rect(x, y, txtCodeW, row), joinCode).ToUpperInvariant().Trim();
			if (joinCode.Length > 6) joinCode = joinCode.Substring(0, 6);

			bool canJoin = !isConnecting && joinCode.Length == 6;
			GUI.enabled = canJoin;
			if (GUI.Button(new Rect(x + txtCodeW + pad, y, btnJoinW, row), "JOIN ROOM"))
			{
				try
				{
					roomCode = joinCode;
					statusText = "Joining room " + joinCode + "...";
					ConnectSocket();
					JObj jMsg = new JObj();
					jMsg.Set("code", joinCode);
					Coop.Socket.SendJson((byte)'J', Json.Write(jMsg));
				}
				catch (Exception e)
				{
					statusText = "Join error: " + e.Message;
				}
			}
			GUI.enabled = true;
			y += row + pad * 2f;

			string displayStatus = statusText;
			if (isConnecting)
			{
				displayStatus = "Connecting...";
			}
			else if (Coop.Socket != null && Coop.Socket.State == CoopSocket.SocketState.Closed && !string.IsNullOrEmpty(Coop.Socket.LastError))
			{
				displayStatus = Coop.Socket.LastError;
			}

			if (!string.IsNullOrEmpty(displayStatus))
			{
				GUI.Label(new Rect(x, y, iw, row * 1.5f), displayStatus);
				y += row * 1.5f + pad;
			}

			// Close button at bottom
			if (GUI.Button(new Rect(x, r.yMax - row - pad, iw, row), "Close"))
			{
				Close();
			}
		}

		private void DrawLobby(float x, float y, float iw, float row, float pad, Rect r)
		{
			// Big room code for host
			if (myRole == "host")
			{
				GUI.Label(new Rect(x, y, iw, row), "Tell your partner code:  " + roomCode);
			}
			else
			{
				GUI.Label(new Rect(x, y, iw, row), "Room Code:  " + roomCode);
			}
			y += row + pad;

			// Host summary line
			string hostStatus = hostReady ? "[READY]" : "[WAITING]";
			string hostLine = string.Format("Host: {0} ({1} ms) {2} - {3}", hostName, hostPing, hostStatus, FormatFighterSummary(hostFighter));
			GUI.Label(new Rect(x, y, iw, row), hostLine);
			y += row;

			// Guest summary line
			string guestStatus = guestReady ? "[READY]" : "[WAITING]";
			string guestLine = string.Format("Guest: {0} ({1} ms) {2} - {3}", guestName, guestPing, guestStatus, FormatFighterSummary(guestFighter));
			GUI.Label(new Rect(x, y, iw, row), guestLine);
			y += row + pad;

			GUI.Label(new Rect(x, y, iw, row), "Co-op uses level, HP and cards; runes don't apply");
			y += row + pad;

			// Roster picker label
			GUI.Label(new Rect(x, y, iw, row), "Choose your fighter:");
			y += row;

			// Roster buttons
			float rosterH = row * 2.5f;
			Rect viewRect = new Rect(x, y, iw, rosterH);
			if (roster.Count > 0)
			{
				float itemW = iw * 0.45f;
				float scrollTotalW = roster.Count * (itemW + pad);
				rosterScroll = GUI.BeginScrollView(viewRect, rosterScroll, new Rect(0, 0, scrollTotalW, rosterH - pad));
				for (int i = 0; i < roster.Count; i++)
				{
					FighterInfo f = roster[i];
					string fName = (f.FighterDefinition != null && !string.IsNullOrEmpty(f.FighterDefinition.DisplayNameLong))
						? f.FighterDefinition.DisplayNameLong
						: ("Fighter " + f.FighterId);
					string btnLabel = string.Format("{0}\nLv.{1} ({2} HP)", fName, f.FighterLevel, f.FighterHPCurrent);
					if (i == selectedFighterIndex)
					{
						btnLabel = "* " + btnLabel + " *";
					}
					Rect btnR = new Rect(i * (itemW + pad), 0, itemW, rosterH - pad * 1.5f);
					if (GUI.Button(btnR, btnLabel))
					{
						selectedFighterIndex = i;
						JObj pick = BuildFighterPick(f);
						JObj body = new JObj();
						body.Set("fighter", pick);
						if (Coop.Socket != null)
						{
							Coop.Socket.SendJson((byte)'T', Json.Write(body));
						}
					}
				}
				GUI.EndScrollView();
			}
			else
			{
				GUI.Label(viewRect, "No healthy roster fighters available. (Using default pick)");
			}
			y += rosterH + pad;

			// Controls: Ready toggle + Start button + Leave button
			float btnW3 = (iw - pad * 2f) / 3f;
			bool myReady = (myRole == "host") ? hostReady : guestReady;
			if (GUI.Button(new Rect(x, y, btnW3, row), myReady ? "READY [x]" : "NOT READY [ ]"))
			{
				JObj rMsg = new JObj();
				rMsg.Set("ready", !myReady);
				if (Coop.Socket != null)
				{
					Coop.Socket.SendJson((byte)'R', Json.Write(rMsg));
				}
			}

			if (myRole == "host")
			{
				bool canStart = hostReady && guestReady && hostFighter != null && guestFighter != null;
				GUI.enabled = canStart;
				if (GUI.Button(new Rect(x + btnW3 + pad, y, btnW3, row), canStart ? "START" : "START (Wait Ready)"))
				{
					if (Coop.Socket != null)
					{
						Coop.Socket.SendJson((byte)'S', "{}");
					}
				}
				GUI.enabled = true;
			}
			else
			{
				GUI.Label(new Rect(x + btnW3 + pad, y, btnW3, row), hostReady ? "Host is ready" : "Waiting for host");
			}

			if (GUI.Button(new Rect(x + (btnW3 + pad) * 2f, y, btnW3, row), "Leave"))
			{
				if (Coop.Socket != null && Coop.Socket.IsConnected)
				{
					Coop.Socket.Send((byte)'X', new byte[0]);
					Coop.Socket.Close();
				}
				currentScreen = ScreenState.HostOrJoin;
				statusText = "";
			}
			y += row + pad;

			string displayLobbyError = lobbyError;
			if (Coop.Socket != null && Coop.Socket.State == CoopSocket.SocketState.Closed && !string.IsNullOrEmpty(Coop.Socket.LastError))
			{
				displayLobbyError = Coop.Socket.LastError;
			}
			if (!string.IsNullOrEmpty(displayLobbyError))
			{
				GUI.Label(new Rect(x, y, iw, row * 1.5f), displayLobbyError);
			}
		}
	}
}
