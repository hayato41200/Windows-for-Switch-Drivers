// SD loader update (EFI\Boot\bootaa64.efi on the SD's ESP).
//
// The UEFI's DSDT has no SD host. On SDs made by SwitchPatcher, the ESP's
// EFI\Boot\bootaa64.efi is the SD loader (SDLOADAA64.EFI, or SDLOADAA64-NOCID.EFI
// on Windows 11): it installs the SDH0 SSDT and then starts bootmgfw.efi. The
// loaders ship in the drivers ZIP (manifest "sd").
//
// "--update-sd-loader <tag>" runs elevated: it fetches the release itself,
// checks the ZIP's SHA-256 and both loaders against the manifest, mounts the ESP
// and replaces bootaa64.efi only if the file there is already an SD loader (it
// carries the T210SDH0 SSDT). The variant on the SD is kept: a loader whose
// compatible ID is NVD0D40 gets the NOCID loader, PNP0D40 the standard one.
// The old file stays next to it as bootaa64.efi.prev.
//
// The result is written to HKLM\SOFTWARE\SwitchWOA (SdLoaderSha256), so the
// unelevated window can tell whether the SD already has the release's loader.
using System;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Security.Principal;
using System.Text;
using System.Threading.Tasks;
using Microsoft.Win32;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    static class SdLoaderUpdate
    {
        public const int ExitUpdated = 0, ExitFailed = 1, ExitUpToDate = 2, ExitNoLoader = 4;
        const string Loader = @"EFI\Boot\bootaa64.efi";
        const string StateKey = @"SOFTWARE\SwitchWOA";

        /// <summary>Windows sees the SD host the loader adds (ACPI\NVDA0101), so this Switch boots through an SD loader.</summary>
        public static bool Present()
        {
            using RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Enum\ACPI\NVDA0101");
            return k != null && k.SubKeyCount > 0;
        }

        /// <summary>The SD already has this release's loader (as last seen by the elevated update).</summary>
        public static bool UpToDate(SdBoot sd)
        {
            using RegistryKey k = Registry.LocalMachine.OpenSubKey(StateKey);
            string sha = k?.GetValue("SdLoaderSha256") as string;
            return sd != null && sha != null && (sha == sd.LoaderSha256 || sha == sd.LoaderNoCidSha256);
        }

        /// <summary>Starts this program elevated to update the loader from the release tag. null = UAC declined.</summary>
        public static async Task<int?> RunElevatedAsync(string tag)
        {
            var psi = new ProcessStartInfo(Environment.ProcessPath, $"--update-sd-loader {tag}") { UseShellExecute = true, Verb = "runas" };
            Process p;
            try { p = Process.Start(psi); }
            catch (System.ComponentModel.Win32Exception e) when (e.NativeErrorCode == 1223) { return null; }
            using (p)
            {
                await p.WaitForExitAsync();
                return p.ExitCode;
            }
        }

        /// <summary>The elevated part. log() shows progress; returns one of the Exit codes.</summary>
        public static async Task<int> RunAsync(string tag, Action<string> log)
        {
            if (!new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator))
                throw new UnauthorizedAccessException(T("管理者として実行されていません。", "Not running as administrator."));

            log(T($"リリース {tag} を GitHub から読んでいます…", $"Reading release {tag} from GitHub..."));
            Release release = await ReleaseClient.FetchAsync(tag);
            if (release.Sd == null) throw new InvalidDataException(T($"{tag} には SD ローダーがありません。", $"{tag} has no SD loader."));
            string work = ReleaseClient.CreateAdminOnlyFolder();
            string letter = null;
            try
            {
                string zip = Path.Combine(work, "drivers.zip");
                log(T($"{release.DriversFile} をダウンロードしています…", $"Downloading {release.DriversFile}..."));
                await ReleaseClient.DownloadToFileAsync(release.DriversUrl, zip);
                string hash = ReleaseClient.Sha256(zip);
                if (hash != release.DriversSha256)
                    throw new InvalidDataException(T($"ZIP の SHA-256 が manifest と合いません（{hash}）。", $"The ZIP's SHA-256 does not match the manifest ({hash})."));
                string files = Path.Combine(work, "files");
                ZipFile.ExtractToDirectory(zip, files);
                (_, string std, string nocid) = ReleaseClient.VerifySd(files, release.Sd);
                log(T("ローダーの SHA-256 が manifest と合いました。", "The loaders' SHA-256 match the manifest."));

                letter = UefiUpdate.MountEsp(log);
                return ApplyToEsp(letter + @":\", std, nocid, release.Sd, log);
            }
            finally
            {
                if (letter != null) UefiUpdate.UnmountEsp(letter, log);
                try { Directory.Delete(work, true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
            }
        }

        static int ApplyToEsp(string esp, string std, string nocid, SdBoot sd, Action<string> log)
        {
            string cur = Path.Combine(esp, Loader);
            byte[] old = File.Exists(cur) ? File.ReadAllBytes(cur) : null;
            if (old == null || !Contains(old, "T210SDH0"))
            {
                log(T("ESP の EFI\\Boot\\bootaa64.efi が SD ローダーではありません。変えずに終わります。",
                      "EFI\\Boot\\bootaa64.efi on the ESP is not an SD loader; nothing was changed."));
                return ExitNoLoader;
            }
            bool isNoCid = Contains(old, "NVD0D40");
            string src = isNoCid ? nocid : std;
            string sha = isNoCid ? sd.LoaderNoCidSha256 : sd.LoaderSha256;
            log(isNoCid ? T("今のローダーは Windows 11 用（NOCID）です。", "The current loader is the Windows 11 (NOCID) one.")
                        : T("今のローダーは Windows 10 用です。", "The current loader is the Windows 10 one."));

            if (ReleaseClient.Sha256(cur) == sha)
            {
                Remember(sha);
                log(T("SD ローダーはもう最新です。", "The SD loader is already up to date."));
                return ExitUpToDate;
            }

            UefiUpdate.CopyChecked(cur, cur + ".prev");
            log(T("今のローダーを bootaa64.efi.prev として残しました。", "Kept the current loader as bootaa64.efi.prev."));
            string tmp = cur + ".new";
            UefiUpdate.CopyChecked(src, tmp);
            File.SetAttributes(cur, FileAttributes.Normal);
            File.Move(tmp, cur, true);
            if (ReleaseClient.Sha256(cur) != sha)
                throw new IOException(T("ESP の bootaa64.efi が、置いたあとで合いません。PC で bootaa64.efi.prev を bootaa64.efi に戻してください。",
                                        "bootaa64.efi on the ESP does not match after the copy. On a PC, rename bootaa64.efi.prev back to bootaa64.efi."));
            Remember(sha);
            log(T("SD ローダーを新しくしました。次の起動から使われます。", "Updated the SD loader. It is used from the next boot."));
            log(T("起動しなくなったら、PC で SD の EFI\\Boot\\bootaa64.efi.prev を bootaa64.efi に戻してください。",
                  "If Windows no longer starts, rename EFI\\Boot\\bootaa64.efi.prev back to bootaa64.efi on a PC."));
            return ExitUpdated;
        }

        static void Remember(string sha)
        {
            using RegistryKey k = Registry.LocalMachine.CreateSubKey(StateKey);
            k.SetValue("SdLoaderSha256", sha);
        }

        static bool Contains(byte[] data, string ascii) => data.AsSpan().IndexOf(Encoding.ASCII.GetBytes(ascii)) >= 0;
    }
}
