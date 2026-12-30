// "Report a problem" (0.20.0): one ZIP on the desktop with driver states, blue screens, errors and
// program crashes. Nothing is sent: the user reads it on the Logs page and attaches it to an issue.
//
// Issues are public, so everything goes through Redactor: no Bluetooth / Wi-Fi addresses, no Wi-Fi
// names, no user or computer name, no e-mail address or serial number. Values are dropped by name
// (Private), the rest is cleaned by pattern. Binary values are never written.
// Memory dumps hold pieces of memory and cannot be cleaned: they are a separate file, only on request.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.Eventing.Reader;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;

namespace SwitchCenter
{
    /// <summary>Takes personal details out of text.</summary>
    sealed class Redactor
    {
        const RegexOptions Opt = RegexOptions.IgnoreCase | RegexOptions.CultureInvariant | RegexOptions.Compiled;
        static readonly Regex PrivateName = new Regex(
            @"bdaddr|addresssuffix|localname|^mac(address)?$|ioctlmac$|ssid|scanlist|fwconsole$|serial|password|passphrase|psk|linkkey|hostname|username", Opt);
        static readonly (Regex Find, string Put)[] Patterns =
        {
            (new Regex(@"[A-Z0-9._%+-]+@[A-Z0-9-]+(\.[A-Z0-9-]+)*\.[A-Z]{2,}", Opt), "<email>"),
            (new Regex(@"S-1-5-21(-\d+)+", Opt), "<sid>"),
            // the instance part of a device ID can be a serial number or an address
            (new Regex(@"\b((?:USB|USBSTOR|SD|SCSI|HID|BTHENUM|BTHLE|BTHLEDEVICE|BTHHFENUM|SWD|DISPLAY)\\[^\\\s""']+)\\[^\s""',;)]+", Opt), @"$1\<id>"),
            (new Regex(@"(?<![0-9A-F])[0-9A-F]{2}([:-])[0-9A-F]{2}(\1[0-9A-F]{2}){4}(?![0-9A-F])", Opt), "<address>"),
            (new Regex(@"(?<![0-9A-F])[0-9A-F]{12}(?![0-9A-F])", Opt), "<address>"),
            (new Regex(@"\bX[A-Z]{2}\d{11}\b", Opt), "<serial>"),       // the console's serial number
            (new Regex(@"([\\/]Users[\\/])(?!(?:Public|Default|All Users)(?:[\\/]|\b))[^\\/\r\n""<>|:*?]+?(?=[\\/""\r\n]|$)", Opt | RegexOptions.Multiline), "$1<user>"),
        };
        // Too common as words, and they identify nobody.
        static readonly HashSet<string> Plain = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
            { "user", "users", "admin", "administrator", "guest", "owner", "switch", "nintendo", "windows", "public", "system", "test", "game", "home" };

        readonly List<(Regex Find, string Put)> names = new List<(Regex, string)>();

        public Redactor(string user, string computer)
        {
            // the longer one first: the computer is often named after the user
            bool computerFirst = (computer?.Length ?? 0) >= (user?.Length ?? 0);
            if (computerFirst) AddName(computer, "<computer>");
            AddName(user, "<user>");
            if (!computerFirst) AddName(computer, "<computer>");
        }

        void AddName(string name, string put)
        {
            if (string.IsNullOrWhiteSpace(name) || name.Length < 3 || Plain.Contains(name)) return;
            names.Add((new Regex(@"(?<!\w)" + Regex.Escape(name) + @"(?!\w)", Opt), put));
        }

        public static bool Private(string valueName) => PrivateName.IsMatch(valueName);

        public string Clean(string text)
        {
            if (string.IsNullOrEmpty(text)) return "";
            foreach (var (find, put) in Patterns) text = find.Replace(text, put);
            foreach (var (find, put) in names) text = find.Replace(text, put);
            return text;
        }

        /// <summary>One registry value as a line of the report.</summary>
        public string Value(string name, object v)
        {
            if (Private(name)) return $"{name} = (removed)";
            return v switch
            {
                int i => $"{name} = 0x{i:X8} ({i})",
                long l => $"{name} = {l}",
                byte[] b => $"{name} = (binary, {b.Length} bytes)",
                string[] s => $"{name} = {Clean(string.Join(" | ", s))}",
                _ => $"{name} = {Clean(v?.ToString())}",
            };
        }
    }

    /// <summary>A blue screen, or a stop without one (Code 0: power lost, power button held, or a freeze).</summary>
    sealed class Crash
    {
        public DateTime Time;              // of the event: written at the next start
        public uint Code;
        public string[] Parameters = Array.Empty<string>();
        public bool DumpWritten;

