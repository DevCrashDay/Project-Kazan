using System;
using System.IO;
using UnityEditor;
using UnityEditor.SceneManagement;
using UnityEngine;

public static class Build
{
    // NDK r13b: KAZAN_NDK_R13B, else <repo>/toolchain/ndk/android-ndk-r13b (the editor runs in the project folder).
    static readonly string Ndk = Environment.GetEnvironmentVariable("KAZAN_NDK_R13B")
        ?? Path.GetFullPath(Path.Combine("..", "..", "..", "toolchain", "ndk", "android-ndk-r13b"));

    static string Arg(string name, string def)
    {
        var a = Environment.GetCommandLineArgs();
        for (int i = 0; i < a.Length - 1; i++) if (a[i] == name) return a[i + 1];
        return def;
    }

    public static void Android()
    {
        EditorPrefs.SetString("AndroidNdkRoot", Ndk);
        var sdk = Arg("-sdk", null); if (sdk != null) EditorPrefs.SetString("AndroidSdkRoot", sdk);
        var jdk = Arg("-jdk", null); if (jdk != null) EditorPrefs.SetString("JdkPath", jdk);

        const string scene = "Assets/Scenes/Main.unity";
        if (!File.Exists(scene))
        {
            Directory.CreateDirectory("Assets/Scenes");
            var s = EditorSceneManager.NewScene(NewSceneSetup.DefaultGameObjects, NewSceneMode.Single);
            EditorSceneManager.SaveScene(s, scene);
        }

        EditorUserBuildSettings.SwitchActiveBuildTarget(BuildTargetGroup.Android, BuildTarget.Android);
        PlayerSettings.SetScriptingBackend(BuildTargetGroup.Android, ScriptingImplementation.IL2CPP);
        var arch = Arg("-arch", "both");
        PlayerSettings.Android.targetArchitectures = arch == "arm64" ? AndroidArchitecture.ARM64 : (AndroidArchitecture.ARMv7 | AndroidArchitecture.ARM64);
        PlayerSettings.strippingLevel = StrippingLevel.Disabled;
        PlayerSettings.stripEngineCode = false; // port64: the game data uses engine classes the stub scene does not
        PlayerSettings.SetApplicationIdentifier(BuildTargetGroup.Android, "com.kzn.tk64");
        PlayerSettings.Android.minSdkVersion = AndroidSdkVersions.AndroidApiLevel21;
        EditorUserBuildSettings.androidBuildSystem = AndroidBuildSystem.Gradle;
        var apk = Arg("-apk", null);
        EditorUserBuildSettings.exportAsGoogleAndroidProject = apk == null;

        var outDir = apk ?? Arg("-out", "Export");
        var opts = apk == null ? BuildOptions.AcceptExternalModificationsToPlayer : BuildOptions.None;
        var err = BuildPipeline.BuildPlayer(new[] { scene }, outDir, BuildTarget.Android, opts);
        Debug.Log("BUILD-RESULT: " + err);
        EditorApplication.Exit(string.IsNullOrEmpty(err) ? 0 : 1);
    }
}
