<#
.SYNOPSIS
  Venetium instead of EdgeHTML in all apps, web apps included, a new sign-in window, Google accounts in Settings and Mail.
  For phones with Windows 10 Mobile 10.0.15254.603 (ARM32) that have Root Access (WPInternals' patches), over Mass Storage.
  See README_EN.txt / README_RU.txt.

.DESCRIPTION
  MainOS, Windows\System32:
    EdgeManager.dll   -> ours (decides which engine a WebView gets); Microsoft's stays beside it as EdgeManagerMs.dll
    Wabapis.dll       -> ours (the sign-in window);                  Microsoft's stays beside it as WabapisMs.dll
    Venetium\         -> the engine; kit.txt there says what was done
    config\SOFTWARE   -> one value, WWAInject (Image File Execution Options\wwahost.exe): WWAHost.exe, which runs HTML
                         apps, loads Venetium\VenetiumWebApps.dll by it. HTML apps do not start when that DLL is missing,
                         so the value is written after the DLL and removed before it.
    InternetMail.dll  -> byte changes in place (files\apps\gmail.json): Google's mail servers for the accounts in Settings,
                         which Windows asks of a Microsoft server that is gone
  Data, Programs\WindowsApps, only in the version the change was made for, otherwise the app is left alone:
    Mail   HxComm.dll        a Google account gets imap.gmail.com and smtp.gmail.com
    This too is a byte change to the phone's own file (files\apps\mail.json), written in place; the kit has no Microsoft files.
  Everything is checked before the first write. A run that was cut off can be started again.
  The small archive (manifest: update) has no engine: it is for a phone that has this kit's engine already.
  -Uninstall puts Microsoft's files back and removes the rest.
  -TestRoot, -TestData, -TestDisk, -Yes, -Lang: for testing the kit on a PC.
#>
[CmdletBinding()]
param([switch]$Uninstall, [string]$TestRoot, [string]$TestData, [int]$TestDisk = -1, [switch]$Yes, [string]$KitDir, [string]$OutDir, [string]$Lang)

Set-StrictMode -Version 2
$ErrorActionPreference = 'Stop'
$Here = if ($PSScriptRoot) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
if (-not $KitDir) { $KitDir = $Here }
if (-not $OutDir) { $OutDir = Split-Path -Parent $Here }
# not the UI culture alone: PowerShell falls back to en-US in some consoles of a Russian Windows
if (-not $Lang) { $Lang = if (@((Get-UICulture), (Get-Culture), [Globalization.CultureInfo]::InstalledUICulture).TwoLetterISOLanguageName -contains 'ru') { 'ru' } else { 'en' } }
$Ru = @('ru', 'be', 'uk', 'kk') -contains $Lang
$MainOsGuid = 'a76b8ce2-0187-4c13-8fca-8651c9b0620a'      # the same on every phone

Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using Microsoft.Win32.SafeHandles;
public static class VwIo {
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool OpenProcessToken(IntPtr p, uint acc, out IntPtr tok);
    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool LookupPrivilegeValueW(string sys, string name, out long luid);
    [StructLayout(LayoutKind.Sequential, Pack = 4)] struct TP { public uint Count; public long Luid; public uint Attr; }
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool AdjustTokenPrivileges(IntPtr tok, bool all, ref TP s, uint len, IntPtr prev, IntPtr rl);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr CreateFileW(string p, uint acc, uint share, IntPtr sa, uint disp, uint flags, IntPtr tmpl);
    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool ConvertStringSecurityDescriptorToSecurityDescriptorW(string s, uint rev, out IntPtr sd, out uint len);
    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool ConvertSecurityDescriptorToStringSecurityDescriptorW(IntPtr sd, uint rev, uint info, out IntPtr s, out uint len);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool SetKernelObjectSecurity(IntPtr h, uint info, IntPtr sd);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool GetKernelObjectSecurity(IntPtr h, uint info, IntPtr sd, uint len, out uint need);
    [DllImport("advapi32.dll", SetLastError = true)] static extern bool SetSecurityDescriptorControl(IntPtr sd, ushort interest, ushort set);
    [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
    [StructLayout(LayoutKind.Sequential)] struct BASIC { public long Creation, Access, Write, Change; public uint Attributes; public uint Pad; }
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetFileInformationByHandleEx(IntPtr h, int cls, out BASIC info, uint size);
    [StructLayout(LayoutKind.Sequential)] struct STANDARD { public long Allocation, End; public uint Links; public byte DeletePending, Directory; public ushort Pad; }
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool GetFileInformationByHandleEx(IntPtr h, int cls, out STANDARD info, uint size);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct FIND {
        public uint Attributes; public long Creation, Access, Write; public uint SizeHigh, SizeLow, R0, R1;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string Name; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 14)] public string Short; }
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern IntPtr FindFirstFileW(string p, IntPtr data);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool FindNextFileW(IntPtr h, IntPtr data);
    [DllImport("kernel32.dll")] static extern bool FindClose(IntPtr h);
    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool GetDiskFreeSpaceExW(string p, out long avail, out long total, out long free);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetFileInformationByHandle(IntPtr h, int cls, ref BASIC info, uint size);
    const uint INFO = 7;   // OWNER | GROUP | DACL
    const uint READ_CONTROL = 0x20000, WRITE_DAC = 0x40000, WRITE_OWNER = 0x80000, DELETE = 0x10000;
    const uint GENERIC_READ = 0x80000000, GENERIC_WRITE = 0x40000000, READ_ATTR = 0x80, WRITE_ATTR = 0x100;
    const uint BACKUP = 0x02000000, DELETE_ON_CLOSE = 0x04000000, OPEN_REPARSE = 0x00200000;

    // SeBackup / SeRestore let the backup-semantics handles below open TrustedInstaller's files and set any owner
    public static void EnablePrivileges() {
        foreach (string name in new string[] { "SeBackupPrivilege", "SeRestorePrivilege" }) {
            IntPtr tok;
            if (!OpenProcessToken(GetCurrentProcess(), 0x28, out tok)) throw new Win32Exception();
            try {
                long luid;
                if (!LookupPrivilegeValueW(null, name, out luid)) throw new Win32Exception();
                TP tp = new TP(); tp.Count = 1; tp.Luid = luid; tp.Attr = 2;
                if (!AdjustTokenPrivileges(tok, false, ref tp, 0, IntPtr.Zero, IntPtr.Zero)) throw new Win32Exception();
                if (Marshal.GetLastWin32Error() == 1300) throw new Exception("нет прав администратора / not an administrator");
            } finally { CloseHandle(tok); }
        }
    }
    static string Full(string path) { return path.StartsWith(@"\\?\") ? path : @"\\?\" + path; }
    static IntPtr Try(string path, uint access, uint share, uint disp, uint extra, out int err) {
        IntPtr h = CreateFileW(Full(path), access, share, IntPtr.Zero, disp, BACKUP | OPEN_REPARSE | extra, IntPtr.Zero);
        err = h == new IntPtr(-1) ? Marshal.GetLastWin32Error() : 0;
        return h;
    }
    static IntPtr Open(string path, uint access, uint share, uint disp, uint extra) {
        int err;
        IntPtr h = Try(path, access, share, disp, extra, out err);
        if (err != 0) throw new Win32Exception(err, path + ": " + new Win32Exception(err).Message);
        return h;
    }
    public static bool Exists(string path) {
        int err;
        IntPtr h = Try(path, READ_ATTR, 7, 3, 0, out err);
        if (err == 2 || err == 3) return false;
        if (err != 0) throw new Win32Exception(err, path + ": " + new Win32Exception(err).Message);
        CloseHandle(h);
        return true;
    }
    static BASIC Basic(string path) {
        IntPtr h = Open(path, READ_ATTR, 7, 3, 0);
        try {
            BASIC b;
            if (!GetFileInformationByHandleEx(h, 0, out b, (uint)Marshal.SizeOf(typeof(BASIC)))) throw new Win32Exception(Marshal.GetLastWin32Error(), path);
            return b;
        } finally { CloseHandle(h); }
    }
    static void SetBasic(string path, BASIC b) {
        IntPtr h = Open(path, WRITE_ATTR, 7, 3, 0);
        try { if (!SetFileInformationByHandle(h, 0, ref b, (uint)Marshal.SizeOf(typeof(BASIC)))) throw new Win32Exception(Marshal.GetLastWin32Error(), path); }
        finally { CloseHandle(h); }
    }
    public static bool IsLink(string path) { return (Basic(path).Attributes & 0x400) != 0; }
    public static void CopyTimes(string from, string to) {
        BASIC b = Basic(from); b.Change = 0; b.Attributes = 0;      // 0: left as they are
        SetBasic(to, b);
    }
    public static string GetSddl(string path) {
        IntPtr h = Open(path, READ_CONTROL, 7, 3, 0);
        try {
            uint need;
            GetKernelObjectSecurity(h, INFO, IntPtr.Zero, 0, out need);
            IntPtr buf = Marshal.AllocHGlobal((int)need);
            try {
                if (!GetKernelObjectSecurity(h, INFO, buf, need, out need)) throw new Win32Exception(Marshal.GetLastWin32Error(), path);
                IntPtr s; uint len;
                if (!ConvertSecurityDescriptorToStringSecurityDescriptorW(buf, 1, INFO, out s, out len)) throw new Win32Exception();
                try { return Marshal.PtrToStringUni(s); } finally { LocalFree(s); }
            } finally { Marshal.FreeHGlobal(buf); }
        } finally { CloseHandle(h); }
    }
    public static void SetSddl(string path, string sddl) {
        IntPtr sd; uint len;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, 1, out sd, out len)) throw new Win32Exception(Marshal.GetLastWin32Error(), "SDDL " + sddl);
        try {
            // "D:PAI": ask for auto-inheritance so that the stored DACL keeps SE_DACL_AUTO_INHERITED, as the original's
            if (System.Text.RegularExpressions.Regex.IsMatch(sddl, @"D:[A-Z_]*AI") && !SetSecurityDescriptorControl(sd, 0x0500, 0x0500)) throw new Win32Exception();
            IntPtr h = Open(path, READ_CONTROL | WRITE_DAC | WRITE_OWNER, 7, 3, 0);
            try { if (!SetKernelObjectSecurity(h, INFO, sd)) throw new Win32Exception(Marshal.GetLastWin32Error(), path); }
            finally { CloseHandle(h); }
        } finally { LocalFree(sd); }
    }
    static string Digest(string path, HashAlgorithm a) {
        using (a)
        using (FileStream s = new FileStream(new SafeFileHandle(Open(path, GENERIC_READ, 1, 3, 0), true), FileAccess.Read, 1 << 20))
            return BitConverter.ToString(a.ComputeHash(s)).Replace("-", "").ToLowerInvariant();
    }
    public static string Sha256(string path) { return Digest(path, SHA256.Create()); }
    public static string Sha1(string path) { return Digest(path, SHA1.Create()); }
    public static string ReadText(string path) {
        using (StreamReader r = new StreamReader(new FileStream(new SafeFileHandle(Open(path, GENERIC_READ, 7, 3, 0), true), FileAccess.Read))) return r.ReadToEnd();
    }
    // a file, or an empty folder
    public static void Delete(string path) {
        BASIC b = Basic(path);
        if ((b.Attributes & 1) != 0) { b.Creation = b.Access = b.Write = b.Change = 0; b.Attributes = (b.Attributes & ~1u) | 0x80; SetBasic(path, b); }
        CloseHandle(Open(path, DELETE, 7, 3, DELETE_ON_CLOSE));
        if (Exists(path)) throw new IOException(path + ": не удаляется / cannot be deleted");
    }
    // a new file (never over an old one), written through to the disk
    public static void Create(string path, Stream s) {
        using (FileStream d = new FileStream(new SafeFileHandle(Open(path, GENERIC_WRITE, 0, 1, 0), true), FileAccess.Write, 1 << 20)) {
            s.CopyTo(d, 1 << 20);
            d.Flush(true);
        }
    }
    public static void Copy(string from, string to) {
        using (FileStream s = new FileStream(new SafeFileHandle(Open(from, GENERIC_READ, 1, 3, 0), true), FileAccess.Read, 1 << 20)) Create(to, s);
    }
    public static long FreeSpace(string folder) {
        long a, t, f;
        if (!GetDiskFreeSpaceExW(Full(folder), out a, out t, out f)) throw new Win32Exception();
        return a;
    }
    // a plain file with one name: neither a link, nor encrypted, nor one of several hard links
    public static bool IsPlain(string path) {
        IntPtr h = Open(path, READ_ATTR, 7, 3, 0);
        try {
            STANDARD s;
            if (!GetFileInformationByHandleEx(h, 1, out s, (uint)Marshal.SizeOf(typeof(STANDARD)))) throw new Win32Exception(Marshal.GetLastWin32Error(), path);
            return s.Links == 1 && s.Directory == 0 && (Basic(path).Attributes & 0x4400) == 0;
        } finally { CloseHandle(h); }
    }
    // names in a folder, by mask (works for \\?\Volume{...}\ paths, which PowerShell 5 does not list)
    public static string[] List(string mask) {
        System.Collections.Generic.List<string> r = new System.Collections.Generic.List<string>();
        IntPtr d = Marshal.AllocHGlobal(1024);
        try {
            IntPtr h = FindFirstFileW(Full(mask), d);
            if (h == new IntPtr(-1)) {
                int e = Marshal.GetLastWin32Error();
                if (e == 2 || e == 3 || e == 18) return r.ToArray();
                throw new Win32Exception(e, mask + ": " + new Win32Exception(e).Message);
            }
            try { do { r.Add(Marshal.PtrToStringUni(new IntPtr(d.ToInt64() + 44))); } while (FindNextFileW(h, d)); } finally { FindClose(h); }
        } finally { Marshal.FreeHGlobal(d); }
        return r.ToArray();
    }
    // from + byte changes -> to (a new file on the PC)
    public static void Patch(string from, string to, long size, long[] at, string[] base64) {
        byte[] d;
        using (FileStream s = new FileStream(new SafeFileHandle(Open(from, GENERIC_READ, 1, 3, 0), true), FileAccess.Read, 1 << 20))
        using (MemoryStream m = new MemoryStream()) { s.CopyTo(m, 1 << 20); d = m.ToArray(); }
        Array.Resize(ref d, (int)size);
        for (int i = 0; i < at.Length; i++) { byte[] b = Convert.FromBase64String(base64[i]); Array.Copy(b, 0, d, at[i], b.Length); }
        using (MemoryStream m = new MemoryStream(d)) Create(to, m);
    }
    // new contents in the same file: owner, access list, label and attributes stay; the times come from timesFrom
    public static void WriteInPlace(string path, string src, string timesFrom) {
        BASIC b = Basic(path), t = Basic(timesFrom);
        if ((b.Attributes & 1) != 0) { BASIC c = new BASIC(); c.Attributes = (b.Attributes & ~1u) | 0x80; SetBasic(path, c); }
        b.Creation = t.Creation; b.Access = t.Access; b.Write = t.Write; b.Change = 0;
        SafeFileHandle h = new SafeFileHandle(Open(path, GENERIC_WRITE, 0, 3, 0), true);
        using (FileStream d = new FileStream(h, FileAccess.Write, 1 << 20))
        using (FileStream s = new FileStream(new SafeFileHandle(Open(src, GENERIC_READ, 1, 3, 0), true), FileAccess.Read, 1 << 20)) {
            s.CopyTo(d, 1 << 20);
            d.SetLength(s.Length);
            d.Flush(true);
            if (!SetFileInformationByHandle(h.DangerousGetHandle(), 0, ref b, (uint)Marshal.SizeOf(typeof(BASIC)))) throw new Win32Exception(Marshal.GetLastWin32Error(), path);
        }
    }
    public static void WriteText(string path, string text) {
        using (MemoryStream m = new MemoryStream(System.Text.Encoding.ASCII.GetBytes(text))) Create(path, m);
    }
}
// the phone's SOFTWARE registry file, loaded into this PC's registry for a moment. Plain handles, all closed here: one
// left open would keep the file loaded
public sealed class VwHive : IDisposable {
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegLoadKeyW(IntPtr root, string sub, string file);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegUnLoadKeyW(IntPtr root, string sub);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegLoadAppKeyW(string file, out IntPtr key, uint sam, uint opt, uint res);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegOpenKeyExW(IntPtr k, string sub, uint opt, uint sam, out IntPtr key);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegCreateKeyExW(IntPtr k, string sub, uint res, string cls, uint opt, uint sam, IntPtr sa, out IntPtr key, out uint made);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegQueryValueExW(IntPtr k, string name, IntPtr res, out uint type, byte[] data, ref uint size);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegSetValueExW(IntPtr k, string name, uint res, uint type, byte[] data, uint size);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegDeleteValueW(IntPtr k, string name);
    [DllImport("advapi32.dll", CharSet = CharSet.Unicode)] static extern int RegQueryInfoKeyW(IntPtr k, IntPtr cls, IntPtr n, IntPtr res, out uint keys, IntPtr a, IntPtr b, out uint values, IntPtr c, IntPtr d, IntPtr e, IntPtr f);
    [DllImport("advapi32.dll")] static extern int RegFlushKey(IntPtr k);
    [DllImport("advapi32.dll")] static extern int RegCloseKey(IntPtr k);
    [DllImport("ntdll.dll")] static extern int NtDeleteKey(IntPtr k);
    static readonly IntPtr Users = new IntPtr(unchecked((int)0x80000003));
    const uint READ = 0x20019, ALL = 0xF003F, BY_PRIVILEGE = 4;
    IntPtr root; string mount; uint how;
    public int Stuck;
    static void Check(int e, string what) { if (e != 0) throw new Win32Exception(e, what + ": " + new Win32Exception(e).Message + " (" + e + ")"); }
    // a virus scanner, or the run before this one, may hold the file for a moment
    static int Wait(Func<int> load) {
        int e = load();
        for (int i = 0; e == 32 && i < 40; i++) { System.Threading.Thread.Sleep(250); e = load(); }
        return e;
    }
    // app: without administrator's rights, as an application's own registry (tests)
    public VwHive(string file, bool app) {
        if (app) { Check(Wait(() => RegLoadAppKeyW(file, out root, ALL, 1, 0)), file); return; }
        mount = "VwKit_" + System.Diagnostics.Process.GetCurrentProcess().Id;
        Check(Wait(() => RegLoadKeyW(Users, mount, file)), file);
        int e = RegOpenKeyExW(Users, mount, 0, READ, out root);
        if (e != 0) { Dispose(); Check(e, file); }
        how = BY_PRIVILEGE;
    }
    // null: no such key or value
    public string Get(string key, string name) {
        IntPtr k;
        int e = RegOpenKeyExW(root, key, 0, READ, out k);
        if (e == 2 || e == 3) return null;
        Check(e, key);
        try {
            uint type, size = 4096;
            byte[] d = new byte[size];
            e = RegQueryValueExW(k, name, IntPtr.Zero, out type, d, ref size);
            if (e == 2) return null;
            Check(e, name);
            return type == 1 || type == 2 ? System.Text.Encoding.Unicode.GetString(d, 0, (int)size).TrimEnd('\0') : "(" + type + ")";
        } finally { RegCloseKey(k); }
    }
    // a string value; the key is made when its parent is there
    public void Set(string key, string name, string data) {
        IntPtr k; uint made;
        string parent = key.Substring(0, key.LastIndexOf('\\'));
        Check(RegOpenKeyExW(root, parent, 0, READ, out k), parent);
        RegCloseKey(k);
        Check(RegCreateKeyExW(root, key, 0, null, how, ALL, IntPtr.Zero, out k, out made), key);
        try {
            byte[] d = System.Text.Encoding.Unicode.GetBytes(data + "\0");
            Check(RegSetValueExW(k, name, 0, 1, d, (uint)d.Length), name);
            Check(RegFlushKey(k), key);
        } finally { RegCloseKey(k); }
        if (Get(key, name) != data) throw new IOException(name + ": не записалось / was not written");
    }
    // the value, and its key when nothing else is in it
    public void Remove(string key, string name) {
        if (Get(key, name) == null) return;
        IntPtr k; uint made, keys, values;
        Check(RegCreateKeyExW(root, key, 0, null, how, ALL, IntPtr.Zero, out k, out made), key);
        try {
            Check(RegDeleteValueW(k, name), name);
            if (RegQueryInfoKeyW(k, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, out keys, IntPtr.Zero, IntPtr.Zero, out values, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero) == 0 && keys == 0 && values == 0) NtDeleteKey(k);
        } finally { RegCloseKey(k); }
        Check(RegFlushKey(root), key);
        if (Get(key, name) != null) throw new IOException(name + ": не удаляется / cannot be deleted");
    }
    public void Dispose() {
        if (root != IntPtr.Zero) { RegCloseKey(root); root = IntPtr.Zero; }
        if (mount == null) return;
        // a virus scanner may look into it for a moment
        for (int i = 0; i < 40; i++) {
            Stuck = RegUnLoadKeyW(Users, mount);
            if (Stuck == 0) break;
            System.Threading.Thread.Sleep(250);
        }
        mount = null;
    }
}
'@

