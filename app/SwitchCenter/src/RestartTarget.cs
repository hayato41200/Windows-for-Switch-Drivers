// Where hekate goes after a Windows restart (switchpwrbtn 1.0.3.0+ RebootToId).
//
// switchpwrbtn hands hekate a boot config when it restarts the console: RebootToId =
// "SWOAHKT" autoboots the hekate_ipl.ini entry with id=SWOAHKT (the entry SwitchPatcher
// adds), an empty value leaves hekate at its menu. The driver re-reads its Parameters
// every 10 s, so a change applies to the next restart without restarting first.
// Writing under HKLM needs administrator: "--restart-to windows|menu" runs elevated.
using System;
using System.Diagnostics;
using System.Security.Principal;
using System.Threading.Tasks;
using Microsoft.Win32;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    static class RestartTarget
    {
        public const string WindowsId = "SWOAHKT";
        const string Key = @"SYSTEM\CurrentControlSet\Services\switchpwrbtn\Parameters";

        /// <summary>switchpwrbtn is installed and new enough (1.0.3.0+) for RebootToId.</summary>
        public static bool Supported => DriverTrace.Get("switchpwrbtn", "DriverVersion") is int v && v >= 3;

        /// <summary>True when a restart autoboots the SwitchWOA entry.</summary>
        public static bool AutoWindows
        {
            get
            {
                using RegistryKey k = Registry.LocalMachine.OpenSubKey(Key);
                return string.Equals(k?.GetValue("RebootToId") as string, WindowsId, StringComparison.Ordinal);
            }
        }

        /// <summary>The driver's last check of the id: 0 = it ignored RebootToId (bad characters).</summary>
        public static bool IdRejected => DriverTrace.Get("switchpwrbtn", "CfgBootIdOk") == 0;

        /// <summary>Starts this program elevated to change the target. null = the user said no to UAC.</summary>
        public static async Task<int?> RunElevatedAsync(bool windows)
        {
            var psi = new ProcessStartInfo(Environment.ProcessPath, windows ? "--restart-to windows" : "--restart-to menu") { UseShellExecute = true, Verb = "runas" };
            Process p;
            try { p = Process.Start(psi); }
            catch (System.ComponentModel.Win32Exception e) when (e.NativeErrorCode == 1223) { return null; }
            using (p)
            {
                await p.WaitForExitAsync();
                return p.ExitCode;
            }
        }

        /// <summary>The elevated part. Returns 0 when the value was written.</summary>
        public static int Apply(bool windows)
        {
            try
            {
                if (!new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator))
                    return 2;
                using RegistryKey k = Registry.LocalMachine.CreateSubKey(Key);
                k.SetValue("RebootToId", windows ? WindowsId : "", RegistryValueKind.String);
                k.SetValue("RebootToIndex", 0, RegistryValueKind.DWord);
                return 0;
            }
            catch (Exception e) when (e is UnauthorizedAccessException || e is System.Security.SecurityException || e is System.IO.IOException)
            {
                return 1;
            }
        }
    }
}
