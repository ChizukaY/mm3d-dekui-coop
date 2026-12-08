// Copyright 2026 Dekui co-op contributors
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Dekui launcher: keeps a Dekui folder up to date from a GitHub repository's releases,
// then starts Dekui.exe. It sits next to Dekui.exe (the install folder is its own folder).
//
//  - launcher.ini (optional, beside it): repo=owner/name, asset=Dekui-*-Windows-x64.zip,
//    api=https://api.github.com (tests: a local server), skip=<tag ignored by the player>.
//  - On start: GET {api}/repos/{repo}/releases/latest; a tag other than the installed one
//    (release-tag.txt) offers the update. Offline or any error: the installed Dekui plays.
//  - Update: the zip asset is downloaded to %TEMP%, its size checked (and its SHA-256 when
//    the release has "<asset>.sha256"), unpacked to launcher\staging, then each program file
//    replaces the installed one. The replaced files (and the old release's files the new one
//    no longer has) go to launcher\backup, for "Revenir à la version précédente".
//    user\ (saves, settings, coop.ini) and files the player added are never touched.
//  - Dekui.exe starts with SDL_JOYSTICK_HIDAPI=0.
//  Command line (tests): --update (install an update if any, no window), --rollback, --no-launch.
//
// Builds with the C# compiler of the .NET Framework 4 in every Windows 10/11 (build_launcher.ps1).
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;
using System.Windows.Forms;

[assembly: System.Reflection.AssemblyTitle("Dekui Launcher")]
[assembly: System.Reflection.AssemblyVersion("1.0.0.0")]

namespace Dekui {

class Release {
    public string Tag = "", Name = "", Notes = "", AssetName = "", AssetUrl = "", ShaUrl = "";
    public long AssetSize;
}

class Updater {
    public const string DefaultRepo = "ChizukaY/mm3d-dekui-coop";
    public readonly string Root, Dir;
    public string Repo = DefaultRepo, AssetPattern = "Dekui-*-Windows-x64.zip", Api = "https://api.github.com", Skip = "";
    public Action<string> Log = delegate { };
    public Action<int> Progress = delegate { };

    public Updater(string root) {
        Root = root;
        Dir = Path.Combine(root, "launcher");
        Directory.CreateDirectory(Dir);
        ReadIni();
    }

    string IniPath { get { return Path.Combine(Root, "launcher.ini"); } }
    void ReadIni() {
        if (!File.Exists(IniPath)) return;
        foreach (var raw in File.ReadAllLines(IniPath)) {
            var line = raw.Trim();
            if (line.StartsWith(";") || line.StartsWith("#") || !line.Contains("=")) continue;
            var key = line.Substring(0, line.IndexOf('=')).Trim().ToLowerInvariant();
            var value = line.Substring(line.IndexOf('=') + 1).Trim();
            if (key == "repo" && value.Length > 0) Repo = value;
            else if (key == "asset" && value.Length > 0) AssetPattern = value;
            else if (key == "api" && value.Length > 0) Api = value.TrimEnd('/');
            else if (key == "skip") Skip = value;
        }
    }
    public void SaveSkip(string tag) {
        Skip = tag;
        var lines = File.Exists(IniPath) ? File.ReadAllLines(IniPath).Where(l => !l.Trim().StartsWith("skip=")).ToList() : new List<string>();
        if (lines.Count == 0) lines.Add("repo=" + Repo);
        lines.Add("skip=" + tag);
        File.WriteAllLines(IniPath, lines.ToArray());
    }

    public string Installed {
        get {
            var f = Path.Combine(Root, "release-tag.txt");
            return File.Exists(f) ? File.ReadAllText(f).Trim() : "";
        }
    }
    public string Previous {
        get {
            var f = Path.Combine(Dir, "backup", "release-tag.txt");
            return Directory.Exists(Path.Combine(Dir, "backup")) && File.Exists(f) ? File.ReadAllText(f).Trim() : (Directory.Exists(Path.Combine(Dir, "backup", "files")) ? "?" : "");
        }
    }

    WebClient Client() {
        var c = new WebClient { Encoding = Encoding.UTF8 };
        c.Headers[HttpRequestHeader.UserAgent] = "DekuiLauncher";
        c.Headers[HttpRequestHeader.Accept] = "application/vnd.github+json";
        return c;
    }

