// The quick menu's panel (0.17.0): see QuickMenu.cs for what opens it.
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.Linq;
using System.Runtime.InteropServices;
using System.Threading.Tasks;
using System.Windows.Forms;
using Microsoft.Win32;
using Windows.Devices.Radios;
using static SwitchCenter.Lang;
using Timer = System.Windows.Forms.Timer;

namespace SwitchCenter
{
    /// <summary>Wi-Fi and Bluetooth radios, as in the Windows quick settings (no administrator rights needed).</summary>
    static class Radios
    {
        static IReadOnlyList<Radio> list = Array.Empty<Radio>();

        static Radio Find(RadioKind kind) => list.FirstOrDefault(r => r.Kind == kind);

        /// <summary>null: there is no such radio.</summary>
        public static bool? On(RadioKind kind)
        {
            try { return Find(kind) is Radio r ? r.State == RadioState.On : null; }
            catch (Exception) { return null; }               // the device went away
        }

        public static async Task Refresh()
        {
            try { list = await Radio.GetRadiosAsync(); }
            catch (Exception) { list = Array.Empty<Radio>(); }
        }

        public static async Task Set(RadioKind kind, bool on)
        {
            try
            {
                await Radio.RequestAccessAsync();
                if (Find(kind) is Radio r) await r.SetStateAsync(on ? RadioState.On : RadioState.Off);
            }
            catch (Exception) { }                            // the tile shows the state that is read back
            await Refresh();
        }
    }

    /// <summary>Which screens are used, the same four choices as Windows + P.</summary>
    static class Screens
    {
        public const int Internal = 1, Clone = 2, Extend = 4, External = 8;
        const int PathBytes = 72, ModeBytes = 64;

        [DllImport("user32.dll")]
        static extern int GetDisplayConfigBufferSizes(uint flags, out int paths, out int modes);
        [DllImport("user32.dll")]
        static extern int QueryDisplayConfig(uint flags, ref int paths, [Out] byte[] path, ref int modes, [Out] byte[] mode, IntPtr topology);
        [DllImport("user32.dll")]
        static extern int QueryDisplayConfig(uint flags, ref int paths, [Out] byte[] path, ref int modes, [Out] byte[] mode, out int topology);
        [DllImport("user32.dll")]
        static extern int SetDisplayConfig(int paths, IntPtr path, int modes, IntPtr mode, uint flags);

        /// <summary>A screen other than the built-in one is connected.</summary>
        public static bool TvConnected()
        {
            if (GetDisplayConfigBufferSizes(1, out int paths, out int modes) != 0) return false;
            var path = new byte[paths * PathBytes];
            if (QueryDisplayConfig(1, ref paths, path, ref modes, new byte[modes * ModeBytes], IntPtr.Zero) != 0) return false;
            for (int i = 0; i < paths; i++)
            {
                uint technology = BitConverter.ToUInt32(path, i * PathBytes + 36);
                if (BitConverter.ToInt32(path, i * PathBytes + 60) != 0 && technology is not (0x80000000 or 11 or 13)) return true;
            }
            return false;
        }

        public static int Current()
        {
            if (GetDisplayConfigBufferSizes(4, out int paths, out int modes) != 0) return 0;
            return QueryDisplayConfig(4, ref paths, new byte[paths * PathBytes], ref modes, new byte[modes * ModeBytes], out int topology) == 0 ? topology : 0;
        }

        public static int Set(int topology) => SetDisplayConfig(0, IntPtr.Zero, 0, IntPtr.Zero, 0x80u | (uint)topology);

        public static string Name(int topology) => topology switch
        {
            Internal => T("本体のみ", "Switch only"),
            Clone => T("複製", "Duplicate"),
            Extend => T("拡張", "Extend"),
            External => T("テレビのみ", "TV only"),
            _ => "—",
        };
    }

    /// <summary>What can be hidden from the quick menu, and the user's choice
    /// (HKCU\Software\SwitchWOA\SwitchCenter\QuickMenuHidden: keys with commas between them).</summary>
    static class QuickMenuItems
    {
        const string SettingsKey = @"Software\SwitchWOA\SwitchCenter", ValueName = "QuickMenuHidden";

        public static readonly string[] Readings = { "cpu", "clock", "temp", "memory", "gpu", "fanspeed" };
        public static readonly string[] Tiles = { "cpuprofile", "wifi", "bluetooth", "autolight", "autorotate", "fan", "tv", "mouse" };
        public static readonly string[] Actions = { "desktop", "keyboard", "center", "sleep", "restart", "shutdown" };

        static HashSet<string> hidden;

        static HashSet<string> Hidden
        {
            get
            {
                if (hidden == null)
                {
                    using RegistryKey k = Registry.CurrentUser.OpenSubKey(SettingsKey);
                    hidden = new HashSet<string>((k?.GetValue(ValueName) as string ?? "").Split(',', StringSplitOptions.RemoveEmptyEntries));
                }
                return hidden;
            }
        }