function L([string]$r, [string]$e) { if ($Ru) { $r } else { $e } }
function Note([string]$t) { [IO.File]::AppendAllText($log, ($t -replace '\r?\n', "`r`n") + "`r`n", [Text.Encoding]::UTF8) }
function Say([string]$t, [string]$c = 'Gray') { Write-Host $t -ForegroundColor $c; Note $t }
function HashOf([string]$p) { if ([VwIo]::Exists($p)) { [VwIo]::Sha256($p) } else { '' } }
$Nothing = L 'Ничего не изменено.' 'Nothing was changed.'
# test folder: owner and group = this user, plus full access for him, so that the folder can be deleted
function UseSddl([string]$s) {
    if (-not $TestRoot) { return $s }
    $me = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    if ($s.StartsWith("O:${me}G:")) { return $s }
    [regex]::Replace($s, '^O:.*?G:.*?D:', "O:${me}G:${me}D:") + "(A;;FA;;;$me)"
}
# replaces (or makes) a file, then checks it
function Put([string]$from, [string]$to, [string]$sha, [string]$sddl) {
    if ([VwIo]::Exists($to)) { [VwIo]::Delete($to) }
    [VwIo]::Copy($from, $to)
    if ([VwIo]::Sha256($to) -ne $sha) { throw (L "Файл записался с ошибкой: $to. Запустите ещё раз; если повторится, проверьте кабель." "A file was written with an error: $to. Run it again; if this repeats, check the cable.") }
    [VwIo]::SetSddl($to, $sddl)
}
# kit.txt: written anew each time; kit.tmp holds the same text meanwhile, so that one of the two is always whole
function SetState([string]$stage) {
    $text = "kit=webview-stock`r`nversion=$($M.version)`r`nstage=$stage`r`nEdgeManager.dll=$($M.pairs[0].new_sha256)`r`nWabapis.dll=$($M.pairs[1].new_sha256)`r`nmail=$($St.mail)`r`nwebapps=$($St.webapps)`r`ngmail=$($St.gmail)`r`ntime=$stamp`r`n"
    foreach ($f in $StateTmp, $StateFile) {
        if ([VwIo]::Exists($f)) { [VwIo]::Delete($f) }
        [VwIo]::WriteText($f, $text)
    }
    [VwIo]::Delete($StateTmp)
}
function ReadState {
    foreach ($f in $StateFile, $StateTmp) {
        if ([VwIo]::Exists($f)) { $t = [VwIo]::ReadText($f); if ($t -match '(?m)^time=\d+_\d+') { return $t } }
    }
    ''
}

