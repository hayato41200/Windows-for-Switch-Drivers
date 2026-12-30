// \SWOAUEFI.CFG on the ESP: where the UEFI (R457H and later) saves its settings screen.
// The UEFI never makes or resizes a file on the SD, it only changes two sectors of this one
// (Drivers/SdMmcDxe/SettingsFile.c in Windows-for-Switch has the format), so Windows makes
// it: once, with its final size and in one piece.
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    static class UefiSettingsFile
    {
        public const string Name = "SWOAUEFI.CFG";      // 8.3, upper case: the UEFI looks for the short name
        public const int FirstUefi = 457;               // R457H
        const int Sector = 512, Sectors = 8, Size = Sector * Sectors, DataSize = 32;
        static readonly byte[] Mark = Encoding.ASCII.GetBytes("SWOA-UEFI-CFG-1\0");

        [DllImport("kernel32.dll", SetLastError = true)]
        static extern bool DeviceIoControl(SafeFileHandle file, uint code, ref long input, int inputSize, byte[] output, int outputSize, out int returned, IntPtr overlapped);
        const uint FSCTL_GET_RETRIEVAL_POINTERS = 0x90073;

        /// <summary>Makes the file if it is missing or cannot be used; settings already saved stay. Returns true if it is there.</summary>
        public static bool Ensure(string root, Action<string> log)
        {
            string path = Path.Combine(root, Name);
            try
            {
                if (File.Exists(path) && IsGood(File.ReadAllBytes(path)) && InOnePiece(path)) return true;
                Create(root, path);
                log(T("UEFI の設定を保存するファイルを作りました（ESP の SWOAUEFI.CFG）。", "Created the file for the UEFI settings (SWOAUEFI.CFG on the ESP)."));
                return true;
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException)
            {
                // Everything else works without it.
                log(T("UEFI の設定を保存するファイルを作れませんでした。UEFI の設定は再起動までになります: ", "Could not create the file for the UEFI settings; they last until a restart: ") + e.Message);
                return false;
            }
        }

        static void Create(string root, string path)
        {
            byte[] content = NewContent();
            var tries = new List<string>();
            try
            {
                for (int i = 0; i < 16; i++)
                {
                    // In several pieces: keep it, so that the next one gets other clusters.
                    string tmp = Path.Combine(root, $"SWOACFG{i:X}.TMP");
                    tries.Add(tmp);
                    using (var f = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None))
                    {
                        f.SetLength(Size);
                        f.Write(content);
                        f.Flush(true);
                    }
                    if (!InOnePiece(tmp)) continue;
                    if (File.Exists(path)) File.SetAttributes(path, FileAttributes.Normal);
                    File.Move(tmp, path, true);
                    if (!File.ReadAllBytes(path).AsSpan().SequenceEqual(content)) throw new IOException(Name);
                    return;
                }
                throw new IOException(T("ESP の空きが細かく分かれています。", "The free space of the ESP is in too many pieces."));
            }
            finally
            {
                foreach (string t in tries) if (File.Exists(t)) File.Delete(t);
            }
        }

        internal static byte[] NewContent()
        {
            byte[] b = new byte[Size];
            for (int n = 0; n < Sectors; n++)
            {
                Span<byte> s = b.AsSpan(n * Sector, Sector);
                Mark.CopyTo(s);
                BitConverter.TryWriteBytes(s.Slice(16), n);
                BitConverter.TryWriteBytes(s.Slice(24), DataSize);
                BitConverter.TryWriteBytes(s.Slice(508), Crc32(s.Slice(0, 508)));
            }
            return b;
        }

        /// <summary>The size, the marks, and at least one valid copy (sectors 0 and 4).</summary>
        internal static bool IsGood(byte[] b)
        {
            if (b.Length != Size) return false;
            bool valid = false;
            foreach (int n in new[] { 0, 4 })
            {
                ReadOnlySpan<byte> s = b.AsSpan(n * Sector, Sector);
                if (!s.Slice(0, 16).SequenceEqual(Mark) || BitConverter.ToInt32(s.Slice(16)) != n) return false;
                valid |= BitConverter.ToInt32(s.Slice(24)) == DataSize && BitConverter.ToUInt32(s.Slice(508)) == Crc32(s.Slice(0, 508));
            }
            return valid;
        }

        static bool InOnePiece(string path)
        {
            using var f = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            long start = 0;
            byte[] o = new byte[16 + 16 * 16];
            return DeviceIoControl(f.SafeFileHandle, FSCTL_GET_RETRIEVAL_POINTERS, ref start, 8, o, o.Length, out int got, IntPtr.Zero) && got >= 4 && BitConverter.ToInt32(o, 0) == 1;
        }

        static uint Crc32(ReadOnlySpan<byte> data)
        {
            uint c = 0xFFFFFFFF;
            foreach (byte x in data)
            {
                c ^= x;
                for (int i = 0; i < 8; i++) c = (c >> 1) ^ ((c & 1) != 0 ? 0xEDB88320u : 0);
            }
            return ~c;
        }
    }
}