        static bool? holdHome;
        /// <summary>Holding HOME on a controller opens the menu (QuickMenuHome, default on).</summary>
        public static bool HoldHome
        {
            get
            {
                if (holdHome == null)
                {
                    using RegistryKey k = Registry.CurrentUser.OpenSubKey(SettingsKey);
                    holdHome = k?.GetValue("QuickMenuHome") is not int v || v != 0;
                }
                return holdHome.Value;
            }
            set
            {
                holdHome = value;
                using RegistryKey k = Registry.CurrentUser.CreateSubKey(SettingsKey);
                k.SetValue("QuickMenuHome", value ? 1 : 0);
            }
        }

        /// <summary>The controller moves the mouse pointer (not kept: off at every start).</summary>
        public static bool MouseMode;

        /// <summary>Pointer speed at full tilt in pixels a second, for the speeds 1..5.</summary>
        public static readonly int[] MousePixels = { 400, 750, 1200, 1800, 2600 };
        /// <summary>Scrolling at full tilt a second (120 = one wheel notch), for the speeds 1..5.</summary>
        public static readonly int[] ScrollUnits = { 500, 900, 1500, 2300, 3300 };
        static int? pointerSpeed, scrollSpeed;
        /// <summary>1 (slow) .. 5 (fast), chosen in the control center (PadPointerSpeed, default 2).</summary>
        public static int PointerSpeed { get => pointerSpeed ??= ReadSpeed("PadPointerSpeed", 2); set => WriteSpeed("PadPointerSpeed", (pointerSpeed = value).Value); }
        /// <summary>1 (slow) .. 5 (fast), chosen in the control center (PadScrollSpeed, default 2).</summary>
        public static int ScrollSpeed { get => scrollSpeed ??= ReadSpeed("PadScrollSpeed", 2); set => WriteSpeed("PadScrollSpeed", (scrollSpeed = value).Value); }

        static int ReadSpeed(string name, int initial)
        {
            using RegistryKey k = Registry.CurrentUser.OpenSubKey(SettingsKey);
            return k?.GetValue(name) is int v ? Math.Clamp(v, 1, 5) : initial;
        }

        static void WriteSpeed(string name, int speed)
        {
            using RegistryKey k = Registry.CurrentUser.CreateSubKey(SettingsKey);
            k.SetValue(name, speed);
        }

        public static string SpeedName(int speed) => speed switch
        {
            1 => T("遅い", "Slow"),
            2 => T("やや遅い", "Slower"),
            3 => T("標準", "Normal"),
            4 => T("やや速い", "Faster"),
            _ => T("速い", "Fast"),
        };

        public static bool Shown(string key) => !Hidden.Contains(key);

        public static void Show(string key, bool show)
        {
            if (show ? !Hidden.Remove(key) : !Hidden.Add(key)) return;
            using RegistryKey k = Registry.CurrentUser.CreateSubKey(SettingsKey);
            k.SetValue(ValueName, string.Join(",", Hidden.OrderBy(s => s)));
        }

        public static string Name(string key) => key switch
        {
            "cpu" => T("CPU の使用率", "CPU usage"),
            "clock" => T("CPU のクロック", "CPU clock"),
            "temp" => T("温度", "Temperature"),
            "memory" => T("メモリ", "Memory"),
            "gpu" => T("GPU の使用率", "GPU usage"),
            "fanspeed" => T("ファンの回転", "Fan speed"),
            "cpuprofile" => T("CPU クロック", "CPU clock"),
            "wifi" => "Wi-Fi",
            "bluetooth" => "Bluetooth",
            "autolight" => T("明るさ自動", "Auto brightness"),
            "autorotate" => T("自動回転", "Auto rotate"),
            "fan" => T("ファン", "Fan"),
            "tv" => T("テレビ", "TV"),
            "mouse" => T("マウス操作", "Mouse mode"),
            "keyboard" => T("画面キーボード", "Touch keyboard"),
            "desktop" => T("デスクトップ", "Desktop"),
            "center" => T("コントロールセンター", "Control center"),
            "sleep" => T("スリープ", "Sleep"),
            "restart" => T("再起動", "Restart"),
            "shutdown" => T("シャットダウン", "Shut down"),
            _ => T("閉じる", "Close"),
        };
    }