# the phone's MainOS: a USB disk of a phone in Mass Storage mode (the two names WPInternals looks for), never a PC's disk
function FindPhone {
    $found = @()
    foreach ($p in @(Get-Partition | Where-Object { ("$($_.Guid)" -replace '[{}]', '') -eq $MainOsGuid })) {
        $d = Get-Disk -Number $p.DiskNumber
        if ($d.IsSystem -or $d.IsBoot) { continue }
        if ("$($d.Path)" -notmatch 'prod_(phone_)?mmc_stor' -and $p.DiskNumber -ne $TestDisk) { continue }
        $found += [pscustomobject]@{ Part = $p; Disk = $d }
    }
    if ($found.Count -eq 0) {
        throw (L "Телефон не найден.`nПодключите телефон кабелем и переведите его в режим Mass Storage (на Lumia — через WPInternals). В «Этом компьютере» должен появиться диск MainOS. Затем запустите ещё раз." "No phone was found.`nConnect the phone with a cable and switch it to Mass Storage mode (on a Lumia, with WPInternals). A drive named MainOS should appear in This PC. Then run this again.")
    }
    if ($found.Count -gt 1) { throw (L 'Подключено несколько телефонов. Оставьте один и запустите ещё раз.' 'More than one phone is connected. Leave one and run this again.') }
    $f = $found[0]
    if ($f.Disk.IsOffline -or $f.Disk.IsReadOnly) { throw (L 'Диск телефона отключён или доступен только для чтения. Переподключите телефон и запустите ещё раз.' 'The phone''s disk is offline or read-only. Reconnect the phone and run this again.') }
    $f
}
# the partition with the apps (Data): on the same disk, known by its folder, since its identifier differs between models
function FindData($part) {
    foreach ($p in @(Get-Partition -DiskNumber $part.DiskNumber | Where-Object { $_.PartitionNumber -ne $part.PartitionNumber -and $_.Size -gt 256MB } | Sort-Object Size -Descending)) {
        $v = @($p.AccessPaths | Where-Object { $_ -like '\\?\Volume*' })[0]
        if (-not $v) { continue }
        try { if ([VwIo]::Exists("${v}Programs\WindowsApps")) { return $v } } catch { }
    }
    ''
}

