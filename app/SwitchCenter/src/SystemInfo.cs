// Stage 3 data: power plan settings (PowrProf), the state of each Switch
// driver (cfgmgr32 + the Enum / Class registry, no WMI) and the text of the
// problem report (Report.cs).
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Windows.Forms;
using Microsoft.Win32;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    /// <summary>Settings of the active power plan, for AC and battery together.</summary>
    static class PowerSettings
    {
        [DllImport("powrprof.dll")] static extern uint PowerGetActiveScheme(IntPtr root, out IntPtr scheme);
        [DllImport("powrprof.dll")] static extern uint PowerReadACValueIndex(IntPtr root, ref Guid scheme, ref Guid sub, ref Guid setting, out uint value);
        [DllImport("powrprof.dll")] static extern uint PowerWriteACValueIndex(IntPtr root, ref Guid scheme, ref Guid sub, ref Guid setting, uint value);
        [DllImport("powrprof.dll")] static extern uint PowerWriteDCValueIndex(IntPtr root, ref Guid scheme, ref Guid sub, ref Guid setting, uint value);
        [DllImport("powrprof.dll")] static extern uint PowerSetActiveScheme(IntPtr root, ref Guid scheme);
        [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr mem);

        public static readonly Guid SubButtons = new Guid("4f971e89-eebd-4455-a8de-9e59040e7347");
        public static readonly Guid PowerButtonAction = new Guid("7648efa3-dd9c-4e3e-b566-50f929386280");   // 0 nothing 1 sleep 2 hibernate 3 shut down 4 display off
        public static readonly Guid SubVideo = new Guid("7516b95f-f776-4464-8c53-06167f40cc99");
        public static readonly Guid DisplayOffSeconds = new Guid("3c0bc021-c8a8-4e07-a973-6b14cbcb2b7e");   // 0 = never
        public static readonly Guid SubBattery = new Guid("e73a048d-bf27-4f12-9731-8b2076e8891f");
        public static readonly Guid CriticalAction = new Guid("637ea02f-bbcb-4015-8e2c-a1c7b9c0b546");      // 0 nothing 1 sleep 2 hibernate 3 shut down
        public static readonly Guid CriticalLevel = new Guid("9a66d8d7-4ff7-4ef9-b5a2-5a326ca2a469");       // percent

        static Guid ActiveScheme()
        {
            if (PowerGetActiveScheme(IntPtr.Zero, out IntPtr p) != 0) throw new InvalidOperationException("PowerGetActiveScheme");
            try { return Marshal.PtrToStructure<Guid>(p); }
            finally { LocalFree(p); }
        }

        /// <summary>The AC value (the Switch is mostly on a charger); null if it cannot be read.</summary>
        public static uint? Read(Guid sub, Guid setting)
        {
            try
            {
                Guid scheme = ActiveScheme();
                return PowerReadACValueIndex(IntPtr.Zero, ref scheme, ref sub, ref setting, out uint v) == 0 ? v : null;
            }
            catch (InvalidOperationException) { return null; }
        }

        /// <summary>Write AC and DC and re-apply the plan. Returns a Win32 error code, 0 on success.</summary>
        public static uint Write(Guid sub, Guid setting, uint value)
        {
            Guid scheme;
            try { scheme = ActiveScheme(); } catch (InvalidOperationException) { return 1; }
            uint e = PowerWriteACValueIndex(IntPtr.Zero, ref scheme, ref sub, ref setting, value);
            if (e == 0) e = PowerWriteDCValueIndex(IntPtr.Zero, ref scheme, ref sub, ref setting, value);
            if (e == 0) e = PowerSetActiveScheme(IntPtr.Zero, ref scheme);
            return e;
        }
    }

    /// <summary>One Switch device (ACPI\SWOAxxxx instance) and its driver.</summary>
    sealed class DriverRow
    {
        public string Name, HardwareId, Instance, Service, State, Installed, Running;
        public bool Ok, ReinstallPending;     // ReinstallPending: marked to get a new driver at the next boot
    }

    static class DriverStatus
    {
        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] static extern int CM_Locate_DevNodeW(out uint devInst, string id, uint flags);
        [DllImport("cfgmgr32.dll")] static extern int CM_Get_DevNode_Status(out uint status, out uint problem, uint devInst, uint flags);
        const uint DN_STARTED = 0x8, DN_HAS_PROBLEM = 0x400;

        /// <summary>The Switch devices this project adds to the DSDT, with their drivers.</summary>
        static readonly (string Hwid, string Service, string Ja, string En)[] Known =
        {
            ("SWOA0101", "tegra210gpio",  "GPIO コントローラー", "GPIO controller"),
            ("SWOA0201", "tegra210i2c",   "I2C コントローラー",  "I2C controller"),
            ("SWOA0301", "switchbattery", "バッテリー・USB-C",   "Battery, USB-C"),
            ("SWOA0401", "switchfan",     "ファン・バックライト", "Fan, backlight"),
            ("SWOA0501", "switchtouch",   "タッチパネル",        "Touch screen"),
            ("SWOA0601", "switchpwrbtn",  "電源ボタン",          "Power button"),
            ("SWOA0701", "switchcpu",     "CPU のクロック",      "CPU clock"),
            ("SWOA0801", "switchrtc",     "時計（RTC）",         "Clock (RTC)"),
            ("SWOA0901", "switchsensor",  "明るさ・傾きセンサー", "Light, tilt sensors"),
            // 0.8.1: listed before "Check for updates" too (they used to appear only from the release's manifest)
            ("SWOA0B01", "switchbt",      "Bluetooth",           "Bluetooth"),
            ("SWOA0C01", "switchaudio",   "音声（スピーカー）",  "Audio (speaker)"),
            ("SWOA0D01", "switchwlan",    "Wi-Fi",               "Wi-Fi"),
        };

        /// <summary>The known devices, plus any other device the release has a driver for (named from the manifest).</summary>
        public static List<DriverRow> Read(Release release = null)
        {
            var devices = new List<(string Hwid, string Service, string Ja, string En)>(Known);
            if (release != null)
                foreach (ManifestDriver d in release.Drivers)
                {
                    string hwid = d.Hwid.Substring(d.Hwid.IndexOf('\\') + 1);
                    if (!devices.Exists(x => x.Hwid.Equals(hwid, StringComparison.OrdinalIgnoreCase)))
                        devices.Add((hwid, d.Service, d.NameJa ?? d.Service, d.NameEn ?? d.Service));
                }
            var rows = new List<DriverRow>();
            foreach (var k in devices)
            {
                string name = T(k.Ja, k.En);
                using RegistryKey enumKey = Registry.LocalMachine.OpenSubKey($@"SYSTEM\CurrentControlSet\Enum\ACPI\{k.Hwid}");
                string[] instances = enumKey?.GetSubKeyNames() ?? Array.Empty<string>();
                if (instances.Length == 0)
                {
                    rows.Add(new DriverRow
                    {
                        Name = name, HardwareId = "ACPI\\" + k.Hwid, Service = k.Service, Instance = "",
                        State = T("デバイスが無い（UEFI が古い？）", "no device (older UEFI?)"), Installed = "—", Running = "—",
                    });
                    continue;
                }
                foreach (string inst in instances)
                {
                    string id = $@"ACPI\{k.Hwid}\{inst}";
                    var row = new DriverRow { Name = instances.Length > 1 ? $"{name} #{inst}" : name, HardwareId = "ACPI\\" + k.Hwid, Instance = id, Service = k.Service };
                    if (CM_Locate_DevNodeW(out uint dev, id, 0) != 0)
                    {
                        row.State = T("今は見えていない", "not present now");
                    }
                    else if (CM_Get_DevNode_Status(out uint status, out uint problem, dev, 0) == 0)
                    {
                        row.Ok = (status & DN_STARTED) != 0 && (status & DN_HAS_PROBLEM) == 0;
                        row.State = row.Ok ? T("正常", "OK")
                                  : (status & DN_HAS_PROBLEM) != 0 ? T($"エラー（コード {problem}）", $"error (code {problem})")
                                  : T("停止中", "stopped");
                    }
                    else
                    {
                        row.State = T("不明", "unknown");
                    }
                    using (RegistryKey dk = Registry.LocalMachine.OpenSubKey($@"SYSTEM\CurrentControlSet\Enum\{id}"))
                    {
                        row.ReinstallPending = dk?.GetValue("ConfigFlags") is int flags && (flags & Updater.CONFIGFLAG_REINSTALL) != 0;
                        if (dk?.GetValue("Driver") is string cls)
                        {
                            using RegistryKey ck = Registry.LocalMachine.OpenSubKey($@"SYSTEM\CurrentControlSet\Control\Class\{cls}");
                            row.Installed = ck?.GetValue("DriverVersion") as string ?? "—";
                        }
                        else
                        {
                            row.Installed = T("ドライバー無し", "no driver");
                        }
                    }
                    // The I2C driver keeps one trace for all controllers, with I2C_ names.
                    row.Running = (DriverTrace.Get(k.Service, "DriverVersion") ?? DriverTrace.Get(k.Service, "I2C_0000_DriverVersion")) is int v ? "v" + v
                                : DriverTrace.Get(k.Service, "WlanVersion") is int w ? $"{(w >> 16) & 0xFF}.{(w >> 8) & 0xFF}"     // switchwlan: 0x00MMmm00
                                : "—";
                    rows.Add(row);
                }
            }
            return rows;
        }
    }

    /// <summary>The text of the report (Report.cs): the driver states always, the event logs on request (slower).</summary>
    static class DiagnosticReport
    {
        static readonly string[] Services =
            { "tegra210gpio", "tegra210i2c", "switchbattery", "switchfan", "switchtouch", "switchpwrbtn", "switchcpu", "switchrtc", "switchsensor",
              "switchbt", "switchaudio", "switchwlan", "switchdisplay", "switchgpu", "switchjoy" };

        public static Redactor NewRedactor() => new Redactor(Environment.UserName, Environment.MachineName);

        public static string BuildText(SystemUsage usage, bool events)
        {
            Redactor redact = NewRedactor();
            var r = new StringBuilder();
            r.AppendLine($"Switch Control Center {Application.ProductVersion}  {DateTime.Now:yyyy-MM-dd HH:mm:ss}");
            r.AppendLine($"UEFI: {UefiUpdate.RunningVersion() ?? "unknown"}");
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SOFTWARE\Microsoft\Windows NT\CurrentVersion"))
                r.AppendLine($"Windows: {k?.GetValue("EditionID")} {k?.GetValue("DisplayVersion")} build {k?.GetValue("CurrentBuildNumber")}.{k?.GetValue("UBR")} ({RuntimeInformation.OSArchitecture}), " +
                             $"up {TimeSpan.FromMilliseconds(Environment.TickCount64):d\\.hh\\:mm}, runtime {RuntimeInformation.FrameworkDescription}");
            r.AppendLine($"CPU usage: {usage.Total}%  per core: {string.Join(" ", usage.PerCore)}  memory: {usage.MemoryUsedMb}/{usage.MemoryTotalMb} MB");
            r.AppendLine(GpuUsage.Available ? $"GPU usage: {GpuUsage.Percent}%  running: {GpuUsage.Running}  clock: {GpuUsage.Khz} kHz" : "GPU usage: not available");
            PowerStatus ps = SystemInformation.PowerStatus;
            r.AppendLine($"Windows power status: {ps.PowerLineStatus}, {ps.BatteryChargeStatus}, {ps.BatteryLifePercent:P0}");
            if (events)
            {
                Section(r, "Blue screens and unexpected stops, last 30 days", EventReport.Crashes().ConvertAll(c => c.ToString()));
                Section(r, "Blue screen settings", DumpSettings());
                Section(r, "Errors of devices, services and disks, last 14 days", EventReport.Errors());
                Section(r, "Programs that crashed, last 14 days", EventReport.Programs());
            }
            r.AppendLine();
            r.AppendLine("== Devices");
            foreach (DriverRow d in DriverStatus.Read())
                r.AppendLine($"{d.Instance,-22} {d.Service,-14} state={d.State} installed={d.Installed} running={d.Running}");
            foreach (string s in Services)
            {
                using RegistryKey k = Registry.LocalMachine.OpenSubKey($@"SYSTEM\CurrentControlSet\Services\{s}\Parameters");
                var lines = new List<string>();
                if (k != null)
                    foreach (string name in k.GetValueNames()) lines.Add(redact.Value(name, k.GetValue(name)));
                Section(r, $"{s} trace", lines);
            }
            return redact.Clean(r.ToString());
        }

        static void Section(StringBuilder r, string title, List<string> lines)
        {
            r.AppendLine();
            r.AppendLine("== " + title);
            if (lines.Count == 0) r.AppendLine("(none)");
            foreach (string l in lines) r.AppendLine(l);
        }

        /// <summary>Why there may be no dump: the kind of dump, the page file and the free space.</summary>
        static List<string> DumpSettings()
        {
            var lines = new List<string>();
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\CrashControl"))
                lines.Add($"CrashDumpEnabled = {k?.GetValue("CrashDumpEnabled")} (0 none, 1 complete, 2 kernel, 3 small, 7 automatic), AutoReboot = {k?.GetValue("AutoReboot")}");
            using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Control\Session Manager\Memory Management"))
                lines.Add("Page file: " + (k?.GetValue("ExistingPageFiles") is string[] f && f.Length > 0 ? string.Join(", ", f) : "none"));
            try
            {
                var c = new DriveInfo(Path.GetPathRoot(Environment.SystemDirectory));
                lines.Add($"System drive: {c.DriveType}, {c.AvailableFreeSpace >> 20} of {c.TotalSize >> 20} MB free");
            }
            catch (IOException) { }
            return lines;
        }
    }
}
