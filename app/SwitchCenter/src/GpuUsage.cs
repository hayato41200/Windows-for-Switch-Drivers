// GPU usage (0.16.0): switchgpu 0.23.14 counts how long the graphics and copy engines were
// busy (drivers\SwitchGpu\src\swgpu-uapi.h, SWGPU_IOCTL_H3_USAGE). Reading it only copies
// the driver's counters: a GPU that is resting stays powered off.
// Task Manager cannot show this: its GPU page needs a WDDM 2.0 driver.
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    static class GpuUsage
    {
        const uint UsageCode = 0x0022E070;
        const int UsageBytes = 64, MinDriver = 0x170E;      // 0.23.14
        static Guid interfaceGuid = new Guid("2cc9cb4d-6412-4f31-a781-5d781e094b63");

        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
        static extern int CM_Get_Device_Interface_List_SizeW(out uint length, ref Guid guid, string deviceId, uint flags);
        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)]
        static extern int CM_Get_Device_Interface_ListW(ref Guid guid, string deviceId, [Out] char[] buffer, uint length, uint flags);

        static string path;
        static ulong lastBusy, lastSampled;

        /// <summary>The GPU is in use and its driver reports usage (read at the last Sample).</summary>
        public static bool Available { get; private set; }
        /// <summary>Busy time since the previous Sample, in percent. null when it cannot be read.</summary>
        public static int? Percent { get; private set; }
        /// <summary>false: the driver powered the idle GPU off.</summary>
        public static bool Running { get; private set; }
        public static int Khz { get; private set; }

        public static string ClockText => !Available ? "—" : !Running ? T("休止中", "Resting") : Khz > 0 ? $"{Khz / 1000.0:0} MHz" : "—";

        /// <summary>Called by the tray every 2 s.</summary>
        public static void Sample()
        {
            // An older driver would pass the unknown request on to a queue that wakes the GPU: do not ask it.
            if (DriverTrace.Get("switchgpu", "AutoResident") != 1 || (DriverTrace.Get("switchgpu", "Version") ?? 0) < MinDriver) { Clear(); return; }
            try
            {
                path ??= FindInterface();
                if (path == null) { Clear(); return; }
                byte[] b = Native.Ioctl(path, UsageCode, null, UsageBytes);
                int last = Native.I32(b, 3);
                ulong busy = BitConverter.ToUInt64(b, 16), sampled = BitConverter.ToUInt64(b, 24);
                Percent = Compute(busy, sampled, last);
                lastBusy = busy;
                lastSampled = sampled;
                Running = Native.I32(b, 2) != 0;
                Khz = Native.I32(b, 8);
                Available = true;
            }
            catch (Win32Exception) { path = null; Clear(); }     // the driver is restarting or being replaced
        }

        static int? Compute(ulong busy, ulong sampled, int last)
        {
            if (sampled == 0) return null;                          // nothing measured yet
            if (lastSampled == 0 || sampled <= lastSampled || busy < lastBusy) return Math.Clamp(last, 0, 100);
            return (int)Math.Clamp(((busy - lastBusy) * 100 + (sampled - lastSampled) / 2) / (sampled - lastSampled), 0UL, 100UL);
        }

        static void Clear()
        {
            Available = Running = false;
            Percent = null;
            Khz = 0;
            lastBusy = lastSampled = 0;
        }

        static string FindInterface()
        {
            if (CM_Get_Device_Interface_List_SizeW(out uint length, ref interfaceGuid, null, 0) != 0 || length <= 1) return null;
            var buffer = new char[length];
            if (CM_Get_Device_Interface_ListW(ref interfaceGuid, null, buffer, length, 0) != 0) return null;
            int end = Array.IndexOf(buffer, '\0');
            return end > 0 ? new string(buffer, 0, end) : null;
        }
    }
}