    /// <summary>The Windows touch keyboard (the one of the taskbar button); the old On-Screen Keyboard if that fails.</summary>
    static class TouchKeyboard
    {
        [ComImport, Guid("37c994e7-432b-4834-a2f7-dce1f13b834b"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface ITipInvocation { void Toggle(IntPtr window); }

        [ComImport, Guid("4ce576fa-83dc-4F88-951c-9d0782b4e376")]
        class TipInvocation { }

        [DllImport("user32.dll")]
        static extern IntPtr GetDesktopWindow();

        public static void Toggle()
        {
            try
            {
                if (Process.GetProcessesByName("TabTip").Length == 0)
                {
                    string tabTip = System.IO.Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonProgramFiles), @"microsoft shared\ink\TabTip.exe");
                    Process.Start(new ProcessStartInfo(tabTip) { UseShellExecute = true })?.Dispose();
                    System.Threading.Thread.Sleep(500);
                }
                object tip = new TipInvocation();
                ((ITipInvocation)tip).Toggle(GetDesktopWindow());
                Marshal.ReleaseComObject(tip);
            }
            catch (Exception)
            {
                Process.Start(new ProcessStartInfo(System.IO.Path.Combine(Environment.SystemDirectory, "osk.exe")) { UseShellExecute = true })?.Dispose();
            }
        }
    }

    /// <summary>What the menu needs from the rest of the app.</summary>
    sealed class QuickMenuHost
    {
        public Action OpenCenter;
        public Func<int, bool> SetBrightness, ChooseProfile;
        public Func<CpuClock.Profile[]> Profiles;
        public Func<int, string> ProfileName;
        public AutoScreen Auto;
        public SystemUsage Usage;
    }

    /// <summary>The panel at the top edge: two sliders and the readings, a row of settings, a row of actions.
    /// A setting with several choices shows them in place of the actions.</summary>
    sealed class QuickMenu : Form
    {
        const int PanelWidth = 960;
        const int Sound = 0, Light = 1;
        const int Cpu = 2, Wifi = 3, Bt = 4, AutoLight = 5, AutoTurn = 6, Fan = 7, Tv = 8, Mouse = 9;           // QuickMenuItems.Tiles
        const int Desktop = 10, Keyboard = 11, Center = 12, SleepNow = 13, Restart = 14, Shutdown = 15, CloseItem = 16;   // QuickMenuItems.Actions, close
        const int FirstChoice = 20, SlideSteps = 8;

        static readonly Color Back = Color.FromArgb(32, 32, 32), Box = Color.FromArgb(50, 50, 50), BoxSelected = Color.FromArgb(66, 66, 66),
                              BoxOn = Color.FromArgb(0, 84, 140), Track = Color.FromArgb(96, 96, 96), Accent = Color.FromArgb(76, 194, 255),
                              Text1 = Color.White, Text2 = Color.FromArgb(190, 190, 190), Off = Color.FromArgb(120, 120, 120), Warn = Color.FromArgb(196, 43, 28);

        sealed class Choice
        {
            public string Text;
            public bool Current, ClosesMenu;
            public Action Run;
        }

        readonly QuickMenuHost host;
        readonly Timer refresh = new Timer { Interval = 1000 };
        readonly Timer sleepDelay = new Timer { Interval = 700 };
        readonly Timer slide = new Timer { Interval = 15 };
        float k = 1f;
        Rectangle area;
        Font clockFont, textFont, smallFont, iconFont;
        int selected, confirm = -1, confirmUntil, dragging = -1, pressedItem = -1, slideStep;
        int? volume, brightness, battery, joyLeft, joyRight;
        bool charging, nintendo, tvConnected, radioBusy;
        int topology;
        CpuClock.Status cpu;
        FanControl.Status fan;
        // What the user wants to see, read when the menu opens.
        string[] readings = Array.Empty<string>();
        int[] tiles = Array.Empty<int>(), actions = { CloseItem };
        int choicesOf = -1;                                 // the tile whose choices are shown
        List<Choice> choices = new List<Choice>();

        public QuickMenu(QuickMenuHost host)
        {
            this.host = host;
            FormBorderStyle = FormBorderStyle.None;
            ShowInTaskbar = false;
            StartPosition = FormStartPosition.Manual;
            AutoScaleMode = AutoScaleMode.None;
            BackColor = Back;
            Text = "Switch quick menu";
            SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.UserPaint | ControlStyles.OptimizedDoubleBuffer, true);
            refresh.Tick += (_, _) =>
            {
                ReadValues();
                Rectangle now = Screen.FromHandle(Handle).WorkingArea;
                if (now != area) Place(now);                // the screen was rotated
                Invalidate();
            };
            sleepDelay.Tick += (_, _) => { sleepDelay.Stop(); PostMessage(Handle, 0x112, (IntPtr)0xF170, (IntPtr)2); };
            slide.Tick += (_, _) =>
            {
                if (++slideStep >= SlideSteps) slide.Stop();
                Top = SlideTop();
            };
        }

        [DllImport("user32.dll")]
        static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")]
        static extern bool PostMessage(IntPtr window, int message, IntPtr w, IntPtr l);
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

