// GPU mode (experimental, 0.15.0, step 2b): switchdisplay 1.13.9 or later runs as a full WDDM
// display + render driver. DWM composes the desktop on the GM20B (swrumd -> DXVK -> NVK) and
// sends each frame to the panel; the boot screen is copied to the panel by the driver itself.
//
// The switch writes Services\switchdisplay\Parameters FullWanted (1/0) and applies from the next
// restart. The driver decides once per boot (ModeNow). After a GPU-mode boot that did not get
// far enough (BSOD, hang, power off) the next boot is display-only and the driver sets
// FullWanted back to 0 (FallbackCount + 1); enabled.txt remembers that the user wanted it, so the
// status line can say what happened.
//
// 0.14.x had a different "GPU desktop" (SwitchIdd virtual screen + a sign-in task running
// Render.ps1). Turning GPU mode on or off removes that task if it is still there.
using System;
using System.Diagnostics;
using System.IO;
using System.Security.Principal;
using System.Threading.Tasks;
using System.Windows.Forms;
using Microsoft.Win32;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    static class GpuDesktop
    {
        const string Dir = @"C:\ProgramData\SwitchWOA\GpuDesktop";
        const string OldTaskName = @"SwitchWOA\GpuDesktop";
        const string DisplayKey = @"SYSTEM\CurrentControlSet\Services\switchdisplay\Parameters";
        static string Marker => Path.Combine(Dir, "enabled.txt");
        static string OldScript => Path.Combine(Dir, "Render.ps1");

        /// <summary>switchdisplay 1.13.9+ put the user-mode driver and DXVK + NVK in System32.</summary>
        public static bool Available =>
            File.Exists(Path.Combine(Environment.SystemDirectory, "swrumd.dll")) &&
            File.Exists(Path.Combine(Environment.SystemDirectory, @"swrdxvk\vulkan_nouveau.dll")) &&
            DriverTrace.Get("switchdisplay", "ModeNow") != null;

        /// <summary>The GPU driver of the same release or later (0.23.12 = 0x170C) runs; an older one lacks what the parts need.</summary>
        public static bool GpuDriverOk => DriverTrace.Get("switchgpu", "Version") is int v && v >= 0x170C;

        static string GpuDriverOld => T("GPU のドライバー（switchgpu）が古いため使えません。「ドライバー」タブで更新して、Windows を再起動してください。",
                                        "The GPU driver (switchgpu) is too old. Update it on the Drivers tab and restart Windows.");

        /// <summary>GPU mode is asked for (from the next restart).</summary>
        public static bool Enabled => DriverTrace.Get("switchdisplay", "FullWanted") == 1;

        /// <summary>This boot runs in GPU mode.</summary>
        public static bool Running => DriverTrace.Get("switchdisplay", "ModeNow") == 1;

        /// <summary>One line on what GPU mode is doing.</summary>
        public static string StatusLine()
        {
            if (!Available)
                return T("GPU モードの部品が入っていません（switchdisplay 1.13.9 以降が必要です）。",
                         "The GPU mode parts are not installed (needs switchdisplay 1.13.9 or later).");
            if (!GpuDriverOk) return GpuDriverOld;
            bool wanted = Enabled, running = Running, remembered = File.Exists(Marker);
            if (running && wanted) return T("GPU モードで動いています。", "Running in GPU mode.");
            if (running) return T("GPU モードで動いています（次の再起動から通常の表示に戻ります）。", "Running in GPU mode (back to the usual drawing from the next restart).");
            if (wanted) return T("オン（再起動すると GPU モードになります）", "On (GPU mode from the next restart)");
            if (remembered)
                return T("前回 GPU モードで起動できなかったため、通常の表示に戻しました。オンにし直すと、もう一度試します。",
                         "GPU mode did not start last time, so the usual drawing is back. Turn it on again to retry.");
            return T("オフ", "Off");
        }

        /// <summary>Starts this program elevated to turn GPU mode on or off. null = the user said no to UAC.</summary>
        public static async Task<int?> RunElevatedAsync(bool on)
        {
            var psi = new ProcessStartInfo(Environment.ProcessPath, on ? "--gpu-desktop on" : "--gpu-desktop off") { UseShellExecute = true, Verb = "runas" };
            Process p;
            try { p = Process.Start(psi); }
            catch (System.ComponentModel.Win32Exception e) when (e.NativeErrorCode == 1223) { return null; }
            using (p)
            {
                await p.WaitForExitAsync();
                return p.ExitCode;
            }
        }

        static int Run(string exe, string args, int timeoutMs)
        {
            var psi = new ProcessStartInfo(exe, args) { UseShellExecute = false, CreateNoWindow = true };
            using Process p = Process.Start(psi);
            p.WaitForExit(timeoutMs);
            return p.HasExited ? p.ExitCode : -1;
        }

        static string Sys(string exe) => Path.Combine(Environment.SystemDirectory, exe);

        /// <summary>Removes the 0.14.x sign-in task (SwitchIdd GPU desktop) if it is still there.</summary>
        static void RemoveOldDesktop()
        {
            Run(Sys("schtasks.exe"), $"/Delete /TN \"{OldTaskName}\" /F", 30000);
            if (File.Exists(OldScript))
                Run(Sys(@"WindowsPowerShell\v1.0\powershell.exe"), $"-NoProfile -ExecutionPolicy Bypass -File \"{OldScript}\" -Mode DesktopStop", 90000);
        }

        // ------------------------------------------------ Vulkan for other programs (0.15.1)
        // With GPU mode on, the NVK inside the switchdisplay package is registered as a Windows Vulkan
        // driver, so ARM64 Vulkan programs draw on the GPU. VkInstall.cmd of the 2026.12.5 kit registered
        // its own, older copy in Program Files: that entry is switched off (value 1) meanwhile.
        const string IcdKey = @"SOFTWARE\Khronos\Vulkan\Drivers";
        static string PartsDir => Path.Combine(Environment.SystemDirectory, "swrdxvk");
        static string Icd => Path.Combine(PartsDir, "nouveau_icd.json");
        static string OldIcd => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), @"SwitchWOA\Vulkan\nouveau_icd.json");
        static string SystemLoader => Path.Combine(Environment.SystemDirectory, "vulkan-1.dll");
        static string LoaderMarker => Path.Combine(Dir, "installed-system-loader.txt");

        static void RegisterVulkan(bool on)
        {
            using RegistryKey k = Registry.LocalMachine.CreateSubKey(IcdKey);
            if (on) k.SetValue(Icd, 0, RegistryValueKind.DWord);
            else k.DeleteValue(Icd, false);
            if (k.GetValue(OldIcd) != null) k.SetValue(OldIcd, on ? 1 : 0, RegistryValueKind.DWord);
            // Windows has no Vulkan loader of its own: ours goes into System32 and stays there (programs may
            // have it open). A loader that something else installed is never touched.
            string ours = Path.Combine(PartsDir, "vulkan-1-system.dll");
            if (on && !File.Exists(SystemLoader) && File.Exists(ours))
            {
                File.Copy(ours, SystemLoader);
                File.WriteAllText(LoaderMarker, "SwitchCenter put vulkan-1.dll into System32.\r\n");
            }
        }

        /// <summary>Turns GPU mode off (also used when GPU drawing is turned off). Needs administrator rights.</summary>
        public static void WriteOff()
        {
            using RegistryKey display = Registry.LocalMachine.CreateSubKey(DisplayKey);
            display.SetValue("FullWanted", 0, RegistryValueKind.DWord);
            display.SetValue("FullTry", 0, RegistryValueKind.DWord);
            RegisterVulkan(false);
            if (File.Exists(Marker)) File.Delete(Marker);
        }

        /// <summary>The elevated part. Returns 0 when it worked.</summary>
        public static int Apply(bool on)
        {
            string error = null;
            int code = 1;
            try
            {
                if (!new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator))
                    throw new UnauthorizedAccessException(T("管理者として実行されていません。", "Not running as administrator."));
                RemoveOldDesktop();
                if (on)
                {
                    if (!Available)
                        throw new InvalidOperationException(T("GPU モードの部品が入っていません（switchdisplay 1.13.9 以降が必要です）。",
                                                              "The GPU mode parts are not installed (needs switchdisplay 1.13.9 or later)."));
                    if (!GpuDriverOk) throw new InvalidOperationException(GpuDriverOld);
                    if (!GpuAccel.Enabled)
                        throw new InvalidOperationException(T("先に「GPU で画面を描く」をオンにしてください。", "Turn on \"Draw the screen with the GPU\" first."));
                    Directory.CreateDirectory(Dir);
                    RegisterVulkan(true);
                    using RegistryKey display = Registry.LocalMachine.CreateSubKey(DisplayKey);
                    display.SetValue("FullWanted", 1, RegistryValueKind.DWord);
                    display.SetValue("FullTry", 0, RegistryValueKind.DWord);
                    File.WriteAllText(Marker, "on\r\n");
                }
                else WriteOff();
                code = 0;
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException || e is InvalidOperationException ||
                                      e is System.Security.SecurityException || e is System.ComponentModel.Win32Exception)
            {
                error = e.Message;
            }
            // 0.14.1: no box when it worked; the status line under the switch says what happens.
            if (code != 0)
                MessageBox.Show(T("失敗しました: ", "Failed: ") + error, T("GPU モード", "GPU mode"),
                                MessageBoxButtons.OK, MessageBoxIcon.Error, MessageBoxDefaultButton.Button1, MessageBoxOptions.DefaultDesktopOnly);
            return code;
        }
    }
}