# an app on the phone, or a file of Windows that gets byte changes. Is: ms, new (changed), old (changed by an earlier version of this
# kit), broken (cut off), done (changed in another way), or skip with a reason. Undo leads from the file as it is now to Microsoft's
function LookAtApp($a) {
    $o = [pscustomobject]@{ A = $a; Title = (L $a.title_ru $a.title_en); File = ''; Is = 'skip'; Why = ''; Bak = (Join-Path (Join-Path $OutDir 'backup') $a.name); Undo = $a.undo }
    if ($a.PSObject.Properties['system']) {                  # a file of Windows, in System32
        $o.File = Join-Path $sys $a.name
        $h = HashOf $o.File
        $was = @($a.old | Where-Object { $_.src_sha256 -eq $h })
        if ($h -eq $a.do.dst_sha256) { $o.Is = 'new' }
        elseif (-not $h) { $o.Why = L "на телефоне нет файла $($a.name)" "the phone has no file $($a.name)" }
        elseif ($h -eq $a.do.src_sha256) {
            if ([VwIo]::IsPlain($o.File)) { $o.Is = 'ms' } else { $o.Why = L "файл $($a.name) хранится необычно (ссылка или шифрование)" "the file $($a.name) is stored in an unusual way (a link or encryption)" }
        } elseif ($was.Count) { $o.Is = 'old'; $o.Undo = $was[0] }
        elseif ($St[$a.id] -eq 'writing') { $o.Is = 'broken' }
        elseif ($a.also -contains $h) { $o.Is = 'done' }
        else { $o.Why = L "файл $($a.name) уже кем-то изменён" "the file $($a.name) was already changed by someone else" }
        return $o
    }
    if (-not $Data) { $o.Why = L 'на диске телефона не найден раздел с приложениями' 'the partition with the apps was not found on the phone''s disk'; return $o }
    $apps = "${Data}Programs\WindowsApps"
    $o.File = "$apps\$($a.package)\$($a.name)"
    $want = $a.package.Split('_')[1]
    $others = @([VwIo]::List("$apps\$($a.package.Split('_')[0])_*") | Where-Object { $_ -match '_arm__8wekyb3d8bbwe$' -and $_ -ne $a.package })
    if ([VwIo]::Exists($o.File)) {
        $h = [VwIo]::Sha256($o.File)
        if ($h -eq $a.do.dst_sha256) { $o.Is = 'new'; return $o }
        if ($St[$a.id] -eq 'writing' -and $h -ne $a.do.src_sha256) { $o.Is = 'broken'; return $o }
        if ($a.also -contains $h) { $o.Is = 'done'; return $o }
    } else { $h = '' }
    foreach ($n in $others) { if ($a.also -contains (HashOf "$apps\$n\$($a.name)")) { $o.Is = 'done'; return $o } }
    $later = @($others | Where-Object { [version]$_.Split('_')[1] -gt [version]$want })
    if ($later.Count -or (-not $h -and $others.Count)) {
        $v = (@($(if ($later.Count) { $later } else { $others })) | ForEach-Object { $_.Split('_')[1] }) -join ', '
        $o.Why = if ($later.Count) { L "на телефоне версия $v, а правка сделана для $want" "the phone has version $v, the change was made for $want" }
                 else { L "на телефоне версия $v, а нужна $want. Обновите приложение в магазине приложений и запустите install.cmd ещё раз" "the phone has version $v, $want is needed. Update the app in the phone's app store and run install.cmd again" }
    } elseif (-not $h) { $o.Why = L 'приложение на телефоне не установлено (значок без загруженного приложения не считается). Установите его из магазина приложений и запустите install.cmd ещё раз' 'the app is not installed on the phone (a tile without the downloaded app does not count). Install it from the phone''s app store and run install.cmd again' }
    elseif ($h -ne $a.do.src_sha256) { $o.Why = L "файл $($a.name) уже кем-то изменён" "the file $($a.name) was already changed by someone else" }
    elseif (-not [VwIo]::IsPlain($o.File)) { $o.Why = L "файл $($a.name) хранится необычно (ссылка или шифрование)" "the file $($a.name) is stored in an unusual way (a link or encryption)" }
    else { $o.Is = 'ms' }
    $o
}
# Microsoft's whole file on the PC, made from ours that is on the phone
function MakeWhole($o) {
    if ((HashOf $o.Bak) -eq $o.A.do.src_sha256) { return }
    if (Test-Path -LiteralPath $o.Bak) { Remove-Item -LiteralPath $o.Bak -Force }
    [VwIo]::Patch($o.File, $o.Bak, $o.Undo.dst_size, [long[]]@($o.Undo.edits | ForEach-Object { $_[0] }), [string[]]@($o.Undo.edits | ForEach-Object { $_[1] }))
    if ((HashOf $o.Bak) -ne $o.A.do.src_sha256) { throw (L "Файл Microsoft $($o.A.name) не удалось восстановить на ПК; файл на телефоне не тронут." "Microsoft's $($o.A.name) could not be restored on the PC; the phone's file was not touched.") }
    [VwIo]::CopyTimes($o.File, $o.Bak)
}
# writes the other variant into the app's file; $p is the patch that leads there, $from the whole file it is applied to
function WriteApp($o, $p, [string]$from, [string]$times) {
    $tmp = "$($o.Bak).tmp"
    if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force }
    try {
        if ($p) {
            [VwIo]::Patch($from, $tmp, $p.dst_size, [long[]]@($p.edits | ForEach-Object { $_[0] }), [string[]]@($p.edits | ForEach-Object { $_[1] }))
            $want = $p.dst_sha256
        } else { [VwIo]::Copy($from, $tmp); $want = $o.A.do.src_sha256 }
        if ([VwIo]::Sha256($tmp) -ne $want) { throw (L "Правка $($o.A.name) не сошлась; файл на телефоне не тронут." "The change to $($o.A.name) did not come out right; the phone's file was not touched.") }
        $sd = [VwIo]::GetSddl($o.File)
        [VwIo]::WriteInPlace($o.File, $tmp, $times)
        if ([VwIo]::Sha256($o.File) -ne $want -or [VwIo]::GetSddl($o.File) -ne $sd) { throw (L "Файл записался с ошибкой: $($o.A.name). Запустите ещё раз; если повторится, проверьте кабель." "A file was written with an error: $($o.A.name). Run it again; if this repeats, check the cable.") }
    } finally { if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Force } }
}