        int SlideTop()
        {
            float left = 1f - Math.Min(slideStep, SlideSteps) / (float)SlideSteps;
            return area.Y - (int)(Height * left * left);
        }

        int ActionsTop => tiles.Length > 0 ? 230 : 156;
        int PanelHeight => ActionsTop + 94;

        void Place(Rectangle workingArea)
        {
            area = workingArea;
            float scale = Math.Min(Theme.K, Math.Min(area.Width / (float)PanelWidth, area.Height / (float)PanelHeight));
            if (scale != k || clockFont == null)
            {
                k = scale;
                DisposeFonts();
                clockFont = new Font("Segoe UI", 30 * k, FontStyle.Regular, GraphicsUnit.Pixel);
                textFont = new Font("Yu Gothic UI", 16 * k, FontStyle.Regular, GraphicsUnit.Pixel);
                smallFont = new Font("Yu Gothic UI", 13 * k, FontStyle.Regular, GraphicsUnit.Pixel);
                iconFont = new Font(Theme.IconFamily ?? "Segoe UI", 20 * k, FontStyle.Regular, GraphicsUnit.Pixel);
            }
            Size = new Size((int)(PanelWidth * k), (int)(PanelHeight * k));
            Location = new Point(area.X + (area.Width - Width) / 2, SlideTop());
            // Round at the bottom only: the top edge is the edge of the screen.
            using GraphicsPath path = Theme.Round(new RectangleF(0, -20 * k, Width, Height + 20 * k), 12 * k);
            Region old = Region;
            Region = new Region(path);
            old?.Dispose();
        }

        public void Open()
        {
            readings = QuickMenuItems.Readings.Where(QuickMenuItems.Shown).ToArray();
            tiles = Enumerable.Range(Cpu, QuickMenuItems.Tiles.Length).Where(i => QuickMenuItems.Shown(Key(i))).ToArray();
            actions = Enumerable.Range(Desktop, QuickMenuItems.Actions.Length).Where(i => QuickMenuItems.Shown(Key(i))).Append(CloseItem).ToArray();
            selected = Sound;
            confirm = dragging = pressedItem = choicesOf = -1;
            nintendo = Pad.NintendoLayout;
            ReadValues();
            if (!Visible) slideStep = 0;
            Place(Screen.FromHandle(GetForegroundWindow()).WorkingArea);
            Show();
            SetWindowPos(Handle, (IntPtr)(-1), 0, 0, 0, 0, 0x0013);     // to the front again: no move, size, activate
            slide.Start();
            refresh.Start();
            Invalidate();
            RefreshRadios();
        }

        public void CloseMenu()
        {
            refresh.Stop();
            slide.Stop();
            Hide();
        }

        async void RefreshRadios()
        {
            await Radios.Refresh();
            if (!IsDisposed) Invalidate();
        }

        async void ToggleRadio(RadioKind kind)
        {
            if (radioBusy || Radios.On(kind) is not bool on) return;
            radioBusy = true;
            Invalidate();
            await Radios.Set(kind, !on);
            radioBusy = false;
            if (!IsDisposed) Invalidate();
        }

        void ReadValues()
        {
            if (dragging < 0)
            {
                volume = Volume.Get();
                try { brightness = Backlight.LevelToPercent(Backlight.Get().Level); }
                catch (Win32Exception) { brightness = null; }
            }
            try { cpu = CpuClock.GetStatus(); } catch (Win32Exception) { cpu = null; }
            try { fan = FanControl.Get(); } catch (Win32Exception) { fan = null; }
            tvConnected = Screens.TvConnected();
            topology = Screens.Current();
            PowerStatus ps = SystemInformation.PowerStatus;
            battery = (ps.BatteryChargeStatus & BatteryChargeStatus.NoSystemBattery) != 0 || ps.BatteryLifePercent > 1f
                ? null : (int)Math.Round(ps.BatteryLifePercent * 100);
            charging = (ps.BatteryChargeStatus & BatteryChargeStatus.Charging) != 0;
            joyLeft = Pad.AnyJoyCon("L");
            joyRight = Pad.AnyJoyCon("R");
            if (confirm >= 0 && unchecked(Environment.TickCount - confirmUntil) >= 0) confirm = -1;
        }

        // ------------------------------------------------------------ items

        static string Key(int item) =>
            item <= Mouse ? QuickMenuItems.Tiles[item - Cpu] : item < CloseItem ? QuickMenuItems.Actions[item - Desktop] : "close";

        int[] BottomRow => choicesOf < 0 ? actions : Enumerable.Range(FirstChoice, choices.Count).ToArray();

        IEnumerable<int> Items => new[] { Sound, Light }.Concat(tiles).Concat(BottomRow);

