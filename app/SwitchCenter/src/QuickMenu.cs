// Quick menu (0.17.0): a panel over the running app, opened by holding
// HOME on a controller (XInput, e.g. the Joy-Cons through switchjoy.sys) or from
// the notification-area menu. It never takes the focus, so the app below keeps
// running. While it is open only the menu gets the input of the Joy-Cons
// (switchjoy 0.6.0, PadHold). Other controllers still reach that app: XInput
// has no way to hide them.
using System;
using System.Runtime.InteropServices;
using System.Windows.Forms;
using Microsoft.Win32.SafeHandles;

namespace SwitchCenter
{
    /// <summary>XInput state including HOME (ordinal 100 of xinput1_4.dll; the named call leaves HOME out).</summary>
    static class Pad
    {
        [StructLayout(LayoutKind.Sequential)]
        struct State
        {
            public uint Packet;
            public ushort Buttons;
            public byte Lt, Rt;
            public short Lx, Ly, Rx, Ry;
            public uint Reserved;
        }

        [DllImport("xinput1_4.dll", EntryPoint = "#100")]
        static extern uint GetStateEx(uint user, out State state);

        public const int Up = 1, Down = 2, Left = 4, Right = 8, Guide = 0x0400, ButtonBottom = 0x1000, ButtonRight = 0x2000;
        const int StickLimit = 18000;

        static readonly bool[] present = new bool[4];
        /// <summary>The sticks at the last Read (-32768..32767, up is positive).</summary>
        public static int Lx, Ly, Rx, Ry;
        static int nextScan;
        static bool unavailable;

        /// <summary>The buttons of all controllers together; the left stick counts as the direction buttons.</summary>
        public static int Read()
        {
            if (unavailable) return 0;
            // Asking for an empty slot is slow: look for new controllers every 2 s only.
            bool scan = unchecked(Environment.TickCount - nextScan) >= 0;
            if (scan) nextScan = unchecked(Environment.TickCount + 2000);
            int buttons = 0;
            Lx = Ly = Rx = Ry = 0;
            try
            {
                for (uint i = 0; i < 4; i++)
                {
                    if (!present[i] && !scan) continue;
                    present[i] = GetStateEx(i, out State s) == 0;
                    if (!present[i]) continue;
                    buttons |= s.Buttons;
                    if (Math.Abs((int)s.Lx) + Math.Abs((int)s.Ly) > Math.Abs(Lx) + Math.Abs(Ly)) { Lx = s.Lx; Ly = s.Ly; }
                    if (Math.Abs((int)s.Rx) + Math.Abs((int)s.Ry) > Math.Abs(Rx) + Math.Abs(Ry)) { Rx = s.Rx; Ry = s.Ry; }
                    if (s.Ly > StickLimit) buttons |= Up;
                    if (s.Ly < -StickLimit) buttons |= Down;
                    if (s.Lx < -StickLimit) buttons |= Left;
                    if (s.Lx > StickLimit) buttons |= Right;
                }
            }
            catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException) { unavailable = true; }
            return buttons;
        }

        /// <summary>Joy-Cons: the right button is A (decide) and the bottom one B (back), the other way round from an Xbox pad.</summary>
        public static bool NintendoLayout => AnyJoyCon("L") != null || AnyJoyCon("R") != null;

        /// <summary>Battery of a Joy-Con on the rail in percent (steps of 25), or null if it is not connected.</summary>
        public static int? JoyCon(string side) => Battery(side + "_Connected", side + "_Battery");

        /// <summary>The same for one that is part of the gamepad wirelessly (switchjoy 0.5.0).</summary>
        public static int? WirelessJoyCon(string side) => Battery(side + "_AirConnected", side + "_AirBattery");

        public static int? AnyJoyCon(string side) => JoyCon(side) ?? WirelessJoyCon(side);