        public string Name => StopCodes.Name(Code);
        public override string ToString() => Code == 0
            ? $"{Time:yyyy-MM-dd HH:mm}  stopped without a blue screen (power lost, power button held or a freeze)"
            : $"{Time:yyyy-MM-dd HH:mm}  0x{Code:X8} {Name} ({string.Join(", ", Parameters)}){(DumpWritten ? "  dump written" : "")}";
    }

    static class StopCodes
    {
        static readonly Dictionary<uint, string> Names = new Dictionary<uint, string>
        {
            [0x0A] = "IRQL_NOT_LESS_OR_EQUAL", [0x18] = "REFERENCE_BY_POINTER", [0x1A] = "MEMORY_MANAGEMENT", [0x1E] = "KMODE_EXCEPTION_NOT_HANDLED",
            [0x24] = "NTFS_FILE_SYSTEM", [0x3B] = "SYSTEM_SERVICE_EXCEPTION", [0x44] = "MULTIPLE_IRP_COMPLETE_REQUESTS",
            [0x50] = "PAGE_FAULT_IN_NONPAGED_AREA", [0x74] = "BAD_SYSTEM_CONFIG_INFO", [0x77] = "KERNEL_STACK_INPAGE_ERROR",
            [0x7A] = "KERNEL_DATA_INPAGE_ERROR", [0x7B] = "INACCESSIBLE_BOOT_DEVICE", [0x7E] = "SYSTEM_THREAD_EXCEPTION_NOT_HANDLED",
            [0x7F] = "UNEXPECTED_KERNEL_MODE_TRAP", [0x80] = "NMI_HARDWARE_FAILURE", [0x9F] = "DRIVER_POWER_STATE_FAILURE", [0xA0] = "INTERNAL_POWER_ERROR",
            [0xBE] = "ATTEMPTED_WRITE_TO_READONLY_MEMORY", [0xC2] = "BAD_POOL_CALLER", [0xC4] = "DRIVER_VERIFIER_DETECTED_VIOLATION",
            [0xC5] = "DRIVER_CORRUPTED_EXPOOL", [0xC9] = "DRIVER_VERIFIER_IOMANAGER_VIOLATION", [0xD1] = "DRIVER_IRQL_NOT_LESS_OR_EQUAL",
            [0xE2] = "MANUALLY_INITIATED_CRASH", [0xEF] = "CRITICAL_PROCESS_DIED", [0xFC] = "ATTEMPTED_EXECUTE_OF_NOEXECUTE_MEMORY",
            [0x101] = "CLOCK_WATCHDOG_TIMEOUT", [0x10D] = "WDF_VIOLATION", [0x113] = "VIDEO_DXGKRNL_FATAL_ERROR", [0x116] = "VIDEO_TDR_FAILURE",
            [0x117] = "VIDEO_TDR_TIMEOUT_DETECTED", [0x119] = "VIDEO_SCHEDULER_INTERNAL_ERROR", [0x124] = "WHEA_UNCORRECTABLE_ERROR",
            [0x133] = "DPC_WATCHDOG_VIOLATION", [0x139] = "KERNEL_SECURITY_CHECK_FAILURE", [0x13A] = "KERNEL_MODE_HEAP_CORRUPTION",
            [0x154] = "UNEXPECTED_STORE_EXCEPTION", [0x15F] = "CONNECTED_STANDBY_WATCHDOG_TIMEOUT_LIVEDUMP", [0x1000007E] = "SYSTEM_THREAD_EXCEPTION_NOT_HANDLED",
            [0xDEADDEAD] = "MANUALLY_INITIATED_CRASH1",
        };

        public static string Name(uint code) => code == 0 ? "" : Names.TryGetValue(code, out string n) ? n : "(no name known)";

        /// <summary>"0x0000009f (0x3, 0xffff..., 0x..., 0x...)" as event 1001 writes it.</summary>
        public static bool TryParse(string text, out uint code, out string[] parameters)
        {
            code = 0;
            parameters = Array.Empty<string>();
            Match m = Regex.Match(text ?? "", @"^\s*0x([0-9a-f]{1,8})\s*(?:\(([^)]*)\))?", RegexOptions.IgnoreCase);
            if (!m.Success) return false;
            code = uint.Parse(m.Groups[1].Value, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
            parameters = m.Groups[2].Value.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
            return true;
        }
    }

    /// <summary>What the Windows event logs know. Readable without administrator rights.</summary>
    static class EventReport
    {
        const int Days = 30;
        static readonly string[] ErrorSources =
        {
            "Microsoft-Windows-Kernel-PnP", "Microsoft-Windows-WHEA-Logger", "Microsoft-Windows-DriverFrameworks-UserMode", "Microsoft-Windows-Ntfs",
            "Service Control Manager", "Display", "disk", "volmgr", "Ntfs", "nvtsdhc",
        };