# web apps: the registry value by which the phone's WWAHost.exe finds our DLL. Written when the DLL is on the phone, removed
# before it goes. The registry file is copied to the PC first
function SetHook([bool]$on) {
    $file = Join-Path $sys 'config\SOFTWARE'
    $bak = Join-Path (Join-Path $OutDir 'backup') "SOFTWARE_$stamp"
    if (-not (Test-Path -LiteralPath $bak)) {
        New-Item -ItemType Directory -Force -Path $bak | Out-Null
        foreach ($n in 'SOFTWARE', 'SOFTWARE.LOG1', 'SOFTWARE.LOG2') { $f = Join-Path $sys "config\$n"; if ([VwIo]::Exists($f)) { [VwIo]::Copy($f, (Join-Path $bak $n)) } }
    }
    $h = New-Object VwHive $file, ([bool]$TestRoot)
    try {
        $now = $h.Get($M.hook.key, $M.hook.value)
        if ($on) {
            if ($now -and $now -ne $M.hook.data) { throw (L "в реестре телефона уже стоит чужое значение $($M.hook.value): $now" "the phone's registry already has someone else's $($M.hook.value): $now") }
            if ($now -ne $M.hook.data) { $h.Set($M.hook.key, $M.hook.value, $M.hook.data) }
        } elseif ($now -eq $M.hook.data) { $h.Remove($M.hook.key, $M.hook.value) }
        Note "$($M.hook.value): '$now' -> $on"
    } finally {
        $h.Dispose()
        if ($h.Stuck) { Say (L "Windows ещё держит реестр телефона открытым ($($h.Stuck)). Перед отключением телефона выключите компьютер." "Windows still holds the phone's registry open ($($h.Stuck)). Shut the PC down before you disconnect the phone.") 'Yellow' }
    }
}