        RectangleF Item(int i)
        {
            if (i <= Light) return new RectangleF(16 * k, (60 + i * 46) * k, (readings.Length > 0 ? 452 : PanelWidth - 32) * k, 40 * k);
            int[] row = i <= Mouse ? tiles : BottomRow;
            float w = (PanelWidth - 32 - (row.Length - 1) * 8) / (float)row.Length;
            return new RectangleF((16 + Array.IndexOf(row, i) * (w + 8)) * k, (i <= Mouse ? 156 : ActionsTop) * k, w * k, (i <= Mouse ? 66 : 58) * k);
        }

        bool Usable(int i) => i switch
        {
            Cpu => cpu != null && host.Profiles() != null,
            Wifi => Radios.On(RadioKind.WiFi) != null,
            Bt => Radios.On(RadioKind.Bluetooth) != null,
            AutoLight or AutoTurn => host.Auto != null,
            Fan => fan != null,
            Tv => tvConnected,
            _ => true,
        };

        static string Glyph(int item) => item switch
        {
            Cpu => "\uE950",
            Wifi => "\uE701",
            Bt => "\uE702",
            AutoLight => "\uE706",
            AutoTurn => "\uE7AD",
            Fan => "\uE9CA",
            Tv => "\uE7F4",
            Mouse => "\uE962",
            Keyboard => "\uE765",
            Desktop => "\uE8FC",
            Center => "\uE713",
            SleepNow => "\uE708",
            Restart => "\uE72C",
            Shutdown => "\uE7E8",
            _ => "\uE711",
        };

        static string OnOff(bool? on) => on switch { true => T("オン", "On"), false => T("オフ", "Off"), _ => "—" };

        string TileValue(int item) => item switch
        {
            Cpu => cpu == null ? "—" : cpu.Auto ? T("自動", "Automatic") : host.ProfileName(cpu.Requested),
            Wifi => radioBusy ? "…" : OnOff(Radios.On(RadioKind.WiFi)),
            Bt => radioBusy ? "…" : OnOff(Radios.On(RadioKind.Bluetooth)),
            AutoLight => OnOff(host.Auto?.AutoBrightness),
            AutoTurn => OnOff(host.Auto?.AutoRotate),
            Fan => fan == null ? "—" : fan.Manual ? fan.ManualPercent + "%" : T("自動", "Automatic"),
            Mouse => OnOff(QuickMenuItems.MouseMode),
            _ => tvConnected ? Screens.Name(topology) : T("未接続", "No TV"),
        };

        bool TileOn(int item) => item switch
        {
            Wifi => Radios.On(RadioKind.WiFi) == true,
            Bt => Radios.On(RadioKind.Bluetooth) == true,
            AutoLight => host.Auto?.AutoBrightness == true,
            AutoTurn => host.Auto?.AutoRotate == true,
            Tv => tvConnected && topology > Screens.Internal,
            Mouse => QuickMenuItems.MouseMode,
            _ => false,
        };

        void ShowChoices(int tile)
        {
            choices = new List<Choice>();
            switch (tile)
            {
                case Cpu:
                    if (cpu.AutoSupported)
                        choices.Add(new Choice { Text = T("自動", "Automatic"), Current = cpu.Auto, Run = () => host.ChooseProfile(CpuClock.AutoIndex) });
                    foreach (CpuClock.Profile p in host.Profiles())
                    {
                        if (p.Experimental) continue;                  // those ask first: in the control center
                        int index = p.Index;
                        choices.Add(new Choice { Text = $"{host.ProfileName(index)}\n{p.Khz / 1000.0:0} MHz", Current = !cpu.Auto && cpu.Requested == index, Run = () => host.ChooseProfile(index) });
                    }
                    break;
                case Fan:
                    choices.Add(new Choice { Text = T("自動", "Automatic"), Current = !fan.Manual, Run = () => SetFan(-1) });
                    foreach (int percent in new[] { 30, 50, 70, 100 })
                        choices.Add(new Choice { Text = percent + "%", Current = fan.Manual && fan.ManualPercent == percent, Run = () => SetFan(percent) });
                    break;
                case Tv:
                    foreach (int mode in new[] { Screens.Internal, Screens.Clone, Screens.Extend, Screens.External })
                        choices.Add(new Choice { Text = Screens.Name(mode), Current = topology == mode, ClosesMenu = true, Run = () => Task.Run(() => Screens.Set(mode)) });
                    break;
            }
            choicesOf = tile;
            selected = FirstChoice + Math.Max(0, choices.FindIndex(c => c.Current));
        }

        static void SetFan(int percent)
        {
            try { if (percent < 0) FanControl.SetAuto(); else FanControl.SetManual(percent); }
            catch (Win32Exception) { }                       // the tile shows what is read back
        }

        void HideChoices()
        {
            if (choicesOf < 0) return;
            selected = choicesOf;
            choicesOf = -1;
        }

