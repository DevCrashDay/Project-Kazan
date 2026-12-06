// HTTPS through Android's own Java stack (HttpsURLConnection).
// The game's Mono/IL2CPP HttpWebRequest cannot complete a TLS handshake with Cloudflare
// ("The authentication or decryption has failed"), so password and save calls go through Java.
// All Java calls run on one long-lived worker thread that attaches to the JVM once and never
// exits, so no pooled thread is ever left attached when it dies.
// C# 5 only.
using System;
using System.Collections.Generic;
using System.Text;
using System.Threading;
using UnityEngine;

namespace TekkenOffline
{
	internal static class JavaHttps
	{
		private class Job
		{
			public string Method, Url, Json, Bearer;
			public int Status;
			public string Body, Error;
			public readonly ManualResetEvent Done = new ManualResetEvent(false);
		}

		private static readonly Queue<Job> queue = new Queue<Job>();
		private static Thread worker;
		private const int TimeoutMs = 10000;

		// Returns true when the server answered (any HTTP status). status 0 = no answer.
		internal static bool Send(string method, string url, string json, string bearer, out int status, out string body, out string error)
		{
			Job job = new Job();
			job.Method = method;
			job.Url = url;
			job.Json = json;
			job.Bearer = bearer;
			lock (queue)
			{
				if (worker == null)
				{
					worker = new Thread(Loop);
					worker.IsBackground = true;
					worker.Name = "tekken-https";
					worker.Start();
				}
				queue.Enqueue(job);
				Monitor.Pulse(queue);
			}
			if (!job.Done.WaitOne(TimeoutMs * 2 + 2000))
			{
				status = 0;
				body = null;
				error = "timeout";
				return false;
			}
			status = job.Status;
			body = job.Body;
			error = job.Error;
			return status > 0;
		}

		private static void Loop()
		{
			try
			{
				AndroidJNI.AttachCurrentThread();
			}
			catch (Exception e)
			{
				Log.Write("online: https worker could not attach: " + e.Message);
			}
			while (true)
			{
				Job job;
				lock (queue)
				{
					while (queue.Count == 0) Monitor.Wait(queue);
					job = queue.Dequeue();
				}
				try
				{
					Run(job);
				}
				catch (Exception e)
				{
					job.Status = 0;
					job.Error = e.Message;
				}
				job.Done.Set();
			}
		}

		// Raw JNI only: UnityEngine.AndroidJavaObject needs AndroidReflection, whose static
		// constructor looks up an app class and fails on a natively attached thread.
		private static IntPtr Mid(IntPtr cls, string name, string sig)
		{
			IntPtr m = AndroidJNI.GetMethodID(cls, name, sig);
			Check();
			return m;
		}

		private static void Check()
		{
			IntPtr ex = AndroidJNI.ExceptionOccurred();
			if (ex == IntPtr.Zero) return;
			AndroidJNI.ExceptionClear();
			string msg = "java exception";
			try
			{
				IntPtr tcls = AndroidJNI.FindClass("java/lang/Throwable");
				IntPtr ts = AndroidJNI.GetMethodID(tcls, "toString", "()Ljava/lang/String;");
				msg = AndroidJNI.CallStringMethod(ex, ts, new jvalue[0]);
				AndroidJNI.ExceptionClear();
			}
			catch (Exception) { }
			throw new Exception(msg);
		}

		private static jvalue[] Args(params object[] a)
		{
			jvalue[] v = new jvalue[a.Length];
			for (int i = 0; i < a.Length; i++)
			{
				if (a[i] is string) v[i].l = AndroidJNI.NewStringUTF((string)a[i]);
				else if (a[i] is int) v[i].i = (int)a[i];
				else if (a[i] is bool) v[i].z = (bool)a[i];
				else if (a[i] is IntPtr) v[i].l = (IntPtr)a[i];
			}
			return v;
		}