        static string Since(int days) => $"TimeCreated[timediff(@SystemTime) <= {(long)days * 86400000}]";

        static List<EventRecord> Query(string log, string xpath, int max)
        {
            var list = new List<EventRecord>();
            try
            {
                using var reader = new EventLogReader(new EventLogQuery(log, PathType.LogName, xpath) { ReverseDirection = true });
                while (list.Count < max && reader.ReadEvent() is EventRecord e) list.Add(e);
            }
            catch (Exception e) when (e is EventLogException || e is UnauthorizedAccessException) { }
            return list;
        }

        /// <summary>Newest first. Event 1001 (the blue screen itself) wins over event 41 of the same start.</summary>
        public static List<Crash> Crashes(int max = 10)
        {
            var list = new List<Crash>();
            foreach (EventRecord e in Query("System", $"*[System[Provider[@Name='Microsoft-Windows-WER-SystemErrorReporting'] and EventID=1001 and {Since(Days)}]]", max))
                using (e)
                    if (e.TimeCreated is DateTime t && e.Properties.Count > 0 && StopCodes.TryParse(e.Properties[0].Value as string, out uint code, out string[] p))
                        list.Add(new Crash { Time = t, Code = code, Parameters = p, DumpWritten = e.Properties.Count > 1 && !string.IsNullOrEmpty(e.Properties[1].Value as string) });
            foreach (EventRecord e in Query("System", $"*[System[Provider[@Name='Microsoft-Windows-Kernel-Power'] and EventID=41 and {Since(Days)}]]", max))
                using (e)
                {
                    if (!(e.TimeCreated is DateTime t) || e.Properties.Count < 5) continue;
                    uint code;
                    string[] p;
                    try
                    {
                        code = Convert.ToUInt32(e.Properties[0].Value, CultureInfo.InvariantCulture);
                        p = Enumerable.Range(1, 4).Select(i => "0x" + Convert.ToUInt64(e.Properties[i].Value, CultureInfo.InvariantCulture).ToString("x")).ToArray();
                    }
                    catch (Exception x) when (x is FormatException || x is InvalidCastException || x is OverflowException) { continue; }
                    Merge(list, new Crash { Time = t, Code = code, Parameters = code == 0 ? Array.Empty<string>() : p });
                }
            return list.OrderByDescending(c => c.Time).Take(max).ToList();
        }

        internal static void Merge(List<Crash> list, Crash c)
        {
            if (!list.Exists(o => Math.Abs((o.Time - c.Time).TotalMinutes) < 5 && (c.Code == 0 || o.Code == c.Code))) list.Add(c);
        }

        static string OneLine(string s, int max = 300)
        {
            s = Regex.Replace(s ?? "", @"\s+", " ").Trim();
            return s.Length > max ? s.Substring(0, max) + "..." : s;
        }

        static string Message(EventRecord e)
        {
            string text = null;
            try { text = e.FormatDescription(); } catch (EventLogException) { }
            return OneLine(string.IsNullOrEmpty(text) ? string.Join(" | ", e.Properties.Select(p => p.Value is byte[] ? "(binary)" : Convert.ToString(p.Value, CultureInfo.InvariantCulture))) : text);
        }

        /// <summary>Newest first; equal texts once, with a count and the time of the last one.</summary>
        internal static List<string> Collapse(IEnumerable<(DateTime Time, string Text)> events, int max)
        {
            var lines = new List<(string Text, DateTime Last, int Count)>();
            foreach (var (time, text) in events)
            {
                int at = lines.FindIndex(l => l.Text == text);
                if (at >= 0) lines[at] = (text, lines[at].Last, lines[at].Count + 1);
                else if (lines.Count < max) lines.Add((text, time, 1));
            }
            return lines.Select(l => $"{l.Last:yyyy-MM-dd HH:mm:ss}  {(l.Count > 1 ? $"x{l.Count}  " : "")}{l.Text}").ToList();
        }

        static List<string> Read(string log, string xpath, int max, Func<EventRecord, string> text)
        {
            var events = new List<(DateTime, string)>();
            foreach (EventRecord e in Query(log, xpath, 400))
                using (e) events.Add((e.TimeCreated ?? DateTime.MinValue, text(e)));
            return Collapse(events, max);
        }

        /// <summary>Errors and warnings of devices, services and disks.</summary>
        public static List<string> Errors(int max = 60)
        {
            string sources = string.Join(" or ", ErrorSources.Select(s => $"@Name='{s}'"));
            return Read("System", $"*[System[Provider[{sources}] and (Level=1 or Level=2 or Level=3) and {Since(14)}]]", max,
                        e => $"{e.ProviderName} {e.Id}: {Message(e)}");
        }

