// Firmware from the user's own Switchroot Linux install files. hekate's Linux
// installer ships the root filesystem as switchroot\install\l4t.00, l4t.01, ...:
// the parts of one ext4 image, which hekate writes to the SD one after another.
// This reads that image in place (read only) and copies out just the firmware
// SwitchPatcher uses, into a folder SwitchFirmware.Find understands:
//
//   usr/lib/firmware/tegra21x_xusb_firmware          -> tegra21x_xusb_firmware
//   usr/lib/firmware/brcm/brcmfmac4356A3-pcie.bin/.txt, BCM4356A3.hcd -> brcm\
//   usr/lib/firmware/nvidia/gm20b/{acr,gr,pmu}/*.bin(.zst) -> nvidia\gm20b\... (unpacked)
//
// The console's MAC address is not in the image (it differs per console).
// Only what this needs of ext4 is read: the superblock, group descriptors (32 or
// 64 bit), inodes, extent trees and linear directory blocks (hashed directories
// read the same way). Old-style block maps and inline data are not handled; the
// Switchroot images use extents.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using static SwitchCenter.Lang;

namespace SwitchPatcher
{
    static class SwitchrootImage
    {
        /// <summary>l4t.00 for a dropped or chosen path: the file itself, a part next to it, or a folder
        /// that has it (install\, switchroot\install\). Null when there is none.</summary>
        public static string FindFirstPart(string path)
        {
            if (File.Exists(path))
            {
                string name = Path.GetFileName(path);
                if (System.Text.RegularExpressions.Regex.IsMatch(name, @"^l4t\.\d\d$", System.Text.RegularExpressions.RegexOptions.IgnoreCase))
                {
                    string first = Path.Combine(Path.GetDirectoryName(path), "l4t.00");
                    return File.Exists(first) ? first : null;
                }
                return null;
            }
            if (!Directory.Exists(path)) return null;
            foreach (string sub in new[] { "", "install", @"switchroot\install" })
            {
                string f = Path.Combine(path, sub, "l4t.00");
                if (File.Exists(f)) return f;
            }
            return null;
        }