        int? Value(int item) => item == Sound ? volume : brightness;

        void Change(int item, int percent)
        {
            if (Value(item) is not int old) return;
            percent = Math.Clamp(percent, 0, 100);
            if (percent == old) return;
            if (item == Sound) { if (Volume.Set(percent)) volume = percent; }
            else if (host.SetBrightness(percent)) brightness = percent;
            Invalidate();
        }

        void Run(int item)
        {
            if (!Usable(item)) return;
            if (item >= FirstChoice)
            {
                Choice c = choices[item - FirstChoice];
                HideChoices();
                if (c.ClosesMenu) CloseMenu();
                c.Run();
                ReadValues();
                Invalidate();
                return;
            }
            switch (item)
            {
                case Cpu: case Fan: case Tv: ShowChoices(item); Invalidate(); return;
                case Wifi: ToggleRadio(RadioKind.WiFi); return;
                case Bt: ToggleRadio(RadioKind.Bluetooth); return;
                case AutoLight: host.Auto.AutoBrightness = !host.Auto.AutoBrightness; Invalidate(); return;
                case AutoTurn: host.Auto.AutoRotate = !host.Auto.AutoRotate; Invalidate(); return;
                // Turning it on closes the menu: the stick moves the pointer from now on.
                case Mouse: QuickMenuItems.MouseMode = !QuickMenuItems.MouseMode; if (QuickMenuItems.MouseMode) CloseMenu(); else Invalidate(); return;
            }
            if ((item == Restart || item == Shutdown) && confirm != item)
            {
                confirm = item;                                          // press twice
                confirmUntil = unchecked(Environment.TickCount + 5000);
                Invalidate();
                return;
            }
            CloseMenu();
            try
            {
                switch (item)
                {
                    case Desktop:
                        object shell = Activator.CreateInstance(Type.GetTypeFromProgID("Shell.Application"));
                        shell.GetType().InvokeMember("MinimizeAll", System.Reflection.BindingFlags.InvokeMethod, null, shell, null);
                        Marshal.ReleaseComObject(shell);
                        break;
                    case Keyboard: TouchKeyboard.Toggle(); break;
                    case Center: host.OpenCenter(); break;
                    // Modern standby: the Switch goes to sleep when the screen goes off.
                    // Wait until the finger or the button is up, or it wakes at once.
                    case SleepNow: sleepDelay.Start(); break;
                    case Restart: PowerCommand("/r"); break;
                    case Shutdown: PowerCommand("/s"); break;
                }
            }
            catch (Exception e)
            {
                MessageBox.Show(T("実行できませんでした: ", "That did not work: ") + e.Message, T("Switch コントロールセンター", "Switch Control Center"),
                                MessageBoxButtons.OK, MessageBoxIcon.Error);
            }
        }

        static void PowerCommand(string what) =>
            Process.Start(new ProcessStartInfo(System.IO.Path.Combine(Environment.SystemDirectory, "shutdown.exe"), what + " /t 0")
                          { UseShellExecute = false, CreateNoWindow = true })?.Dispose();

        // ------------------------------------------------------------ controller

        /// <summary>The item of a row that is nearest to the selected one.</summary>
        int Nearest(int[] row)
        {
            float x = Item(selected).X + Item(selected).Width / 2;
            return row.OrderBy(i => Math.Abs(Item(i).X + Item(i).Width / 2 - x)).First();
        }

        /// <summary>Buttons that went down (or repeat) since the last call.</summary>
        public void PadInput(int pressed)
        {
            int before = selected;
            if ((pressed & (Pad.Up | Pad.Down)) != 0)
            {
                bool up = (pressed & Pad.Up) != 0;
                if (choicesOf >= 0) { if (up) HideChoices(); }
                else if (selected == Sound) selected = up ? Sound : Light;
                else if (selected == Light) selected = up ? Sound : tiles.Length > 0 ? tiles[0] : actions[0];
                else if (selected <= Mouse) selected = up ? Light : Nearest(actions);
                else if (up) selected = tiles.Length > 0 ? Nearest(tiles) : Light;
            }
            else if ((pressed & (Pad.Left | Pad.Right)) != 0)
            {
                int step = (pressed & Pad.Right) != 0 ? 1 : -1;
                if (selected <= Light) Change(selected, (Value(selected) ?? 0) / 5 * 5 + step * 5);
                else
                {
                    int[] row = selected <= Mouse ? tiles : BottomRow;
                    selected = row[Math.Clamp(Array.IndexOf(row, selected) + step, 0, row.Length - 1)];
                }
            }
            if (selected != before) confirm = -1;
            if ((pressed & (nintendo ? Pad.ButtonBottom : Pad.ButtonRight)) != 0)
            {
                if (choicesOf >= 0) { HideChoices(); Invalidate(); } else CloseMenu();
                return;
            }
            if ((pressed & (nintendo ? Pad.ButtonRight : Pad.ButtonBottom)) != 0 && selected > Light) { Run(selected); return; }
            if (pressed != 0) Invalidate();
        }

