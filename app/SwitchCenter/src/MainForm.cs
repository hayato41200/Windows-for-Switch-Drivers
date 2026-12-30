// Control center window: Overview, Performance, Display, Power, Drivers and
// Logs pages. Refreshes every 2 s while visible; closing only hides it (the
// tray icon keeps running). Laid out for the Switch's 720 x 1280 portrait touch
// screen: a light theme with white cards (Shared\Ui.cs), a bar of big page
// buttons at the bottom (on the left in landscape), big switches, choices and
// sliders. Texts follow Lang (the tray rebuilds this window when the language
// changes).
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Linq;
using System.Windows.Forms;
using static SwitchCenter.Lang;

namespace SwitchCenter
{
    /// <summary>One page of the window, with the title and icon shown for it.</summary>
    sealed class PageView : Panel
    {
        public string Title { get; }
        public string Glyph { get; }

        public PageView(string title, string glyph)
        {
            Title = title;
            Glyph = glyph;
            Dock = DockStyle.Fill;
            BackColor = Theme.Background;
            Visible = false;
        }

        /// <summary>A scrolling column of cards filling the page.</summary>
        public StackPanel AddStack()
        {
            var stack = new StackPanel { Dock = DockStyle.Fill };
            Controls.Add(stack);
            return stack;
        }
    }

    sealed class MainForm : Form
    {
        readonly Func<int, bool> chooseProfile;          // TrayApp.ChooseProfile (asks for experimental profiles)
        readonly SystemUsage usage;                      // sampled by the tray every 2 s
        readonly AutoScreen auto;                        // automatic brightness and rotation (owned by the tray)
        readonly Timer timer = new Timer { Interval = 2000 };
        readonly Font bodyFont = Theme.Body;
        readonly Font bodyBoldFont = Theme.BodyBold;

        // Window chrome: page title on top, page buttons at the bottom (left in landscape).
        readonly NavBar nav = new NavBar();
        readonly Panel header = new Panel { Dock = DockStyle.Top, BackColor = Theme.Background };
        readonly Label pageTitle = new Label { Dock = DockStyle.Fill, Font = Theme.PageTitle, ForeColor = Theme.Text, TextAlign = ContentAlignment.MiddleLeft };
        readonly Label versionLabel = new Label { Dock = DockStyle.Right, Font = Theme.Small, ForeColor = Theme.TextSecondary, TextAlign = ContentAlignment.MiddleRight };
        // Top right: switches the language (the tray rebuilds this window, like its Language menu).
        readonly UiButton languageButton = new UiButton { Glyph = "\uE774", Dock = DockStyle.Right };
        readonly List<PageView> pages = new List<PageView>();

        // Overview
        readonly Tile cpuValue = new Tile(), tempValue = new Tile(), batteryValue = new Tile(), brightValue = new Tile();
        readonly Tile loadValue = new Tile(), memoryValue = new Tile();
        readonly Label details = new Label { Font = Theme.Small, ForeColor = Theme.Text };
        readonly HistoryChart chart = new HistoryChart();
        // The overview stacks tiles, details and chart when the window is tall,
        // and puts the chart beside them when it is wide (landscape), so it stays visible.
        PageView overviewPage;
        TableLayoutPanel overviewGrid;
        Card overviewDetails, overviewChart;
        readonly Tile gpuLoadValue = new Tile(), gpuClockValue = new Tile();
        Control gpuLoadTile, gpuClockTile;

        // Performance
        readonly VBox profilePanel = new VBox { Gap = Theme.Px(8) };
        readonly Label perfStatus = new Label { Font = Theme.BodyBold };
        readonly List<RadioButton> profileButtons = new List<RadioButton>();
        bool updatingRadios;
        // 0.13.0: automatic CPU clock (switchcpu 1.0.0.5). Set by the tray.
        public Func<int, bool> ChooseAutoMax;
        public Func<int> GetAutoMax;
        readonly ComboBox autoCap = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly Label autoCapLabel = new Label { Font = Theme.BodyBold, AutoSize = true };
        readonly List<int> autoCapIndexes = new List<int>();
        bool updatingAutoCap;
        // 0.9.2: manual fan (switchfan 1.0.0.3). The driver keeps it until the next boot only.
        readonly ToggleSwitch fanManual = new ToggleSwitch();
        readonly Label fanLabel = new Label { Font = Theme.BodyBold };
        readonly Slider fanBar = new Slider { Minimum = 0, Maximum = 100, LargeChange = 10, SmallChange = 5 };
        readonly Label fanState = new Label();
        readonly Timer fanApply = new Timer { Interval = 100 };
        bool updatingFan;

        // Display
        readonly Slider brightnessBar = new Slider { Minimum = 3, Maximum = 100, LargeChange = 10, SmallChange = 5 };
        readonly Label brightnessLabel = new Label { Font = Theme.BodyBold };
        readonly Label displayState = new Label();
        readonly Timer brightnessApply = new Timer { Interval = 100 };
        readonly ToggleSwitch autoBright = new ToggleSwitch();
        readonly ToggleSwitch autoRotate = new ToggleSwitch();
        readonly ToggleSwitch rotateReverse = new ToggleSwitch();
        readonly UiButton rotateBase = new UiButton { Glyph = Glyphs.Check };
        readonly UiButton rotateTurn = new UiButton { Glyph = Glyphs.Rotate };
        readonly Label sensorValues = Theme.Note("");
        readonly Timer sensorTimer = new Timer { Interval = 500 };
        bool updatingBar;

        /// <summary>This control center's version, e.g. 0.5.3 (shown in the title and on the Drivers tab).</summary>
        static string AppVersion => Application.ProductVersion.Split('+')[0];

        public MainForm(Func<int, bool> chooseProfile, SystemUsage usage, AutoScreen auto, Action<bool> changeLanguage = null)
        {
            this.chooseProfile = chooseProfile;
            this.usage = usage;
            this.auto = auto;
            Text = T("Switch コントロールセンター", "Switch Control Center") + " " + AppVersion;
            Theme.StyleForm(this);
            StartPosition = FormStartPosition.CenterScreen;
            Rectangle area = Screen.PrimaryScreen?.WorkingArea ?? new Rectangle(0, 0, 720, 1280);
            ClientSize = area.Width > area.Height
                ? new Size(Math.Min(Theme.Px(1000), area.Width - 40), Math.Min(Theme.Px(760), area.Height - 60))   // landscape: wide window
                : new Size(Math.Min(Theme.Px(580), area.Width - 40), Math.Min(Theme.Px(1000), area.Height - 60));
            MinimumSize = new Size(Theme.Px(420), Theme.Px(480));

            pages.Add(BuildOverview());
            pages.Add(BuildPerformance());
            pages.Add(BuildDisplay());
            pages.Add(BuildController());
            pages.Add(BuildQuickMenu());
            PageView power = BuildPower(), drivers = BuildDrivers(), logs = BuildLogs();
            pages.Add(power);
            pages.Add(drivers);
            pages.Add(logs);

            var content = new Panel { Dock = DockStyle.Fill, BackColor = Theme.Background };
            foreach (PageView p in pages)
            {
                content.Controls.Add(p);
                nav.Add(p.Glyph, p.Title, p.Glyph == Glyphs.Controller ? "Joy-Con" : p.Glyph == Glyphs.Menu ? T("メニュー", "Menu") : null);
            }
            header.Padding = new Padding(Theme.Px(20), Theme.Px(6), Theme.Px(20), 0);
            header.Height = Theme.Px(58);
            versionLabel.Text = AppVersion;
            versionLabel.Width = Theme.Px(80);
            header.Controls.Add(pageTitle);
            header.Controls.Add(versionLabel);
            if (changeLanguage != null)
            {
                languageButton.Text = English ? "日本語" : "English";
                languageButton.Width = Theme.Px(130);
                // After this click returns: the change disposes this window.
                languageButton.Click += (_, _) => BeginInvoke(new Action(() => changeLanguage(!English)));
                header.Controls.Add(languageButton);
                header.Padding = new Padding(Theme.Px(20), Theme.Px(7), Theme.Px(16), Theme.Px(3));
            }
            Controls.Add(content);     // Fill: added first so it is docked last
            Controls.Add(header);
            Controls.Add(nav);

            nav.SelectedIndexChanged += (_, _) =>
            {
                if (nav.IsHandleCreated) nav.Update();     // the tapped button lights up at once
                PageView shown = pages[nav.SelectedIndex];
                // One repaint for the whole switch instead of control by control.
                SetRedraw(content, false);
                try
                {
                    shown.Visible = true;
                    shown.BringToFront();
                    foreach (PageView p in pages) if (p != shown) p.Visible = false;
                    pageTitle.Text = shown.Title;
                }
                finally
                {
                    SetRedraw(content, true);
                    content.Invalidate(true);
                    if (content.IsHandleCreated) content.Update();     // painted before the slow reads below
                }
                // Slow reads (devices, power plan, report) after the page is on screen.
                if (shown == power || shown == drivers || shown == logs)
                    BeginInvoke(new Action(() =>
                    {
                        if (nav.SelectedIndex < 0 || pages[nav.SelectedIndex] != shown) return;
                        if (shown == power) LoadPower();
                        else if (shown == drivers) LoadDrivers();
                        else LoadReport();
                    }));
            };
            nav.SelectedIndex = 0;
            Resize += (_, _) => LayoutChrome();
            LayoutChrome();

            timer.Tick += (_, _) => RefreshAll();
            brightnessApply.Tick += (_, _) => { brightnessApply.Stop(); ApplyBrightness(); };
            sensorTimer.Tick += (_, _) => RefreshSensors();
            // The first time the window is shown, make the windows of the other pages while idle,
            // so that the first switch to each page does not have to.
            Shown += (_, _) => BeginInvoke(new Action(() => { foreach (PageView p in pages) CreateHandles(p); }));
            VisibleChanged += (_, _) =>
            {
                auto.Watching = Visible;
                if (Visible) { RefreshAll(); timer.Start(); sensorTimer.Start(); } else { timer.Stop(); sensorTimer.Stop(); }
            };
            FormClosing += (_, e) =>
            {
                if (e.CloseReason == CloseReason.UserClosing) { e.Cancel = true; Hide(); }
            };
        }

        [System.Runtime.InteropServices.DllImport("user32.dll")]
        static extern IntPtr SendMessage(IntPtr hWnd, int msg, IntPtr wParam, IntPtr lParam);

        static void SetRedraw(Control c, bool on)
        {
            if (c.IsHandleCreated) SendMessage(c.Handle, 0x000B, (IntPtr)(on ? 1 : 0), IntPtr.Zero);     // WM_SETREDRAW
        }

        static void CreateHandles(Control c)
        {
            if (c.IsDisposed) return;
            if (!c.IsHandleCreated) _ = c.Handle;
            foreach (Control child in c.Controls) CreateHandles(child);
        }

        /// <summary>Portrait: page buttons along the bottom, where a thumb reaches. Landscape: down the left side.</summary>
        void LayoutChrome()
        {
            bool wide = ClientSize.Width >= Theme.Px(760) && ClientSize.Width > ClientSize.Height;
            nav.Vertical = wide;
            nav.Dock = wide ? DockStyle.Left : DockStyle.Bottom;
            if (wide) nav.Width = nav.BarSize; else nav.Height = nav.BarSize;
        }

        /// <summary>Called by the tray every 2 s even while hidden, so the chart has history.</summary>
        public void AddSample(CpuClock.Status s) => chart.Add(s.TempValid ? s.TempSoC : (int?)null, s.Khz / 1000, usage.Total, GpuUsage.Percent);

        /// <summary>Keep the chart when the window is rebuilt for another language.</summary>
        public void CopyHistoryFrom(MainForm other) => chart.CopyFrom(other.chart);

        // ---------------------------------------------------------------- pages