        /// <summary>Copies the firmware out of the image whose first part is l4t00 into outDir
        /// (emptied first). Returns the files written. Throws InvalidDataException when the parts
        /// are not a whole ext4 image.</summary>
        public static List<string> Extract(string l4t00, string outDir, Action<string> progress)
        {
            using var image = PartsStream.Open(l4t00);
            var fs = new Ext4(image);
            if (Directory.Exists(outDir)) Directory.Delete(outDir, true);
            Directory.CreateDirectory(outDir);
            var written = new List<string>();

            // usr-merged images (Ubuntu Noble) have /lib -> usr/lib; older ones a real /lib.
            uint? fw = fs.Lookup("usr/lib/firmware") ?? fs.Lookup("lib/firmware");
            if (fw == null) throw new InvalidDataException(T("このイメージには /lib/firmware がありません。", "This image has no /lib/firmware."));

            void Copy(string from, string to)
            {
                uint? ino = fs.Lookup(from, fw.Value);
                bool zst = false;
                if (ino == null) { ino = fs.Lookup(from + ".zst", fw.Value); zst = ino != null; }
                if (ino == null) return;
                byte[] data = fs.ReadFile(ino.Value);
                if (zst) data = Unzstd(data);
                string dest = Path.Combine(outDir, to);
                Directory.CreateDirectory(Path.GetDirectoryName(dest));
                File.WriteAllBytes(dest, data);
                written.Add(to);
                progress?.Invoke(to);
            }

            Copy("tegra21x_xusb_firmware", "tegra21x_xusb_firmware");
            Copy("brcm/brcmfmac4356A3-pcie.bin", @"brcm\brcmfmac4356A3-pcie.bin");
            Copy("brcm/brcmfmac4356A3-pcie.txt", @"brcm\brcmfmac4356A3-pcie.txt");
            Copy("brcm/BCM4356A3.hcd", @"brcm\BCM4356A3.hcd");
            foreach (string f in new[] {
                @"acr\bl.bin", @"acr\ucode_load.bin", @"pmu\desc.bin", @"pmu\image.bin", @"pmu\sig.bin",
                @"gr\fecs_bl.bin", @"gr\fecs_inst.bin", @"gr\fecs_data.bin", @"gr\fecs_sig.bin",
                @"gr\gpccs_inst.bin", @"gr\gpccs_data.bin", @"gr\sw_ctx.bin", @"gr\sw_nonctx.bin", @"gr\sw_bundle_init.bin" })
                Copy("nvidia/gm20b/" + f.Replace('\\', '/'), @"nvidia\gm20b\" + f);
            return written;
        }

        static byte[] Unzstd(byte[] data)
        {
            using var d = new ZstdSharp.Decompressor();
            return d.Unwrap(data).ToArray();
        }

        /// <summary>l4t.00, l4t.01, ... read as one stream.</summary>
        sealed class PartsStream : Stream
        {
            readonly List<FileStream> parts = new List<FileStream>();
            readonly List<long> starts = new List<long>();
            long length, position;

            public static PartsStream Open(string first)
            {
                var s = new PartsStream();
                string dir = Path.GetDirectoryName(first);
                for (int i = 0; i < 100; i++)
                {
                    string p = Path.Combine(dir, $"l4t.{i:00}");
                    if (!File.Exists(p)) break;
                    var f = new FileStream(p, FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 16, FileOptions.RandomAccess);
                    s.starts.Add(s.length);
                    s.parts.Add(f);
                    s.length += f.Length;
                }
                return s;
            }

            public override int Read(byte[] buffer, int offset, int count)
            {
                if (position >= length) return 0;
                int i = starts.FindLastIndex(st => st <= position);
                FileStream f = parts[i];
                f.Position = position - starts[i];
                int n = f.Read(buffer, offset, (int)Math.Min(count, f.Length - f.Position));
                position += n;
                return n;
            }

            public override bool CanRead => true;
            public override bool CanSeek => true;
            public override bool CanWrite => false;
            public override long Length => length;
            public override long Position { get => position; set => position = value; }
            public override long Seek(long offset, SeekOrigin origin) =>
                position = origin switch { SeekOrigin.Begin => offset, SeekOrigin.Current => position + offset, _ => length + offset };
            public override void Flush() { }
            public override void SetLength(long value) => throw new NotSupportedException();
            public override void Write(byte[] buffer, int offset, int count) => throw new NotSupportedException();
            protected override void Dispose(bool disposing) { if (disposing) foreach (var f in parts) f.Dispose(); base.Dispose(disposing); }
        }

        /// <summary>A read-only ext4 reader, just enough for files and directories with extents.</summary>
        sealed class Ext4
        {
            const uint RootInode = 2;
            const uint ExtentsFlag = 0x80000, InlineDataFlag = 0x10000000;
            readonly Stream s;
            readonly int blockSize, inodeSize, descSize;
            readonly uint inodesPerGroup;
            readonly long groupDescStart, imageBlocks;

            public Ext4(Stream stream)
            {
                s = stream;
                byte[] sb = ReadAt(1024, 1024);
                if (BitConverter.ToUInt16(sb, 0x38) != 0xEF53) throw new InvalidDataException(T("ext4 のイメージではありません。", "Not an ext4 image."));
                blockSize = 1024 << (int)BitConverter.ToUInt32(sb, 0x18);
                inodesPerGroup = BitConverter.ToUInt32(sb, 0x28);
                inodeSize = BitConverter.ToUInt16(sb, 0x58);
                uint incompat = BitConverter.ToUInt32(sb, 0x60);
                descSize = (incompat & 0x80) != 0 ? Math.Max(32, (int)BitConverter.ToUInt16(sb, 0xFE)) : 32;
                imageBlocks = BitConverter.ToUInt32(sb, 0x04) | ((incompat & 0x80) != 0 ? (long)BitConverter.ToUInt32(sb, 0x150) << 32 : 0);
                if (imageBlocks * blockSize > s.Length)
                    throw new InvalidDataException(T("インストールファイルが足りません（l4t.00、l4t.01… がすべてそろっていません）。",
                                                     "The install files are incomplete (not all of l4t.00, l4t.01, ... are there)."));
                groupDescStart = (BitConverter.ToUInt32(sb, 0x14) + 1L) * blockSize;     // the block after the superblock's
            }

            byte[] ReadAt(long offset, int count)
            {
                var b = new byte[count];
                s.Position = offset;
                int done = 0;
                while (done < count)
                {
                    int n = s.Read(b, done, count - done);
                    if (n <= 0) throw new EndOfStreamException();
                    done += n;
                }
                return b;
            }

            byte[] Inode(uint ino)
            {
                uint group = (ino - 1) / inodesPerGroup, index = (ino - 1) % inodesPerGroup;
                byte[] gd = ReadAt(groupDescStart + (long)group * descSize, descSize);
                long table = BitConverter.ToUInt32(gd, 0x08) | (descSize >= 64 ? (long)BitConverter.ToUInt32(gd, 0x28) << 32 : 0);
                return ReadAt(table * blockSize + (long)index * inodeSize, inodeSize);
            }

            public byte[] ReadFile(uint ino)
            {
                byte[] inode = Inode(ino);
                long size = BitConverter.ToUInt32(inode, 0x04) | (long)BitConverter.ToUInt32(inode, 0x6C) << 32;
                if (size > 64L << 20) throw new InvalidDataException("file too large");
                uint flags = BitConverter.ToUInt32(inode, 0x20);
                if ((flags & InlineDataFlag) != 0) throw new InvalidDataException("inline data is not supported");
                if ((flags & ExtentsFlag) == 0) throw new InvalidDataException("block-mapped files are not supported");
                var data = new byte[size];
                ReadExtents(inode.AsSpan(0x28, 60).ToArray(), data);
                return data;
            }

            void ReadExtents(byte[] node, byte[] data)
            {
                if (BitConverter.ToUInt16(node, 0) != 0xF30A) throw new InvalidDataException("bad extent header");
                int entries = BitConverter.ToUInt16(node, 2), depth = BitConverter.ToUInt16(node, 6);
                for (int i = 0; i < entries; i++)
                {
                    int e = 12 + i * 12;
                    if (depth > 0)
                    {
                        long child = BitConverter.ToUInt32(node, e + 4) | (long)BitConverter.ToUInt16(node, e + 8) << 32;
                        ReadExtents(ReadAt(child * blockSize, blockSize), data);
                        continue;
                    }
                    long logical = BitConverter.ToUInt32(node, e);
                    int len = BitConverter.ToUInt16(node, e + 4);
                    bool unwritten = len > 32768;                  // preallocated: reads as zeros
                    if (unwritten) len -= 32768;
                    long physical = BitConverter.ToUInt16(node, e + 6) * (1L << 32) | BitConverter.ToUInt32(node, e + 8);
                    long at = logical * blockSize;
                    if (at >= data.Length || unwritten) continue;
                    int count = (int)Math.Min((long)len * blockSize, data.Length - at);
                    byte[] chunk = ReadAt(physical * blockSize, count);
                    Buffer.BlockCopy(chunk, 0, data, (int)at, count);
                }
            }

            /// <summary>The inode of a path (slash separated, from dir), or null. Follows no links.</summary>
            public uint? Lookup(string path, uint dir = RootInode)
            {
                uint cur = dir;
                foreach (string part in path.Split('/', StringSplitOptions.RemoveEmptyEntries))
                {
                    uint? next = Find(cur, part);
                    if (next == null) return null;
                    cur = next.Value;
                }
                return cur;
            }

            uint? Find(uint dirInode, string name)
            {
                byte[] inode = Inode(dirInode);
                if ((BitConverter.ToUInt16(inode, 0) & 0xF000) != 0x4000) return null;     // not a directory
                byte[] dir = ReadFile(dirInode);
                byte[] want = Encoding.UTF8.GetBytes(name);
                for (int block = 0; block < dir.Length; block += blockSize)
                {
                    int p = block;
                    while (p + 8 <= block + blockSize)
                    {
                        uint ino = BitConverter.ToUInt32(dir, p);
                        int recLen = BitConverter.ToUInt16(dir, p + 4);
                        int nameLen = dir[p + 6];
                        if (recLen < 8) break;
                        if (ino != 0 && nameLen == want.Length && dir.AsSpan(p + 8, nameLen).SequenceEqual(want)) return ino;
                        p += recLen;
                    }
                }
                return null;
            }
        }
    }
}