        // ------------------------------------------------------------ touch and mouse

        RectangleF Bar(int i)
        {
            RectangleF r = Item(i);
            return new RectangleF(r.X + 52 * k, r.Y, r.Width - 118 * k, r.Height);
        }

        void Drag(int item, int x)
        {
            RectangleF b = Bar(item);
            Change(item, (int)Math.Round((x - b.X) / b.Width * 100));
        }

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            pressedItem = -1;
            if (e.Button != MouseButtons.Left) return;
            foreach (int i in Items.ToArray())
            {
                if (!Item(i).Contains(e.Location)) continue;
                if (i < FirstChoice) HideChoices();
                if (selected != i) confirm = -1;
                selected = pressedItem = i;
                if (i <= Light) { dragging = i; Drag(i, e.X); }
                Invalidate();
                return;
            }
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            if (dragging >= 0) Drag(dragging, e.X);
        }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            if (e.Button != MouseButtons.Left) return;
            int item = pressedItem;
            pressedItem = -1;
            if (dragging >= 0) { dragging = -1; return; }
            if (item > Light && Item(item).Contains(e.Location)) Run(item);
        }

        protected override void OnMouseCaptureChanged(EventArgs e)
        {
            base.OnMouseCaptureChanged(e);
            if (!Capture) dragging = -1;
        }

        // ------------------------------------------------------------ drawing

        protected override void OnPaint(PaintEventArgs e)
        {
            if (clockFont == null) return;
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
            using var left = new StringFormat(StringFormatFlags.NoWrap) { LineAlignment = StringAlignment.Center };
            using var right = new StringFormat(StringFormatFlags.NoWrap) { LineAlignment = StringAlignment.Center, Alignment = StringAlignment.Far };
            using var centre = new StringFormat(StringFormatFlags.NoWrap) { LineAlignment = StringAlignment.Center, Alignment = StringAlignment.Center };
            using var white = new SolidBrush(Text1);
            using var grey = new SolidBrush(Text2);
            using var off = new SolidBrush(Off);

            DateTime now = DateTime.Now;
            g.DrawString(now.ToString("H:mm"), clockFont, white, new RectangleF(12 * k, 8 * k, 110 * k, 44 * k), left);
            g.DrawString(now.ToString(English ? "ddd, MMM d" : "M月d日 (ddd)", System.Globalization.CultureInfo.GetCultureInfo(English ? "en-US" : "ja-JP")),
                         textFont, grey, new RectangleF(118 * k, 12 * k, 220 * k, 40 * k), left);
            string power = T("本体 ", "Switch ") + (battery is int b ? b + "%" + (charging ? T(" 充電中", " charging") : "") : "—");
            if (joyLeft != null || joyRight != null)
                power = "Joy-Con  L " + (joyLeft is int l ? l + "%" : "—") + "  R " + (joyRight is int r ? r + "%" : "—") + "     " + power;
            g.DrawString(power, textFont, white, new RectangleF(340 * k, 12 * k, (PanelWidth - 356) * k, 40 * k), right);

            DrawReadings(g, centre, white, grey);
            foreach (int i in Items)
            {
                RectangleF box = Item(i);
                bool current = i == selected, usable = Usable(i);
                bool on = i >= FirstChoice ? choices[i - FirstChoice].Current : TileOn(i);
                Color fill = confirm == i ? Warn : on ? BoxOn : current ? BoxSelected : Box;
                using (GraphicsPath path = Theme.Round(box, 8 * k))
                {
                    using (var brush = new SolidBrush(fill)) g.FillPath(brush, path);
                    if (current || i == choicesOf) using (var pen = new Pen(current ? Accent : Text2, 2 * k)) g.DrawPath(pen, path);
                }
                if (i <= Light) { DrawSlider(g, i, box, left, right, white, grey); continue; }
                if (i >= FirstChoice) { g.DrawString(choices[i - FirstChoice].Text, smallFont, white, box, centre); continue; }
                string text = QuickMenuItems.Name(Key(i));
                if (i <= Mouse)
                {
                    if (Theme.IconFamily != null) g.DrawString(Glyph(i), iconFont, usable ? white : off, new RectangleF(box.X + 4 * k, box.Y + 4 * k, 36 * k, 32 * k), centre);
                    g.DrawString(TileValue(i), smallFont, usable ? white : off, new RectangleF(box.X + 38 * k, box.Y + 5 * k, box.Width - 42 * k, 30 * k), centre);
                    g.DrawString(text, smallFont, usable ? grey : off, new RectangleF(box.X, box.Y + 38 * k, box.Width, 22 * k), centre);
                    continue;
                }
                if (Theme.IconFamily != null) g.DrawString(Glyph(i), iconFont, white, new RectangleF(box.X, box.Y + 5 * k, box.Width, 28 * k), centre);
                g.DrawString(confirm == i ? T("もう一度押すと実行", "Press again") : text, smallFont, white,
                             new RectangleF(box.X, box.Y + 33 * k, box.Width, 22 * k), centre);
            }
            string decide = nintendo ? "A" : T("下のボタン", "A"), back = nintendo ? "B" : T("右のボタン", "B");
            g.DrawString(T($"十字キー: 選ぶ・調整    {decide}: 決定    {back}: 戻る    HOME: 閉じる", $"D-pad: select, adjust    {decide}: OK    {back}: back    HOME: close"),
                         smallFont, grey, new RectangleF(16 * k, (PanelHeight - 30) * k, (PanelWidth - 32) * k, 24 * k), centre);
        }

        string Reading(string key)
        {
            SystemUsage usage = host.Usage;
            return key switch
            {
                "cpu" => usage?.Total is int t ? t + "%" : "—",
                "clock" => cpu != null ? $"{cpu.Khz / 1000.0:0} MHz" : "—",
                "temp" => cpu is { TempValid: true } ? cpu.TempSoC + "℃" : "—",
                "memory" => usage is { MemoryTotalMb: > 0 } ? $"{usage.MemoryUsedMb / 1024.0:0.0} / {usage.MemoryTotalMb / 1024.0:0.0} GB" : "—",
                "gpu" => !GpuUsage.Available ? "—" : !GpuUsage.Running ? GpuUsage.ClockText : GpuUsage.Percent is int p ? p + "%" : "—",
                _ => fan != null ? fan.Percent + "%" : "—",
            };
        }

        void DrawReadings(Graphics g, StringFormat centre, Brush white, Brush grey)
        {
            if (readings.Length == 0) return;
            const float x0 = 480, y0 = 60, gap = 6, h = 40;
            int rows = readings.Length > 1 ? 2 : 1, columns = (readings.Length + rows - 1) / rows;
            float w = (PanelWidth - 16 - x0 - (columns - 1) * gap) / columns;
            using var back = new SolidBrush(Color.FromArgb(41, 41, 41));
            for (int i = 0; i < readings.Length; i++)
            {
                var r = new RectangleF((x0 + i % columns * (w + gap)) * k, (y0 + i / columns * (h + gap)) * k, w * k, h * k);
                using (GraphicsPath path = Theme.Round(r, 6 * k)) g.FillPath(back, path);
                g.DrawString(QuickMenuItems.Name(readings[i]), smallFont, grey, new RectangleF(r.X, r.Y + 2 * k, r.Width, 18 * k), centre);
                g.DrawString(Reading(readings[i]), smallFont, white, new RectangleF(r.X, r.Y + 19 * k, r.Width, 19 * k), centre);
            }
        }

        void DrawSlider(Graphics g, int i, RectangleF box, StringFormat left, StringFormat right, Brush white, Brush grey)
        {
            int? value = Value(i);
            if (Theme.IconFamily != null)
                g.DrawString(i == Sound ? (value is 0 or null ? "\uE74F" : "\uE767") : "\uE706", iconFont, white,
                             new RectangleF(box.X + 10 * k, box.Y, 40 * k, box.Height), left);
            RectangleF bar = Bar(i);
            if (value is not int v)
            {
                g.DrawString(i == Sound ? T("音の出力先がありません", "No playback device") : T("明るさを変えられません", "Brightness is not available"), smallFont, grey, bar, left);
                return;
            }
            float y = bar.Y + bar.Height / 2, x = bar.X + bar.Width * v / 100f;
            using (var pen = new Pen(Track, 4 * k) { StartCap = LineCap.Round, EndCap = LineCap.Round }) g.DrawLine(pen, bar.X, y, bar.Right, y);
            if (v > 0) using (var pen = new Pen(Accent, 4 * k) { StartCap = LineCap.Round, EndCap = LineCap.Round }) g.DrawLine(pen, bar.X, y, x, y);
            g.FillEllipse(white, x - 8 * k, y - 8 * k, 16 * k, 16 * k);
            g.DrawString(v + "%", smallFont, white, new RectangleF(box.Right - 62 * k, box.Y, 50 * k, box.Height), right);
        }

        void DisposeFonts()
        {
            clockFont?.Dispose(); textFont?.Dispose(); smallFont?.Dispose(); iconFont?.Dispose();
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing) { refresh.Dispose(); sleepDelay.Dispose(); slide.Dispose(); DisposeFonts(); }
            base.Dispose(disposing);
        }
    }
}