		private static void Run(Job job)
		{
			AndroidJNI.PushLocalFrame(64);
			try
			{
				IntPtr urlCls = AndroidJNI.FindClass("java/net/URL");
				Check();
				IntPtr url = AndroidJNI.NewObject(urlCls, Mid(urlCls, "<init>", "(Ljava/lang/String;)V"), Args(job.Url));
				Check();
				IntPtr conn = AndroidJNI.CallObjectMethod(url, Mid(urlCls, "openConnection", "()Ljava/net/URLConnection;"), new jvalue[0]);
				Check();
				IntPtr hc = AndroidJNI.FindClass("java/net/HttpURLConnection");
				Check();
				try
				{
					AndroidJNI.CallVoidMethod(conn, Mid(hc, "setRequestMethod", "(Ljava/lang/String;)V"), Args(job.Method)); Check();
					AndroidJNI.CallVoidMethod(conn, Mid(hc, "setConnectTimeout", "(I)V"), Args(TimeoutMs)); Check();
					AndroidJNI.CallVoidMethod(conn, Mid(hc, "setReadTimeout", "(I)V"), Args(TimeoutMs)); Check();
					AndroidJNI.CallVoidMethod(conn, Mid(hc, "setUseCaches", "(Z)V"), Args(false)); Check();
					IntPtr setProp = Mid(hc, "setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V");
					AndroidJNI.CallVoidMethod(conn, setProp, Args("X-Client-Build", Online.ClientBuild.ToString())); Check();
					AndroidJNI.CallVoidMethod(conn, setProp, Args("Accept", "application/json")); Check();
					if (!string.IsNullOrEmpty(job.Bearer))
					{
						AndroidJNI.CallVoidMethod(conn, setProp, Args("Authorization", "Bearer " + job.Bearer)); Check();
					}
					if (job.Json != null && job.Method != "GET")
					{
						byte[] data = Encoding.UTF8.GetBytes(job.Json);
						AndroidJNI.CallVoidMethod(conn, setProp, Args("Content-Type", "application/json")); Check();
						AndroidJNI.CallVoidMethod(conn, Mid(hc, "setDoOutput", "(Z)V"), Args(true)); Check();
						AndroidJNI.CallVoidMethod(conn, Mid(hc, "setFixedLengthStreamingMode", "(I)V"), Args(data.Length)); Check();
						IntPtr os = AndroidJNI.CallObjectMethod(conn, Mid(hc, "getOutputStream", "()Ljava/io/OutputStream;"), new jvalue[0]);
						Check();
						IntPtr osCls = AndroidJNI.FindClass("java/io/OutputStream");
						IntPtr arr = AndroidJNI.ToByteArray(data);
						AndroidJNI.CallVoidMethod(os, Mid(osCls, "write", "([B)V"), Args(arr)); Check();
						AndroidJNI.CallVoidMethod(os, Mid(osCls, "close", "()V"), new jvalue[0]); Check();
					}
					job.Status = AndroidJNI.CallIntMethod(conn, Mid(hc, "getResponseCode", "()I"), new jvalue[0]);
					Check();
					IntPtr stream = AndroidJNI.CallObjectMethod(conn,
						Mid(hc, job.Status >= 400 ? "getErrorStream" : "getInputStream", "()Ljava/io/InputStream;"), new jvalue[0]);
					if (AndroidJNI.ExceptionOccurred() != IntPtr.Zero) { AndroidJNI.ExceptionClear(); stream = IntPtr.Zero; }
					job.Body = stream == IntPtr.Zero ? "" : ReadAll(stream);
				}
				finally
				{
					AndroidJNI.CallVoidMethod(conn, AndroidJNI.GetMethodID(hc, "disconnect", "()V"), new jvalue[0]);
					AndroidJNI.ExceptionClear();
				}
			}
			catch (Exception e)
			{
				if (job.Status == 0) job.Error = e.Message;
			}
			finally
			{
				AndroidJNI.PopLocalFrame(IntPtr.Zero);
			}
		}

		private static string ReadAll(IntPtr stream)
		{
			IntPtr isCls = AndroidJNI.FindClass("java/io/InputStream");
			IntPtr read = Mid(isCls, "read", "([B)I");
			IntPtr buf = AndroidJNI.NewByteArray(8192);
			System.IO.MemoryStream ms = new System.IO.MemoryStream();
			while (true)
			{
				int n = AndroidJNI.CallIntMethod(stream, read, Args(buf));
				Check();
				if (n < 0) break;
				if (n == 0) continue;
				byte[] chunk = AndroidJNI.FromByteArray(buf);
				ms.Write(chunk, 0, n);
				if (ms.Length > 4 * 1024 * 1024) break;
			}
			AndroidJNI.CallVoidMethod(stream, Mid(isCls, "close", "()V"), new jvalue[0]);
			AndroidJNI.ExceptionClear();
			return Encoding.UTF8.GetString(ms.ToArray());
		}
	}
}