    // The latest release, or null with the reason in `error`.
    public Release Latest(out string error) {
        error = "";
        try {
            string json;
            using (var c = Client()) json = c.DownloadString(Api + "/repos/" + Repo + "/releases/latest");
            var o = (Dictionary<string, object>)new JavaScriptSerializer().DeserializeObject(json);
            var r = new Release();
            r.Tag = (o["tag_name"] ?? "").ToString();
            r.Name = o.ContainsKey("name") && o["name"] != null ? o["name"].ToString() : r.Tag;
            r.Notes = o.ContainsKey("body") && o["body"] != null ? o["body"].ToString() : "";
            var pattern = new Regex("^" + Regex.Escape(AssetPattern).Replace("\\*", ".*").Replace("\\?", ".") + "$", RegexOptions.IgnoreCase);
            foreach (var a in (object[])o["assets"]) {
                var asset = (Dictionary<string, object>)a;
                var name = asset["name"].ToString();
                var url = asset["browser_download_url"].ToString();
                if (pattern.IsMatch(name)) {
                    r.AssetName = name;
                    r.AssetUrl = url;
                    r.AssetSize = Convert.ToInt64(asset["size"]);
                }
            }
            foreach (var a in (object[])o["assets"]) {
                var asset = (Dictionary<string, object>)a;
                if (r.AssetName.Length > 0 && asset["name"].ToString().Equals(r.AssetName + ".sha256", StringComparison.OrdinalIgnoreCase))
                    r.ShaUrl = asset["browser_download_url"].ToString();
            }
            if (r.Tag.Length == 0) { error = "réponse sans version"; return null; }
            if (r.AssetUrl.Length == 0) { error = "la version " + r.Tag + " n'a pas de fichier " + AssetPattern; return null; }
            return r;
        } catch (WebException e) {
            var http = e.Response as HttpWebResponse;
            error = http != null && http.StatusCode == HttpStatusCode.NotFound ? "aucune version publiée sur " + Repo : "hors ligne (" + e.Message + ")";
        } catch (Exception e) {
            error = e.Message;
        }
        return null;
    }

    public bool Newer(Release r) { return r != null && r.Tag != Installed; }

    static string Sha256(string path) {
        using (var s = File.OpenRead(path))
        using (var h = SHA256.Create()) return BitConverter.ToString(h.ComputeHash(s)).Replace("-", "").ToLowerInvariant();
    }

    public bool DekuiRunning() {
        var exe = Path.Combine(Root, "Dekui.exe");
        foreach (var p in Process.GetProcessesByName("Dekui")) {
            try { if (string.Equals(p.MainModule.FileName, exe, StringComparison.OrdinalIgnoreCase)) return true; } catch { }
        }
        return false;
    }

    // Program files of a release: everything in the zip under its top folder, except user\.
    static bool Program(string rel) {
        rel = rel.Replace('/', '\\');
        return rel.Length > 0 && !rel.StartsWith("user\\", StringComparison.OrdinalIgnoreCase) &&
               !rel.StartsWith("launcher\\", StringComparison.OrdinalIgnoreCase) &&
               !rel.Equals("launcher.ini", StringComparison.OrdinalIgnoreCase);
    }
    string Manifest { get { return Path.Combine(Dir, "files.txt"); } }
    List<string> ReadList(string path) {
        return File.Exists(path) ? File.ReadAllLines(path).Where(l => l.Trim().Length > 0).ToList() : new List<string>();
    }