$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$log = Join-Path $OutDir "log_$stamp.txt"
$temp = $null; $exit = 0; $touched = $false; $root = $null; $Data = ''
$St = @{ mail = ''; webapps = ''; gmail = '' }
$Bye = L "Отключите диск телефона через «Безопасное извлечение», затем держите кнопку питания, пока телефон не перезагрузится (около 10 секунд)." "Eject the phone's drive with Safely Remove Hardware, then hold the power button until the phone restarts (about 10 seconds)."
try {
    # ---- the kit itself
    $manifest = Join-Path $KitDir 'manifest.json'
    if (-not (Test-Path -LiteralPath $manifest)) { throw (L 'Нет файлов набора. Распакуйте архив целиком в папку и запускайте оттуда.' 'The kit''s files are missing. Extract the whole archive to a folder and run it from there.') }
    $M = Get-Content -LiteralPath $manifest -Raw -Encoding UTF8 | ConvertFrom-Json
    Say $(if ($Uninstall) { L 'Удаление: вернутся файлы Microsoft' 'Uninstalling: Microsoft''s files come back' } else { L "Venetium для приложений Windows 10 Mobile, версия $($M.version): установка" "Venetium for Windows 10 Mobile apps, version $($M.version): installing" }) 'Cyan'
    Say (L 'Проверяю файлы набора...' 'Checking the kit''s files...')
    $kitFiles = @($M.apps | ForEach-Object { [pscustomobject]@{ path = $_.file; sha256 = $_.sha256 } })
    if (-not $Uninstall) { $kitFiles += @($M.files | ForEach-Object { [pscustomobject]@{ path = "phone\$($_.path)"; sha256 = $_.sha256 } }) + @($M.pairs | ForEach-Object { [pscustomobject]@{ path = "phone\$($_.name)"; sha256 = $_.new_sha256 } }) }
    $small = [bool]$M.PSObject.Properties['update']
    foreach ($f in $kitFiles) {
        $h = HashOf (Join-Path $KitDir $f.path)
        if ($small -and -not $h -and $f.path -like 'phone\Venetium\*' -and $f.path -ne "phone\$($M.hook.file)") { continue }     # the phone must have it, see below
        if ($h -ne $f.sha256) { throw (L "Файл набора повреждён или пропал: $($f.path). Распакуйте архив заново. На телефоне ничего не изменено." "A file of the kit is damaged or missing: $($f.path). Extract the archive again. Nothing was changed on the phone.") }
    }
    $appList = @($M.apps | ForEach-Object { Get-Content -LiteralPath (Join-Path $KitDir $_.file) -Raw -Encoding UTF8 | ConvertFrom-Json })

    # ---- the phone
    if ($TestRoot) {
        $root = (Resolve-Path -LiteralPath $TestRoot).Path.TrimEnd('\') + '\'
        if ($TestData -like '\\?\*') { $Data = $TestData.TrimEnd('\') + '\' } elseif ($TestData) { $Data = (Resolve-Path -LiteralPath $TestData).Path.TrimEnd('\') + '\' }
        try { [VwIo]::EnablePrivileges() } catch { }
    } else {
        $ph = FindPhone
        Say (L "Телефон найден: $($ph.Disk.FriendlyName), диск $($ph.Disk.Number)" "Phone found: $($ph.Disk.FriendlyName), disk $($ph.Disk.Number)")
        [VwIo]::EnablePrivileges()
        $p = $ph.Part
        if ([int][char]$p.DriveLetter -ne 0) { $root = "$($p.DriveLetter):\" } else {
            $used = @(Get-PSDrive -PSProvider FileSystem | ForEach-Object { $_.Name.ToUpperInvariant() })
            $letter = @([char[]](90..68) | ForEach-Object { [string]$_ } | Where-Object { $used -notcontains $_ })[0]
            Add-PartitionAccessPath -DiskNumber $p.DiskNumber -PartitionNumber $p.PartitionNumber -AccessPath "${letter}:\"
            $temp = [pscustomobject]@{ Part = $p; Path = "${letter}:\" }
            for ($i = 0; $i -lt 30 -and -not (Test-Path -LiteralPath "${letter}:\"); $i++) { Start-Sleep -Milliseconds 500 }
            $root = "${letter}:\"
        }
        $Data = FindData $p
    }
    $sys = Join-Path $root 'Windows\System32'
    $dir = Join-Path $sys 'Venetium'
    $StateFile = Join-Path $dir 'kit.txt'
    $StateTmp = Join-Path $dir 'kit.tmp'
    $Kept = Join-Path $dir 'edgehtml-apps.txt'               # the user's list of web apps that stay on EdgeHTML (README)
    if (-not [VwIo]::Exists((Join-Path $sys 'ntoskrnl.exe'))) { throw (L "На диске $root нет Windows телефона. $Nothing" "Drive $root has no phone Windows. $Nothing") }
    if ([VwIo]::Exists((Join-Path $root 'Windows\SysArm32'))) { throw (L "На телефоне 64-битная система, этот набор для неё не подходит. $Nothing" "The phone has a 64-bit system, this kit is not for it. $Nothing") }

    # ---- what is there: Microsoft's file, ours, or something else
    $state = ReadState
    foreach ($k in 'mail', 'webapps', 'gmail') { if ($state -match "(?m)^$k=(\w+)") { $St[$k] = $Matches[1] } }
    $unfinished = $state -and $state -notmatch '(?m)^stage=installed'
    $pairs = @()
    foreach ($q in $M.pairs) {
        $file = Join-Path $sys $q.name; $copy = Join-Path $sys $q.copy
        $h = HashOf $file; $hc = HashOf $copy
        $prev = if ($state -match "(?m)^$([regex]::Escape($q.name))=([0-9a-f]{64})") { $Matches[1] } else { '' }
        $is = if (-not $h) { 'none' } elseif ($h -eq $q.ms_sha256) { 'ms' } elseif ($h -eq $q.new_sha256) { 'new' } elseif ($h -eq $prev) { 'old' } else { 'other' }
        $isCopy = if (-not $hc) { 'none' } elseif ($hc -eq $q.ms_sha256) { 'ms' } else { 'other' }
        # cut off while it was being written: ours to write again
        if ($is -eq 'other' -and $unfinished) { $is = 'none' }
        $stale = $isCopy -eq 'other' -and $is -eq 'ms' -and $unfinished
        if ($stale) { $isCopy = 'none' }
        $what = @{ none = (L 'нет' 'none'); ms = 'Microsoft'; new = (L 'наш' 'ours'); old = (L 'наш, другой версии' 'ours, another version'); other = (L "неизвестный ($h)" "unknown ($h)") }
        Say "$($q.name): $($what[$is]); $($q.copy): $(@{ none = $what.none; ms = 'Microsoft'; other = (L "неизвестный ($hc)" "unknown ($hc)") }[$isCopy])"
        $pairs += [pscustomobject]@{ Q = $q; File = $file; Copy = $copy; Is = $is; IsCopy = $isCopy; Stale = $stale }
    }
    $appsNow = @()
    foreach ($a in $appList) {
        try { $o = LookAtApp $a } catch { $o = [pscustomobject]@{ A = $a; Title = (L $a.title_ru $a.title_en); File = ''; Is = 'skip'; Why = $_.Exception.Message; Bak = ''; Undo = $null } }
        $appsNow += $o
        Note "$($a.id) $($a.name): $($o.Is) $($o.Why)"
    }

    if (-not $Uninstall) {
        # ---- is it the Windows this kit is made for, with Root Access
        $ver = [Diagnostics.FileVersionInfo]::GetVersionInfo((Join-Path $sys 'ntoskrnl.exe'))
        $verText = "$($ver.FileMajorPart).$($ver.FileMinorPart).$($ver.FileBuildPart).$($ver.FilePrivatePart)"
        foreach ($c in $M.system) {
            if ((HashOf (Join-Path $sys $c.name)) -ne $c.sha256) {
                $also = if ($verText -eq $M.build) { L " с другим файлом $($c.name)" " with a different $($c.name)" } else { '' }
                throw (L "Набор сделан для Windows 10 Mobile $($M.build), а на телефоне $verText$also. Обновите телефон до $($M.build), снова включите Root Access и повторите. $Nothing" "This kit is for Windows 10 Mobile $($M.build), the phone has $verText$also. Update the phone to $($M.build), enable Root Access again and retry. $Nothing")
            }
        }
        $ci = [VwIo]::Sha1((Join-Path $sys 'ci.dll'))
        if ($ci -eq $M.ci.original_sha1) { throw (L "Root Access не включён, без него телефон не загрузит чужие системные файлы. На Lumia включите его в WPInternals (Enable Root Access) и повторите. $Nothing" "Root Access is not enabled; without it the phone will not load changed system files. On a Lumia, enable it in WPInternals (Enable Root Access) and retry. $Nothing") }
        if ($ci -ne $M.ci.wpinternals_sha1) { throw (L "Файл ci.dll не такой, каким его делает WPInternals ($ci). $Nothing" "ci.dll is not the file that WPInternals makes ($ci). $Nothing") }
        Say (L "Windows $verText, Root Access включён." "Windows $verText, Root Access is enabled.") 'Green'

        foreach ($x in $pairs) {
            if ($x.Is -eq 'other') { throw (L "$($x.Q.name) на телефоне уже кем-то заменён. $Nothing" "$($x.Q.name) on the phone was already replaced by someone else. $Nothing") }
            if ($x.IsCopy -eq 'other') { throw (L "$($x.Q.copy) на телефоне уже есть, и это не файл Microsoft. $Nothing" "$($x.Q.copy) is already on the phone and is not Microsoft's file. $Nothing") }
            if ($x.Is -ne 'ms' -and $x.IsCopy -ne 'ms') { throw (L "На телефоне не осталось файла Microsoft $($x.Q.name). Сначала запустите uninstall.cmd. $Nothing" "Microsoft's $($x.Q.name) is no longer on the phone. Run uninstall.cmd first. $Nothing") }
        }
        if ([VwIo]::Exists($dir) -and [VwIo]::IsLink($dir)) { throw (L "System32\Venetium на телефоне — ссылка, а не папка. $Nothing" "System32\Venetium on the phone is a link, not a folder. $Nothing") }
        if ([VwIo]::Exists($dir) -and -not $state -and @(Get-ChildItem -LiteralPath $dir -Recurse -Force -File).Count) { throw (L "Папка System32\Venetium на телефоне уже есть, но сделана не этим набором. $Nothing" "The folder System32\Venetium is already on the phone, but was not made by this kit. $Nothing") }

        # ---- space
        $todo = @($M.files | Where-Object { (HashOf (Join-Path $sys $_.path)) -ne $_.sha256 })
        if ($small -and @($todo | Where-Object { -not [VwIo]::Exists((Join-Path $KitDir "phone\$($_.path)")) }).Count) {
            throw (L "Это архив обновления: движка в нём нет, а на телефоне нет подходящего. Возьмите полный архив версии $($M.version) (около 120 МБ). $Nothing" "This is the update archive: it has no engine, and the phone does not have the right one. Take the full archive of version $($M.version) (about 120 MB). $Nothing")
        }
        $need = [long]1MB
        foreach ($f in $todo) {
            $need += $f.size
            $t = Join-Path $sys $f.path
            if (Test-Path -LiteralPath $t) { $need -= (Get-Item -LiteralPath $t -Force).Length }
        }
        $free = [VwIo]::FreeSpace($root)
        $margin = [long]$M.margin
        $web = [bool]($todo.Count -or $unfinished -or -not $state -or @($pairs | Where-Object { $_.Is -ne 'new' }).Count)
        if ($web) {
            Say ((L "Записать на MainOS: {0:N0} МБ, свободно: {1:N0} МБ." "To write to MainOS: {0:N0} MB, free: {1:N0} MB.") -f ([Math]::Max(0, $need) / 1MB), ($free / 1MB))
            if ($free -lt $need + $margin) { throw ((L "Мало места на системном разделе: нужно {0:N0} МБ, свободно {1:N0} МБ. $Nothing" "Not enough space on the system partition: {0:N0} MB needed, {1:N0} MB free. $Nothing") -f (($need + $margin) / 1MB), ($free / 1MB)) }
        }
        foreach ($o in $appsNow) {
            if ($o.Is -eq 'broken' -and (HashOf $o.Bak) -ne $o.A.do.src_sha256) { $o.Is = 'skip'; $o.Why = "$(L 'прошлая запись оборвалась, а целой копии файла в папке backup нет. Запустите из той папки, из которой ставили' 'the last run was cut off while writing it and there is no whole copy in the backup folder. Run this from the folder you installed from')$(if ($o.A.PSObject.Properties['package']) { L ', или переустановите приложение' ', or reinstall the app' })" }
            if (@('ms', 'old', 'broken') -contains $o.Is -and [VwIo]::FreeSpace((Split-Path -Parent $o.File)) -lt $o.A.do.dst_size + 32MB) { $o.Is = 'skip'; $o.Why = L 'мало места на диске телефона' 'not enough space on the phone' }
        }

        # ---- what will be done
        Say ''
        Say "  $(L 'Страницы в приложениях и окно входа' 'Web pages in apps and the sign-in window'): $(if ($web) { L 'будут заменены' 'will be replaced' } else { L 'уже стоят' 'already installed' })"
        foreach ($o in $appsNow) {
            Say "  $($o.Title): $(@{ ms = (L 'будет исправлено' 'will be changed'); old = (L 'будет обновлено' 'will be updated'); broken = (L 'будет записано заново' 'will be written again'); new = (L 'уже исправлено' 'already changed'); done = (L 'уже исправлено' 'already changed'); skip = "$(L 'пропускаю' 'skipped'): $($o.Why)" }[$o.Is])" $(if ($o.Is -eq 'skip') { 'Yellow' } else { 'Gray' })
        }
        $hookDll = Join-Path $sys $M.hook.file
        $hookWhy = if ((HashOf (Join-Path $sys $M.hook.host)) -ne $M.hook.host_sha256) { L "на телефоне другой файл $($M.hook.host)" "the phone has a different $($M.hook.host)" } else { '' }
        $hookTodo = -not $hookWhy -and ($St.webapps -ne 'on' -or $unfinished)
        Say "  $(L 'Веб-приложения (PWA)' 'Web apps (PWA)'): $(if ($hookWhy) { "$(L 'пропускаю' 'skipped'): $hookWhy" } elseif ($hookTodo) { L 'будут открываться в Venetium' 'will open in Venetium' } else { L 'уже открываются в Venetium' 'already open in Venetium' })" $(if ($hookWhy) { 'Yellow' } else { 'Gray' })
        $appsTodo = @($appsNow | Where-Object { @('ms', 'old', 'broken') -contains $_.Is })
        if (-not $web -and -not $appsTodo.Count -and -not $hookTodo) { Say (L "`nЗаписывать нечего." "`nNothing to write.") 'Green' } else {
            if (-not $Yes) { [void](Read-Host (L "`nНе отключайте телефон до конца. Нажмите Enter, чтобы начать, или закройте окно" "`nDo not disconnect the phone until the end. Press Enter to start, or close this window")) }
            # the files that will be replaced, on the PC as well
            $bak = Join-Path $OutDir 'backup'
            New-Item -ItemType Directory -Force -Path $bak | Out-Null
            $save = @()
            if ($web) { $save += @($pairs | ForEach-Object { [pscustomobject]@{ From = $(if ($_.Is -eq 'ms') { $_.File } else { $_.Copy }); To = (Join-Path $bak $_.Q.name); Sha = $_.Q.ms_sha256 } }) }
            $save += @($appsTodo | Where-Object { $_.Is -eq 'ms' } | ForEach-Object { [pscustomobject]@{ From = $_.File; To = $_.Bak; Sha = $_.A.do.src_sha256 } })
            foreach ($s in $save) {
                if ((HashOf $s.To) -ne $s.Sha) {
                    if (Test-Path -LiteralPath $s.To) { Remove-Item -LiteralPath $s.To -Force }
                    [VwIo]::Copy($s.From, $s.To)
                    if ((HashOf $s.To) -ne $s.Sha) { throw (L "Копия на ПК не сошлась: $($s.To). На телефоне ничего не изменено." "The copy on the PC came out wrong: $($s.To). Nothing was changed on the phone.") }
                }
                [VwIo]::CopyTimes($s.From, $s.To)
            }
            foreach ($o in @($appsTodo | Where-Object { $_.Is -eq 'old' })) { MakeWhole $o }
            $touched = $true
            if ($web) {
                $msFile = if ($pairs[0].Is -eq 'ms') { $pairs[0].File } else { $pairs[0].Copy }
                $sddl = [VwIo]::GetSddl($msFile)
                if ($sddl -notmatch '\(A;[A-Z]*;(FA|0x1200a9|0x1f01ff);;;(AC|S-1-15-2-1)\)') { $sddl = $M.sddl }     # apps must be able to load it
                $sddl = UseSddl $sddl
                # 1. the engine: nothing uses it until the router is there
                New-Item -ItemType Directory -Force -Path $dir | Out-Null
                # HTML apps do not start while the value is there and the DLL is not
                if ($St.webapps -and @($todo | ForEach-Object { $_.path }) -contains $M.hook.file -and [VwIo]::Exists($hookDll)) { SetHook $false; $St.webapps = ''; $hookTodo = -not $hookWhy }
                SetState 'installing'
                foreach ($d in $M.dirs) { New-Item -ItemType Directory -Force -Path (Join-Path $sys $d) | Out-Null }
                $n = 0
                foreach ($f in $todo) {
                    $n++
                    Write-Progress -Activity (L 'Запись на телефон' 'Writing to the phone') -Status "$n / $($todo.Count): $($f.path)" -PercentComplete (100 * $n / $todo.Count)
                    Put (Join-Path $KitDir "phone\$($f.path)") (Join-Path $sys $f.path) $f.sha256 $sddl
                }
                Write-Progress -Activity (L 'Запись на телефон' 'Writing to the phone') -Completed
                if ($todo.Count) { Say (L "Движок записан и проверен: файлов $($todo.Count)." "The engine is written and checked: $($todo.Count) files.") }
                # 2. each of the two files: Microsoft's gets its copy first, then ours takes the place
                foreach ($x in $pairs) {
                    if ($x.Is -eq 'ms') {
                        $sd = UseSddl ([VwIo]::GetSddl($x.File))
                        if ($x.IsCopy -ne 'ms') { Put $x.File $x.Copy $x.Q.ms_sha256 $sd; [VwIo]::CopyTimes($x.File, $x.Copy) }
                    } else { $sd = UseSddl ([VwIo]::GetSddl($x.Copy)) }
                    if ($x.Is -ne 'new') { Put (Join-Path $KitDir "phone\$($x.Q.name)") $x.File $x.Q.new_sha256 $sd }
                    Say (L "$($x.Q.name) заменён, файл Microsoft сохранён как $($x.Q.copy)." "$($x.Q.name) is replaced, Microsoft's file is kept as $($x.Q.copy).")
                }
                SetState 'installed'
            }
            # 3. web apps: the DLL is on the phone, now the value
            if ($hookTodo) {
                $St.webapps = 'writing'; SetState 'installed'
                try {
                    SetHook $true
                    $St.webapps = 'on'; SetState 'installed'
                    Say (L 'Веб-приложения (PWA): включены.' 'Web apps (PWA): turned on.')
                } catch { $hookWhy = $_.Exception.Message; Note "$($_.Exception.GetType().FullName), line $($_.InvocationInfo.ScriptLineNumber)" }
            }
            # 4. the byte changes: the apps, InternetMail.dll
            foreach ($o in $appsTodo) {
                $St[$o.A.id] = 'writing'; SetState 'installed'
                WriteApp $o $o.A.do $o.Bak $o.Bak
                $St[$o.A.id] = 'changed'; SetState 'installed'
                Say (L "$($o.Title): исправлено." "$($o.Title): changed.")
            }
            if (-not $TestRoot) { Write-VolumeCache -DriveLetter $root[0] }
            Say (L "`nГотово." "`nDone.") 'Green'
            foreach ($o in @($appsNow | Where-Object { $_.Is -eq 'skip' })) { Say "$($o.Title): $(L 'пропущено' 'skipped'): $($o.Why)." 'Yellow' }
            if ($hookWhy) { Say (L "Веб-приложения (PWA): остались на EdgeHTML: $hookWhy." "Web apps (PWA) stay on EdgeHTML: $hookWhy.") 'Yellow' }
            Say $Bye
        }
    } else {
        # ---- uninstall: the apps and Microsoft's two files first, then the engine
        $src = @{}
        foreach ($x in $pairs) {
            if ($x.Is -eq 'other') { throw (L "$($x.Q.name) на телефоне — неизвестный файл, не наш и не Microsoft. $Nothing" "$($x.Q.name) on the phone is an unknown file, neither ours nor Microsoft's. $Nothing") }
            if ($x.Is -ne 'ms') {
                $b = Join-Path (Join-Path $OutDir 'backup') $x.Q.name
                if ($x.IsCopy -eq 'ms') { $src[$x.Q.name] = $x.Copy }
                elseif ((HashOf $b) -eq $x.Q.ms_sha256) { $src[$x.Q.name] = $b }
                else { throw (L "Нет файла Microsoft $($x.Q.name) ни на телефоне, ни в папке backup рядом с набором. Запустите из той папки, из которой ставили. $Nothing" "Microsoft's $($x.Q.name) is neither on the phone nor in the backup folder beside the kit. Run this from the folder you installed from. $Nothing") }
            }
        }
        $has = [VwIo]::Exists($dir) -and $state
        $appsTodo = @($appsNow | Where-Object { @('new', 'old', 'broken') -contains $_.Is })
        if (-not $src.Count -and -not $has -and -not $appsTodo.Count -and -not @($pairs | Where-Object { $_.IsCopy -eq 'ms' }).Count) { Say (L "`nНа телефоне файлы Microsoft, удалять нечего." "`nThe phone has Microsoft's files, there is nothing to remove.") 'Green' } else {
            if (-not $Yes) { [void](Read-Host (L "`nНе отключайте телефон до конца. Нажмите Enter, чтобы удалить, или закройте окно" "`nDo not disconnect the phone until the end. Press Enter to uninstall, or close this window")) }
            $touched = $true
            if ($has) { SetState 'removing' }
            # the registry value before its DLL. When it cannot be removed the DLL stays: beside Microsoft's EdgeManager.dll it does nothing
            $keep = ''
            if ($St.webapps -or [VwIo]::Exists((Join-Path $sys $M.hook.file))) {
                try {
                    SetHook $false
                    $St.webapps = ''; if ($has) { SetState 'removing' }
                    Say (L 'Веб-приложения (PWA): снова на EdgeHTML.' 'Web apps (PWA): on EdgeHTML again.')
                } catch { $keep = $_.Exception.Message; Note "$($_.Exception.GetType().FullName), line $($_.InvocationInfo.ScriptLineNumber)" }
            }
            foreach ($o in $appsTodo) {
                $whole = (HashOf $o.Bak) -eq $o.A.do.src_sha256
                if ($o.Is -eq 'broken' -and -not $whole) { Say "$($o.Title): $(L 'прошлая запись оборвалась, а целой копии в папке backup нет.' 'the last run was cut off and there is no whole copy in the backup folder.') $(if ($o.A.PSObject.Properties['package']) { L 'Переустановите приложение.' 'Reinstall the app.' } else { L 'Запустите uninstall.cmd из той папки, из которой ставили.' 'Run uninstall.cmd from the folder you installed from.' })" 'Yellow'; continue }
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $o.Bak) | Out-Null
                if ($has) { $St[$o.A.id] = 'writing'; SetState 'removing' }
                if ($o.Is -ne 'broken') { MakeWhole $o }      # the whole file goes to the PC first, in case this run is cut off
                WriteApp $o $null $o.Bak $o.Bak
                if ($has) { $St[$o.A.id] = ''; SetState 'removing' }
                Say (L "$($o.Title): на месте файл Microsoft." "$($o.Title): Microsoft's file is back.")
            }
            foreach ($x in $pairs) {
                if ($src.ContainsKey($x.Q.name)) {
                    $from = $src[$x.Q.name]
                    $sd = UseSddl $(if ($x.IsCopy -eq 'ms') { [VwIo]::GetSddl($x.Copy) } else { $M.sddl })
                    Put $from $x.File $x.Q.ms_sha256 $sd
                    [VwIo]::CopyTimes($from, $x.File)
                }
                if ($x.IsCopy -eq 'ms' -or $x.Stale) { [VwIo]::Delete($x.Copy) }
                Say (L "$($x.Q.name): на месте файл Microsoft." "$($x.Q.name): Microsoft's file is back.")
            }
            if ($has) {
                foreach ($f in $M.files) { $t = Join-Path $sys $f.path; if (-not ($keep -and $f.path -eq $M.hook.file) -and [VwIo]::Exists($t)) { [VwIo]::Delete($t) } }
                $rest = @(Get-ChildItem -LiteralPath $dir -Recurse -Force -File | Where-Object { $_.FullName -ne $StateFile -and $_.FullName -ne $StateTmp -and $_.FullName -ne $Kept -and -not ($keep -and $_.Name -eq (Split-Path -Leaf $M.hook.file)) })
                if ($keep) { }
                elseif ($rest.Count) { $names = ($rest | Select-Object -First 3 | ForEach-Object { $_.Name }) -join ', '; Say (L "В System32\Venetium остались чужие файлы ($($rest.Count)), их не трогаю: $names" "System32\Venetium still has files that are not this kit's ($($rest.Count)), left alone: $names") 'Yellow' }
                else {
                    foreach ($f in $StateFile, $StateTmp, $Kept) { if ([VwIo]::Exists($f)) { [VwIo]::Delete($f) } }
                    foreach ($d in @($M.dirs | Sort-Object Length -Descending)) { $t = Join-Path $sys $d; if ([VwIo]::Exists($t)) { [VwIo]::Delete($t) } }
                }
            }
            if (-not $TestRoot) { Write-VolumeCache -DriveLetter $root[0] }
            Say (L "`nГотово: на телефоне снова файлы Microsoft." "`nDone: the phone has Microsoft's files again.") 'Green'
            if ($keep) { Say (L "Не удалось изменить реестр телефона: $keep. Поэтому на нём остался файл $($M.hook.file); он ни на что не влияет. Чтобы убрать и его, запустите uninstall.cmd ещё раз." "The phone's registry could not be changed: $keep. That is why the file $($M.hook.file) stayed on it; it has no effect. To remove it as well, run uninstall.cmd again.") 'Yellow' }
            Say $Bye
        }
    }
} catch {
    $exit = 1
    Say "`n$(L 'ОШИБКА' 'ERROR'): $($_.Exception.Message)" 'Red'
    if ($touched) { Say (L "Запись прервалась. Пока телефон в Mass Storage, запустите install.cmd или uninstall.cmd ещё раз: они продолжат с этого места." "Writing was cut off. While the phone is in Mass Storage, run install.cmd or uninstall.cmd again: they go on from here.") 'Yellow' }
    Note "$($_.Exception.GetType().FullName), line $($_.InvocationInfo.ScriptLineNumber)"
} finally {
    if ($temp) { try { Remove-PartitionAccessPath -DiskNumber $temp.Part.DiskNumber -PartitionNumber $temp.Part.PartitionNumber -AccessPath $temp.Path } catch { } }
    Write-Host "$(L 'Журнал' 'Log'): $log"
}
exit $exit