        PageView BuildOverview()
        {
            var page = new PageView(T("概要", "Overview"), Glyphs.Home) { AutoScroll = true };
            var grid = new TableLayoutPanel { ColumnCount = 2, RowCount = 3, BackColor = Theme.Background, Margin = Padding.Empty, Padding = Padding.Empty };
            overviewPage = page;
            overviewGrid = grid;
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50));
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 50));
            for (int i = 0; i < 3; i++) grid.RowStyles.Add(new RowStyle(SizeType.Percent, 33.3f));
            grid.Controls.Add(Tile("CPU", cpuValue), 0, 0);
            grid.Controls.Add(Tile(T("CPU の使用率", "CPU usage"), loadValue), 1, 0);
            grid.Controls.Add(Tile(T("SoC の温度", "SoC temperature"), tempValue), 0, 1);
            grid.Controls.Add(Tile(T("メモリ", "Memory"), memoryValue), 1, 1);
            grid.Controls.Add(Tile(T("バッテリー", "Battery"), batteryValue), 0, 2);
            grid.Controls.Add(Tile(T("画面の明るさ", "Brightness"), brightValue), 1, 2);

            gpuLoadTile = Tile(T("GPU の使用率", "GPU usage"), gpuLoadValue);
            gpuClockTile = Tile(T("GPU のクロック", "GPU clock"), gpuClockValue);
            RefreshGpuTiles();

            overviewDetails = new Card { Title = T("詳しい状態", "Details") };
            overviewDetails.Controls.Add(details);
            overviewChart = new Card { Title = chart.RangeTitle, FillLast = true };
            chart.RangeChanged += () => overviewChart.Title = chart.RangeTitle;
            chart.Height = Theme.Px(160);
            overviewChart.Controls.Add(chart);
            page.Controls.Add(grid);
            page.Controls.Add(overviewDetails);
            page.Controls.Add(overviewChart);
            page.Layout += (_, _) => LayoutOverview();
            details.TextChanged += (_, _) => LayoutOverview();
            return page;
        }

        /// <summary>0.16.0: a fourth row of tiles while the GPU is in use (GPU drawing on and switchgpu 0.23.14 or later).</summary>
        void RefreshGpuTiles()
        {
            gpuLoadValue.Text = GpuUsage.Percent is int p ? $"{p}%" : "—";
            gpuClockValue.Text = GpuUsage.ClockText;
            bool shown = overviewGrid.RowCount == 4;
            if (GpuUsage.Available == shown) return;
            overviewGrid.SuspendLayout();
            if (shown)
            {
                overviewGrid.Controls.Remove(gpuLoadTile);
                overviewGrid.Controls.Remove(gpuClockTile);
            }
            overviewGrid.RowCount = shown ? 3 : 4;
            overviewGrid.RowStyles.Clear();
            for (int i = 0; i < overviewGrid.RowCount; i++) overviewGrid.RowStyles.Add(new RowStyle(SizeType.Percent, 100f / overviewGrid.RowCount));
            if (!shown)
            {
                overviewGrid.Controls.Add(gpuLoadTile, 0, 3);
                overviewGrid.Controls.Add(gpuClockTile, 1, 3);
            }
            overviewGrid.ResumeLayout();
            if (overviewDetails != null) LayoutOverview();
        }

        /// <summary>Tall window: tiles, details, chart from the top. Wide window: tiles and details
        /// on the left, the chart on the right (otherwise the chart has no room in landscape).</summary>
        void LayoutOverview()
        {
            if (overviewPage == null) return;
            int pad = Theme.Px(16), gap = Theme.Px(12), tileMargin = Theme.Px(6);
            int width = overviewPage.ClientSize.Width - 2 * pad;
            if (width <= 0) return;
            bool wide = width >= Theme.Px(700) && overviewPage.ClientSize.Width > overviewPage.ClientSize.Height;
            int gridHeight = overviewGrid.RowCount * Theme.Px(96);
            // A short window scrolls: leave room for the vertical scroll bar now, or the cards end up
            // a bar too wide and a horizontal scroll bar appears as well.
            if (!wide && !overviewPage.VerticalScroll.Visible &&
                pad + gridHeight + gap + overviewDetails.HeightFor(width) + gap + Theme.Px(280) + pad > overviewPage.ClientSize.Height)
                width -= SystemInformation.VerticalScrollBarWidth;
            int left = wide ? Math.Max(Theme.Px(360), width * 45 / 100) : width;
            int y0 = overviewPage.AutoScrollPosition.Y;
            overviewGrid.SetBounds(pad - tileMargin, pad - tileMargin + y0, left + 2 * tileMargin, gridHeight + 2 * tileMargin);
            int dy = pad + gridHeight + gap;
            int dh = overviewDetails.HeightFor(left);
            overviewDetails.SetBounds(pad, dy + y0, left, dh);
            if (wide)
            {
                int h = Math.Max(Theme.Px(280), overviewPage.ClientSize.Height - 2 * pad);
                overviewChart.SetBounds(pad + left + gap, pad + y0, width - left - gap, h);
                overviewPage.AutoScrollMinSize = new Size(0, Math.Max(h, dy + dh) + 2 * pad);
            }
            else
            {
                int cy = dy + dh + gap;
                int h = Math.Max(Theme.Px(280), overviewPage.ClientSize.Height - pad - cy);
                overviewChart.SetBounds(pad, cy + y0, left, h);
                overviewPage.AutoScrollMinSize = new Size(0, cy + h + pad);
            }
        }

        static Control Tile(string title, Tile value)
        {
            value.Title = title;
            value.Dock = DockStyle.Fill;
            value.Margin = new Padding(Theme.Px(6));
            return value;
        }

        PageView BuildPerformance()
        {
            var page = new PageView(T("パフォーマンス", "Performance"), Glyphs.Speed);
            StackPanel stack = page.AddStack();
            var cpu = new Card { Title = T("CPU のプロファイル", "CPU profile") };
            cpu.Controls.Add(perfStatus);
            cpu.Controls.Add(profilePanel);
            Theme.StyleCombo(autoCap);
            autoCapLabel.Text = T("自動のときの上限", "Automatic: highest clock");
            autoCap.SelectionChangeCommitted += (_, _) =>
            {
                if (updatingAutoCap || autoCap.SelectedIndex < 0 || ChooseAutoMax == null) return;
                if (!ChooseAutoMax(autoCapIndexes[autoCap.SelectedIndex])) RefreshAll();
            };
            cpu.Controls.Add(autoCapLabel);
            cpu.Controls.Add(autoCap);
            cpu.Controls.Add(Theme.Note(T("・自動: 負荷に合わせて 614.4 MHz から上限まで 0.1 秒ごとに切り替えます。画面が消えている間は 614.4 MHz です。\n" +
                                          "・SoC が 80℃ 以上になると、自動で標準に下げます（70℃ 未満で戻ります）。\n" +
                                          "・ログインしたとき、前回のプロファイルに戻します。\n" +
                                          "・タスクマネージャーの「速度」は変わりません。ここの値が実際のクロックです。",
                                          "- Automatic: every 0.1 s the clock follows the load, from 614.4 MHz up to the highest clock chosen. 614.4 MHz while the display is off.\n" +
                                          "- At 80℃ or more the SoC is held at the standard profile (released below 70℃).\n" +
                                          "- At login the last profile is restored.\n" +
                                          "- Task Manager keeps showing the boot speed; the clock shown here is the real one.")));
            stack.Controls.Add(cpu);
            stack.Controls.Add(BuildFanBox());
            return page;
        }

        Card BuildFanBox()
        {
            var box = new Card { Title = T("ファン", "Fan") };
            fanManual.Text = T("ファンの強さを手動で決める", "Set the fan speed by hand");
            fanBar.Enabled = false;
            fanLabel.Text = T("手動の強さ: ", "Manual speed: ") + $"{fanBar.Value}%";
            fanManual.CheckedChanged += (_, _) =>
            {
                fanBar.Enabled = fanManual.Checked;
                if (!updatingFan) ApplyFan();
            };
            fanBar.ValueChanged += (_, _) =>
            {
                fanLabel.Text = T("手動の強さ: ", "Manual speed: ") + $"{fanBar.Value}%";
                if (!updatingFan && fanManual.Checked && !fanApply.Enabled) fanApply.Start();     // at most every 100 ms while dragging
            };
            fanApply.Tick += (_, _) => { fanApply.Stop(); ApplyFan(); };
            box.Controls.Add(fanManual);
            box.Controls.Add(fanLabel);
            box.Controls.Add(fanBar);
            box.Controls.Add(fanState);
            box.Controls.Add(Theme.Note(T("・自動: 42℃ で 20% から 70℃ で 100% まで、温度に合わせてなだらかに変えます（ファンのドライバー 1.0.0.5 以降）。\n" +
                                          "・68℃ 以上になると、手動でもファンを 100% にします（65℃ 未満で戻ります）。\n" +
                                          "・Windows を再起動すると、自動に戻ります。",
                                          "- Automatic: from 20% at 42℃ to 100% at 70℃, changing gradually with the temperature (fan driver 1.0.0.5 or later).\n" +
                                          "- At 68℃ or more the fan runs at 100% even when manual (released below 65℃).\n" +
                                          "- Restarting Windows goes back to automatic.")));
            return box;
        }

        void ApplyFan()
        {
            try
            {
                if (fanManual.Checked) FanControl.SetManual(fanBar.Value);
                else FanControl.SetAuto();
            }
            catch (Win32Exception e) { fanState.Text = T("ファンを変えられませんでした: ", "Could not change the fan: ") + e.Message; }
        }

        void RefreshFan(FanControl.Status fan)
        {
            if (fan == null)
            {
                fanState.Text = T("手動の調整には、ファンのドライバー 1.0.0.3 以降が必要です。", "Manual control needs fan driver 1.0.0.3 or later.");
                fanManual.Enabled = fanBar.Enabled = false;
                return;
            }
            fanManual.Enabled = true;
            if (!fanApply.Enabled && !fanBar.Capture)
            {
                updatingFan = true;
                fanManual.Checked = fan.Manual;
                fanBar.Value = Math.Clamp(fan.Manual ? fan.ManualPercent : fan.Percent, fanBar.Minimum, fanBar.Maximum);
                fanBar.Enabled = fan.Manual;
                fanLabel.Text = T("手動の強さ: ", "Manual speed: ") + $"{fanBar.Value}%";
                updatingFan = false;
            }
            string why = fan.Failsafe ? T("（温度が読めないため 65% 以上）", " (temperature unreadable: 65% or more)")
                       : fan.Guard ? T("（68℃ 以上のため 100%）", " (68℃ or more: 100%)")
                       : fan.Manual ? T("（手動）", " (manual)") : T("（自動）", " (automatic)");
            fanState.Text = T("今: ", "Now: ") + $"{fan.Percent}%" + why +
                            (fan.TempValid ? T("    温度: ", "    Temperature: ") + fan.Temp + "℃" : "");
        }

        void BuildProfileButtons(CpuClock.Profile[] profiles, Func<CpuClock.Profile, string> label)
        {
            profilePanel.Controls.Clear();
            profileButtons.Clear();
            autoCap.Items.Clear();
            autoCapIndexes.Clear();
            var autoRadio = new ChoiceButton { Text = T("自動（負荷に合わせる）", "Automatic (follows the load)"), Tag = CpuClock.AutoIndex };
            autoRadio.CheckedChanged += (sender, _) =>
            {
                var r = (RadioButton)sender;
                if (updatingRadios || !r.Checked) return;
                if (!chooseProfile(CpuClock.AutoIndex)) RefreshAll();
            };
            profileButtons.Add(autoRadio);
            profilePanel.Controls.Add(autoRadio);
            foreach (CpuClock.Profile p in profiles)
            {
                if (p.Index == 0 || p.Experimental) continue;
                autoCap.Items.Add(label(p));
                autoCapIndexes.Add(p.Index);
            }
            foreach (CpuClock.Profile p in profiles)
            {
                var radio = new ChoiceButton { Text = label(p), Tag = p.Index, Highlight = p.Experimental };
                radio.CheckedChanged += (sender, _) =>
                {
                    var r = (RadioButton)sender;
                    if (updatingRadios || !r.Checked) return;
                    if (!chooseProfile((int)r.Tag)) RefreshAll();     // cancelled or failed: show the real state again
                };
                profileButtons.Add(radio);
                profilePanel.Controls.Add(radio);
            }
        }

        PageView BuildDisplay()
        {
            var page = new PageView(T("画面", "Display"), Glyphs.Display);
            StackPanel stack = page.AddStack();
            brightnessBar.ValueChanged += (_, _) =>
            {
                brightnessLabel.Text = T("明るさ: ", "Brightness: ") + $"{brightnessBar.Value}%";
                if (!updatingBar && !brightnessApply.Enabled) brightnessApply.Start();     // follows the finger, at most every 100 ms
            };
            Label note = Theme.Note(T("・Windows が画面を暗くすると 1/3 に、画面を消すとバックライトも消します。\n" +
                                      "・選んだ明るさは、次に起動したときにも戻ります。\n" +
                                      "・Windows 標準の明るさの設定は、今の画面ドライバーでは使えません。",
                                      "- When Windows dims the display the backlight goes to 1/3; when it turns the display off, so does the backlight.\n" +
                                      "- The brightness you choose is restored at the next boot.\n" +
                                      "- The Windows brightness setting does not work with the current display driver."));
            autoBright.Text = T("明るさを自動で調整する（明るさセンサー）", "Adjust the brightness automatically (light sensor)");
            autoRotate.Text = T("画面を自動で回転する（傾きセンサー）", "Rotate the screen automatically (tilt sensor)");
            rotateReverse.Text = T("回転の向きを逆にする（横と縦の両方を覚えたら不要）", "Reverse the rotation (not needed once landscape and portrait are remembered)");
            rotateTurn.Text = T("画面を 90° 回す（向きを手で直す）", "Turn the screen 90° (put it right by hand)");
            rotateBase.Text = T("今の画面の向きを、今の持ち方の正しい向きとして覚える", "Remember this orientation as right for how the Switch is held now");
            autoBright.Checked = auto.AutoBrightness;
            autoRotate.Checked = auto.AutoRotate;
            rotateReverse.Checked = auto.RotateReverse;
            autoBright.CheckedChanged += (_, _) => { auto.AutoBrightness = autoBright.Checked; brightnessBar.Enabled = !autoBright.Checked; };
            autoRotate.CheckedChanged += (_, _) => auto.AutoRotate = autoRotate.Checked;
            rotateReverse.CheckedChanged += (_, _) => auto.RotateReverse = rotateReverse.Checked;
            rotateBase.Click += (_, _) =>
            {
                if (!auto.SetBaseFromNow())
                    MessageBox.Show(this, T("本体の向きが分かりませんでした。机に置かずに、横か縦にまっすぐ持って、もう一度押してください。",
                                            "Could not tell how the Switch is held. Hold it upright (not flat), landscape or portrait, and press again."),
                                    Text, MessageBoxButtons.OK, MessageBoxIcon.Information);
                RefreshSensors();
            };
            rotateTurn.Click += (_, _) => { AutoScreen.TurnScreen(); RefreshSensors(); };
            var light = new Card { Title = T("明るさ", "Brightness") };
            light.Controls.Add(brightnessLabel);
            light.Controls.Add(brightnessBar);
            light.Controls.Add(autoBright);
            light.Controls.Add(displayState);
            light.Controls.Add(note);
            var turn = new Card { Title = T("画面の向き", "Orientation") };
            turn.Controls.Add(autoRotate);
            turn.Controls.Add(rotateReverse);
            turn.Controls.Add(rotateTurn);
            turn.Controls.Add(rotateBase);
            turn.Controls.Add(sensorValues);
            stack.Controls.Add(light);
            stack.Controls.Add(turn);
            stack.Controls.Add(BuildGpuBox());
            return page;
        }

        // 0.18.0: notices, and the registration of a Joy-Con that is put on the rail.
        public Action<Notice> ShowNotice { get; set; }

        readonly JoyConRow[] joyRows = { new JoyConRow(0), new JoyConRow(1) };

        // 0.18.4: pages of their own (were cards on the Display page).
        PageView BuildController()
        {
            var page = new PageView(T("コントローラー", "Controllers"), Glyphs.Controller);
            StackPanel stack = page.AddStack();
            var now = new Card { Title = T("今の状態", "Now") };
            foreach (JoyConRow row in joyRows) { row.RefreshState(); now.Controls.Add(row); }
            stack.Controls.Add(now);
            stack.Controls.Add(BuildPairBox());
            stack.Controls.Add(BuildNoticeBox());
            stack.Controls.Add(BuildMouseBox());
            return page;
        }

        PageView BuildQuickMenu()
        {
            var page = new PageView(T("クイックメニュー", "Quick menu"), Glyphs.Menu);
            page.AddStack().Controls.Add(BuildQuickMenuBox());
            return page;
        }

        Card BuildPairBox()
        {
            var box = new Card { Title = T("ペアリング", "Pairing") };
            var auto = new ToggleSwitch { Text = T("レールにつけた Joy-Con を自動でペアリングする", "Pair a Joy-Con when it is put on the rail"), Checked = JoyCons.AutoPair, Enabled = JoyCons.Available };
            var state = new Label { Visible = false };
            bool busy = false;
            auto.CheckedChanged += async (_, _) =>
            {
                if (busy) return;
                busy = true;
                auto.Enabled = false;
                int? r = await JoyCons.RunElevatedAsync(auto.Checked);
                state.Visible = r != 0;
                state.Text = r == null ? T("管理者の確認がキャンセルされました。", "Administrator approval was cancelled.") : r != 0 ? T("変更できませんでした。", "Could not change it.") : "";
                auto.Checked = JoyCons.AutoPair;
                auto.Enabled = true;
                busy = false;
            };
            box.Controls.Add(auto);
            box.Controls.Add(state);
            box.Controls.Add(Theme.Note(JoyCons.Available
                ? T("つけるだけでペアリングされ、外すとワイヤレスで使えます。5 分使わないと Joy-Con の電源が切れ、ボタンを押すとまたつながります。ペアリング中は、Bluetooth が 10 秒ほど切れます。ほかの本体で使っていた Joy-Con は、その本体とはつながらなくなります。",
                    "It is paired and works wirelessly when taken off. Not used for 5 minutes it turns itself off; press a button to connect it again. Bluetooth is away for about 10 seconds while pairing. A Joy-Con used with another console no longer connects to that one.")
                : T("Joy-Con のドライバー（switchjoy 0.4.0 以降）が必要です。", "Needs the Joy-Con driver (switchjoy 0.4.0 or later).")));
            return box;
        }

        Card BuildNoticeBox()
        {
            var box = new Card { Title = T("通知", "Notices") };
            var show = new ToggleSwitch { Text = T("画面の上に通知を出す（Joy-Con・Bluetooth）", "Show notices at the top of the screen (Joy-Con, Bluetooth)"), Checked = JoyCons.ShowNotices };
            show.CheckedChanged += (_, _) => JoyCons.ShowNotices = show.Checked;
            box.Controls.Add(show);
            var test = new UiButton { Text = T("通知を出して確かめる", "Show a test notice") };
            test.Click += (_, _) => ShowNotice?.Invoke(new Notice { Tag = "test", Side = 1, Title = "Joy-Con (R)", Text = T("テスト・通知はここに出ます", "Test - notices appear here") });
            box.Controls.Add(test);
            return box;
        }

        // 0.17.0: the quick menu (hold HOME) and what it shows.
        public Action OpenQuickMenu { get; set; }

        Card BuildQuickMenuBox()
        {
            var box = new Card { Title = T("開き方と表示する項目", "Opening and contents") };
            box.Controls.Add(Theme.Note(T("実行中のアプリの上に開くメニューです。表示する項目を選べます（音量・明るさ・閉じるは、いつも出ます）。",
                                          "A menu over the running app. Choose what it shows (volume, brightness and Close are always there).")));
            var home = new ToggleSwitch { Text = T("コントローラーの HOME 長押しで開く", "Open it by holding HOME on a controller"), Checked = QuickMenuItems.HoldHome };
            home.CheckedChanged += (_, _) => QuickMenuItems.HoldHome = home.Checked;
            box.Controls.Add(home);
            var open = new UiButton { Text = T("メニューを開いて確かめる", "Open the menu") };
            open.Click += (_, _) => OpenQuickMenu?.Invoke();
            box.Controls.Add(open);
            void Group(string title, string[] keys)
            {
                box.Controls.Add(new Label { Text = title, Font = Theme.BodyBold });
                foreach (string key in keys)
                {
                    var item = new ToggleSwitch { Text = QuickMenuItems.Name(key), Checked = QuickMenuItems.Shown(key) };
                    item.CheckedChanged += (_, _) => QuickMenuItems.Show(key, item.Checked);
                    box.Controls.Add(item);
                }
            }
            Group(T("状態の表示", "Readings"), QuickMenuItems.Readings);
            Group(T("切り替え", "Settings"), QuickMenuItems.Tiles);
            Group(T("操作", "Actions"), QuickMenuItems.Actions);
            return box;
        }

        Card BuildMouseBox()
        {
            var box = new Card { Title = T("マウス操作", "Mouse mode") };
            box.Controls.Add(Theme.Note(T("オン・オフは、クイックメニューの「マウス操作」で切り替えます。", "Turn it on or off with \"Mouse mode\" in the quick menu.")));
            void Speed(string title, int value, Action<int> set)
            {
                var label = new Label { Text = title + QuickMenuItems.SpeedName(value) };
                var bar = new Slider { Minimum = 1, Maximum = 5, LargeChange = 1, Value = value };
                bar.ValueChanged += (_, _) => { set(bar.Value); label.Text = title + QuickMenuItems.SpeedName(bar.Value); };
                box.Controls.Add(label);
                box.Controls.Add(bar);
            }
            Speed(T("ポインターの速さ（左スティック）: ", "Pointer speed (left stick): "), QuickMenuItems.PointerSpeed, v => QuickMenuItems.PointerSpeed = v);
            Speed(T("スクロールの速さ（右スティック）: ", "Scroll speed (right stick): "), QuickMenuItems.ScrollSpeed, v => QuickMenuItems.ScrollSpeed = v);
            return box;
        }

        // 0.10.0: GPU drawing (switchgpu + switchdisplay GpuPresent/DoubleBuffer), from the next restart.
        readonly ToggleSwitch gpuOn = new ToggleSwitch();
        readonly Label gpuState = new Label();
        bool updatingGpu, gpuBusy;
        // 0.15.0 (step 2b): GPU mode (switchdisplay as a full WDDM display + render driver), from the next restart.
        readonly ToggleSwitch deskOn = new ToggleSwitch();
        readonly Label deskState = new Label();
        bool updatingDesk, deskBusy;

        Card BuildGpuBox()
        {
            var box = new Card { Title = T("GPU（実験的）", "GPU (experimental)") };
            Label gpuNote = Theme.Note(T("・画面の書き換えを GPU で行い、ちらつきを減らします（アプリの 3D 描画は速くなりません）。\n" +
                                         "・自分で用意した GPU のファームウェア（nvidia\\gm20b）が必要です。\n" +
                                         "・切り替えは Windows の再起動から有効です。",
                                         "- Screen updates are drawn by the GPU, with less tearing (apps' 3D drawing is not faster).\n" +
                                         "- Needs your own GPU firmware (nvidia\\gm20b).\n" +
                                         "- Changes apply from the next Windows restart."));
            gpuOn.Text = T("GPU で画面を描く", "Draw the screen with the GPU");
            gpuOn.CheckedChanged += async (_, _) =>
            {
                if (updatingGpu || gpuBusy) return;
                bool want = gpuOn.Checked;
                gpuBusy = true;
                gpuOn.Enabled = false;
                int? r = await GpuAccel.RunElevatedAsync(want);
                gpuBusy = false;
                if (r == null) gpuState.Text = T("管理者の確認がキャンセルされました。", "Administrator approval was cancelled.");
                RefreshGpu();
            };
            box.Controls.Add(gpuOn);
            box.Controls.Add(gpuState);
            box.Controls.Add(gpuNote);
            deskOn.Text = T("GPU モード（実験的）", "GPU mode (experimental)");
            deskOn.CheckedChanged += async (_, _) =>
            {
                if (updatingDesk || deskBusy) return;
                bool want = deskOn.Checked;
                deskBusy = true;
                deskOn.Enabled = false;
                int? r = await GpuDesktop.RunElevatedAsync(want);
                deskBusy = false;
                if (r == null) deskState.Text = T("管理者の確認がキャンセルされました。", "Administrator approval was cancelled.");
                RefreshGpu();
            };
            Label deskNote = Theme.Note(T("・デスクトップ全体を GPU で合成します（Windows から GPU が見えるようになります）。Direct3D 9〜11・OpenGL・Vulkan のアプリも GPU で動きます（Direct3D 12 は未対応）。\n" +
                                          "・切り替えは Windows の再起動から有効です。「GPU で画面を描く」をオンにしてから使えます。\n" +
                                          "・GPU モードで起動できなかったときは、次の起動で自動的に今までの表示に戻ります。",
                                          "- The whole desktop is composed on the GPU (Windows sees the GPU). Direct3D 9 to 11, OpenGL and Vulkan programs use it too (not Direct3D 12).\n" +
                                          "- Changes apply from the next Windows restart. Needs \"Draw the screen with the GPU\" on.\n" +
                                          "- If Windows could not start in GPU mode, the next start goes back to the usual drawing by itself."));
            box.Controls.Add(deskOn);
            box.Controls.Add(deskState);
            box.Controls.Add(deskNote);
            RefreshGpu();
            return box;
        }

        void RefreshGpu()
        {
            if (!deskBusy)
            {
                updatingDesk = true;
                deskOn.Checked = GpuDesktop.Enabled;
                updatingDesk = false;
                deskOn.Enabled = (GpuDesktop.Available && GpuDesktop.GpuDriverOk && GpuAccel.Enabled) || deskOn.Checked;
                deskState.Text = GpuDesktop.StatusLine();
            }
            if (gpuBusy) return;
            bool driver = GpuAccel.DriverInstalled(), fw = GpuAccel.FirmwarePresent();
            updatingGpu = true;
            gpuOn.Checked = GpuAccel.Enabled;
            updatingGpu = false;
            gpuOn.Enabled = driver && (fw || gpuOn.Checked);
            gpuState.Text = !driver ? T("GPU のドライバー（switchgpu）が入っていません。「ドライバー」タブから入れられます。", "The GPU driver (switchgpu) is not installed. It can be installed from the Drivers tab.")
                          : !fw && !gpuOn.Checked ? T("GPU のファームウェアがありません。「ドライバー」タブのファームウェアの取り込みか SwitchPatcher で、nvidia\\gm20b を入れてください。",
                                                    "The GPU firmware is missing. Add nvidia\\gm20b with the firmware import on the Drivers tab or with SwitchPatcher.")
                          : GpuAccel.StatusLine() ?? (gpuOn.Checked ? T("オン（再起動すると動きます）", "On (runs after a restart)") : T("オフ", "Off"));
        }

        // ------------------------------------------------------- stage 3 tabs

        readonly ComboBox buttonAction = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly ComboBox displayOff = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly ComboBox criticalAction = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly Stepper criticalLevel = new Stepper { Minimum = 1, Maximum = 50, Suffix = "%" };
        readonly Label powerResult = new Label { Font = Theme.BodyBold, ForeColor = Theme.Success };
        readonly Label powerWindowsInfo = new Label();
        static readonly uint[] DisplayOffChoices = { 60, 120, 300, 600, 900, 1800, 0 };
        bool loadingPower;

        PageView BuildPower()
        {
            var page = new PageView(T("電源", "Power"), Glyphs.Power);
            StackPanel stack = page.AddStack();
            buttonAction.Items.AddRange(new object[]
            {
                T("何もしない", "Do nothing"), T("スリープ（未確認）", "Sleep (untested)"), T("休止状態（未確認）", "Hibernate (untested)"),
                T("シャットダウン", "Shut down"), T("画面を消す", "Turn off the display"),
            });
            displayOff.Items.AddRange(new object[]
            {
                T("1 分", "1 minute"), T("2 分", "2 minutes"), T("5 分", "5 minutes"), T("10 分", "10 minutes"),
                T("15 分", "15 minutes"), T("30 分", "30 minutes"), T("消さない", "Never"),
            });
            criticalAction.Items.AddRange(new object[]
            {
                T("何もしない", "Do nothing"), T("スリープ（未確認）", "Sleep (untested)"), T("休止状態（未確認）", "Hibernate (untested)"), T("シャットダウン", "Shut down"),
            });
            Theme.StyleCombo(buttonAction);
            Theme.StyleCombo(displayOff);
            Theme.StyleCombo(criticalAction);
            buttonAction.SelectionChangeCommitted += (_, _) => WritePower(PowerSettings.SubButtons, PowerSettings.PowerButtonAction, (uint)buttonAction.SelectedIndex);
            displayOff.SelectionChangeCommitted += (_, _) => WritePower(PowerSettings.SubVideo, PowerSettings.DisplayOffSeconds, DisplayOffChoices[displayOff.SelectedIndex]);
            criticalAction.SelectionChangeCommitted += (_, _) => WritePower(PowerSettings.SubBattery, PowerSettings.CriticalAction, (uint)criticalAction.SelectedIndex);
            criticalLevel.ValueChanged += (_, _) => { if (!loadingPower) WritePower(PowerSettings.SubBattery, PowerSettings.CriticalLevel, (uint)criticalLevel.Value); };

            var button = new Card { Title = T("電源ボタンを押したとき", "When the power button is pressed") };
            button.Controls.Add(buttonAction);
            var screen = new Card { Title = T("画面を消すまでの時間（操作しないとき）", "Turn off the display after (when idle)") };
            screen.Controls.Add(displayOff);
            var battery = new Card { Title = T("電池が少なくなったとき", "When the battery is critically low") };
            battery.Controls.Add(criticalAction);
            var levelLabel = new Label { Text = T("少ないとみなす残量", "Critical level"), TextAlign = ContentAlignment.MiddleLeft, AutoSize = false, Height = Theme.Px(48) };
            battery.Controls.Add(new FieldRow(levelLabel, criticalLevel));
            var status = new Card();
            status.Controls.Add(powerResult);
            status.Controls.Add(powerWindowsInfo);
            status.Controls.Add(Theme.Note(T("・今の電源プランの、AC とバッテリーの両方に設定します。\n" +
                                             "・スリープと休止状態は、この Switch ではまだ確かめていません。\n" +
                                             "・電池が少ないときの動作は、Windows がバッテリーを認識しているときだけ働きます（上の表示を参照）。",
                                             "- Applied to the active power plan, for both AC and battery.\n" +
                                             "- Sleep and hibernate are not tested on this Switch yet.\n" +
                                             "- The critical-battery action only works when Windows sees the battery (see the line above).")));
            stack.Controls.Add(button);
            stack.Controls.Add(screen);
            stack.Controls.Add(battery);
            stack.Controls.Add(BuildRestartBox());
            stack.Controls.Add(status);
            return page;
        }

        // 0.11.1: where hekate goes after a Windows restart (switchpwrbtn RebootToId).
        readonly ToggleSwitch restartWindows = new ToggleSwitch();
        readonly Label restartState = new Label();
        bool updatingRestart, restartBusy;

        Card BuildRestartBox()
        {
            var box = new Card { Title = T("再起動したとき", "When Windows restarts") };
            restartWindows.Text = T("hekate から Windows を自動で起動する", "Start Windows from hekate automatically");
            restartWindows.CheckedChanged += async (_, _) =>
            {
                if (updatingRestart || restartBusy) return;
                bool want = restartWindows.Checked;
                restartBusy = true;
                restartWindows.Enabled = false;
                int? r = await RestartTarget.RunElevatedAsync(want);
                restartBusy = false;
                RefreshRestart();
                if (r == null) restartState.Text = T("管理者の確認がキャンセルされました。", "Administrator approval was cancelled.");
                else if (r != 0) restartState.Text = T($"設定できませんでした（コード {r}）。", $"Could not save (code {r}).");
            };
            box.Controls.Add(restartWindows);
            box.Controls.Add(restartState);
            box.Controls.Add(Theme.Note(T("・オンにすると、Windows を再起動したとき、hekate のメニューで止まらずに「Windows (SwitchWOA)」を起動します。オフにすると、hekate のメニューに戻ります。\n" +
                                          "・オンのままメニューを出したいときは、hekate が起動するときに音量の「−」ボタンを押したままにします。\n" +
                                          "・hekate_ipl.ini に id=SWOAHKT の項目が必要です（SwitchPatcher が入れます）。\n" +
                                          "・切り替えてから 10 秒ほどで有効になります（すぐに再起動するときは、少し待ってから）。",
                                          "- On: a Windows restart starts \"Windows (SwitchWOA)\" instead of stopping at the hekate menu. Off: back to the hekate menu.\n" +
                                          "- To get the menu while this is on, hold volume down while hekate starts.\n" +
                                          "- Needs the hekate_ipl.ini entry with id=SWOAHKT (SwitchPatcher adds it).\n" +
                                          "- Takes effect about 10 s after switching (wait a moment before restarting right away).")));
            RefreshRestart();
            return box;
        }

        void RefreshRestart()
        {
            if (restartBusy) return;
            bool supported = RestartTarget.Supported;
            updatingRestart = true;
            restartWindows.Checked = supported && RestartTarget.AutoWindows;
            updatingRestart = false;
            restartWindows.Enabled = supported;
            restartState.Text = !supported ? T("電源ボタンのドライバー（switchpwrbtn 1.0.3.0 以降）が入っていません。「ドライバー」タブから入れられます。",
                                               "The power button driver (switchpwrbtn 1.0.3.0 or later) is not installed. It can be installed from the Drivers tab.")
                              : RestartTarget.IdRejected ? T("ドライバーが設定を受け付けていません。もう一度切り替えてください。", "The driver did not accept the setting. Switch it again.")
                              : restartWindows.Checked ? T("オン: 再起動すると Windows を自動で起動します。", "On: a restart starts Windows automatically.")
                              : T("オフ: 再起動すると hekate のメニューに戻ります。", "Off: a restart goes back to the hekate menu.");
        }

        void LoadPower()
        {
            loadingPower = true;
            uint? action = PowerSettings.Read(PowerSettings.SubButtons, PowerSettings.PowerButtonAction);
            buttonAction.SelectedIndex = action is uint a && a < buttonAction.Items.Count ? (int)a : -1;
            uint? off = PowerSettings.Read(PowerSettings.SubVideo, PowerSettings.DisplayOffSeconds);
            int offIndex = off is uint o ? Array.IndexOf(DisplayOffChoices, o) : -1;
            displayOff.SelectedIndex = offIndex;
            uint? crit = PowerSettings.Read(PowerSettings.SubBattery, PowerSettings.CriticalAction);
            criticalAction.SelectedIndex = crit is uint c && c < criticalAction.Items.Count ? (int)c : -1;
            uint? level = PowerSettings.Read(PowerSettings.SubBattery, PowerSettings.CriticalLevel);
            criticalLevel.Value = level is uint l ? (int)Math.Clamp(l, 1u, 50u) : 5;
            loadingPower = false;
            powerResult.Text = "";
            RefreshRestart();
            PowerStatus ps = SystemInformation.PowerStatus;
            bool noBattery = (ps.BatteryChargeStatus & BatteryChargeStatus.NoSystemBattery) != 0;
            powerWindowsInfo.Text = T("Windows の電源の情報: ", "Windows power status: ") +
                (noBattery ? T("バッテリーを認識していない", "no system battery") : T($"バッテリー {ps.BatteryLifePercent:P0}", $"battery {ps.BatteryLifePercent:P0}")) +
                (ps.PowerLineStatus == PowerLineStatus.Online ? " / AC" : "");
            powerWindowsInfo.ForeColor = noBattery ? Theme.Warning : Theme.Text;
        }

        void WritePower(Guid sub, Guid setting, uint value)
        {
            if (loadingPower) return;
            uint e = PowerSettings.Write(sub, setting, value);
            powerResult.ForeColor = e == 0 ? Theme.Success : Theme.Danger;
            powerResult.Text = e == 0 ? T("設定しました。", "Saved.")
                : T($"設定できませんでした（エラー {e}）。管理者として実行すると変えられる場合があります。",
                    $"Could not save (error {e}). Running as administrator may help.");
        }

        readonly ListView driverList = new ListView { View = View.Details, FullRowSelect = true, HeaderStyle = ColumnHeaderStyle.Nonclickable, ShowItemToolTips = true };
        readonly UiButton checkButton = new UiButton { Glyph = Glyphs.Sync, AutoSize = true };
        readonly UiButton installButton = new UiButton { Primary = true, AutoSize = true, Enabled = false };
        readonly UiButton appButton = new UiButton { Primary = true, Visible = false };
        readonly UiButton uefiButton = new UiButton { Visible = false };
        readonly UiButton sdLoaderButton = new UiButton { Visible = false };
        readonly Label updateStatus = new Label();
        // Kept away from the buttons (a tap meant for them opened it), at the bottom.
        readonly LinkLabel releaseLink = new LinkLabel { Visible = false, Margin = new Padding(3, 24, 3, 3), LinkColor = Theme.Accent, ActiveLinkColor = Theme.AccentPressed };
        Release latest;                       // set by "Check for updates"
        // GitHub sign-in: the releases can be read only by invited accounts (GitHubAuth).
        readonly Label signStatus = new Label();
        readonly UiButton signButton = new UiButton { AutoSize = true };
        readonly UiButton wifiButton = new UiButton { Glyph = Glyphs.Folder, AutoSize = true };
        readonly Label wifiStatus = new Label();
        List<UpdateRow> updates;

        void ShowWifiFirmware()
        {
            bool wifi = WifiFirmware.Present(), bt = WifiFirmware.BluetoothPresent();
            wifiStatus.Text = T($"Wi-Fi: {(wifi ? "あり" : "なし")}、Bluetooth: {(bt ? "あり" : "なし")}", $"Wi-Fi: {(wifi ? "present" : "missing")}, Bluetooth: {(bt ? "present" : "missing")}")
                + (wifi && bt ? "" : T("（自分の Switchroot Linux の /lib/firmware/brcm からコピーしてください）", " (copy them from your own Switchroot Linux /lib/firmware/brcm)"));
        }

        /// <summary>The user's own Wi-Fi firmware + NVRAM, Bluetooth patch (+ wifi-mac.txt) from a folder; never downloaded.</summary>
        async System.Threading.Tasks.Task AddWifiFirmware()
        {
            using var dlg = new FolderBrowserDialog
            {
                Description = T("Switchroot Linux の /lib/firmware/brcm からコピーした brcmfmac4356A3-pcie.bin、.txt、BCM4356A3.hcd があるフォルダーを選んでください。wifi-mac.txt があれば、本体の MAC アドレスも設定します。",
                                "Choose the folder with brcmfmac4356A3-pcie.bin, .txt and BCM4356A3.hcd copied from Switchroot Linux's /lib/firmware/brcm. A wifi-mac.txt there also sets the console's MAC address."),
                UseDescriptionForTitle = true,
            };
            if (dlg.ShowDialog(this) != DialogResult.OK) return;
            wifiButton.Enabled = false;
            try { await WifiFirmware.RunElevatedAsync(dlg.SelectedPath); }
            finally { wifiButton.Enabled = true; ShowWifiFirmware(); LoadDrivers(); }
        }

        PageView BuildDrivers()
        {
            var page = new PageView(T("ドライバー", "Drivers"), Glyphs.Sync);
            StackPanel stack = page.AddStack();
            Theme.StyleList(driverList);
            driverList.Columns.Add(T("デバイス", "Device"), Theme.Px(150));
            driverList.Columns.Add(T("状態", "State"), Theme.Px(100));
            driverList.Columns.Add(T("入っている版", "Installed"), Theme.Px(90));
            driverList.Columns.Add(T("動作中", "Running"), Theme.Px(60));
            driverList.Columns.Add(T("最新", "Latest"), Theme.Px(100));
            driverList.Height = Theme.Px(420);
            var reload = new UiButton { Text = T("再読み込み", "Reload"), Glyph = Glyphs.Refresh, AutoSize = true };
            reload.Click += (_, _) => LoadDrivers();
            checkButton.Text = T("更新を確認", "Check for updates");
            checkButton.Click += async (_, _) => await CheckUpdates();
            installButton.Text = T("更新する", "Update");
            installButton.Click += async (_, _) => await InstallUpdates();
            appButton.Click += async (_, _) => await UpdateApp();
            uefiButton.Click += async (_, _) => await UpdateUefi();
            sdLoaderButton.Click += async (_, _) => await UpdateSdLoader();
            releaseLink.Text = T("リリースのページを開く", "Open the release page");
            releaseLink.LinkClicked += (_, _) => { if (latest != null) OpenInBrowser(latest.PageUrl); };
            signButton.Click += async (_, _) => await SignInOrOut();
            ShowSignIn();
            wifiButton.Text = T("ファームウェア（Wi-Fi・BT）…", "Firmware (Wi-Fi, BT)...");
            wifiButton.Click += async (_, _) => await AddWifiFirmware();
            ShowWifiFirmware();
            updateStatus.Text = T($"コントロールセンター {AppVersion}。「更新を確認」で、GitHub の最新のリリースと比べます。",
                                  $"Control center {AppVersion}. \"Check for updates\" compares with the latest release on GitHub.") +
                                "\n" + UefiLine(Updater.EstimateUefi());

            var update = new Card { Title = T("更新", "Updates") };
            update.Controls.Add(updateStatus);
            update.Controls.Add(new Row(checkButton, installButton, reload));
            update.Controls.Add(appButton);
            update.Controls.Add(uefiButton);
            update.Controls.Add(sdLoaderButton);
            var list = new Card { Title = T("ドライバー", "Drivers") };
            list.Controls.Add(driverList);
            var account = new Card { Title = "GitHub" };
            account.Controls.Add(signStatus);
            account.Controls.Add(new Row(signButton));
            var firmware = new Card { Title = T("ファームウェア", "Firmware") };
            firmware.Controls.Add(wifiStatus);
            firmware.Controls.Add(new Row(wifiButton));
            stack.Controls.Add(update);
            stack.Controls.Add(list);
            stack.Controls.Add(account);
            stack.Controls.Add(firmware);
            stack.Controls.Add(releaseLink);
            return page;
        }

        void ShowSignIn()
        {
            string login = GitHubAuth.SignedIn ? GitHubAuth.Login : null;
            signButton.Text = login != null ? T("サインアウト", "Sign out") : T("GitHub でサインイン", "Sign in with GitHub");
            signStatus.Text = login != null ? T($"GitHub: {login} でサインイン中", $"GitHub: signed in as {login}")
                                            : T("GitHub: サインインしていません", "GitHub: not signed in");
        }

        async System.Threading.Tasks.Task SignInOrOut()
        {
            if (GitHubAuth.SignedIn)
            {
                if (MessageBox.Show(this, T("GitHub からサインアウトしますか？ 更新を確認するには、もう一度サインインが必要になります。",
                                            "Sign out of GitHub? Checking for updates will need a sign-in again."),
                                    T("サインアウト", "Sign out"), MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
                GitHubAuth.SignOut();
                ShowSignIn();
                return;
            }
            using (var form = new GitHubSignInForm())
            {
                if (form.ShowDialog(this) != DialogResult.OK) { ShowSignIn(); return; }
            }
            ShowSignIn();
            await CheckUpdates();
        }

        /// <summary>Edge if it is installed: the default browser of this Windows is still IE11, which GitHub no longer supports.</summary>
        static void OpenInBrowser(string url)
        {
            foreach (Environment.SpecialFolder f in new[] { Environment.SpecialFolder.ProgramFilesX86, Environment.SpecialFolder.ProgramFiles })
            {
                string edge = System.IO.Path.Combine(Environment.GetFolderPath(f), @"Microsoft\Edge\Application\msedge.exe");
                if (System.IO.File.Exists(edge))
                {
                    System.Diagnostics.Process.Start(edge, url)?.Dispose();
                    return;
                }
            }
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(url) { UseShellExecute = true })?.Dispose();
        }

        void LoadDrivers()
        {
            List<DriverRow> rows = DriverStatus.Read(latest);
            if (latest != null) updates = Updater.Compare(latest, rows, Updater.EstimateUefi());
            driverList.BeginUpdate();
            driverList.Items.Clear();
            foreach (DriverRow d in rows)
            {
                UpdateRow u = updates?.Find(x => x.Item.Hwid.Equals(d.HardwareId, StringComparison.OrdinalIgnoreCase));
                // Per instance: of the three I2C controllers only the ones with an older driver are marked.
                bool rowUpdate = u is { Update: true } && !d.ReinstallPending &&
                                 (!Version.TryParse(d.Installed, out Version have) || have < Version.Parse(u.Item.Version));
                string newest = d.ReinstallPending ? T("再起動待ち", "after restart")
                              : u == null ? "" : u.UefiTooOld ? T($"要 UEFI {u.Item.MinUefi}", $"needs {u.Item.MinUefi}")
                              : rowUpdate ? u.Item.Version + " ↑" : u.Item.Version;
                var item = new ListViewItem(new[] { d.Name, d.State, d.Installed, d.Running, newest })
                {
                    ForeColor = !d.Ok ? Theme.Danger : rowUpdate || d.ReinstallPending ? Theme.Accent : Theme.Text,
                    ToolTipText = d.Instance,
                };
                driverList.Items.Add(item);
            }
            driverList.EndUpdate();
            int count = updates?.FindAll(x => x.Update).Count ?? 0;
            installButton.Enabled = count > 0;
            installButton.Text = count > 0 ? T($"更新する（{count} 件）", $"Update ({count})") : T("更新する", "Update");
        }

        async System.Threading.Tasks.Task CheckUpdates()
        {
            checkButton.Enabled = false;
            updateStatus.ForeColor = Theme.Text;
            updateStatus.Text = T("GitHub を確認しています…", "Checking GitHub...");
            try
            {
                latest = await Updater.FetchAsync(null);     // releases/latest (one channel, no beta)
                LoadDrivers();
                int count = updates.FindAll(x => x.Update).Count;
                int pending = updates.Sum(x => x.Pending);
                int uefi = Updater.EstimateUefi();
                updateStatus.Text =
                    T($"最新のリリース: {latest.Tag}", $"Latest release: {latest.Tag}") + "\n" +
                    T($"コントロールセンター: 今 {AppVersion} / 最新 {latest.AppVersion}", $"Control center: {AppVersion} installed / {latest.AppVersion} latest") + "\n" +
                    (count > 0 ? T($"更新できるドライバー: {count} 件（青い行）", $"Driver updates: {count} (blue rows)")
                               : T("ドライバーはすべて最新です。", "All drivers are up to date.")) + "\n" +
                    (pending > 0 ? T($"再起動を待っているデバイス: {pending} 個\n", $"Devices waiting for a restart: {pending}\n") : "") +
                    UefiLine(uefi);
                bool newApp = Updater.AppIsOlder(latest) && latest.AppUrl != null;
                appButton.Visible = newApp;
                appButton.Enabled = true;
                appButton.Text = T($"コントロールセンターを {latest.AppVersion} に更新", $"Update the control center to {latest.AppVersion}");
                // The button only when it can help: a release UEFI, and not known to be RCM or already that version.
                string running = UefiUpdate.RunningVersion();
                bool rcm = running != null && !UefiUpdate.IsHekate(running);
                bool same = running != null && latest.Uefi != null && running == latest.Uefi.Version;
                uefiButton.Visible = latest.Uefi != null && !rcm;
                // Updated by an older control center: the file for the UEFI's settings is still missing.
                uefiFileOnly = same && UefiUpdate.Number(running) >= UefiSettingsFile.FirstUefi && !UefiUpdate.SettingsFileMade;
                uefiButton.Enabled = !same || uefiFileOnly;
                if (latest.Uefi != null)
                    uefiButton.Text = uefiFileOnly ? T("UEFI の設定を保存できるようにする…", "Let the UEFI save its settings...")
                                    : same ? T($"UEFI は最新です（{running}）", $"UEFI is up to date ({running})")
                                    : running != null ? T($"UEFI を {running} から {latest.Uefi.Version} にする…", $"Update the UEFI from {running} to {latest.Uefi.Version}...")
                                    : T($"UEFI を {latest.Uefi.Version} にする（hekate から起動のとき）…", $"UEFI {latest.Uefi.Version} (when booted from hekate)...");
                // SD loader (EFI\Boot\bootaa64.efi): only on Switches that boot through one.
                bool sdSame = SdLoaderUpdate.UpToDate(latest.Sd);
                sdLoaderButton.Visible = latest.Sd != null && SdLoaderUpdate.Present();
                sdLoaderButton.Enabled = !sdSame;
                sdLoaderButton.Text = sdSame ? T("SD ローダーは最新です", "The SD loader is up to date")
                                             : T($"SD ローダーを {latest.Tag} のものにする…", $"Update the SD loader from {latest.Tag}...");
                releaseLink.Visible = true;
            }
            catch (SignInRequiredException e)
            {
                updateStatus.ForeColor = Theme.Danger;
                updateStatus.Text = e.Message + "\n" +
                    T("「GitHub でサインイン」を押してください。招待されていないアカウントでは読めません。",
                      "Press \"Sign in with GitHub\". Accounts that were not invited cannot read it.");
                ShowSignIn();
            }
            catch (Exception e) when (e is System.Net.Http.HttpRequestException || e is System.Threading.Tasks.TaskCanceledException ||
                                      e is System.Text.Json.JsonException || e is System.IO.InvalidDataException || e is KeyNotFoundException)
            {
                updateStatus.ForeColor = Theme.Danger;
                updateStatus.Text = T("確認できませんでした: ", "Could not check: ") + e.Message;
            }
            checkButton.Enabled = true;
        }

        async System.Threading.Tasks.Task InstallUpdates()
        {
            List<UpdateRow> todo = updates?.FindAll(x => x.Update);
            if (latest == null || todo == null || todo.Count == 0) return;
            string list = string.Join("\n", todo.ConvertAll(u => $"・{u.Item.Service}: {u.Installed ?? T("無し", "none")} → {u.Item.Version}" +
                                                               (u.AtNextBoot ? T("（次の起動のとき）", " (at the next boot)") : "")));
            string bootNote = todo.Exists(u => u.AtNextBoot)
                ? T("\n\n「次の起動のとき」のドライバーは使用中なので、今は Windows に登録だけして、次に起動したときに入れ替えます。",
                    "\n\nDrivers marked \"at the next boot\" are in use, so they are only added now and replaced at the next boot.")
                : "";
            if (MessageBox.Show(this,
                    T($"{latest.Tag} から、次のドライバーを入れます。\n\n{list}\n\n管理者の確認が出ます。入れる前に、SHA-256 と署名を確かめます。{bootNote}",
                      $"Install these drivers from {latest.Tag}?\n\n{list}\n\nWindows will ask for administrator approval. SHA-256 and signatures are checked first.{bootNote}"),
                    T("ドライバーの更新", "Driver update"), MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;

            installButton.Enabled = checkButton.Enabled = false;
            int? code = await Updater.RunElevatedAsync(latest.Tag, todo.ConvertAll(u => u.Item.Service));
            updateStatus.ForeColor = code is 0 or Updater.ExitReboot ? Theme.Success : Theme.Danger;
            updateStatus.Text = code switch
            {
                null => T("管理者の確認がキャンセルされました。", "Administrator approval was cancelled."),
                0 => T("更新しました。", "Updated."),
                Updater.ExitReboot => T("更新しました。再起動すると新しいドライバーになります。", "Updated. Restart to finish."),
                _ => T("更新できませんでした。理由は、更新の画面に出ています。", "The update failed; the update window shows why."),
            };
            checkButton.Enabled = true;
            LoadDrivers();
        }

        /// <summary>"UEFI: R442H (hekate)" from SMBIOS, or the DSDT estimate for UEFIs older than R442.</summary>
        static string UefiLine(int estimate)
        {
            string v = UefiUpdate.RunningVersion();
            if (v != null)
                return UefiUpdate.IsHekate(v) ? T($"UEFI: {v}（hekate から起動）", $"UEFI: {v} (booted from hekate)")
                                              : T($"UEFI: {v}（RCM・coreboot から起動）", $"UEFI: {v} (booted from RCM / coreboot)");
            return T($"UEFI: R{estimate} 以降（DSDT のデバイスからの推定。R442 より前の UEFI は版を出しません）",
                     $"UEFI: R{estimate} or later (estimated from the DSDT devices; UEFIs before R442 do not report a version)");
        }

        bool uefiFileOnly;       // the UEFI is up to date, only the file for its settings is missing

        /// <summary>hekate chain only: bl33.bin on the ESP, replaced by the elevated --update-uefi process.</summary>
        async System.Threading.Tasks.Task UpdateUefi()
        {
            if (latest?.Uefi == null) return;
            if (uefiFileOnly)
            {
                if (MessageBox.Show(this,
                        T("UEFI の設定画面で変えた内容（向きや明るさ）を残すための小さなファイルを、ESP に作ります。UEFI は変えません。\n\n管理者の確認が出ます。",
                          "Create a small file on the ESP where the UEFI keeps what you change in its settings screen (rotation, brightness)? The UEFI itself is not changed.\n\nWindows will ask for administrator approval."),
                        T("UEFI の設定", "UEFI settings"), MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
            }
            else if (MessageBox.Show(this,
                    T($"ESP の UEFI（switchroot\\switchwoa\\bl33.bin）を、{latest.Tag} の {latest.Uefi.Version} にします。\n\n" +
                      "hekate から Windows を起動しているときだけ使えます（RCM の ROM は PC で更新してください）。\n" +
                      "今の UEFI は、hekate のメニューの「Windows (previous UEFI)」として残します。新しい UEFI で起動しなかったら、そちらを選んでください。\n\n" +
                      "管理者の確認が出ます。置く前に SHA-256 を確かめます。",
                      $"Replace the UEFI on the ESP (switchroot\\switchwoa\\bl33.bin) with {latest.Uefi.Version} from {latest.Tag}?\n\n" +
                      "Only when Windows is booted from hekate (update an RCM ROM on your PC).\n" +
                      "The current UEFI stays as \"Windows (previous UEFI)\" in the hekate menu; choose it if the new one does not boot.\n\n" +
                      "Windows will ask for administrator approval. The SHA-256 is checked first."),
                    T("UEFI の更新", "UEFI update"), MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
            uefiButton.Enabled = checkButton.Enabled = false;
            bool fileOnly = uefiFileOnly;
            int? code = await UefiUpdate.RunElevatedAsync(latest.Tag);
            updateStatus.ForeColor = code is UefiUpdate.ExitUpdated or UefiUpdate.ExitUpToDate ? Theme.Success : Theme.Danger;
            updateStatus.Text = code switch
            {
                null => T("管理者の確認がキャンセルされました。", "Administrator approval was cancelled."),
                UefiUpdate.ExitUpdated => T($"UEFI を {latest.Uefi.Version} にしました。次に hekate から起動したときに新しくなります。", $"UEFI {latest.Uefi.Version} is in place; it starts at the next boot from hekate."),
                UefiUpdate.ExitUpToDate when fileOnly && UefiUpdate.SettingsFileMade => T("UEFI の設定を保存できるようになりました。", "The UEFI can save its settings now."),
                UefiUpdate.ExitUpToDate => T($"UEFI はもう {latest.Uefi.Version} です。", $"The UEFI is already {latest.Uefi.Version}."),
                UefiUpdate.ExitNotHekate => T("hekate から起動していないので、UEFI は変えていません。RCM の ROM は PC で更新してください。", "Not booted from hekate, so the UEFI was not changed. Update an RCM ROM on your PC."),
                _ => T("UEFI を更新できませんでした。理由は、更新の画面に出ています。", "The UEFI update failed; the update window shows why."),
            };
            uefiButton.Enabled = checkButton.Enabled = true;
        }

        /// <summary>The SD loader on the ESP (EFI\Boot\bootaa64.efi), replaced by the elevated --update-sd-loader process.</summary>
        async System.Threading.Tasks.Task UpdateSdLoader()
        {
            if (latest?.Sd == null) return;
            if (MessageBox.Show(this,
                    T($"SD の起動用ローダー（ESP の EFI\\Boot\\bootaa64.efi）を、{latest.Tag} のものにします。\n\n" +
                      "Windows に SD ホストを見せるローダーです。今のものは bootaa64.efi.prev として残します。" +
                      "新しいローダーで起動しなくなったら、PC で SD の bootaa64.efi.prev を bootaa64.efi に戻してください。\n\n" +
                      "管理者の確認が出ます。置く前に SHA-256 を確かめます。",
                      $"Replace the SD boot loader (EFI\\Boot\\bootaa64.efi on the ESP) with the one from {latest.Tag}?\n\n" +
                      "This loader shows the SD host to Windows. The current one stays as bootaa64.efi.prev; " +
                      "if Windows no longer starts, rename bootaa64.efi.prev back to bootaa64.efi on a PC.\n\n" +
                      "Windows will ask for administrator approval. The SHA-256 is checked first."),
                    T("SD ローダーの更新", "SD loader update"), MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
            sdLoaderButton.Enabled = checkButton.Enabled = false;
            int? code = await SdLoaderUpdate.RunElevatedAsync(latest.Tag);
            updateStatus.ForeColor = code is SdLoaderUpdate.ExitUpdated or SdLoaderUpdate.ExitUpToDate ? Theme.Success : Theme.Danger;
            updateStatus.Text = code switch
            {
                null => T("管理者の確認がキャンセルされました。", "Administrator approval was cancelled."),
                SdLoaderUpdate.ExitUpdated => T("SD ローダーを新しくしました。再起動すると使われます。", "The SD loader is updated; it is used after a restart."),
                SdLoaderUpdate.ExitUpToDate => T("SD ローダーはもう最新です。", "The SD loader is already up to date."),
                SdLoaderUpdate.ExitNoLoader => T("ESP に SD ローダーがないので、何も変えていません。", "There is no SD loader on the ESP, so nothing was changed."),
                _ => T("SD ローダーを更新できませんでした。理由は、更新の画面に出ています。", "The SD loader update failed; the update window shows why."),
            };
            bool same = code is SdLoaderUpdate.ExitUpdated or SdLoaderUpdate.ExitUpToDate;
            if (same) sdLoaderButton.Text = T("SD ローダーは最新です", "The SD loader is up to date");
            sdLoaderButton.Enabled = !same;
            checkButton.Enabled = true;
        }

        async System.Threading.Tasks.Task UpdateApp()
        {
            if (latest == null) return;
            if (MessageBox.Show(this,
                    T($"コントロールセンターを {Application.ProductVersion} から {latest.AppVersion} に更新します。\n\nダウンロードして SHA-256 を確かめたあと、いったん終了して、新しい版で起動し直します。",
                      $"Update the control center from {Application.ProductVersion} to {latest.AppVersion}?\n\nIt is downloaded and its SHA-256 checked; then the control center exits and starts again as the new version."),
                    T("コントロールセンターの更新", "Control center update"), MessageBoxButtons.OKCancel, MessageBoxIcon.Question) != DialogResult.OK) return;
            appButton.Enabled = checkButton.Enabled = installButton.Enabled = false;
            updateStatus.ForeColor = Theme.Text;
            updateStatus.Text = T($"{latest.AppFile} をダウンロードしています…", $"Downloading {latest.AppFile}...");
            try
            {
                string exe = await Updater.DownloadAppAsync(latest);
                Updater.StartSelfUpdate(exe);
                Application.Exit();
            }
            catch (Exception e) when (e is System.Net.Http.HttpRequestException || e is System.Threading.Tasks.TaskCanceledException ||
                                      e is System.IO.IOException || e is UnauthorizedAccessException || e is System.ComponentModel.Win32Exception ||
                                      e is SignInRequiredException)
            {
                updateStatus.ForeColor = Theme.Danger;
                updateStatus.Text = T("コントロールセンターを更新できませんでした: ", "Could not update the control center: ") + e.Message;
                appButton.Enabled = checkButton.Enabled = true;
                LoadDrivers();
            }
        }

        readonly Label crashText = new Label(), reportSaved = new Label();
        readonly UiButton reportButton = new UiButton { Primary = true, AutoSize = true };
        readonly UiButton reportFolder = new UiButton { Glyph = Glyphs.Folder, AutoSize = true, Visible = false };
        readonly UiButton reportIssue = new UiButton { AutoSize = true, Visible = false };
        readonly UiButton reportDumps = new UiButton { AutoSize = true, Visible = false };
        string reportPath;
        bool reportShown;                  // the box holds the saved report: do not replace it with the short state
        readonly TextBox reportBox = new TextBox { Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Both, WordWrap = false };

        PageView BuildLogs()
        {
            var page = new PageView(T("記録", "Logs"), Glyphs.Document) { Padding = new Padding(Theme.Px(16)) };
            var top = new Card { Title = T("問題を報告", "Report a problem"), Dock = DockStyle.Top };
            top.Controls.Add(new Label
            {
                Text = T("ドライバーの状態、ブルースクリーン、エラー、止まったアプリの名前を 1 つの ZIP にまとめて、デスクトップに保存します。どこにも送信しません。" +
                         "ユーザー名、パソコンの名前、Wi-Fi や Bluetooth のアドレス、Wi-Fi の名前は自動で消します。内容は下で確かめられます。",
                         "Puts the driver states, blue screens, errors and the names of crashed programs into one ZIP on the desktop. Nothing is sent. " +
                         "User name, computer name, Wi-Fi and Bluetooth addresses and Wi-Fi names are removed. Check the content below.")
            });
            crashText.Text = "";
            top.Controls.Add(crashText);
            reportButton.Text = T("報告を作る", "Create the report");
            reportFolder.Text = T("保存した場所を開く", "Show the file");
            reportIssue.Text = T("GitHub に書く", "Write on GitHub");
            reportDumps.Text = T("メモリダンプを保存", "Save memory dumps");
            reportButton.Click += async (_, _) => await MakeReport();
            reportFolder.Click += (_, _) =>
            {
                if (reportPath != null) System.Diagnostics.Process.Start("explorer.exe", $"/select,\"{reportPath}\"")?.Dispose();
            };
            reportIssue.Click += (_, _) => OpenInBrowser(IssueUrl());
            reportDumps.Click += async (_, _) => await SaveDumps();
            top.Controls.Add(new Row(reportButton, reportFolder, reportIssue, reportDumps));
            top.Controls.Add(reportSaved);
            Theme.StyleLog(reportBox);
            reportBox.Height = Theme.Px(200);
            var report = new Card { Title = T("今の状態", "Current state"), Dock = DockStyle.Fill, FillLast = true };
            report.Controls.Add(reportBox);
            var gap = new Panel { Dock = DockStyle.Top, Height = Theme.Px(12), BackColor = Theme.Background };
            page.Controls.Add(report);     // Fill: docked last
            page.Controls.Add(gap);
            page.Controls.Add(top);
            page.Layout += (_, _) => { if (top.Width > 0) top.Height = top.HeightFor(top.Width); };
            return page;
        }

        static string BoxText(string text) => text.Replace("\n", Environment.NewLine).Replace("\r\r", "\r");

        async void LoadReport()
        {
            if (!reportShown) reportBox.Text = BoxText(DiagnosticReport.BuildText(usage, false));
            List<Crash> crashes = await System.Threading.Tasks.Task.Run(() => EventReport.Crashes());
            if (IsDisposed) return;
            var blue = crashes.FindAll(c => c.Code != 0);
            crashText.Text = blue.Count == 0
                ? T("過去 30 日のブルースクリーン: なし", "Blue screens in the last 30 days: none")
                : T("過去 30 日のブルースクリーン（新しい順）:", "Blue screens in the last 30 days, newest first:") + "\n" +
                  string.Join("\n", blue.GetRange(0, Math.Min(3, blue.Count)).ConvertAll(c => $"{c.Time:yyyy-MM-dd HH:mm}  {c.Name} (0x{c.Code:X})")) +
                  (blue.Count > 3 ? "\n" + T($"ほか {blue.Count - 3} 件", $"and {blue.Count - 3} more") : "");
            reportDumps.Visible = blue.Count > 0;
        }

        async System.Threading.Tasks.Task MakeReport()
        {
            reportButton.Enabled = false;
            reportSaved.ForeColor = Theme.Text;
            reportSaved.Text = T("記録を集めています…", "Collecting...");
            try
            {
                string folder = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
                (string text, string path) = await System.Threading.Tasks.Task.Run(() =>
                {
                    string t = DiagnosticReport.BuildText(usage, true);
                    return (t, ReportFiles.Save(folder, t, DiagnosticReport.NewRedactor()));
                });
                if (IsDisposed) return;
                reportBox.Text = BoxText(text);
                reportShown = true;
                reportPath = path;
                reportFolder.Visible = reportIssue.Visible = true;
                reportSaved.Text = T("デスクトップに保存しました: ", "Saved to the desktop: ") + System.IO.Path.GetFileName(path) + "\n" +
                                   T("GitHub に書くときは、この ZIP を本文の欄に入れてください。だれでも見られるので、先に下の内容を確かめてください。",
                                     "To report on GitHub, drop this ZIP into the text field. Everybody can see it, so check the content below first.");
            }
            catch (Exception e) when (e is System.IO.IOException || e is UnauthorizedAccessException || e is System.Security.SecurityException)
            {
                reportSaved.ForeColor = Theme.Danger;
                reportSaved.Text = T("保存できませんでした: ", "Could not save: ") + e.Message;
            }
            finally { reportButton.Enabled = true; }
        }

        async System.Threading.Tasks.Task SaveDumps()
        {
            if (MessageBox.Show(this, T("メモリダンプには、止まったときのメモリの一部がそのまま入ります。個人情報が含まれることがあるので、GitHub などの公開の場所には載せないでください。\n\n報告の ZIP とは別のファイルに保存しますか？",
                                        "Memory dumps hold a part of the memory as it was at the blue screen. They can contain personal data: do not put them in public places such as GitHub.\n\nSave them to a file of their own?"),
                                Text, MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
            string path = System.IO.Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory), $"SwitchCenter-dumps-{DateTime.Now:yyyyMMdd-HHmmss}.zip");
            reportDumps.Enabled = false;
            int? result = await ReportFiles.CopyDumpsElevatedAsync(path);
            if (IsDisposed) return;
            reportDumps.Enabled = true;
            reportSaved.ForeColor = result is 0 or 3 or null ? Theme.Text : Theme.Danger;
            reportSaved.Text = result switch
            {
                0 => T("デスクトップに保存しました（公開しないでください）: ", "Saved to the desktop (do not publish): ") + System.IO.Path.GetFileName(path),
                3 => T("メモリダンプはありませんでした。ブルースクリーンの種類は、報告の ZIP に入ります。", "There are no memory dumps. The report ZIP has the kinds of blue screens."),
                null => T("取り消しました。", "Cancelled."),
                _ => T("メモリダンプを保存できませんでした。", "Could not save the memory dumps."),
            };
        }

        /// <summary>A new issue with headings to fill in. Only versions go into the address.</summary>
        static string IssueUrl()
        {
            string body = T("## 何が起きましたか\n\n\n## どうすると起きますか\n\n\n## 最後に変えたもの（更新、機器など）\n\n\n## 報告のファイル\nデスクトップの SwitchCenter-report-….zip をここに入れてください。\n",
                            "## What happened\n\n\n## How to make it happen\n\n\n## What you changed last (updates, devices)\n\n\n## Report file\nDrop SwitchCenter-report-….zip from the desktop here.\n") +
                          $"\nSwitchCenter {AppVersion}, UEFI {UefiUpdate.RunningVersion() ?? "?"}\n";
            return "https://github.com/hayato41200/Windows-for-Switch-Drivers/issues/new?body=" + Uri.EscapeDataString(body);
        }

        void RefreshSensors()
        {
            Sensors.Status s = auto.Last;
            autoBright.Checked = auto.AutoBrightness;     // the tray menu may have changed them
            autoRotate.Checked = auto.AutoRotate;
            if (s == null)
            {
                sensorValues.Text = T("センサーのドライバーに接続できません（UEFI R379 以降と switchsensor が必要）。",
                                      "Cannot reach the sensor driver (needs UEFI R379 or later and switchsensor).") +
                                    (auto.LastError != null ? $" ({auto.LastError})" : "");
                autoBright.Enabled = autoBright.Checked;
                autoRotate.Enabled = autoRotate.Checked;
                return;
            }
            autoBright.Enabled = s.LightValid || autoBright.Checked;
            autoRotate.Enabled = s.AccelValid || autoRotate.Checked;
            string light = s.LightValid
                ? $"{s.Lux:0.#} lux (DATA0 {s.Data0}, DATA1 {s.Data1}, x{s.Gain}) -> {AutoScreen.PercentForLux(s.Lux)}%"
                : T("なし", "none");
            string tilt = s.AccelValid
                ? $"X {s.X}  Y {s.Y}  Z {s.Z} mg  " + T("上の軸: ", "up: ") + (AutoScreen.UpAxisName(s) ?? T("不明（平ら・斜め）", "unclear (flat or tilted)"))
                : T("なし", "none") + $" (ID {s.ImuId:X2})";
            string orientation = Display.Current() is int o ? $"{o * 90}°" : "—";
            sensorValues.Text = T("明るさセンサー: ", "Light sensor: ") + light + "\n" +
                                T("傾きセンサー: ", "Tilt sensor: ") + tilt + "\n" +
                                T("今の画面の向き: ", "Screen orientation now: ") + orientation;
        }

        void ApplyBrightness()
        {
            if (autoBright.Checked) autoBright.Checked = false;     // a manual choice turns the automatic one off
            try { Backlight.Set(Backlight.PercentToLevel(brightnessBar.Value)); }
            catch (Win32Exception e) { brightnessLabel.Text = T("明るさを変えられませんでした: ", "Could not change the brightness: ") + e.Message; }
        }

        // ------------------------------------------------------------- refresh

        public void RefreshAll() => RefreshAll(null, null);

        public void RefreshAll(CpuClock.Profile[] profiles, Func<CpuClock.Profile, string> label)
        {
            if (profiles != null && profileButtons.Count != profiles.Length + 1) BuildProfileButtons(profiles, label);   // + automatic
            if (!Visible) return;

            CpuClock.Status cpu = null;
            try { cpu = CpuClock.GetStatus(); } catch (Win32Exception) { }
            Backlight.Status light = null;
            try { light = Backlight.Get(); } catch (Win32Exception) { }
            foreach (JoyConRow row in joyRows) row.RefreshState();
            BatteryInfo battery = BatteryInfo.Read();
            int? fan = FanInfo.Percent;
            FanControl.Status fanStatus = null;
            try { fanStatus = FanControl.Get(); } catch (Win32Exception) { }
            if (fanStatus != null) fan = fanStatus.Percent;
            RefreshFan(fanStatus);
            RefreshGpu();
            RefreshGpuTiles();

            cpuValue.Text = cpu != null ? $"{cpu.Khz / 1000.0:0} MHz" : "—";
            tempValue.Text = cpu is { TempValid: true } ? $"{cpu.TempSoC}℃" : "—";
            tempValue.ForeColor = cpu is { TempValid: true, TempSoC: >= 70 } ? Theme.Danger : Theme.Text;
            batteryValue.Text = battery.Percent is int pct ? $"{pct}%" : "—";
            brightValue.Text = light != null ? $"{Backlight.LevelToPercent(light.Level)}%" : "—";
            loadValue.Text = usage.Total is int load ? $"{load}%" : "—";
            memoryValue.Text = usage.MemoryTotalMb > 0 ? $"{usage.MemoryUsedMb / 1024.0:0.0}/{usage.MemoryTotalMb / 1024.0:0.0} GB" : "—";

            string cores = usage.PerCore.Length > 0 ? string.Join("  ", Array.ConvertAll(usage.PerCore, c => c + "%")) : "—";
            string limit = cpu == null ? "—" : cpu.Throttled ? T("制限中（標準に下げています）", "active (held at standard)") : T("なし", "none");
            details.Text =
                T("コアごとの使用率: ", "Usage per core: ") + cores + "\n" +
                T("CPU の電圧: ", "CPU voltage: ") + (cpu != null ? cpu.Mv + " mV" : "—") + "\n" +
                T("基板の温度: ", "Board temperature: ") + (cpu is { TempValid: true } ? cpu.TempBoard + "℃" : "—") +
                T("    ファン: ", "    Fan: ") + (fan is int f ? f + "%" : "—") +
                (fanStatus is { Manual: true } ? T("（手動）", " (manual)") : "") + "\n" +
                T("電源: ", "Power: ") + battery.PowerText +
                T("    バッテリーの電圧: ", "    Battery voltage: ") + (battery.Millivolts is int mv ? mv + " mV" : "—") + "\n" +
                "USB-C: " + battery.UsbcText + "\n" +
                T("温度による制限: ", "Thermal limit: ") + limit +
                "\n" + T("電池による制限: ", "Battery limit: ") + (cpu == null ? "—" : cpu.WeakCharger ? T("制限中（充電が追いつかない）", "active (the charger cannot keep up)") :
                    cpu.BatteryLow ? T("制限中（電池が残りわずか）", "active (battery nearly empty)") : T("なし", "none"));

            if (cpu != null)
            {
                updatingRadios = true;
                foreach (RadioButton r in profileButtons)
                {
                    int tag = (int)r.Tag;
                    r.Checked = tag == CpuClock.AutoIndex ? cpu.Auto : !cpu.Auto && tag == cpu.Requested;
                    r.Font = tag == cpu.Active ? bodyBoldFont : bodyFont;
                    if (tag == CpuClock.AutoIndex) r.Visible = cpu.AutoSupported;
                }
                updatingRadios = false;
                autoCap.Visible = autoCapLabel.Visible = cpu.AutoSupported;
                if (cpu.AutoSupported && !autoCap.DroppedDown)
                {
                    updatingAutoCap = true;
                    autoCap.SelectedIndex = autoCapIndexes.IndexOf(cpu.Auto ? cpu.AutoMax : GetAutoMax?.Invoke() ?? 3);
                    updatingAutoCap = false;
                }
                perfStatus.Text = T("今: ", "Now: ") + $"{cpu.Khz / 1000.0:0.0} MHz / {cpu.Mv} mV" +
                                  (cpu.Auto ? T($"（自動、負荷 {cpu.LoadMax}%）", $" (automatic, load {cpu.LoadMax}%)") : "") +
                                  (cpu.Throttled ? T("（温度で標準に制限中）", " (held at standard: too hot)") :
                                   cpu.WeakCharger ? T("（充電が追いつかないため制限中）", " (held down: the charger cannot keep up)") :
                                   cpu.BatteryLow ? T("（電池が残りわずかのため制限中）", " (held down: battery nearly empty)") : "");
            }
            else
            {
                perfStatus.Text = T("CPU のドライバーに接続できません。", "Cannot reach the CPU clock driver.");
            }

            if (light != null)
            {
                if (!brightnessApply.Enabled && !brightnessBar.Capture)
                {
                    updatingBar = true;
                    brightnessBar.Value = Math.Clamp(Backlight.LevelToPercent(light.Level), brightnessBar.Minimum, brightnessBar.Maximum);
                    brightnessLabel.Text = T("明るさ: ", "Brightness: ") + $"{brightnessBar.Value}%";
                    updatingBar = false;
                }
                displayState.Text = T("画面の状態: ", "Display: ") + light.DisplayState switch
                {
                    0 => T("オフ", "off"),
                    2 => T("暗くしている", "dimmed"),
                    _ => T("オン", "on"),
                };
                brightnessBar.Enabled = !autoBright.Checked;
            }
            else
            {
                brightnessLabel.Text = T("バックライトのドライバーに接続できません（ファンのドライバー v2 と UEFI R376 以降が必要）。",
                                         "Cannot reach the backlight driver (needs the fan driver v2 and UEFI R376 or later).");
                brightnessBar.Enabled = false;
            }
        }

        protected override void Dispose(bool disposing)
        {
            if (disposing)
            {
                timer.Dispose();
                brightnessApply.Dispose();
                fanApply.Dispose();
                sensorTimer.Dispose();
            }
            base.Dispose(disposing);
        }
    }

    /// <summary>SoC temperature, CPU clock, CPU usage and GPU usage of the last 1 minute to 1 hour
    /// (0.16.1: chosen with the buttons on top). One sample every 2 s; a longer range draws averages.</summary>
    sealed class HistoryChart : Control
    {
        const int Points = 150, Capacity = 60 * 30;      // points drawn; samples kept (1 hour)
        const string SettingsKey = @"Software\SwitchWOA\SwitchClock";
        static readonly int[] Ranges = { 1, 3, 5, 15, 30, 60 };
        readonly Queue<(int? temp, int mhz, int? load, int? gpu)> samples = new Queue<(int?, int, int?, int?)>();
        readonly List<RadioButton> buttons = new List<RadioButton>();
        long added;             // samples ever added: keeps the averaged groups from shifting
        int minutes = 5;

        /// <summary>Another range was chosen.</summary>
        public event Action RangeChanged;

        static string RangeName(int m) => m == 60 ? T("1 時間", "1 hour") : T($"{m} 分", $"{m} min");
        public string RangeTitle => minutes == 60 ? T("直近 1 時間", "Last hour") : T($"直近 {minutes} 分", minutes == 1 ? "Last minute" : $"Last {minutes} minutes");

        public HistoryChart()
        {
            DoubleBuffered = true;
            BackColor = Theme.Surface;
            try
            {
                using Microsoft.Win32.RegistryKey k = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(SettingsKey);
                if (k?.GetValue("ChartMinutes") is int saved && Array.IndexOf(Ranges, saved) >= 0) minutes = saved;
            }
            catch (Exception) { }       // no setting: 5 minutes
            foreach (int m in Ranges)
            {
                var b = new RadioButton
                {
                    Appearance = Appearance.Button, FlatStyle = FlatStyle.Flat, Text = RangeName(m), Font = Theme.Small,
                    TextAlign = ContentAlignment.MiddleCenter, AutoSize = false, Checked = m == minutes, Tag = m,
                };
                b.FlatAppearance.BorderColor = Theme.Border;
                b.FlatAppearance.CheckedBackColor = Theme.Accent;
                ColorButton(b);
                b.CheckedChanged += (_, _) => { ColorButton(b); if (b.Checked) SetRange((int)b.Tag); };
                buttons.Add(b);
                Controls.Add(b);
            }
        }

        static void ColorButton(RadioButton b)
        {
            b.BackColor = b.Checked ? Theme.Accent : Theme.Surface;
            b.ForeColor = b.Checked ? Color.White : Theme.Text;
        }

        static int ButtonHeight => Theme.Px(34);

        protected override void OnLayout(LayoutEventArgs e)
        {
            base.OnLayout(e);
            int gap = Theme.Px(6), w = Math.Min(Theme.Px(84), (Width - gap * (Ranges.Length - 1)) / Ranges.Length);
            for (int i = 0; i < buttons.Count; i++) buttons[i].SetBounds(i * (w + gap), 0, w, ButtonHeight);
        }

        void SetRange(int value)
        {
            if (value == minutes) return;
            minutes = value;
            try
            {
                using Microsoft.Win32.RegistryKey k = Microsoft.Win32.Registry.CurrentUser.CreateSubKey(SettingsKey);
                k.SetValue("ChartMinutes", value);
            }
            catch (Exception) { }       // not remembered, still shown
            RangeChanged?.Invoke();
            Invalidate();
        }

        /// <summary>The chosen range as at most Points + 1 groups of samples; pos 0..1 is the place from left to right.</summary>
        List<(float pos, float? temp, float mhz, float? load, float? gpu)> Groups()
        {
            var result = new List<(float, float?, float, float?, float?)>();
            int window = minutes * 30, size = Math.Max(1, window / Points), skip = Math.Max(0, samples.Count - window);
            long number = added - samples.Count, first = added - window;
            float tempSum = 0, mhzSum = 0, loadSum = 0, gpuSum = 0, posSum = 0;
            int n = 0, tempN = 0, loadN = 0, gpuN = 0;
            void Close()
            {
                if (n == 0) return;
                result.Add((posSum / n, tempN > 0 ? tempSum / tempN : null, mhzSum / n, loadN > 0 ? loadSum / loadN : null, gpuN > 0 ? gpuSum / gpuN : null));
                tempSum = mhzSum = loadSum = gpuSum = posSum = 0;
                n = tempN = loadN = gpuN = 0;
            }
            foreach (var (temp, mhz, load, gpu) in samples)
            {
                long at = number++;
                if (skip-- > 0) continue;
                if (at % size == 0) Close();
                n++;
                posSum += (at - first) / (float)(window - 1);
                mhzSum += mhz;
                if (temp is int t) { tempSum += t; tempN++; }
                if (load is int l) { loadSum += l; loadN++; }
                if (gpu is int u) { gpuSum += u; gpuN++; }
            }
            Close();
            return result;
        }

        public void Add(int? temp, int mhz, int? load, int? gpu)
        {
            samples.Enqueue((temp, mhz, load, gpu));
            added++;
            while (samples.Count > Capacity) samples.Dequeue();
            Invalidate();
        }

        public void CopyFrom(HistoryChart other)
        {
            samples.Clear();
            foreach (var s in other.samples) samples.Enqueue(s);
            added = other.added;
            Invalidate();
        }

        static readonly Color TempColor = Color.FromArgb(209, 52, 56), ClockColor = Theme.Accent, LoadColor = Color.FromArgb(16, 137, 62), GpuColor = Color.FromArgb(136, 23, 152);
        static readonly Font AxisFont = new Font("Segoe UI", 8f);

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            Graphics g = e.Graphics;
            g.SmoothingMode = SmoothingMode.AntiAlias;

            // Legend under the range buttons: a short line in each colour and its name.
            int lx = 0, legendTop = ButtonHeight + Theme.Px(8), legend = Theme.Small.Height + Theme.Px(8);
            bool gpuSeen = false;
            foreach (var s in samples) gpuSeen |= s.gpu != null;
            var names = new List<(Color, string)> { (TempColor, gpuSeen ? T("温度", "Temp.") : T("温度 30〜90℃", "Temperature 30-90℃")), (ClockColor, T("クロック", "Clock")),
                                                    (LoadColor, gpuSeen ? T("CPU 使用率", "CPU usage") : T("使用率", "Usage")) };
            if (gpuSeen) names.Add((GpuColor, T("GPU 使用率", "GPU usage")));
            foreach (var (color, name) in names)
            {
                using (var p = new Pen(color, 3f)) g.DrawLine(p, lx, legendTop + legend / 2, lx + Theme.Px(16), legendTop + legend / 2);
                lx += Theme.Px(20);
                Size ts = TextRenderer.MeasureText(name, Theme.Small);
                TextRenderer.DrawText(g, name, Theme.Small, new Point(lx, legendTop + (legend - ts.Height) / 2), Theme.TextSecondary);
                lx += ts.Width + Theme.Px(12);
            }

            int axis = TextRenderer.MeasureText("2000", AxisFont).Width + Theme.Px(4);
            int top = legendTop + legend + Theme.Px(6);
            var area = new Rectangle(axis, top, Math.Max(10, Width - 2 * axis), Math.Max(10, Height - top - Theme.Px(8)));
            using var grid = new Pen(Theme.Border);
            for (int i = 0; i <= 4; i++)
            {
                int y = area.Top + area.Height * i / 4;
                g.DrawLine(grid, area.Left, y, area.Right, y);
                int th = AxisFont.Height;
                TextRenderer.DrawText(g, $"{90 - i * 15}℃", AxisFont, new Point(0, y - th / 2), TempColor);               // 30..90 C
                TextRenderer.DrawText(g, $"{2000 - i * 400}", AxisFont, new Point(area.Right + Theme.Px(4), y - th / 2), ClockColor); // 400..2000 MHz
            }
            var groups = Groups();
            if (groups.Count < 2) return;
            var tempPts = new List<PointF>();
            var mhzPts = new List<PointF>();
            var loadPts = new List<PointF>();
            var gpuPts = new List<PointF>();
            foreach (var (pos, temp, mhz, load, gpu) in groups)
            {
                float x = area.Left + area.Width * pos;
                if (temp is float t) tempPts.Add(new PointF(x, area.Bottom - area.Height * (Math.Clamp(t, 30, 90) - 30) / 60f));
                mhzPts.Add(new PointF(x, area.Bottom - area.Height * (Math.Clamp(mhz, 400, 2000) - 400) / 1600f));
                if (load is float l) loadPts.Add(new PointF(x, area.Bottom - area.Height * Math.Clamp(l, 0, 100) / 100f));
                if (gpu is float u) gpuPts.Add(new PointF(x, area.Bottom - area.Height * Math.Clamp(u, 0, 100) / 100f));
            }
            using var bluePen = new Pen(ClockColor, 2f * Theme.K);
            using var redPen = new Pen(TempColor, 2f * Theme.K);
            using var greenPen = new Pen(LoadColor, 1.5f * Theme.K);
            using var purplePen = new Pen(GpuColor, 1.5f * Theme.K);
            if (gpuPts.Count >= 2) g.DrawLines(purplePen, gpuPts.ToArray());
            if (loadPts.Count >= 2) g.DrawLines(greenPen, loadPts.ToArray());
            if (mhzPts.Count >= 2) g.DrawLines(bluePen, mhzPts.ToArray());
            if (tempPts.Count >= 2) g.DrawLines(redPen, tempPts.ToArray());
        }
    }
}