    // Puts `incoming` (a folder of program files) in place; the files it replaces and the
    // old release's files it no longer has go to launcher\backup (the previous one is dropped).
    void Swap(string incoming, List<string> files, string tag) {
        var backup = Path.Combine(Dir, "backup");
        var next = Path.Combine(Dir, "backup.new");
        if (Directory.Exists(next)) Directory.Delete(next, true);
        Directory.CreateDirectory(Path.Combine(next, "files"));
        var old = ReadList(Manifest);
        if (old.Count == 0) // first update of a folder unpacked by hand: the list the zip shipped
            old = ReadList(Path.Combine(Root, "release-files.txt")).Select(l => l.Trim().Replace('/', '\\')).Where(Program).ToList();
        var previousTag = Installed;
        var self = Process.GetCurrentProcess().MainModule.FileName;
        int done = 0;
        foreach (var rel in files.Concat(old.Where(o => !files.Contains(o, StringComparer.OrdinalIgnoreCase))).Distinct(StringComparer.OrdinalIgnoreCase)) {
            var target = Path.Combine(Root, rel);
            var saved = Path.Combine(next, "files", rel);
            if (File.Exists(target)) {
                Directory.CreateDirectory(Path.GetDirectoryName(saved));
                if (string.Equals(Path.GetFullPath(target), self, StringComparison.OrdinalIgnoreCase)) {
                    File.Copy(target, saved, true); // running launcher: renamed below, never deleted
                    var aside = target + ".old";
                    if (File.Exists(aside)) File.Delete(aside);
                    File.Move(target, aside);
                } else File.Move(target, saved);
            }
            var source = Path.Combine(incoming, rel);
            if (File.Exists(source)) {
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                File.Move(source, target);
            }
            if (++done % 25 == 0) Progress(70 + 30 * done / Math.Max(1, files.Count + old.Count));
        }
        File.WriteAllLines(Path.Combine(next, "files.txt"), old.ToArray());
        File.WriteAllText(Path.Combine(next, "release-tag.txt"), previousTag);
        File.WriteAllLines(Manifest, files.ToArray());
        File.WriteAllText(Path.Combine(Root, "release-tag.txt"), tag);
        if (Directory.Exists(backup)) Directory.Delete(backup, true);
        Directory.Move(next, backup);
    }

    public bool Install(Release r) {
        if (DekuiRunning()) { Log("Ferme Dekui avant la mise à jour."); return false; }
        var zip = Path.Combine(Path.GetTempPath(), "DekuiLauncher-" + r.AssetName);
        var staging = Path.Combine(Dir, "staging");
        try {
            Log("Téléchargement de " + r.AssetName + "...");
            using (var c = Client()) {
                c.Headers.Remove(HttpRequestHeader.Accept);
                var finished = new ManualResetEvent(false);
                Exception failure = null;
                c.DownloadProgressChanged += (s, e) => Progress(r.AssetSize > 0 ? (int)(60 * e.BytesReceived / r.AssetSize) : 0);
                c.DownloadFileCompleted += (s, e) => { failure = e.Error; finished.Set(); };
                c.DownloadFileAsync(new Uri(r.AssetUrl), zip);
                finished.WaitOne();
                if (failure != null) throw failure;
            }
            var size = new FileInfo(zip).Length;
            if (r.AssetSize > 0 && size != r.AssetSize) { Log("Téléchargement incomplet (" + size + " octets sur " + r.AssetSize + ")."); return false; }
            if (r.ShaUrl.Length > 0) {
                string expected;
                using (var c = Client()) { c.Headers.Remove(HttpRequestHeader.Accept); expected = c.DownloadString(r.ShaUrl).Trim().Split(' ', '\t', '\r', '\n')[0].ToLowerInvariant(); }
                var actual = Sha256(zip);
                if (actual != expected) { Log("Fichier corrompu (SHA-256 différent) : mise à jour annulée."); return false; }
                Log("SHA-256 vérifié.");
            }
            Progress(62);
            Log("Décompression...");
            if (Directory.Exists(staging)) Directory.Delete(staging, true);
            Directory.CreateDirectory(staging);
            var files = new List<string>();
            using (var archive = ZipFile.OpenRead(zip)) {
                // The release zip holds one top folder (dekui/); its contents are the program.
                var tops = archive.Entries.Select(e => e.FullName.Split('/')[0]).Distinct().ToList();
                var strip = tops.Count == 1 && archive.Entries.All(e => e.FullName.Contains("/")) ? tops[0] + "/" : "";
                foreach (var e in archive.Entries) {
                    if (e.FullName.EndsWith("/")) continue;
                    var rel = e.FullName.Substring(strip.Length).Replace('/', '\\');
                    if (rel.Contains("..") || Path.IsPathRooted(rel) || !Program(rel)) continue;
                    var dest = Path.Combine(staging, rel);
                    Directory.CreateDirectory(Path.GetDirectoryName(dest));
                    e.ExtractToFile(dest, true);
                    files.Add(rel);
                }
            }
            if (!files.Any(f => f.Equals("Dekui.exe", StringComparison.OrdinalIgnoreCase))) { Log("Le paquet ne contient pas Dekui.exe : mise à jour annulée."); return false; }
            Progress(70);
            Log("Installation...");
            Swap(staging, files, r.Tag);
            Directory.Delete(staging, true);
            File.Delete(zip);
            Progress(100);
            Log("Version " + r.Tag + " installée (l'ancienne est gardée pour un retour arrière).");
            return true;
        } catch (Exception e) {
            Log("Échec de la mise à jour : " + e.Message);
            return false;
        }
    }