        /// <summary>Programs that crashed: names, versions and the module, never the command line or the path.</summary>
        public static List<string> Programs(int max = 30) =>
            Read("Application", $"*[System[Provider[@Name='Application Error'] and EventID=1000 and {Since(14)}]]", max, e =>
            {
                string P(int i) => i < e.Properties.Count ? OneLine(Convert.ToString(e.Properties[i].Value, CultureInfo.InvariantCulture), 80) : "";
                return $"{P(0)} {P(1)}  in {P(3)} {P(4)}  code {P(6)} at {P(7)}";
            });
    }

    /// <summary>The report ZIP and the separate one with memory dumps.</summary>
    static class ReportFiles
    {
        const int LogTail = 200 * 1024;
        static readonly string[] Logs =
            { @"C:\SwitchWOA-Battery.txt", @"C:\SwitchWOA-Touch.txt", @"C:\SwitchWOA-CpuClock.txt", @"C:\SwitchWOA-Rtc.txt", @"C:\SwitchWOA-UsbDiag.txt" };

        /// <summary>Writes the ZIP into folder and returns its path. The text must be clean already; the logs are cleaned here.</summary>
        public static string Save(string folder, string text, Redactor redact)
        {
            string path = Path.Combine(folder, $"SwitchCenter-report-{DateTime.Now:yyyyMMdd-HHmmss}.zip");
            using ZipArchive zip = ZipFile.Open(path, ZipArchiveMode.Create);
            Add(zip, "report.txt", text);
            foreach (string log in Logs)
            {
                try { if (File.Exists(log)) Add(zip, Path.GetFileName(log), CleanLog(ReadTail(log), redact)); }
                catch (Exception e) when (e is IOException || e is UnauthorizedAccessException) { }     // in use: the report is still useful
            }
            return path;
        }

        static void Add(ZipArchive zip, string name, string text)
        {
            using var w = new StreamWriter(zip.CreateEntry(name).Open(), new UTF8Encoding(true));
            w.Write(text);
        }

        static string ReadTail(string file)
        {
            using var f = new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            using var r = new StreamReader(f, Encoding.UTF8, true);
            string s = r.ReadToEnd();
            if (s.Length <= LogTail) return s;
            int cut = s.IndexOf('\n', s.Length - LogTail);
            return "(older lines left out)\r\n" + s.Substring(cut < 0 ? s.Length - LogTail : cut + 1);
        }

        /// <summary>The test kits' logs list driver values as "name=value": the private ones go by name here too.</summary>
        internal static string CleanLog(string text, Redactor redact) =>
            redact.Clean(Regex.Replace(text, @"\b(\w+)\s?=\s?('[^'\r\n]*'|""[^""\r\n]*""|\S+)", m => Redactor.Private(m.Groups[1].Value) ? m.Groups[1].Value + "=(removed)" : m.Value));

        /// <summary>Starts this program elevated to copy the dumps. null = the user said no to UAC.</summary>
        public static async Task<int?> CopyDumpsElevatedAsync(string target)
        {
            var psi = new ProcessStartInfo(Environment.ProcessPath) { UseShellExecute = true, Verb = "runas" };
            psi.ArgumentList.Add("--copy-dumps");
            psi.ArgumentList.Add(target);
            Process p;
            try { p = Process.Start(psi); }
            catch (System.ComponentModel.Win32Exception e) when (e.NativeErrorCode == 1223) { return null; }
            using (p)
            {
                await p.WaitForExitAsync();
                return p.ExitCode;
            }
        }

        /// <summary>The elevated part: the 3 newest small dumps into a new ZIP. 0 = done, 3 = there are none, 1 = error.</summary>
        public static int CopyDumps(string target, string dumpFolder = null)
        {
            dumpFolder ??= Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Windows), "Minidump");
            try
            {
                if (!Path.IsPathFullyQualified(target) || !target.EndsWith(".zip", StringComparison.OrdinalIgnoreCase)) return 1;
                var dumps = !Directory.Exists(dumpFolder) ? new List<FileInfo>()
                    : new DirectoryInfo(dumpFolder).GetFiles("*.dmp").Where(f => f.Length < 16 << 20).OrderByDescending(f => f.LastWriteTimeUtc).Take(3).ToList();
                if (dumps.Count == 0) return 3;
                using var file = new FileStream(target, FileMode.CreateNew);        // never over an existing file
                using var zip = new ZipArchive(file, ZipArchiveMode.Create);
                foreach (FileInfo d in dumps) zip.CreateEntryFromFile(d.FullName, d.Name);
                return 0;
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException) { return 1; }
        }
    }
}
