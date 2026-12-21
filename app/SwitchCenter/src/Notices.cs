// Notices at the top centre of the screen (0.18.0): a Joy-Con put on the rail, its registration with
// Bluetooth (switchjoysvc.exe does it, HKLM\SOFTWARE\SwitchWOA\JoyCon tells), and Bluetooth devices that
// connect or go away. The window never takes the focus, so a game keeps running below it.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Principal;
using System.Threading.Tasks;
using System.Windows.Forms;
using Microsoft.Win32;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    sealed class Notice
    {
        public string Tag, Glyph, Title, Text;
        public int Side = -1;               // 0, 1: the picture of that Joy-Con in its own color, with the glyph as a badge
        public bool Busy, Warning;          // Busy: stays until a notice with the same tag follows
    }

    /// <summary>One dark strip that slides in from the top; notices wait for their turn.</summary>
    sealed class NoticeForm : Form
    {
        const int SlideSteps = 10, ShowMs = 3500, BusyMs = 90000;
        static readonly Color Back = Color.FromArgb(32, 32, 32), Text2 = Color.FromArgb(190, 190, 190),
                              Accent = Color.FromArgb(76, 194, 255), Warn = Color.FromArgb(255, 170, 68);

        readonly List<Notice> waiting = new List<Notice>();
        readonly Timer tick = new Timer { Interval = 15 };
        Notice current;
        int step, shownAt;
        bool leaving;
        float k = 1f;
        Rectangle area;
        Font titleFont, textFont, iconFont;

        /// <summary>The lower edge of a window that is at the top already (the quick menu), or 0.</summary>
        public Func<int> Below { get; set; }

        public NoticeForm()
        {
            FormBorderStyle = FormBorderStyle.None;
            ShowInTaskbar = false;
            StartPosition = FormStartPosition.Manual;
            AutoScaleMode = AutoScaleMode.None;
            BackColor = Back;
            Text = "Switch notice";
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer, true);
            tick.Tick += (_, _) => Advance();
            MouseDown += (_, _) => leaving = true;
        }

        [DllImport("user32.dll")]
        static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")]
        static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int cx, int cy, uint flags);

        protected override bool ShowWithoutActivation => true;

        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams p = base.CreateParams;
                p.ExStyle |= 0x08000000 | 0x00000080 | 0x00000008;      // no activate, tool window, topmost
                return p;
            }
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg == 0x21) { m.Result = (IntPtr)3; return; }        // WM_MOUSEACTIVATE: MA_NOACTIVATE
            base.WndProc(ref m);
        }

        public void Post(Notice n)
        {
            waiting.RemoveAll(w => w.Tag == n.Tag);
            if (current != null && current.Tag == n.Tag && !leaving)
            {
                current = n;                    // the same matter goes on: changed in place
                shownAt = Environment.TickCount;
                Place();
                Invalidate();
                return;
            }
            waiting.Add(n);
            if (current == null) Next();
        }

        void Next()
        {
            if (waiting.Count == 0) { current = null; tick.Stop(); Hide(); return; }
            current = waiting[0];
            waiting.RemoveAt(0);
            step = 0;
            leaving = false;
            area = Screen.FromHandle(GetForegroundWindow()).WorkingArea;
            Place();
            Show();
            SetWindowPos(Handle, (IntPtr)(-1), 0, 0, 0, 0, 0x0013);     // to the front: no move, size, activate
            Invalidate();
            tick.Interval = 15;
            tick.Start();
        }

        void Advance()
        {
            if (leaving)
            {
                tick.Interval = 15;
                if (--step <= 0) { Next(); return; }
            }
            else if (step < SlideSteps)
            {
                if (++step == SlideSteps) { shownAt = Environment.TickCount; tick.Interval = 100; }
            }
            else
            {
                int age = unchecked(Environment.TickCount - shownAt);
                if (age > (current.Busy ? BusyMs : ShowMs) || (waiting.Count > 0 && !current.Busy && age > 1500)) leaving = true;
                return;
            }
            Top = SlideTop();
        }

        int SlideTop()
        {
            float left = 1f - step / (float)SlideSteps;
            int top = Math.Max(area.Y, Below?.Invoke() ?? 0) + (int)(10 * k);
            return top - (int)((Height + top - area.Y) * left * left);
        }

        void Place()
        {
            float scale = Math.Min(Theme.K, area.Width / 460f);
            if (scale != k || titleFont == null)
            {
                k = scale;
                DisposeFonts();
                titleFont = new Font("Yu Gothic UI", 17 * k, FontStyle.Bold, GraphicsUnit.Pixel);
                textFont = new Font("Yu Gothic UI", 14 * k, FontStyle.Regular, GraphicsUnit.Pixel);
                iconFont = new Font(Theme.IconFamily ?? "Segoe UI", 24 * k, FontStyle.Regular, GraphicsUnit.Pixel);
            }
            float text;
            using (Graphics g = CreateGraphics())
                text = Math.Max(g.MeasureString(current.Title, titleFont).Width, g.MeasureString(current.Text ?? "", textFont).Width);
            Size = new Size((int)Math.Clamp(text + 84 * k, 260 * k, area.Width - 20 * k), (int)(64 * k));
            Location = new Point(area.X + (area.Width - Width) / 2, SlideTop());
            using GraphicsPath path = Theme.Round(new RectangleF(0, 0, Width, Height), 14 * k);
            Region old = Region;
            Region = new Region(path);
            old?.Dispose();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            if (current == null) return;
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
            using var mark = new SolidBrush(current.Warning ? Warn : Accent);
            using var second = new SolidBrush(Text2);
            using var centre = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center };
            using var line = new StringFormat { Trimming = StringTrimming.EllipsisCharacter, FormatFlags = StringFormatFlags.NoWrap, LineAlignment = StringAlignment.Center };
            if (current.Side >= 0)
            {
                JoyConPicture.Draw(g, current.Side, new RectangleF(16 * k, 8 * k, 28 * k, Height - 16 * k));
                if (current.Glyph != null && Theme.IconFamily != null)
                {
                    var badge = new RectangleF(34 * k, Height - 27 * k, 20 * k, 20 * k);
                    using var ring = new SolidBrush(Back);
                    using var small = new Font(Theme.IconFamily, 11 * k, FontStyle.Regular, GraphicsUnit.Pixel);
                    g.FillEllipse(ring, RectangleF.Inflate(badge, 2 * k, 2 * k));
                    g.FillEllipse(mark, badge);
                    g.DrawString(current.Glyph, small, ring, new RectangleF(badge.X, badge.Y + k, badge.Width, badge.Height), centre);
                }
            }
            else if (Theme.IconFamily != null) g.DrawString(current.Glyph, iconFont, mark, new RectangleF(10 * k, 0, 46 * k, Height), centre);
            bool two = !string.IsNullOrEmpty(current.Text);
            float width = Width - 74 * k;
            g.DrawString(current.Title, titleFont, Brushes.White, new RectangleF(60 * k, two ? 8 * k : 0, width, two ? 25 * k : Height), line);
            if (two) g.DrawString(current.Text, textFont, second, new RectangleF(60 * k, 33 * k, width, 22 * k), line);
        }

        void DisposeFonts() { titleFont?.Dispose(); textFont?.Dispose(); iconFont?.Dispose(); }

        protected override void Dispose(bool disposing)
        {
            if (disposing) { tick.Dispose(); DisposeFonts(); }
            base.Dispose(disposing);
        }
    }

    /// <summary>A small Joy-Con, drawn in the colors that the real one reports (switchjoy 0.4.2).</summary>
    static class JoyConPicture
    {
        static Color Read(int side, string name, Color other)
        {
            int? v = DriverTrace.Get("switchjoy", (side == 0 ? "L" : "R") + "_Color" + name);
            return v is int c && c != 0xFFFFFF ? Color.FromArgb(255, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF) : other;
        }

        public static void Draw(Graphics g, int side, RectangleF r) =>
            Draw(g, side, r, Read(side, "Body", Color.FromArgb(130, 130, 130)), Read(side, "Buttons", Color.FromArgb(15, 15, 15)));

        public static void Draw(Graphics g, int side, RectangleF r, Color body, Color buttons)
        {
            bool left = side == 0;
            float w = r.Height * 0.42f, h = r.Height, x0 = r.X + (r.Width - w) / 2, u = w / 20f;    // 20 x 48 units
            float X(float x) => x0 + (left ? x : 20 - x) * u;       // drawn as the left one; the right one is its mirror
            float Y(float y) => r.Y + y * h / 48f;
            void Dot(Brush b, float x, float y, float radius) => g.FillEllipse(b, X(x) - radius * u, Y(y) - radius * u, 2 * radius * u, 2 * radius * u);
            using var path = new GraphicsPath();
            float d = 18 * u;                                       // the outer side is round, the rail side straight
            if (left)
            {
                path.AddArc(x0, r.Y, d, d, 180, 90);
                path.AddLine(x0 + w, r.Y, x0 + w, r.Y + h);
                path.AddArc(x0, r.Y + h - d, d, d, 90, 90);
            }
            else
            {
                path.AddArc(x0 + w - d, r.Y, d, d, 270, 90);
                path.AddArc(x0 + w - d, r.Y + h - d, d, d, 0, 90);
                path.AddLine(x0, r.Y + h, x0, r.Y);
            }
            path.CloseFigure();
            using var fill = new SolidBrush(body);
            using var dark = new SolidBrush(buttons);
            using var edge = new Pen(Color.FromArgb(body.GetBrightness() < 0.35f ? 170 : 70, 255, 255, 255), Math.Max(1f, u * 0.9f));
            using var sign = new Pen(buttons, 1.7f * u);
            g.FillPath(fill, path);
            g.DrawPath(edge, path);
            float stick = left ? 15 : 28, four = left ? 28.5f : 14.5f;
            Dot(dark, 9.5f, stick, 4.4f);
            foreach (var (dx, dy) in new[] { (0f, -4f), (0f, 4f), (-4f, 0f), (4f, 0f) }) Dot(dark, 9.5f + dx, four + dy * 48f * u / h, 1.8f);
            g.DrawLine(sign, X(13.5f), Y(5.5f), X(17.5f), Y(5.5f));                                  // minus, plus
            if (!left) g.DrawLine(sign, X(15.5f), Y(5.5f) - 2 * u, X(15.5f), Y(5.5f) + 2 * u);
        }
    }

    /// <summary>One Joy-Con on the Controllers page: its picture and how it is connected now.</summary>
    class JoyConRow : Control
    {
        readonly int side;
        string state = "";
        int color;

        public JoyConRow(int side)
        {
            this.side = side;
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            Height = Theme.Px(58);
        }

        public void RefreshState()
        {
            string s = side == 0 ? "L" : "R";
            bool wireless = ((DriverTrace.Get("switchjoy", "Wireless") ?? 0) & (1 << side)) != 0;
            string now = Pad.JoyCon(s) is int battery ? T("本体に接続・電池 ", "On the console, battery ") + battery + "%"
                       : Pad.WirelessJoyCon(s) is int air ? T("ワイヤレスで接続・電池 ", "Wireless, battery ") + air + "%"
                       : wireless ? T("ワイヤレスで接続", "Connected wirelessly") : T("つながっていません", "Not connected");
            int c = DriverTrace.Get("switchjoy", s + "_ColorBody") ?? -1;
            if (now == state && c == color) return;
            state = now;
            color = c;
            Invalidate();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            JoyConPicture.Draw(g, side, new RectangleF(Theme.Px(4), Theme.Px(4), Theme.Px(30), Height - 2 * Theme.Px(4)));
            int x = Theme.Px(48), h = Theme.BodyBold.Height + 2, y = (Height - 2 * h) / 2;
            const TextFormatFlags flags = TextFormatFlags.Left | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix;
            TextRenderer.DrawText(g, side == 0 ? "Joy-Con (L)" : "Joy-Con (R)", Theme.BodyBold, new Rectangle(x, y, Width - x, h), Theme.Text, flags);
            TextRenderer.DrawText(g, state, Theme.Body, new Rectangle(x, y + h, Width - x, h), Theme.TextSecondary, flags);
        }
    }

    /// <summary>Registration of a Joy-Con that is put on the rail (switchjoy 0.4.0 and its service).</summary>
    static class JoyCons
    {
        const string DriverKey = @"SYSTEM\CurrentControlSet\Services\switchjoy\Parameters";
        public const string StateKey = @"SOFTWARE\SwitchWOA\JoyCon";
        const string SettingsKey = @"Software\SwitchWOA\SwitchCenter";

        public static bool Available
        {
            get
            {
                using RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\switchjoysvc");
                return k != null;
            }
        }

        public static bool AutoPair => DriverTrace.Get("switchjoy", "AutoPair") is not int v || v != 0;

        static bool? show;
        /// <summary>Notices at the top of the screen (HKCU ShowNotices, default on).</summary>
        public static bool ShowNotices
        {
            get
            {
                if (show == null)
                {
                    using RegistryKey k = Registry.CurrentUser.OpenSubKey(SettingsKey);
                    show = k?.GetValue("ShowNotices") is not int v || v != 0;
                }
                return show.Value;
            }
            set
            {
                show = value;
                using RegistryKey k = Registry.CurrentUser.CreateSubKey(SettingsKey);
                k.SetValue("ShowNotices", value ? 1 : 0);
            }
        }

        /// <summary>null = the user said no to UAC.</summary>
        public static async Task<int?> RunElevatedAsync(bool on)
        {
            Process p;
            try { p = Process.Start(new ProcessStartInfo(Environment.ProcessPath, on ? "--joycon-auto on" : "--joycon-auto off") { UseShellExecute = true, Verb = "runas" }); }
            catch (System.ComponentModel.Win32Exception e) when (e.NativeErrorCode == 1223) { return null; }
            using (p)
            {
                await p.WaitForExitAsync();
                return p.ExitCode;
            }
        }

        /// <summary>The elevated part.</summary>
        public static int Apply(bool on)
        {
            try
            {
                if (!new WindowsPrincipal(WindowsIdentity.GetCurrent()).IsInRole(WindowsBuiltInRole.Administrator)) return 1;
                using RegistryKey k = Registry.LocalMachine.OpenSubKey(DriverKey, true);
                if (k == null) return 1;
                k.SetValue("AutoPair", on ? 1 : 0, RegistryValueKind.DWord);
                return 0;
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException || e is System.Security.SecurityException) { return 1; }
        }
    }

    /// <summary>Looks once a second for something to tell.</summary>
    sealed class NoticeWatch : IDisposable
    {
        const string Blue = "\uE702";
        const int OnRail = 3;                               // looks in a row before it counts

        readonly NoticeForm form;
        readonly Timer timer = new Timer { Interval = 1000 };
        readonly int[] on = new int[2], off = { 99, 99 };
        readonly bool[] rail = new bool[2];
        Dictionary<ulong, string> linked;                   // connected Bluetooth devices, null = not looked yet
        readonly Dictionary<ulong, (string Name, int Since)> gone = new Dictionary<ulong, (string, int)>();
        int? seq;
        int quiet;                                          // looks without Bluetooth notices: the radio restarts
        bool looking, first = true, disposed;

        public NoticeWatch(NoticeForm form)
        {
            this.form = form;
            timer.Tick += async (_, _) => await Look();
            timer.Start();
        }

        /// <summary>On the rail, even when it does not answer just now.</summary>
        static bool Attached(int side) => DriverTrace.Get("switchjoy", (side == 0 ? "L" : "R") + "_Detected") is int v && v != 0;

        static string Name(int side) => side == 0 ? "Joy-Con (L)" : "Joy-Con (R)";

        void Tell(string tag, string glyph, string title, string text, bool busy = false, bool warning = false, int side = -1)
        {
            if (JoyCons.ShowNotices) form.Post(new Notice { Tag = tag, Glyph = glyph, Title = title, Text = text, Busy = busy, Warning = warning, Side = side });
        }

        async Task Look()
        {
            if (looking) return;
            looking = true;
            try
            {
                Rails();
                Registration();
                Dictionary<ulong, string> now = await Task.Run(Bluetooth.Connected);
                if (!disposed) Links(now);
            }
            finally { looking = false; first = false; }
        }

        void Rails()
        {
            for (int i = 0; i < 2; i++)
            {
                int? battery = Pad.JoyCon(i == 0 ? "L" : "R");
                bool there = battery != null;
                if (first) { rail[i] = there || Attached(i); continue; }
                if (there) on[i]++; else on[i] = 0;
                if (there || Attached(i)) off[i] = 0; else off[i]++;      // silent for a moment is not taken off
                if (!rail[i] && on[i] >= 2)
                {
                    rail[i] = true;
                    Tell("joy" + i, null, Name(i), T("本体に接続", "Attached") + (battery > 0 ? T($"・電池 {battery}%", $" - battery {battery}%") : ""), side: i);
                }
                else if (rail[i] && off[i] >= OnRail) rail[i] = false;
            }
        }

        void Registration()
        {
            using RegistryKey k = Registry.LocalMachine.OpenSubKey(JoyCons.StateKey);
            if (k == null) return;
            if (k.GetValue("Busy") is int b && b != 0) quiet = 20;
            int now = k.GetValue("Seq") is int s ? s : 0;
            for (int n = Math.Max(seq ?? now, now - 8); n < now; n++)
            {
                if (k.GetValue("Event" + (n & 7)) is not int e) continue;
                int side = (e >> 8) & 1;
                switch (e & 0xFF)
                {
                    case 1:
                        Tell("joy" + side, Blue, Name(side), T("ペアリング中… 外さないでください", "Pairing... leave it attached"), busy: true, side: side);
                        break;
                    case 2:
                        Tell("joy" + side, Blue, Name(side), T("ペアリング完了・ワイヤレスで使えます", "Paired - ready for wireless use"), side: side);
                        break;
                    case 3:
                        Tell("joy" + side, "\uE783", Name(side), T("ペアリング失敗・つけ直してください", "Pairing failed - attach it again"), warning: true, side: side);
                        break;
                }
            }
            seq = now;
        }

        void Links(Dictionary<ulong, string> now)
        {
            if (quiet > 0) quiet--;
            if (linked == null || now == null) { linked = now ?? linked; return; }
            foreach (var d in now)
            {
                if (linked.ContainsKey(d.Key)) continue;
                bool back = gone.Remove(d.Key);
                if (quiet > 0 && !IsJoyCon(d.Value) || back) continue;
                if (SideOf(d.Value) >= 0 && Attached(SideOf(d.Value))) continue;       // on its way to the rail
                Tell("bt" + d.Key, Blue, d.Value, T("ワイヤレスで接続", "Connected wirelessly"), side: SideOf(d.Value));
            }
            foreach (var d in linked)
                if (!now.ContainsKey(d.Key) && quiet == 0) gone[d.Key] = (d.Value, 0);
            foreach (ulong key in gone.Keys.ToArray())
            {
                var (name, since) = gone[key];
                // on the rail its wireless side is off: that is not worth a word
                if (quiet > 0 || (SideOf(name) >= 0 && Attached(SideOf(name)))) { gone.Remove(key); continue; }
                if (since < 6) { gone[key] = (name, since + 1); continue; }
                gone.Remove(key);
                Tell("bt" + key, SideOf(name) >= 0 ? null : Blue, name, T("切断", "Disconnected"), side: SideOf(name));
            }
            linked = now;
        }

        static int SideOf(string name) => name.StartsWith("Joy-Con (L)", StringComparison.Ordinal) ? 0 : name.StartsWith("Joy-Con (R)", StringComparison.Ordinal) ? 1 : -1;
        static bool IsJoyCon(string name) => name.StartsWith("Joy-Con", StringComparison.Ordinal);

        public void Dispose()
        {
            disposed = true;
            timer.Dispose();
        }
    }

    static class Bluetooth
    {
        [StructLayout(LayoutKind.Sequential)]
        struct SearchParams
        {
            public int Size;
            public int Authenticated, Remembered, Unknown, Connected, Inquiry;
            public byte Timeout;
            public IntPtr Radio;
        }

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        struct DeviceInfo
        {
            public int Size;
            public ulong Address;
            public uint Class;
            public int Connected, Remembered, Authenticated;
            public long LastSeen1, LastSeen2, LastUsed1, LastUsed2;
            [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 248)] public string Name;
        }

        [DllImport("bthprops.cpl", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern IntPtr BluetoothFindFirstDevice(ref SearchParams search, ref DeviceInfo info);
        [DllImport("bthprops.cpl", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern bool BluetoothFindNextDevice(IntPtr find, ref DeviceInfo info);
        [DllImport("bthprops.cpl")]
        static extern bool BluetoothFindDeviceClose(IntPtr find);

        /// <summary>The devices that are connected now (asks Windows only, no search over the air). null = failed.</summary>
        public static Dictionary<ulong, string> Connected()
        {
            var list = new Dictionary<ulong, string>();
            try
            {
                var search = new SearchParams { Size = Marshal.SizeOf<SearchParams>(), Connected = 1 };
                var info = new DeviceInfo { Size = Marshal.SizeOf<DeviceInfo>() };
                IntPtr find = BluetoothFindFirstDevice(ref search, ref info);
                if (find == IntPtr.Zero) return list;
                do
                {
                    if (info.Connected != 0) list[info.Address] = string.IsNullOrWhiteSpace(info.Name) ? T("Bluetooth 機器", "Bluetooth device") : info.Name;
                    info.Size = Marshal.SizeOf<DeviceInfo>();
                } while (BluetoothFindNextDevice(find, ref info));
                BluetoothFindDeviceClose(find);
                return list;
            }
            catch (Exception e) when (e is DllNotFoundException || e is EntryPointNotFoundException) { return null; }
        }
    }
}
