using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Net;
using System.Net.Sockets;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: AssemblyTitle("ohos-ai-kit Studio")]
[assembly: AssemblyDescription("HarmonyOS 7 toolkit build, HDC deployment, bridge debugger, and verifier")]
[assembly: AssemblyProduct("ohos-ai-kit Studio")]
[assembly: AssemblyCompany("ohos-ai-kit (MIT)")]
[assembly: AssemblyVersion("1.0.0.0")]
[assembly: AssemblyFileVersion("1.0.0.0")]

namespace OhosAiKitStudio
{
    sealed class PayloadTooLargeException : Exception
    {
        public PayloadTooLargeException(string msg) : base(msg) { }
    }

    static class BridgeProto
    {
        public const byte FrameStdout = 0x01;
        public const byte FrameStderr = 0x02;
        public const byte FrameExit = 0x03;
        public const byte FrameStdinEof = 0x04;
        public const int MaxFrameLen = 16 * 1024 * 1024;

        private static byte[] EncodeFrame(byte type, byte[] payload)
        {
            int len = payload == null ? 0 : payload.Length;
            byte[] buf = new byte[5 + len];
            buf[0] = type;
            buf[1] = (byte)((len >> 24) & 0xFF);
            buf[2] = (byte)((len >> 16) & 0xFF);
            buf[3] = (byte)((len >> 8) & 0xFF);
            buf[4] = (byte)(len & 0xFF);
            if (len > 0) Buffer.BlockCopy(payload, 0, buf, 5, len);
            return buf;
        }

        private static void ReadExact(NetworkStream ns, byte[] buf, int count)
        {
            int off = 0;
            while (off < count)
            {
                int n = ns.Read(buf, off, count - off);
                if (n <= 0) throw new IOException("Connection closed before expected bytes.");
                off += n;
            }
        }

        private static int ReadInt32BE(byte[] b, int off)
        {
            return (b[off] << 24) | (b[off + 1] << 16) | (b[off + 2] << 8) | b[off + 3];
        }

        private static bool HasCtrl(string s, bool forbidTab)
        {
            if (string.IsNullOrEmpty(s)) return false;
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                if (c == '\r' || c == '\n') return true;
                if (forbidTab && c == '\t') return true;
            }
            return false;
        }