    public bool Rollback() {
        var backup = Path.Combine(Dir, "backup");
        if (!Directory.Exists(Path.Combine(backup, "files"))) { Log("Aucune version précédente gardée."); return false; }
        if (DekuiRunning()) { Log("Ferme Dekui avant le retour arrière."); return false; }
        try {
            var tag = File.Exists(Path.Combine(backup, "release-tag.txt")) ? File.ReadAllText(Path.Combine(backup, "release-tag.txt")).Trim() : "";
            var files = ReadList(Path.Combine(backup, "files.txt"));
            var incoming = Path.Combine(Dir, "rollback");
            if (Directory.Exists(incoming)) Directory.Delete(incoming, true);
            Directory.Move(Path.Combine(backup, "files"), incoming);
            if (files.Count == 0) // no list kept (first update over a folder unpacked by hand)
                files = Directory.GetFiles(incoming, "*", SearchOption.AllDirectories).Select(f => f.Substring(incoming.Length + 1)).ToList();
            Swap(incoming, files, tag);
            Directory.Delete(incoming, true);
            if (tag.Length == 0) File.Delete(Path.Combine(Root, "release-tag.txt"));
            Log("Retour à la version " + (tag.Length > 0 ? tag : "précédente") + " fait.");
            return true;
        } catch (Exception e) {
            Log("Échec du retour arrière : " + e.Message);
            return false;
        }
    }

    public bool Launch() {
        var exe = Path.Combine(Root, "Dekui.exe");
        if (!File.Exists(exe)) { Log("Dekui.exe est introuvable dans " + Root + "."); return false; }
        var info = new ProcessStartInfo(exe) { WorkingDirectory = Root, UseShellExecute = false };
        info.EnvironmentVariables["SDL_JOYSTICK_HIDAPI"] = "0";
        Process.Start(info);
        return true;
    }
}

class Window : Form {
    readonly Updater updater;
    readonly Label status = new Label { AutoSize = false, Dock = DockStyle.Top, Height = 48, Padding = new Padding(8), Font = new Font("Segoe UI", 10f) };
    readonly TextBox notes = new TextBox { Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical, Dock = DockStyle.Fill, Font = new Font("Segoe UI", 9f) };
    readonly ProgressBar bar = new ProgressBar { Dock = DockStyle.Bottom, Height = 14 };
    readonly Button play = new Button { Text = "Jouer", Width = 110, Height = 34, Font = new Font("Segoe UI", 10f, FontStyle.Bold) };
    readonly Button check = new Button { Text = "Vérifier les mises à jour", Width = 170, Height = 34 };
    readonly Button install = new Button { Text = "Installer la mise à jour", Width = 170, Height = 34, Visible = false };
    readonly Button skip = new Button { Text = "Ignorer cette version", Width = 150, Height = 34, Visible = false };
    readonly Button back = new Button { Text = "Revenir à la version précédente", Width = 210, Height = 34, Visible = false };
    Release latest;