        static int? Battery(string connected, string level) =>
            DriverTrace.Get("switchjoy", connected) is int c && c != 0
                ? Math.Clamp((DriverTrace.Get("switchjoy", level) ?? 0) >> 1, 0, 4) * 25 : null;
    }

    /// <summary>
    /// Keeps the input of the Joy-Cons for this process while the quick menu is open: switchjoy 0.6.0 tells every
    /// other program that nothing is pressed. Closing the handle ends it, so it also ends when this process dies.
    /// An older driver refuses the request and all stays as it was.
    /// </summary>
    static class PadHold
    {
        static readonly Guid Feed = new Guid("5C0E3A52-7F0B-4C5E-9A41-5B2D574A4F59");
        const uint HoldCode = 0x0022A404;

        [DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode, EntryPoint = "CM_Get_Device_Interface_ListW")]
        static extern uint InterfaceList(in Guid id, string device, [Out] char[] list, uint length, uint flags);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, EntryPoint = "CreateFileW", SetLastError = true)]
        static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);

        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        static extern bool DeviceIoControl(SafeFileHandle device, uint code, IntPtr input, uint inputSize, IntPtr output, uint outputSize, out uint returned, IntPtr overlapped);

        static SafeFileHandle handle;

        public static void Set(bool on)
        {
            handle?.Dispose();
            handle = null;
            if (!on) return;
            var list = new char[512];
            if (InterfaceList(Feed, null, list, (uint)list.Length, 0) != 0) return;     // 0: present devices, CR_SUCCESS
            string path = new string(list, 0, Math.Max(0, Array.IndexOf(list, '\0')));
            if (path == "") return;
            SafeFileHandle h = CreateFile(path, 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);   // read + write, shared, existing
            if (!h.IsInvalid && DeviceIoControl(h, HoldCode, IntPtr.Zero, 0, IntPtr.Zero, 0, out _, IntPtr.Zero)) handle = h;
            else h.Dispose();
        }
    }

    /// <summary>Master volume of the default playback device.</summary>
    static class Volume
    {
        [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")]
        class Enumerator { }

        [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IMMDeviceEnumerator
        {
            void EnumAudioEndpoints(int flow, int mask, out IntPtr devices);
            void GetDefaultAudioEndpoint(int flow, int role, out IMMDevice device);
        }

        [ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IMMDevice
        {
            void Activate(ref Guid id, int context, IntPtr parameters, [MarshalAs(UnmanagedType.IUnknown)] out object result);
        }

        [ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IAudioEndpointVolume
        {
            void RegisterControlChangeNotify(IntPtr notify);
            void UnregisterControlChangeNotify(IntPtr notify);
            void GetChannelCount(out uint count);
            void SetMasterVolumeLevel(float db, IntPtr context);
            void SetMasterVolumeLevelScalar(float level, IntPtr context);
            void GetMasterVolumeLevel(out float db);
            void GetMasterVolumeLevelScalar(out float level);
            void SetChannelVolumeLevel(uint channel, float db, IntPtr context);
            void SetChannelVolumeLevelScalar(uint channel, float level, IntPtr context);
            void GetChannelVolumeLevel(uint channel, out float db);
            void GetChannelVolumeLevelScalar(uint channel, out float level);
            void SetMute([MarshalAs(UnmanagedType.Bool)] bool mute, IntPtr context);
            void GetMute([MarshalAs(UnmanagedType.Bool)] out bool mute);
        }

        // Opened for each use: the default device changes when a TV is plugged in.
        static T Use<T>(Func<IAudioEndpointVolume, T> action, T failed)
        {
            object enumerator = null, volume = null;
            IMMDevice device = null;
            try
            {
                enumerator = new Enumerator();
                ((IMMDeviceEnumerator)enumerator).GetDefaultAudioEndpoint(0, 1, out device);
                Guid id = typeof(IAudioEndpointVolume).GUID;
                device.Activate(ref id, 23, IntPtr.Zero, out volume);
                return action((IAudioEndpointVolume)volume);
            }
            catch (Exception e) when (e is COMException or InvalidCastException) { return failed; }      // no playback device
            finally
            {
                if (volume != null) Marshal.ReleaseComObject(volume);
                if (device != null) Marshal.ReleaseComObject(device);
                if (enumerator != null) Marshal.ReleaseComObject(enumerator);
            }
        }

        /// <summary>0..100, 0 when muted, null without a playback device.</summary>
        public static int? Get() => Use<int?>(v =>
        {
            v.GetMute(out bool mute);
            v.GetMasterVolumeLevelScalar(out float level);
            return mute ? 0 : (int)Math.Round(level * 100);
        }, null);

        public static bool Set(int percent) => Use(v =>
        {
            v.SetMasterVolumeLevelScalar(percent / 100f, IntPtr.Zero);
            v.SetMute(percent == 0, IntPtr.Zero);
            return true;
        }, false);
    }

    /// <summary>Watches HOME and passes the controller to the open menu.</summary>
    /// <summary>Mouse mode: the left stick moves the pointer, A clicks, B right-clicks, the right stick scrolls.
    /// Windows of programs running as administrator do not take these clicks.</summary>
    static class PadMouse
    {
        [StructLayout(LayoutKind.Sequential)]
        struct Input
        {
            public int Type;
            public int Pad0;                                    // the union is 8-byte aligned on 64-bit
            public int Dx, Dy, Data, Flags, Time;
            public IntPtr Extra;                                // 40 bytes in all, as Windows checks
        }

        [DllImport("user32.dll")]
        static extern uint SendInput(uint count, Input[] inputs, int size);

        const int Move = 1, LeftDown = 2, LeftUp = 4, RightDown = 8, RightUp = 0x10, Wheel = 0x800, HWheel = 0x1000;
        const int Dead = 7000;
        static float restX, restY, restWheel;

        static void Send(int flags, int dx = 0, int dy = 0, int data = 0) =>
            SendInput(1, new[] { new Input { Type = 0, Dx = dx, Dy = dy, Data = data, Flags = flags } }, Marshal.SizeOf<Input>());

        /// <summary>Speed: max per second at full tilt, slow near the centre.</summary>
        static float Speed(int v, float max)
        {
            int a = Math.Abs(v);
            if (a < Dead) return 0;
            float t = (a - Dead) / (32767f - Dead);
            return Math.Sign(v) * t * t * max;
        }

        public static void Tick(int ms, int pressed, int released, bool nintendo)
        {
            int full = QuickMenuItems.MousePixels[QuickMenuItems.PointerSpeed - 1];
            restX += Speed(Pad.Lx, full) * ms / 1000;
            restY -= Speed(Pad.Ly, full) * ms / 1000;
            int dx = (int)restX, dy = (int)restY;
            restX -= dx; restY -= dy;
            if (dx != 0 || dy != 0) Send(Move, dx, dy);
            restWheel += Speed(Pad.Ry, QuickMenuItems.ScrollUnits[QuickMenuItems.ScrollSpeed - 1]) * ms / 1000;
            int wheel = (int)restWheel;
            restWheel -= wheel;
            if (wheel != 0) Send(Wheel, data: wheel);
            int left = nintendo ? Pad.ButtonRight : Pad.ButtonBottom, right = nintendo ? Pad.ButtonBottom : Pad.ButtonRight;
            if ((pressed & left) != 0) Send(LeftDown);
            if ((released & left) != 0) Send(LeftUp);
            if ((pressed & right) != 0) Send(RightDown);
            if ((released & right) != 0) Send(RightUp);
        }
    }

    sealed class QuickMenuInput : IDisposable
    {
        const int HoldMs = 700, RepeatDelay = 400, RepeatMs = 100;
        const int Directions = Pad.Up | Pad.Down | Pad.Left | Pad.Right;

        readonly QuickMenu menu;
        readonly Timer timer = new Timer { Interval = 100 };
        int last, homeSince, repeatAt;
        bool homeUsed, wasMouse, nintendo;
        int lastMouse;

        public QuickMenuInput(QuickMenu menu)
        {
            this.menu = menu;
            menu.VisibleChanged += (_, _) => PadHold.Set(menu.Visible);
            timer.Tick += (_, _) => Tick();
            timer.Start();
        }

        void Tick()
        {
            bool open = menu.Visible;
            bool mouse = !open && QuickMenuItems.MouseMode;
            int wanted = open ? 30 : mouse ? 15 : 100;
            if (timer.Interval != wanted) timer.Interval = wanted;
            if (!open && !mouse && !QuickMenuItems.HoldHome) { last = 0; return; }
            int now = Environment.TickCount, buttons = Pad.Read(), pressed = buttons & ~last;
            if (mouse)
            {
                if (!wasMouse) { nintendo = Pad.NintendoLayout; lastMouse = now; }
                PadMouse.Tick(Math.Clamp(unchecked(now - lastMouse), 1, 100), pressed, last & ~buttons, nintendo);
                lastMouse = now;
            }
            else if (wasMouse) PadMouse.Tick(1, 0, last, nintendo);     // let go of buttons still down
            wasMouse = mouse;
            if ((buttons & Directions & ~last) != 0) repeatAt = unchecked(now + RepeatDelay);
            else if ((buttons & Directions) != 0 && unchecked(now - repeatAt) >= 0)
            {
                pressed |= buttons & Directions;
                repeatAt = unchecked(now + RepeatMs);
            }
            last = buttons;
            if ((buttons & Pad.Guide) == 0) homeUsed = false;
            else if ((pressed & Pad.Guide) != 0)
            {
                homeSince = now;
                if (open) { homeUsed = true; menu.CloseMenu(); return; }
            }
            else if (!open && !homeUsed && QuickMenuItems.HoldHome && unchecked(now - homeSince) >= HoldMs)
            {
                homeUsed = true;
                menu.Open();
                return;
            }
            if (open && (pressed & ~Pad.Guide) != 0) menu.PadInput(pressed);
        }

        public void Dispose() { timer.Dispose(); PadHold.Set(false); }
    }
}