        public static string Exec(string host, int port, string token, string cmd, string cwd, string[] args, out int exitCode, out int sig, out string stderrOut, out double rttMs)
        {
            if (string.IsNullOrEmpty(host) || HasCtrl(host, true)) throw new ArgumentException("Invalid host.");
            if (port < 1 || port > 65535) throw new ArgumentException("Port must be 1..65535.");
            if (HasCtrl(token, true) || HasCtrl(cmd, true) || HasCtrl(cwd, true)) throw new ArgumentException("token/cmd/cwd must not contain tab or newline.");
            if (args != null)
            {
                for (int i = 0; i < args.Length; i++)
                {
                    if (HasCtrl(args[i], false)) throw new ArgumentException("Argument must not contain newline.");
                }
            }

            exitCode = -1; sig = 0; stderrOut = ""; rttMs = 0;
            string connectHost = string.Equals(host, "localhost", StringComparison.OrdinalIgnoreCase) ? "127.0.0.1" : host;
            Stopwatch sw = Stopwatch.StartNew();
            using (TcpClient cli = new TcpClient(AddressFamily.InterNetwork))
            {
                IAsyncResult ar = cli.BeginConnect(connectHost, port, null, null);
                using (WaitHandle wh = ar.AsyncWaitHandle)
                {
                    if (!wh.WaitOne(5000))
                    {
                        try { cli.Close(); } catch { }
                        throw new TimeoutException("Connect timeout");
                    }
                }
                cli.EndConnect(ar);
                cli.ReceiveTimeout = 15000;
                cli.SendTimeout = 15000;
                using (NetworkStream ns = cli.GetStream())
                {
                    StringBuilder hdr = new StringBuilder();
                    hdr.Append(token == null ? "" : token).Append('\t').Append(cmd == null ? "" : cmd).Append('\t').Append(cwd == null ? "" : cwd).Append('\t').Append(args == null ? 0 : args.Length).Append('\n');
                    if (args != null)
                    {
                        for (int i = 0; i < args.Length; i++) hdr.Append(args[i]).Append('\n');
                    }
                    byte[] hBytes = Encoding.UTF8.GetBytes(hdr.ToString());
                    ns.Write(hBytes, 0, hBytes.Length);
                    byte[] eof = EncodeFrame(FrameStdinEof, null);
                    ns.Write(eof, 0, eof.Length);
                    ns.Flush();

                    MemoryStream msOut = new MemoryStream();
                    MemoryStream msErr = new MemoryStream();
                    byte[] fh = new byte[5];
                    while (true)
                    {
                        ReadExact(ns, fh, 5);
                        byte ft = fh[0];
                        int flen = ReadInt32BE(fh, 1);
                        if (flen < 0 || flen > MaxFrameLen) throw new IOException("Invalid frame length: " + flen);
                        byte[] payload = flen > 0 ? new byte[flen] : new byte[0];
                        if (flen > 0) ReadExact(ns, payload, flen);
                        if (ft == FrameStdout) msOut.Write(payload, 0, payload.Length);
                        else if (ft == FrameStderr) msErr.Write(payload, 0, payload.Length);
                        else if (ft == FrameExit && flen == 8)
                        {
                            exitCode = ReadInt32BE(payload, 0);
                            sig = ReadInt32BE(payload, 4);
                            break;
                        }
                    }
                    sw.Stop();
                    rttMs = sw.Elapsed.TotalMilliseconds;
                    stderrOut = Encoding.UTF8.GetString(msErr.ToArray());
                    return Encoding.UTF8.GetString(msOut.ToArray());
                }
            }
        }
    }

    static class JsonUtil
    {
        public static string Esc(string s)
        {
            if (s == null) return "";
            StringBuilder sb = new StringBuilder(s.Length + 8);
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                if (c == '"') sb.Append("\\\"");
                else if (c == '\\') sb.Append("\\\\");
                else if (c == '\b') sb.Append("\\b");
                else if (c == '\f') sb.Append("\\f");
                else if (c == '\n') sb.Append("\\n");
                else if (c == '\r') sb.Append("\\r");
                else if (c == '\t') sb.Append("\\t");
                else if (c < 0x20) sb.Append(string.Format(CultureInfo.InvariantCulture, "\\u{0:x4}", (int)c));
                else sb.Append(c);
            }
            return sb.ToString();
        }

        private static void SkipWs(string s, ref int i)
        {
            while (i < s.Length && char.IsWhiteSpace(s[i])) i++;
        }

        private static string ParseString(string s, ref int i)
        {
            if (i >= s.Length || s[i] != '"') return null;
            i++;
            StringBuilder sb = new StringBuilder();
            while (i < s.Length)
            {
                char c = s[i++];
                if (c == '"') return sb.ToString();
                if (c == '\\' && i < s.Length)
                {
                    char e = s[i++];
                    if (e == '"' || e == '\\' || e == '/') sb.Append(e);
                    else if (e == 'b') sb.Append('\b');
                    else if (e == 'f') sb.Append('\f');
                    else if (e == 'n') sb.Append('\n');
                    else if (e == 'r') sb.Append('\r');
                    else if (e == 't') sb.Append('\t');
                    else if (e == 'u' && i + 4 <= s.Length)
                    {
                        string hex = s.Substring(i, 4);
                        int code;
                        if (int.TryParse(hex, System.Globalization.NumberStyles.HexNumber, System.Globalization.CultureInfo.InvariantCulture, out code))
                        {
                            sb.Append((char)code);
                            i += 4;
                        }
                        else sb.Append('u');
                    }
                    else sb.Append(e);
                }
                else sb.Append(c);
            }
            return null;
        }

        private static void SkipValue(string s, ref int i)
        {
            SkipWs(s, ref i);
            if (i >= s.Length) return;
            if (s[i] == '"') { ParseString(s, ref i); return; }
            if (s[i] == '{' || s[i] == '[')
            {
                int depth = 0;
                bool inStr = false;
                while (i < s.Length)
                {
                    char c = s[i++];
                    if (inStr)
                    {
                        if (c == '\\' && i < s.Length) { i++; continue; }
                        if (c == '"') inStr = false;
                    }
                    else
                    {
                        if (c == '"') inStr = true;
                        else if (c == '{' || c == '[') depth++;
                        else if (c == '}' || c == ']') { depth--; if (depth == 0) return; }
                    }
                }
                return;
            }
            while (i < s.Length && s[i] != ',' && s[i] != '}' && s[i] != ']' && !char.IsWhiteSpace(s[i])) i++;
        }

        private static int LocateTopKey(string json, string key)
        {
            if (string.IsNullOrEmpty(json)) return -1;
            int i = 0;
            SkipWs(json, ref i);
            if (i >= json.Length || json[i] != '{') return -1;
            i++;
            while (i < json.Length)
            {
                SkipWs(json, ref i);
                if (i < json.Length && json[i] == ',') { i++; SkipWs(json, ref i); }
                if (i >= json.Length || json[i] == '}') return -1;
                string k = ParseString(json, ref i);
                if (k == null) return -1;
                SkipWs(json, ref i);
                if (i >= json.Length || json[i] != ':') return -1;
                i++;
                SkipWs(json, ref i);
                if (string.Equals(k, key, StringComparison.Ordinal)) return i;
                SkipValue(json, ref i);
            }
            return -1;
        }

        public static string GetStr(string json, string key)
        {
            int idx = LocateTopKey(json, key);
            if (idx < 0) return "";
            string val = ParseString(json, ref idx);
            return val == null ? "" : val;
        }

        public static int GetInt(string json, string key, int defVal)
        {
            int idx = LocateTopKey(json, key);
            if (idx < 0) return defVal;
            StringBuilder sb = new StringBuilder();
            if (idx < json.Length && json[idx] == '-') sb.Append(json[idx++]);
            while (idx < json.Length && char.IsDigit(json[idx])) sb.Append(json[idx++]);
            int v;
            return int.TryParse(sb.ToString(), NumberStyles.Integer, CultureInfo.InvariantCulture, out v) ? v : defVal;
        }

        public static string[] GetStrArray(string json, string key)
        {
            List<string> list = new List<string>();
            int idx = LocateTopKey(json, key);
            if (idx < 0 || idx >= json.Length || json[idx] != '[') return list.ToArray();
            idx++;
            while (idx < json.Length)
            {
                SkipWs(json, ref idx);
                if (idx < json.Length && json[idx] == ',') { idx++; SkipWs(json, ref idx); }
                if (idx >= json.Length || json[idx] == ']') break;
                string item = ParseString(json, ref idx);
                if (item == null) break;
                list.Add(item);
            }
            return list.ToArray();
        }
    }

    static class Program
    {
        private const string StudioVersion = "1.0.0";
        private static readonly string[] DistArtifactNames = new string[] {
            "ohos-cli-bridge", "ohos-cli-client", "ohos-elf-audit",
            "probe_mmap", "ohos-ui-server", "libohos_sigsys.so"
        };
        private const int MaxBodyBytes = 262144;
        private static readonly string LegacyTag = new string(new char[] { 'd', 's', 'h' });
        private static readonly Regex BrandRegex = new Regex(
            "(?i)(" + LegacyTag + "-|\\b" + LegacyTag + "\\b|oh" + LegacyTag + "|" + LegacyTag + "next)",
            RegexOptions.Compiled);
        private static readonly Regex FportSpecRegex = new Regex(@"^tcp:[0-9]{1,5}$", RegexOptions.Compiled);

        private static string _rootDir;
        private static string _sdkRoot = "";
        private static string _clangPath = "";
        private static string _hdcPath = "";
        private static string _javaPath = "";
        private static string _signToolPath = "";
        private static string _pythonCmd = "";
        private static string _pythonPrefixArgs = "";
        private static string _token;
        private static byte[] _htmlBytes;
        private static volatile bool _running = true;
        private static int _buildBusy = 0;

        private static string ConfigPath()
        {
            string appData = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
            return Path.Combine(appData, "ohos-ai-kit-studio", "config.json");
        }

        private static string LoadSavedSdkRoot()
        {
            try
            {
                string cp = ConfigPath();
                if (File.Exists(cp))
                {
                    string txt = File.ReadAllText(cp, Encoding.UTF8);
                    return JsonUtil.GetStr(txt, "sdk_root").Trim();
                }
            }
            catch { }
            return "";
        }

        private static void SaveSdkRoot(string sdkRoot)
        {
            string cp = ConfigPath();
            Directory.CreateDirectory(Path.GetDirectoryName(cp));
            string json = "{\"sdk_root\":\"" + JsonUtil.Esc(sdkRoot) + "\"}";
            File.WriteAllText(cp, json, new UTF8Encoding(false));
        }

        private static string FindInPath(string exeName)
        {
            string pathEnv = Environment.GetEnvironmentVariable("PATH");
            if (string.IsNullOrEmpty(pathEnv)) return "";
            string[] dirs = pathEnv.Split(';');
            for (int i = 0; i < dirs.Length; i++)
            {
                string d = dirs[i].Trim().Trim('"');
                if (string.IsNullOrEmpty(d)) continue;
                try
                {
                    string full = Path.Combine(d, exeName);
                    if (File.Exists(full)) return full;
                }
                catch { }
            }
            return "";
        }

        internal static byte[] ReadStreamBounded(Stream s, int maxBytes, out bool truncated)
        {
            truncated = false;
            using (MemoryStream ms = new MemoryStream())
            {
                byte[] buf = new byte[8192];
                int remaining = maxBytes;
                while (remaining > 0)
                {
                    int toRead = remaining < buf.Length ? remaining : buf.Length;
                    int n = s.Read(buf, 0, toRead);
                    if (n <= 0) break;
                    ms.Write(buf, 0, n);
                    remaining -= n;
                }
                if (remaining == 0)
                {
                    byte[] probe = new byte[1];
                    if (s.Read(probe, 0, 1) > 0) truncated = true;
                }
                return ms.ToArray();
            }
        }

        internal static string EncodePowerShellCommand(string scriptText)
        {
            return Convert.ToBase64String(Encoding.Unicode.GetBytes(scriptText == null ? "" : scriptText));
        }

        internal static string FormatBridgeExecJson(int exitCode, int sig, double rttMs, string stdout, string stderr)
        {
            return string.Format(
                CultureInfo.InvariantCulture,
                "{{\"exit_code\":{0},\"signal\":{1},\"rtt_ms\":{2:F2},\"stdout\":\"{3}\",\"stderr\":\"{4}\"}}",
                exitCode, sig, rttMs, JsonUtil.Esc(stdout), JsonUtil.Esc(stderr));
        }

        private static string NormalizeSdkRoot(string raw)
        {
            if (string.IsNullOrEmpty(raw)) return "";
            string p = raw.Trim().TrimEnd('\\', '/');
            string[] rels = new string[] { "", @"default\openharmony", @"sdk\default\openharmony", "openharmony" };
            for (int i = 0; i < rels.Length; i++)
            {
                string cand = rels[i].Length == 0 ? p : Path.Combine(p, rels[i]);
                if (File.Exists(Path.Combine(cand, @"native\llvm\bin\clang.exe")) ||
                    File.Exists(Path.Combine(cand, @"toolchains\hdc.exe")))
                {
                    return cand;
                }
            }
            return "";
        }

        private static void DetectToolchain()
        {
            string localApp = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            List<string> sdkCands = new List<string>();
            string saved = LoadSavedSdkRoot();
            if (!string.IsNullOrEmpty(saved)) sdkCands.Add(saved);

            string env1 = Environment.GetEnvironmentVariable("DEVECO_SDK_HOME");
            if (!string.IsNullOrEmpty(env1)) sdkCands.Add(env1);
            string env2 = Environment.GetEnvironmentVariable("OHOS_SDK_HOME");
            if (!string.IsNullOrEmpty(env2)) sdkCands.Add(env2);

            string[] drives = new string[] { @"C:\", @"D:\", @"E:\" };
            for (int i = 0; i < drives.Length; i++)
            {
                sdkCands.Add(Path.Combine(drives[i], @"Program Files\Huawei\DevEco Studio\sdk\default\openharmony"));
                sdkCands.Add(Path.Combine(drives[i], @"DevEco Studio\sdk\default\openharmony"));
            }
            if (!string.IsNullOrEmpty(localApp))
            {
                sdkCands.Add(Path.Combine(localApp, @"Huawei\DevEco Studio\sdk\default\openharmony"));
            }

            _sdkRoot = "";
            for (int i = 0; i < sdkCands.Count; i++)
            {
                string norm = NormalizeSdkRoot(sdkCands[i]);
                if (!string.IsNullOrEmpty(norm)) { _sdkRoot = norm; break; }
            }

            _clangPath = "";
            _hdcPath = "";
            _signToolPath = "";
            if (!string.IsNullOrEmpty(_sdkRoot))
            {
                string c = Path.Combine(_sdkRoot, @"native\llvm\bin\clang.exe");
                if (File.Exists(c)) _clangPath = c;
                string h = Path.Combine(_sdkRoot, @"toolchains\hdc.exe");
                if (File.Exists(h)) _hdcPath = h;
                string st = Path.Combine(_sdkRoot, @"toolchains\lib\binary-sign-tool.jar");
                if (File.Exists(st)) _signToolPath = st;
            }
            if (string.IsNullOrEmpty(_clangPath)) _clangPath = FindInPath("clang.exe");
            if (string.IsNullOrEmpty(_hdcPath)) _hdcPath = FindInPath("hdc.exe");

            _javaPath = "";
            if (!string.IsNullOrEmpty(_sdkRoot))
            {
                try
                {
                    DirectoryInfo d = new DirectoryInfo(_sdkRoot);
                    while (d != null)
                    {
                        string jCand = Path.Combine(d.FullName, @"jbr\bin\java.exe");
                        if (File.Exists(jCand)) { _javaPath = jCand; break; }
                        d = d.Parent;
                    }
                }
                catch { }
            }
            if (string.IsNullOrEmpty(_javaPath)) _javaPath = FindInPath("java.exe");

            _pythonCmd = FindInPath("python.exe");
            _pythonPrefixArgs = "";
            if (string.IsNullOrEmpty(_pythonCmd))
            {
                string pyLauncher = FindInPath("py.exe");
                if (!string.IsNullOrEmpty(pyLauncher))
                {
                    _pythonCmd = pyLauncher;
                    _pythonPrefixArgs = "-3 ";
                }
            }
        }

        private static string GetWinSystemTheme()
        {
            try
            {
                using (RegistryKey key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\Windows\CurrentVersion\Themes\Personalize"))
                {
                    if (key != null)
                    {
                        object v = key.GetValue("AppsUseLightTheme");
                        if (v is int) return ((int)v) == 1 ? "light" : "dark";
                    }
                }
            }
            catch { }
            return "dark";
        }

        private static bool ConstTimeEq(string a, string b)
        {
            if (a == null || b == null) return false;
            int max = a.Length > b.Length ? a.Length : b.Length;
            int diff = a.Length ^ b.Length;
            for (int i = 0; i < max; i++)
            {
                char ca = i < a.Length ? a[i] : '\0';
                char cb = i < b.Length ? b[i] : '\0';
                diff |= (ca ^ cb);
            }
            return diff == 0;
        }

        private static bool IsLoopbackHost(string host)
        {
            if (string.IsNullOrEmpty(host)) return false;
            string h = host.ToLowerInvariant();
            if (h == "127.0.0.1" || h.StartsWith("127.0.0.1:", StringComparison.Ordinal)) return true;
            if (h == "localhost" || h.StartsWith("localhost:", StringComparison.Ordinal)) return true;
            if (h == "[::1]" || h.StartsWith("[::1]:", StringComparison.Ordinal)) return true;
            return false;
        }

        private static bool IsSafeTarget(string t)
        {
            if (string.IsNullOrEmpty(t) || t.Length > 128) return false;
            return Regex.IsMatch(t, @"^[A-Za-z0-9._:\-]+$");
        }

        private static bool IsSafeRemotePath(string p)
        {
            if (string.IsNullOrEmpty(p) || p[0] != '/' || p.Length > 512) return false;
            if (p.IndexOf("..", StringComparison.Ordinal) >= 0) return false;
            if (p.IndexOf('"') >= 0 || p.IndexOf('\'') >= 0 || p.IndexOf(';') >= 0) return false;
            for (int i = 0; i < p.Length; i++)
            {
                if (p[i] < 0x20 || p[i] == '`') return false;
            }
            return true;
        }

        private static string DetectRoot()
        {
            string cur = AppDomain.CurrentDomain.BaseDirectory;
            for (int i = 0; i < 4; i++)
            {
                if (File.Exists(Path.Combine(cur, "scripts", "build-ohos-tools.ps1"))) return cur;
                DirectoryInfo parent = Directory.GetParent(cur.TrimEnd('\\', '/'));
                if (parent == null) break;
                cur = parent.FullName;
            }
            return AppDomain.CurrentDomain.BaseDirectory;
        }

        private static string DetectLatestReleaseZip()
        {
            string relDir = Path.Combine(_rootDir, "release");
            if (!Directory.Exists(relDir)) return "";
            string[] files = Directory.GetFiles(relDir, "ohos-ai-kit-v*.zip");
            string best = "";
            Version bestVer = new Version(0, 0, 0);
            for (int i = 0; i < files.Length; i++)
            {
                string name = Path.GetFileName(files[i]);
                Match m = Regex.Match(name, @"^ohos-ai-kit-v(\d+)\.(\d+)\.(\d+)\.zip$");
                if (m.Success)
                {
                    Version v = new Version(
                        int.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture),
                        int.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture),
                        int.Parse(m.Groups[3].Value, CultureInfo.InvariantCulture));
                    if (v >= bestVer) { bestVer = v; best = files[i]; }
                }
            }
            return best;
        }

        private static byte[] LoadStudioHtml()
        {
            Assembly asm = Assembly.GetExecutingAssembly();
            using (Stream s = asm.GetManifestResourceStream("studio.html"))
            {
                if (s != null)
                {
                    using (MemoryStream ms = new MemoryStream()) { s.CopyTo(ms); return ms.ToArray(); }
                }
            }
            string disk = Path.Combine(_rootDir, "desktop", "studio.html");
            if (File.Exists(disk)) return File.ReadAllBytes(disk);
            return Encoding.UTF8.GetBytes("<html><body><h1>studio.html missing</h1></body></html>");
        }

        private static string RandomToken()
        {
            byte[] b = new byte[16];
            using (RNGCryptoServiceProvider rng = new RNGCryptoServiceProvider()) { rng.GetBytes(b); }
            StringBuilder sb = new StringBuilder(32);
            for (int i = 0; i < b.Length; i++) sb.Append(b[i].ToString("x2"));
            return sb.ToString();
        }

        private static int FindFreePort()
        {
            TcpListener l = new TcpListener(IPAddress.Loopback, 0);
            l.Start();
            int p = ((IPEndPoint)l.LocalEndpoint).Port;
            l.Stop();
            return p;
        }

        private static string FindBrowser()
        {
            string localApp = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            string[] cands = new string[] {
                @"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
                @"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
                string.IsNullOrEmpty(localApp) ? "" : Path.Combine(localApp, @"Microsoft\Edge\Application\msedge.exe"),
                @"C:\Program Files\Google\Chrome\Application\chrome.exe",
                @"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
                string.IsNullOrEmpty(localApp) ? "" : Path.Combine(localApp, @"Google\Chrome\Application\chrome.exe")
            };
            for (int i = 0; i < cands.Length; i++) { if (!string.IsNullOrEmpty(cands[i]) && File.Exists(cands[i])) return cands[i]; }
            return null;
        }

        private static string Sha256File(string path)
        {
            using (FileStream fs = File.OpenRead(path))
            using (SHA256 sha = SHA256.Create())
            {
                byte[] h = sha.ComputeHash(fs);
                StringBuilder sb = new StringBuilder(64);
                for (int i = 0; i < h.Length; i++) sb.Append(h[i].ToString("X2"));
                return sb.ToString();
            }
        }

        private static int RunCmd(string file, string args, int timeoutMs, IDictionary<string, string> envOverrides, out string output)
        {
            object gate = new object();
            StringBuilder sb = new StringBuilder();
            ProcessStartInfo psi = new ProcessStartInfo(file, args);
            psi.UseShellExecute = false;
            psi.RedirectStandardOutput = true;
            psi.RedirectStandardError = true;
            psi.CreateNoWindow = true;
            psi.StandardOutputEncoding = Encoding.UTF8;
            psi.StandardErrorEncoding = Encoding.UTF8;
            if (envOverrides != null)
            {
                foreach (KeyValuePair<string, string> kv in envOverrides)
                {
                    psi.EnvironmentVariables[kv.Key] = kv.Value;
                }
            }

            using (Process p = new Process())
            {
                p.StartInfo = psi;
                p.OutputDataReceived += delegate(object sender, DataReceivedEventArgs e)
                {
                    if (e.Data != null) { lock (gate) { sb.AppendLine(e.Data); } }
                };
                p.ErrorDataReceived += delegate(object sender, DataReceivedEventArgs e)
                {
                    if (e.Data != null) { lock (gate) { sb.AppendLine(e.Data); } }
                };
                p.Start();
                p.BeginOutputReadLine();
                p.BeginErrorReadLine();
                bool done = p.WaitForExit(timeoutMs);
                if (!done)
                {
                    try
                    {
                        ProcessStartInfo tk = new ProcessStartInfo("taskkill.exe", "/PID " + p.Id.ToString(CultureInfo.InvariantCulture) + " /T /F");
                        tk.UseShellExecute = false;
                        tk.CreateNoWindow = true;
                        tk.RedirectStandardOutput = true;
                        tk.RedirectStandardError = true;
                        using (Process tkp = Process.Start(tk))
                        {
                            if (tkp != null) tkp.WaitForExit(5000);
                        }
                    }
                    catch { }
                    try { p.Kill(); } catch { }
                    lock (gate) { sb.AppendLine("[timeout] process tree killed after " + (timeoutMs / 1000) + "s"); }
                    output = sb.ToString();
                    return -1;
                }
                p.WaitForExit();
                lock (gate) { output = sb.ToString(); }
                return p.ExitCode;
            }
        }

        private static void WriteBytes(HttpListenerResponse resp, int status, string ctype, byte[] data)
        {
            resp.StatusCode = status;
            resp.ContentType = ctype;
            resp.Headers["Cache-Control"] = "no-store";
            resp.Headers["X-Content-Type-Options"] = "nosniff";
            resp.Headers["X-Frame-Options"] = "SAMEORIGIN";
            resp.Headers["Referrer-Policy"] = "no-referrer";
            resp.ContentLength64 = data.Length;
            resp.OutputStream.Write(data, 0, data.Length);
            resp.OutputStream.Close();
        }

        private static void WriteJson(HttpListenerResponse resp, int status, string json)
        {
            WriteBytes(resp, status, "application/json; charset=utf-8", Encoding.UTF8.GetBytes(json));
        }

        private static string ReadBody(HttpListenerRequest req)
        {
            if (req.ContentLength64 > MaxBodyBytes)
            {
                throw new PayloadTooLargeException("request body exceeds 256 KB limit");
            }
            using (MemoryStream ms = new MemoryStream())
            {
                byte[] buf = new byte[4096];
                int total = 0;
                int n;
                while ((n = req.InputStream.Read(buf, 0, buf.Length)) > 0)
                {
                    total += n;
                    if (total > MaxBodyBytes) throw new PayloadTooLargeException("request body exceeds 256 KB limit");
                    ms.Write(buf, 0, n);
                }
                return Encoding.UTF8.GetString(ms.ToArray());
            }
        }

        private static string BuildEnvJson()
        {
            string[][] arts = new string[][] {
                new string[] { "ohos-cli-bridge", "回环守护进程" },
                new string[] { "ohos-cli-client", "纯 C 客户端" },
                new string[] { "ohos-elf-audit", "ELF64 体检仪" },
                new string[] { "probe_mmap", "内核映射探针" },
                new string[] { "ohos-ui-server", "Web GUI 服务" },
                new string[] { "libohos_sigsys.so", "SIGSYS 防护库" }
            };
            StringBuilder sb = new StringBuilder();
            sb.Append("{\"version\":\"").Append(StudioVersion)
              .Append("\",\"win_system_theme\":\"").Append(GetWinSystemTheme())
              .Append("\",\"os_version\":\"").Append(JsonUtil.Esc(Environment.OSVersion.VersionString))
              .Append("\",\"root\":\"").Append(JsonUtil.Esc(_rootDir))
              .Append("\",\"sdk_root\":\"").Append(JsonUtil.Esc(_sdkRoot))
              .Append("\",\"clang_path\":\"").Append(JsonUtil.Esc(_clangPath))
              .Append("\",\"hdc_path\":\"").Append(JsonUtil.Esc(_hdcPath))
              .Append("\",\"java_path\":\"").Append(JsonUtil.Esc(_javaPath))
              .Append("\",\"python_cmd\":\"").Append(JsonUtil.Esc(_pythonCmd))
              .Append("\",\"has_clang\":").Append(!string.IsNullOrEmpty(_clangPath) ? "true" : "false")
              .Append(",\"has_hdc\":").Append(!string.IsNullOrEmpty(_hdcPath) ? "true" : "false")
              .Append(",\"has_java\":").Append(!string.IsNullOrEmpty(_javaPath) ? "true" : "false")
              .Append(",\"has_sign_tool\":").Append(!string.IsNullOrEmpty(_signToolPath) ? "true" : "false")
              .Append(",\"has_python\":").Append(!string.IsNullOrEmpty(_pythonCmd) ? "true" : "false")
              .Append(",\"default_zip\":\"").Append(JsonUtil.Esc(DetectLatestReleaseZip()))
              .Append("\",\"artifacts\":[");
            for (int i = 0; i < arts.Length; i++)
            {
                if (i > 0) sb.Append(',');
                string p = Path.Combine(_rootDir, "dist", arts[i][0]);
                bool ex = File.Exists(p);
                long sz = ex ? new FileInfo(p).Length : 0;
                string h = ex ? Sha256File(p) : "";
                sb.Append("{\"name\":\"").Append(arts[i][0])
                  .Append("\",\"role\":\"").Append(arts[i][1])
                  .Append("\",\"exists\":").Append(ex ? "true" : "false")
                  .Append(",\"size\":").Append(sz)
                  .Append(",\"sha256\":\"").Append(h).Append("\"}");
            }
            sb.Append("]}");
            return sb.ToString();
        }

        private static string ParseFportRulesJson(string rawOutput)
        {
            StringBuilder sb = new StringBuilder("[");
            bool first = true;
            string[] lines = rawOutput.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
            for (int i = 0; i < lines.Length; i++)
            {
                string ln = lines[i].Trim();
                if (ln.Length == 0 || ln.IndexOf("[Empty]", StringComparison.OrdinalIgnoreCase) >= 0) continue;
                Match m = Regex.Match(ln, @"(tcp:[0-9]{1,5})\s+(tcp:[0-9]{1,5})");
                if (m.Success)
                {
                    if (!first) sb.Append(',');
                    first = false;
                    sb.Append("{\"local\":\"").Append(JsonUtil.Esc(m.Groups[1].Value))
                      .Append("\",\"remote\":\"").Append(JsonUtil.Esc(m.Groups[2].Value))
                      .Append("\",\"raw\":\"").Append(JsonUtil.Esc(ln)).Append("\"}");
                }
            }
            sb.Append(']');
            return sb.ToString();
        }

        private static void HandleRequest(HttpListenerContext ctx)
        {
            HttpListenerRequest req = ctx.Request;
            HttpListenerResponse resp = ctx.Response;
            string path = req.Url.AbsolutePath;

            try
            {
                string hostHdr = req.Headers["Host"];
                if (!string.IsNullOrEmpty(hostHdr) && !IsLoopbackHost(hostHdr))
                {
                    WriteJson(resp, 403, "{\"error\":\"non-loopback Host rejected\"}");
                    return;
                }

                if (req.HttpMethod == "GET" && (path == "/" || path == "/index.html"))
                {
                    WriteBytes(resp, 200, "text/html; charset=utf-8", _htmlBytes);
                    return;
                }

                if (path.StartsWith("/api/", StringComparison.Ordinal))
                {
                    string tok = req.Headers["X-Studio-Token"];
                    if (string.IsNullOrEmpty(tok) || !ConstTimeEq(tok, _token))
                    {
                        WriteJson(resp, 401, "{\"error\":\"unauthorized\"}");
                        return;
                    }
                }

                if (path == "/api/env")
                {
                    WriteJson(resp, 200, BuildEnvJson());
                }
                else if (path == "/api/config/pick-sdk" && req.HttpMethod == "POST")
                {
                    string picked = "";
                    Thread t = new Thread(new ThreadStart(delegate
                    {
                        using (Form owner = new Form())
                        {
                            owner.TopMost = true;
                            owner.StartPosition = FormStartPosition.Manual;
                            owner.Location = new System.Drawing.Point(-32000, -32000);
                            owner.Size = new System.Drawing.Size(1, 1);
                            owner.ShowInTaskbar = false;
                            owner.Show();
                            owner.Activate();
                            using (FolderBrowserDialog fbd = new FolderBrowserDialog())
                            {
                                fbd.Description = "选择 DevEco Studio 的 OpenHarmony SDK 目录（sdk\\default\\openharmony）";
                                fbd.SelectedPath = string.IsNullOrEmpty(_sdkRoot) ? @"C:\Program Files\Huawei\DevEco Studio\sdk\default\openharmony" : _sdkRoot;
                                if (fbd.ShowDialog(owner) == DialogResult.OK) picked = fbd.SelectedPath;
                            }
                            owner.Close();
                        }
                    }));
                    t.SetApartmentState(ApartmentState.STA);
                    t.Start(); t.Join();
                    WriteJson(resp, 200, "{\"path\":\"" + JsonUtil.Esc(picked) + "\"}");
                }
                else if (path == "/api/config/sdk" && req.HttpMethod == "POST")
                {
                    string body = ReadBody(req);
                    string raw = JsonUtil.GetStr(body, "sdk_root");
                    string norm = NormalizeSdkRoot(raw);
                    if (string.IsNullOrEmpty(norm))
                    {
                        WriteJson(resp, 400, "{\"error\":\"该目录下未找到 native\\\\llvm\\\\bin\\\\clang.exe 或 toolchains\\\\hdc.exe\"}");
                        return;
                    }
                    SaveSdkRoot(norm);
                    DetectToolchain();
                    WriteJson(resp, 200, BuildEnvJson());
                }
                else if (path == "/api/build" && req.HttpMethod == "POST")
                {
                    if (Interlocked.CompareExchange(ref _buildBusy, 1, 0) != 0)
                    {
                        WriteJson(resp, 409, "{\"error\":\"build already in progress\"}");
                        return;
                    }
                    try
                    {
                        string script = Path.Combine(_rootDir, "scripts", "build-ohos-tools.ps1");
                        StringBuilder psCmd = new StringBuilder();
                        psCmd.Append("[Console]::OutputEncoding=[System.Text.UTF8Encoding]::new($false); ");
                        psCmd.Append("$OutputEncoding=[System.Text.UTF8Encoding]::new($false); ");
                        psCmd.Append("& '").Append(script.Replace("'", "''")).Append("'");
                        if (!string.IsNullOrEmpty(_sdkRoot))
                        {
                            psCmd.Append(" -SdkRoot '").Append(_sdkRoot.Replace("'", "''")).Append("'");
                        }
                        if (!string.IsNullOrEmpty(_javaPath))
                        {
                            psCmd.Append(" -JavaExe '").Append(_javaPath.Replace("'", "''")).Append("'");
                        }
                        string b64 = EncodePowerShellCommand(psCmd.ToString());
                        string o;
                        int rc = RunCmd("powershell.exe", "-NoProfile -ExecutionPolicy Bypass -EncodedCommand " + b64, 180000, null, out o);
                        WriteJson(resp, 200, "{\"exit_code\":" + rc + ",\"output\":\"" + JsonUtil.Esc(o) + "\"}");
                    }
                    finally
                    {
                        Interlocked.Exchange(ref _buildBusy, 0);
                    }
                }
                else if (path == "/api/hdc/devices")
                {
                    if (string.IsNullOrEmpty(_hdcPath) || !File.Exists(_hdcPath))
                    {
                        WriteJson(resp, 200, "{\"devices\":[],\"error\":\"hdc.exe not found (请在编译页配置 DevEco SDK 目录)\"}");
                        return;
                    }
                    string o;
                    RunCmd(_hdcPath, "list targets", 60000, null, out o);
                    StringBuilder sb = new StringBuilder("{\"devices\":[");
                    bool first = true;
                    string[] lines = o.Split(new char[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries);
                    for (int i = 0; i < lines.Length; i++)
                    {
                        string t = lines[i].Trim();
                        if (t.Length > 0 && t.IndexOf("[Empty]", StringComparison.OrdinalIgnoreCase) < 0)
                        {
                            if (!first) sb.Append(',');
                            first = false;
                            sb.Append('"').Append(JsonUtil.Esc(t)).Append('"');
                        }
                    }
                    sb.Append("]}");
                    WriteJson(resp, 200, sb.ToString());
                }
                else if (path == "/api/hdc/fport" && req.HttpMethod == "GET")
                {
                    if (string.IsNullOrEmpty(_hdcPath) || !File.Exists(_hdcPath))
                    {
                        WriteJson(resp, 404, "{\"error\":\"hdc.exe not found\"}");
                        return;
                    }
                    string target = req.QueryString["target"];
                    if (!IsSafeTarget(target))
                    {
                        WriteJson(resp, 400, "{\"error\":\"invalid device target\"}");
                        return;
                    }
                    string o;
                    int rc = RunCmd(_hdcPath, string.Format(CultureInfo.InvariantCulture, "-t \"{0}\" fport ls", target), 30000, null, out o);
                    WriteJson(resp, 200, "{\"exit_code\":" + rc + ",\"rules\":" + ParseFportRulesJson(o) + ",\"output\":\"" + JsonUtil.Esc(o) + "\"}");
                }
                else if (path == "/api/hdc/fport" && req.HttpMethod == "POST")
                {
                    if (string.IsNullOrEmpty(_hdcPath) || !File.Exists(_hdcPath))
                    {
                        WriteJson(resp, 404, "{\"error\":\"hdc.exe not found\"}");
                        return;
                    }
                    string body = ReadBody(req);
                    string target = JsonUtil.GetStr(body, "target");
                    int localPort = JsonUtil.GetInt(body, "local_port", 0);
                    int remotePort = JsonUtil.GetInt(body, "remote_port", 0);
                    if (!IsSafeTarget(target)) { WriteJson(resp, 400, "{\"error\":\"invalid device target\"}"); return; }
                    if (localPort < 1 || localPort > 65535 || remotePort < 1 || remotePort > 65535)
                    {
                        WriteJson(resp, 400, "{\"error\":\"ports must be 1..65535\"}");
                        return;
                    }
                    string o;
                    int rc = RunCmd(_hdcPath, string.Format(CultureInfo.InvariantCulture, "-t \"{0}\" fport tcp:{1} tcp:{2}", target, localPort, remotePort), 30000, null, out o);
                    WriteJson(resp, 200, "{\"exit_code\":" + rc + ",\"output\":\"" + JsonUtil.Esc(o) + "\"}");
                }
                else if (path == "/api/hdc/fport-rm" && req.HttpMethod == "POST")
                {
                    if (string.IsNullOrEmpty(_hdcPath) || !File.Exists(_hdcPath))
                    {
                        WriteJson(resp, 404, "{\"error\":\"hdc.exe not found\"}");
                        return;
                    }
                    string body = ReadBody(req);
                    string target = JsonUtil.GetStr(body, "target");
                    string localSpec = JsonUtil.GetStr(body, "local_spec");
                    string remoteSpec = JsonUtil.GetStr(body, "remote_spec");
                    if (!IsSafeTarget(target)) { WriteJson(resp, 400, "{\"error\":\"invalid device target\"}"); return; }
                    if (!FportSpecRegex.IsMatch(localSpec) || !FportSpecRegex.IsMatch(remoteSpec))
                    {
                        WriteJson(resp, 400, "{\"error\":\"invalid fport spec (expected tcp:PORT)\"}");
                        return;
                    }
                    string o;
                    int rc = RunCmd(_hdcPath, string.Format(CultureInfo.InvariantCulture, "-t \"{0}\" fport rm {1} {2}", target, localSpec, remoteSpec), 30000, null, out o);
                    WriteJson(resp, 200, "{\"exit_code\":" + rc + ",\"output\":\"" + JsonUtil.Esc(o) + "\"}");
                }
                else if (path == "/api/hdc/push" && req.HttpMethod == "POST")
                {
                    if (string.IsNullOrEmpty(_hdcPath) || !File.Exists(_hdcPath))
                    {
                        WriteJson(resp, 404, "{\"error\":\"hdc.exe not found\"}");
                        return;
                    }
                    string body = ReadBody(req);
                    string target = JsonUtil.GetStr(body, "target");
                    string remote = JsonUtil.GetStr(body, "remote").TrimEnd('/');
                    if (!IsSafeTarget(target)) { WriteJson(resp, 400, "{\"error\":\"invalid device target\"}"); return; }
                    if (!IsSafeRemotePath(remote)) { WriteJson(resp, 400, "{\"error\":\"invalid remote path (must be absolute, no ..)\"}"); return; }

                    StringBuilder log = new StringBuilder();
                    int pushed = 0;
                    int failed = 0;
                    string tmp;
                    int mkRc = RunCmd(_hdcPath, string.Format(CultureInfo.InvariantCulture, "-t \"{0}\" shell mkdir -p \"{1}/dist\" \"{1}/scripts\"", target, remote), 60000, null, out tmp);
                    log.Append(tmp);
                    if (mkRc != 0) failed++;

                    string dDir = Path.Combine(_rootDir, "dist");
                    int distPushed = 0;
                    if (Directory.Exists(dDir))
                    {
                        for (int i = 0; i < DistArtifactNames.Length; i++)
                        {
                            string artPath = Path.Combine(dDir, DistArtifactNames[i]);
                            if (!File.Exists(artPath)) continue;
                            int rc = RunCmd(_hdcPath, string.Format(CultureInfo.InvariantCulture, "-t \"{0}\" file send \"{1}\" \"{2}/dist/{3}\"", target, artPath, remote, DistArtifactNames[i]), 60000, null, out tmp);
                            log.Append(tmp);
                            if (rc == 0) { pushed++; distPushed++; } else failed++;
                        }
                    }
                    if (distPushed == 0)
                    {
                        log.AppendLine("[warn] no built artifacts found in dist/ (请先点击「一键编译并自签」)");
                    }
                    string sDir = Path.Combine(_rootDir, "scripts");
                    if (Directory.Exists(sDir))
                    {
                        string[] sFiles = Directory.GetFiles(sDir, "*.sh");
                        for (int i = 0; i < sFiles.Length; i++)
                        {
                            int rc = RunCmd(_hdcPath, string.Format(CultureInfo.InvariantCulture, "-t \"{0}\" file send \"{1}\" \"{2}/scripts/{3}\"", target, sFiles[i], remote, Path.GetFileName(sFiles[i])), 60000, null, out tmp);
                            log.Append(tmp);
                            if (rc == 0) pushed++; else failed++;
                        }
                    }
                    int overall = (failed == 0 && pushed > 0) ? 0 : 1;
                    WriteJson(resp, 200, string.Format(CultureInfo.InvariantCulture, "{{\"exit_code\":{0},\"pushed\":{1},\"failed\":{2},\"output\":\"{3}\"}}",
                        overall, pushed, failed, JsonUtil.Esc(log.ToString())));
                }
                else if (path == "/api/bridge/exec" && req.HttpMethod == "POST")
                {
                    string body = ReadBody(req);
                    string host = JsonUtil.GetStr(body, "host");
                    int port = JsonUtil.GetInt(body, "port", 19380);
                    string tok = JsonUtil.GetStr(body, "token");
                    string cmd = JsonUtil.GetStr(body, "cmd");
                    string cwd = JsonUtil.GetStr(body, "cwd");
                    string[] args = JsonUtil.GetStrArray(body, "args");
                    int code, sig; string err; double rtt;
                    string stdout = BridgeProto.Exec(host, port, tok, cmd, cwd, args, out code, out sig, out err, out rtt);
                    WriteJson(resp, 200, FormatBridgeExecJson(code, sig, rtt, stdout, err));
                }
                else if (path == "/api/zip/pick" && req.HttpMethod == "POST")
                {
                    string picked = "";
                    Thread t = new Thread(new ThreadStart(delegate
                    {
                        using (Form owner = new Form())
                        {
                            owner.TopMost = true;
                            owner.StartPosition = FormStartPosition.Manual;
                            owner.Location = new System.Drawing.Point(-32000, -32000);
                            owner.Size = new System.Drawing.Size(1, 1);
                            owner.ShowInTaskbar = false;
                            owner.Show();
                            owner.Activate();
                            using (OpenFileDialog ofd = new OpenFileDialog())
                            {
                                ofd.Filter = "ZIP Archive (*.zip)|*.zip|All Files (*.*)|*.*";
                                if (ofd.ShowDialog(owner) == DialogResult.OK) picked = ofd.FileName;
                            }
                            owner.Close();
                        }
                    }));
                    t.SetApartmentState(ApartmentState.STA);
                    t.Start(); t.Join();
                    WriteJson(resp, 200, "{\"path\":\"" + JsonUtil.Esc(picked) + "\"}");
                }
                else if (path == "/api/zip/verify")
                {
                    string zp = req.QueryString["path"];
                    if (string.IsNullOrEmpty(zp) || !File.Exists(zp))
                    {
                        WriteJson(resp, 404, "{\"error\":\"file not found\"}");
                        return;
                    }
                    FileInfo fi = new FileInfo(zp);
                    string hash = Sha256File(zp);
                    int backslashCount = 0;
                    int pycCount = 0;
                    int brandHits = 0;
                    long totalScannedBytes = 0;
                    const long MaxTotalScanBytes = 64L * 1024L * 1024L;
                    const int MaxEntryScanBytes = 8 * 1024 * 1024;
                    StringBuilder entriesSb = new StringBuilder();
                    using (ZipArchive za = ZipFile.OpenRead(zp))
                    {
                        for (int i = 0; i < za.Entries.Count; i++)
                        {
                            ZipArchiveEntry ze = za.Entries[i];
                            string ename = ze.FullName;
                            if (ename.IndexOf('\\') >= 0) backslashCount++;
                            if (ename.EndsWith(".pyc", StringComparison.OrdinalIgnoreCase) || ename.IndexOf("__pycache__", StringComparison.OrdinalIgnoreCase) >= 0) pycCount++;
                            if (ze.Length > 0 && ze.Length <= MaxEntryScanBytes && totalScannedBytes < MaxTotalScanBytes)
                            {
                                using (Stream es = ze.Open())
                                {
                                    bool trunc;
                                    int budget = (int)Math.Min((long)MaxEntryScanBytes, MaxTotalScanBytes - totalScannedBytes);
                                    byte[] raw = ReadStreamBounded(es, budget, out trunc);
                                    totalScannedBytes += raw.Length;
                                    string ascii = Encoding.ASCII.GetString(raw);
                                    if (BrandRegex.IsMatch(ascii)) brandHits++;
                                }
                            }
                            if (i > 0) entriesSb.Append(',');
                            entriesSb.Append("{\"name\":\"").Append(JsonUtil.Esc(ename))
                                     .Append("\",\"size\":").Append(ze.Length).Append('}');
                        }
                    }
                    StringBuilder sb = new StringBuilder();
                    sb.Append("{\"size\":").Append(fi.Length)
                      .Append(",\"sha256\":\"").Append(hash)
                      .Append("\",\"backslash_count\":").Append(backslashCount)
                      .Append(",\"pyc_count\":").Append(pycCount)
                      .Append(",\"brand_hits\":").Append(brandHits)
                      .Append(",\"entries\":[").Append(entriesSb.ToString()).Append("]}");
                    WriteJson(resp, 200, sb.ToString());
                }
                else if (path == "/api/tests/run" && req.HttpMethod == "POST")
                {
                    if (string.IsNullOrEmpty(_pythonCmd))
                    {
                        WriteJson(resp, 404, "{\"error\":\"python not found in PATH\"}");
                        return;
                    }
                    string py = Path.Combine(_rootDir, "tests", "test_sdk_integration.py");
                    Dictionary<string, string> env = new Dictionary<string, string>();
                    env["PYTHONUTF8"] = "1";
                    env["PYTHONIOENCODING"] = "utf-8";
                    string o;
                    int rc = RunCmd(_pythonCmd, _pythonPrefixArgs + "\"" + py + "\"", 60000, env, out o);
                    WriteJson(resp, 200, "{\"exit_code\":" + rc + ",\"output\":\"" + JsonUtil.Esc(o) + "\"}");
                }
                else if (path == "/api/open" && req.HttpMethod == "POST")
                {
                    string target = req.QueryString["target"];
                    if (target == "github")
                    {
                        Process.Start(new ProcessStartInfo("https://github.com/EVA-Hollow001/ohos-ai-kit") { UseShellExecute = true });
                        WriteJson(resp, 200, "{\"ok\":true}");
                    }
                    else if (target == "webui")
                    {
                        int webPort = 19381;
                        string portRaw = req.QueryString["port"];
                        if (!string.IsNullOrEmpty(portRaw))
                        {
                            if (!int.TryParse(portRaw, NumberStyles.Integer, CultureInfo.InvariantCulture, out webPort) || webPort < 1 || webPort > 65535)
                            {
                                WriteJson(resp, 400, "{\"error\":\"invalid webui port (must be 1..65535)\"}");
                                return;
                            }
                        }
                        Process.Start(new ProcessStartInfo("http://127.0.0.1:" + webPort.ToString(CultureInfo.InvariantCulture) + "/") { UseShellExecute = true });
                        WriteJson(resp, 200, "{\"ok\":true}");
                    }
                    else if (target == "dist" || target == "root")
                    {
                        string dir = target == "dist" ? Path.Combine(_rootDir, "dist") : _rootDir;
                        if (!Directory.Exists(dir))
                        {
                            WriteJson(resp, 404, "{\"error\":\"directory not found\"}");
                            return;
                        }
                        Process.Start(new ProcessStartInfo("explorer.exe", "\"" + dir + "\"") { UseShellExecute = true });
                        WriteJson(resp, 200, "{\"ok\":true}");
                    }
                    else
                    {
                        WriteJson(resp, 400, "{\"error\":\"unknown target\"}");
                    }
                }
                else
                {
                    WriteJson(resp, 404, "{\"error\":\"not found\"}");
                }
            }
            catch (PayloadTooLargeException pex)
            {
                try { WriteJson(resp, 413, "{\"error\":\"" + JsonUtil.Esc(pex.Message) + "\"}"); } catch { }
            }
            catch (Exception ex)
            {
                try { WriteJson(resp, 500, "{\"error\":\"" + JsonUtil.Esc(ex.Message) + "\"}"); } catch { }
            }
        }

        private static void TryDeleteDir(string path)
        {
            for (int i = 0; i < 5; i++)
            {
                try
                {
                    if (!Directory.Exists(path)) return;
                    Directory.Delete(path, true);
                    return;
                }
                catch
                {
                    Thread.Sleep(250);
                }
            }
        }

        private static void CleanupStaleProfiles()
        {
            try
            {
                string tempRoot = Path.GetTempPath();
                string[] dirs = Directory.GetDirectories(tempRoot, "ohos-ai-kit-studio-*");
                int selfPid = Process.GetCurrentProcess().Id;
                for (int i = 0; i < dirs.Length; i++)
                {
                    string name = Path.GetFileName(dirs[i]);
                    string suffix = name.Substring("ohos-ai-kit-studio-".Length);
                    int pid;
                    if (!int.TryParse(suffix, NumberStyles.Integer, CultureInfo.InvariantCulture, out pid)) continue;
                    if (pid == selfPid) continue;
                    bool alive = false;
                    try
                    {
                        Process p = Process.GetProcessById(pid);
                        alive = !p.HasExited;
                    }
                    catch (ArgumentException)
                    {
                        alive = false;
                    }
                    catch
                    {
                        alive = true;
                    }
                    if (!alive)
                    {
                        try { Directory.Delete(dirs[i], true); } catch { }
                    }
                }
            }
            catch { }
        }

        [STAThread]
        static void Main()
        {
            CleanupStaleProfiles();
            _rootDir = DetectRoot();
            DetectToolchain();
            _token = RandomToken();
            _htmlBytes = LoadStudioHtml();
            int port = FindFreePort();
            string prefix = string.Format(CultureInfo.InvariantCulture, "http://127.0.0.1:{0}/", port);

            HttpListener listener = new HttpListener();
            listener.Prefixes.Add(prefix);
            listener.Start();

            Thread serverThread = new Thread(new ThreadStart(delegate
            {
                while (_running)
                {
                    try
                    {
                        HttpListenerContext ctx = listener.GetContext();
                        ThreadPool.QueueUserWorkItem(delegate { HandleRequest(ctx); });
                    }
                    catch { break; }
                }
            }));
            serverThread.IsBackground = true;
            serverThread.Start();

            string url = prefix + "?token=" + _token;
            string browser = FindBrowser();
            string prof = null;
            if (browser != null)
            {
                prof = Path.Combine(Path.GetTempPath(), "ohos-ai-kit-studio-" + Process.GetCurrentProcess().Id);
                Directory.CreateDirectory(prof);
                ProcessStartInfo psi = new ProcessStartInfo(browser,
                    string.Format("--app=\"{0}\" --window-size=1260,820 --user-data-dir=\"{1}\" --no-first-run", url, prof));
                psi.UseShellExecute = false;
                Process winProc = Process.Start(psi);
                if (winProc != null) winProc.WaitForExit();
            }
            else
            {
                Process.Start(new ProcessStartInfo(url) { UseShellExecute = true });
                MessageBox.Show("已在默认浏览器打开 ohos-ai-kit Studio。\n点击「确定」关闭本机服务端。", "ohos-ai-kit Studio", MessageBoxButtons.OK, MessageBoxIcon.Information);
            }

            _running = false;
            try { listener.Stop(); } catch { }
            if (prof != null)
            {
                TryDeleteDir(prof);
            }
        }
    }
}