    public Window(Updater u) {
        updater = u;
        Text = "Dekui - launcher";
        Width = 720; Height = 460;
        StartPosition = FormStartPosition.CenterScreen;
        try { Icon = Icon.ExtractAssociatedIcon(Path.Combine(u.Root, "Dekui.exe")); } catch { }
        var buttons = new FlowLayoutPanel { Dock = DockStyle.Bottom, Height = 46, Padding = new Padding(6), FlowDirection = FlowDirection.LeftToRight };
        buttons.Controls.AddRange(new Control[] { play, install, skip, check, back });
        Controls.Add(notes);
        Controls.Add(status);
        Controls.Add(bar);
        Controls.Add(buttons);
        u.Log = s => Ui(() => { status.Text = s; });
        u.Progress = p => Ui(() => { bar.Value = Math.Max(0, Math.Min(100, p)); });
        play.Click += (s, e) => { if (updater.Launch()) Close(); };
        check.Click += (s, e) => Check();
        install.Click += (s, e) => Run(() => updater.Install(latest), true);
        skip.Click += (s, e) => { updater.SaveSkip(latest.Tag); install.Visible = skip.Visible = false; status.Text = "La version " + latest.Tag + " est ignorée. Installée : " + TagText(updater.Installed) + "."; };
        back.Click += (s, e) => Run(() => updater.Rollback(), false);
        Shown += (s, e) => Check();
    }
    static string TagText(string tag) { return tag.Length > 0 ? tag : "inconnue"; }
    void Ui(Action a) { if (InvokeRequired) BeginInvoke(a); else a(); }
    void Busy(bool on) { play.Enabled = check.Enabled = install.Enabled = skip.Enabled = back.Enabled = !on; }
    void Refresh2() {
        var previous = updater.Previous;
        back.Visible = previous.Length > 0;
        back.Text = previous.Length > 0 && previous != "?" ? "Revenir à " + previous : "Revenir à la version précédente";
    }

    void Check() {
        Busy(true);
        status.Text = "Recherche de mises à jour sur " + updater.Repo + "...";
        install.Visible = skip.Visible = false;
        new Thread(() => {
            string error;
            var r = updater.Latest(out error);
            Ui(() => {
                Busy(false);
                Refresh2();
                latest = r;
                if (r == null) { status.Text = "Impossible de vérifier (" + error + "). Tu peux jouer avec la version installée (" + TagText(updater.Installed) + ")."; return; }
                notes.Text = (r.Name.Length > 0 ? r.Name + "\r\n\r\n" : "") + r.Notes.Replace("\r\n", "\n").Replace("\n", "\r\n");
                if (!updater.Newer(r)) { status.Text = "Dekui est à jour (" + r.Tag + ")."; return; }
                if (r.Tag == updater.Skip) { status.Text = "La version " + r.Tag + " est ignorée. Installée : " + TagText(updater.Installed) + "."; skip.Visible = false; install.Visible = true; return; }
                status.Text = "Nouvelle version " + r.Tag + " disponible (installée : " + TagText(updater.Installed) + ", " + (r.AssetSize / 1048576) + " Mo).";
                install.Visible = skip.Visible = true;
            });
        }) { IsBackground = true }.Start();
    }

    void Run(Func<bool> work, bool update) {
        Busy(true);
        new Thread(() => {
            var ok = work();
            Ui(() => {
                Busy(false);
                Refresh2();
                if (ok && update) install.Visible = skip.Visible = false;
            });
        }) { IsBackground = true }.Start();
    }
}

static class Program {
    [STAThread]
    static int Main(string[] args) {
        ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12 | (SecurityProtocolType)12288; // TLS 1.2 and 1.3
        var root = Path.GetDirectoryName(Process.GetCurrentProcess().MainModule.FileName);
        var updater = new Updater(root);
        var log = Path.Combine(updater.Dir, "launcher.log");
        Action<string> write = s => { try { File.AppendAllText(log, DateTime.Now.ToString("s") + " " + s + Environment.NewLine); } catch { } };
        try { if (File.Exists(log) && new FileInfo(log).Length > 1000000) File.Delete(log); } catch { }
        try { var aside = Process.GetCurrentProcess().MainModule.FileName + ".old"; if (File.Exists(aside)) File.Delete(aside); } catch { }
        if (args.Contains("--update") || args.Contains("--rollback")) {
            updater.Log = s => { write(s); Console.WriteLine(s); };
            var ok = true;
            if (args.Contains("--rollback")) ok = updater.Rollback();
            else {
                string error;
                var r = updater.Latest(out error);
                if (r == null) updater.Log("Pas de vérification possible (" + error + "), version installée gardée.");
                else if (!updater.Newer(r)) updater.Log("À jour (" + r.Tag + ").");
                else ok = updater.Install(r);
            }
            if (!args.Contains("--no-launch")) updater.Launch();
            return ok ? 0 : 1;
        }
        Application.EnableVisualStyles();
        var window = new Window(updater);
        var shown = updater.Log;
        updater.Log = s => { write(s); shown(s); };
        Application.Run(window);
        return 0;
    }
}

}
