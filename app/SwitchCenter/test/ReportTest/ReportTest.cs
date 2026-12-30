// PC test of src/Report.cs: nothing personal may stay, useful values must stay.
using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using SwitchCenter;

static class ReportTest
{
    static int fails, checks;
    static void Is(string got, string want) { checks++; if (got != want) { fails++; Console.WriteLine($"FAIL\n  got  {got}\n  want {want}"); } }
    static void True(bool ok, string what) { checks++; if (!ok) { fails++; Console.WriteLine("FAIL " + what); } }

    static int Main()
    {
        var r = new Redactor("taro", "TARO-SWITCH");
        // private values, by name
        foreach (string n in new[] { "BdAddr", "AddressSuffix", "LocalName", "MacAddress", "IoctlMac", "ScanList", "FwConsole", "ConnSsid" })
        {
            Is(r.Value(n, "x"), n + " = (removed)");
            Is(r.Value(n, 5), n + " = (removed)");
        }
        // values that must stay
        Is(r.Value("LastCapacity", 81), "LastCapacity = 0x00000051 (81)");
        Is(r.Value("MacSource", 1), "MacSource = 0x00000001 (1)");
        Is(r.Value("F1GrTrappedAddr", 0x1234), "F1GrTrappedAddr = 0x00001234 (4660)");
        Is(r.Value("FwConsoleIdx", 7), "FwConsoleIdx = 0x00000007 (7)");
        Is(r.Value("Result", "ok: BCM4356 answers in Windows"), "Result = ok: BCM4356 answers in Windows");
        Is(r.Value("Seq", new byte[] { 0x41, 0x42 }), "Seq = (binary, 2 bytes)");
        // patterns
        Is(r.Clean("a AA:BB:CC:DD:EE:0f b aa-bb-cc-dd-ee-ff"), "a <address> b <address>");
        Is(r.Clean(@"BTHENUM\Dev_A1B2C3D4E5F6\7&1234&0&BluetoothDevice_A1B2C3D4E5F6"), @"BTHENUM\Dev_<address>\<id>");
        Is(r.Clean(@"device USB\VID_0781&PID_5581\4C530001220528115293 failed"), @"device USB\VID_0781&PID_5581\<id> failed");
        Is(r.Clean(@"C:\Users\taro\Desktop\a.exe and C:\Users\Other Name\x and C:\Users\Public\y"), @"C:\Users\<user>\Desktop\a.exe and C:\Users\<user>\x and C:\Users\Public\y");
        Is(r.Clean("mail taro.x@example.co.jp"), "mail <email>");
        Is(r.Clean("S-1-5-21-1111-2222-3333-1001 S-1-5-18"), "<sid> S-1-5-18");
        Is(r.Clean("serial XAJ40012345678."), "serial <serial>.");
        Is(r.Clean("Taro on taro-switch, tarot"), "<user> on <computer>, tarot");
        // useful text must not change
        foreach (string keep in new[] { @"ACPI\SWOA0301\0 switchbattery state=OK installed=1.0.0.15 running=v15", "0x0000009F DRIVER_POWER_STATE_FAILURE (0x3, 0xffffb10412345678, 0x0)",
                                        "2026-12-30 16:51:03 build 22631.7714", "MM:SS 12:34:56", "10.0.22631.7714" }) Is(r.Clean(keep), keep);
        Is(new Redactor("user", "PC").Clean("user mode driver on PC"), "user mode driver on PC");
        // logs of the kits
        Is(ReportFiles.CleanLog("driver trace: BdAddr=00:11:22:33:44:55 LocalName='My Switch' LastCapacity=0x51", r), "driver trace: BdAddr=(removed) LocalName=(removed) LastCapacity=0x51");
        // stop codes
        True(StopCodes.TryParse("0x0000009f (0x0000000000000003, 0xffffb104, 0x1, 0x2)", out uint code, out string[] p) && code == 0x9F && p.Length == 4, "parse 1001");
        True(!StopCodes.TryParse("no code", out _, out _) && !StopCodes.TryParse(null, out _, out _), "parse garbage");
        Is(StopCodes.Name(0x9F), "DRIVER_POWER_STATE_FAILURE");
        var list = new List<Crash> { new Crash { Time = new DateTime(2026, 12, 30, 10, 0, 30), Code = 0x9F } };
        EventReport.Merge(list, new Crash { Time = new DateTime(2026, 12, 30, 10, 0, 0), Code = 0x9F });
        EventReport.Merge(list, new Crash { Time = new DateTime(2026, 12, 30, 10, 0, 0), Code = 0 });
        True(list.Count == 1, "same crash once");
        EventReport.Merge(list, new Crash { Time = new DateTime(2026, 12, 29, 10, 0, 0), Code = 0 });
        True(list.Count == 2, "another stop is kept");
        DateTime d1 = new DateTime(2026, 12, 30, 9, 0, 0);
        Is(string.Join("/", EventReport.Collapse(new[] { (d1, "a"), (d1.AddHours(-1), "b"), (d1.AddHours(-2), "a") }, 5)), "2026-12-30 09:00:00  x2  a/2026-12-30 08:00:00  b");
        Is(new Redactor("taro", "taro-pc").Clean("taro on taro-pc"), "<user> on <computer>");
        // files
        string dir = Path.Combine(Path.GetTempPath(), "swreport-" + Guid.NewGuid().ToString("N")), dumps = Path.Combine(dir, "Minidump");
        Directory.CreateDirectory(dumps);
        try
        {
            string zip = ReportFiles.Save(dir, "hello", r);
            using (ZipArchive z = ZipFile.OpenRead(zip)) True(z.GetEntry("report.txt") != null, "report.txt");
            string target = Path.Combine(dir, "d.zip");
            True(ReportFiles.CopyDumps(target, dumps) == 3 && !File.Exists(target), "no dumps, no file");
            for (int i = 0; i < 5; i++) { string f = Path.Combine(dumps, $"{i}.dmp"); File.WriteAllText(f, "x"); File.SetLastWriteTimeUtc(f, new DateTime(2026, 1, 1 + i)); }
            True(ReportFiles.CopyDumps(target, dumps) == 0, "dumps copied");
            using (ZipArchive z = ZipFile.OpenRead(target)) Is(string.Join(",", z.Entries.Select(e => e.Name).OrderBy(n => n)), "2.dmp,3.dmp,4.dmp");
            True(ReportFiles.CopyDumps(target, dumps) == 1, "never overwrites");
            True(ReportFiles.CopyDumps("d2.zip", dumps) == 1, "relative path refused");
        }
        finally { Directory.Delete(dir, true); }
        // the real logs of this PC: must not throw
        Console.WriteLine($"this PC: {EventReport.Crashes().Count} stops, {EventReport.Errors().Count} errors, {EventReport.Programs().Count} program crashes");
        Console.WriteLine(fails == 0 ? $"all {checks} passed" : $"{fails} of {checks} FAILED");
        return fails == 0 ? 0 : 1;
    }
}
