// Shared look of SwitchCenter and SwitchPatcher (2026-11 redesign): a light
// theme close to the Windows 11 Settings app - light grey page, white rounded
// cards, the Windows blue accent - with owner-drawn controls that are big
// enough for a finger on the Switch's touch screen.
//
// Layout: StackPanel (a scrolling page) and VBox/Card (a column) place their
// children from top to bottom at full width and size them from their content
// (labels wrap). A child's Margin.Left above the default 3 indents it and its
// Margin.Top above 3 adds space above it.
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Text;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Windows.Forms;

namespace SwitchCenter
{
    static class Theme
    {
        public static readonly Color Background = Color.FromArgb(243, 243, 243);
        public static readonly Color Surface = Color.White;
        public static readonly Color SurfaceAlt = Color.FromArgb(249, 249, 249);
        public static readonly Color Border = Color.FromArgb(224, 224, 224);
        public static readonly Color Text = Color.FromArgb(27, 27, 27);
        public static readonly Color TextSecondary = Color.FromArgb(96, 96, 96);
        public static readonly Color TextDisabled = Color.FromArgb(160, 160, 160);
        public static readonly Color Accent = Color.FromArgb(0, 103, 192);
        public static readonly Color AccentHover = Color.FromArgb(25, 117, 197);
        public static readonly Color AccentPressed = Color.FromArgb(0, 84, 158);
        public static readonly Color AccentSoft = Color.FromArgb(226, 239, 251);
        public static readonly Color Pressed = Color.FromArgb(235, 235, 235);
        public static readonly Color Danger = Color.FromArgb(196, 43, 28);
        public static readonly Color Warning = Color.FromArgb(157, 93, 0);
        public static readonly Color WarningSoft = Color.FromArgb(255, 246, 214);
        public static readonly Color Success = Color.FromArgb(15, 123, 15);

        static float? scale;
        /// <summary>System DPI / 96 (the apps are system-DPI aware).</summary>
        public static float K
        {
            get
            {
                if (scale == null)
                {
                    try { using Graphics g = Graphics.FromHwnd(IntPtr.Zero); scale = g.DpiX / 96f; }
                    catch (Exception) { scale = 1f; }
                }
                return scale.Value;
            }
        }

        public static int Px(float v) => (int)Math.Round(v * K);

        static HashSet<string> families;
        static bool Has(string family)
        {
            if (families == null)
            {
                using var installed = new InstalledFontCollection();
                families = new HashSet<string>(installed.Families.Select(f => f.Name), StringComparer.OrdinalIgnoreCase);
            }
            return families.Contains(family);
        }

        static Font Ui(float size, bool bold = false) => new Font("Yu Gothic UI", size, bold ? FontStyle.Bold : FontStyle.Regular);
        static Font Semi(float size) => Has("Yu Gothic UI Semibold") ? new Font("Yu Gothic UI Semibold", size) : Ui(size, true);

        // Shared, never disposed (forms are rebuilt when the language changes).
        public static readonly Font Body = Ui(10.5f);
        public static readonly Font BodyBold = Semi(10.5f);
        public static readonly Font Small = Ui(9f);
        public static readonly Font CardTitle = Semi(12f);
        public static readonly Font PageTitle = Semi(18f);
        public static readonly Font NavLabel = Ui(9f);
        public static readonly Font NavLabelBold = Semi(9f);
        public static readonly Font Value = new Font(Has("Segoe UI Semibold") ? "Segoe UI Semibold" : "Segoe UI", 21f, FontStyle.Regular);
        public static readonly Font Mono = new Font("Consolas", 9f);

        /// <summary>Segoe Fluent Icons (Windows 11) or Segoe MDL2 Assets (Windows 10): the same code points for these glyphs.</summary>
        public static string IconFamily => Has("Segoe Fluent Icons") ? "Segoe Fluent Icons" : Has("Segoe MDL2 Assets") ? "Segoe MDL2 Assets" : null;
        static Font icon;
        public static Font Icon => icon ??= IconFamily != null ? new Font(IconFamily, 15f) : Ui(12f);

        public static GraphicsPath Round(RectangleF r, float radius)
        {
            var p = new GraphicsPath();
            float d = Math.Min(radius * 2, Math.Min(r.Width, r.Height));
            if (d <= 0.5f) { p.AddRectangle(r); return p; }
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.Right - d, r.Y, d, d, 270, 90);
            p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90);
            p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
            p.CloseFigure();
            return p;
        }

        public static Color BackOf(Control c)
        {
            for (Control p = c.Parent; p != null; p = p.Parent)
                if (p.BackColor.A == 255) return p.BackColor;
            return Background;
        }

        public static void StyleForm(Form f)
        {
            f.BackColor = Background;
            f.ForeColor = Text;
            f.Font = Body;
            f.AutoScaleMode = AutoScaleMode.None;
        }

        public static void StyleCombo(ComboBox c)
        {
            c.Font = Body;
            c.DrawMode = DrawMode.OwnerDrawFixed;
            c.ItemHeight = Px(34);
            c.BackColor = Surface;
            c.DrawItem += (_, e) =>
            {
                bool edit = (e.State & DrawItemState.ComboBoxEdit) != 0;
                bool selected = !edit && (e.State & DrawItemState.Selected) != 0;
                using (var b = new SolidBrush(selected ? AccentSoft : Surface)) e.Graphics.FillRectangle(b, e.Bounds);
                if (e.Index < 0) return;
                Rectangle r = e.Bounds;
                r.Inflate(-Px(8), 0);
                TextRenderer.DrawText(e.Graphics, c.GetItemText(c.Items[e.Index]), c.Font, r, c.Enabled ? Text : TextDisabled,
                                      TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
            };
        }

        public static void StyleList(ListView l)
        {
            l.BorderStyle = BorderStyle.None;
            l.Font = Body;
            l.BackColor = Surface;
            l.SmallImageList = new ImageList { ImageSize = new Size(1, Px(36)) };    // taller rows for a finger
        }

        public static void StyleLog(TextBox t)
        {
            t.BorderStyle = BorderStyle.None;
            t.BackColor = Surface;
            t.ForeColor = Text;
            t.Font = Mono;
        }

        /// <summary>A small grey explanation.</summary>
        public static Label Note(string text) => new Label { Text = text, Font = Small, ForeColor = TextSecondary };
    }

    /// <summary>Glyphs of Segoe Fluent Icons / Segoe MDL2 Assets.</summary>
    static class Glyphs
    {
        public const string Home = "", Speed = "", Display = "", Power = "", Sync = "",
                            Document = "", Refresh = "", Folder = "", Check = "", Rotate = "",
                            Controller = "\ue7fc", Menu = "\ue71d", Brightness = "", Back = "", Forward = "";
    }

    /// <summary>Controls that know how tall they are for a width.</summary>
    interface IAutoHeight { int HeightFor(int width); }

    static class UiLayout
    {
        static readonly MethodInfo getState = typeof(Control).GetMethods(BindingFlags.Instance | BindingFlags.NonPublic)
            .FirstOrDefault(m => m.Name == "GetState" && m.GetParameters().Length == 1);
        static readonly object[] visibleFlag = VisibleFlag();
        static readonly ConditionalWeakTable<Control, StrongBox<bool>> lastShown = new ConditionalWeakTable<Control, StrongBox<bool>>();

        static object[] VisibleFlag()
        {
            if (getState == null) return null;
            Type t = getState.GetParameters()[0].ParameterType;
            return new[] { t.IsEnum ? Enum.ToObject(t, 2) : Convert.ChangeType(2, t) };    // States.Visible
        }

        /// <summary>The control's own Visible (Control.Visible is false while a parent is hidden).</summary>
        public static bool Shown(Control c)
        {
            if (visibleFlag != null)
            {
                try { return (bool)getState.Invoke(c, visibleFlag); }
                catch (Exception) { }
            }
            return c.Visible;
        }

        /// <summary>True when the control itself was shown or hidden, not only a parent (a page switch
        /// raises VisibleChanged on every control of the page; those need no new layout).</summary>
        public static bool OwnVisibilityChanged(Control c)
        {
            bool now = Shown(c);
            StrongBox<bool> last = lastShown.GetValue(c, _ => new StrongBox<bool>(!now));
            if (last.Value == now) return false;
            last.Value = now;
            return true;
        }

        public static int HeightFor(Control c, int width)
        {
            switch (c)
            {
                case IAutoHeight a: return a.HeightFor(width);
                case Label l:
                    if (string.IsNullOrEmpty(l.Text)) return 0;
                    // The label's own measure (its renderer and line spacing), plus a little room for descenders.
                    return l.GetPreferredSize(new Size(Math.Max(1, width), 0)).Height + Theme.Px(4);
                case FlowLayoutPanel f: return f.GetPreferredSize(new Size(width, 0)).Height;
                default: return c.Height;
            }
        }

        /// <summary>Lay out again from this control up to the form (a text or visibility changed).</summary>
        public static void Relayout(Control from)
        {
            Invalidate(from);
            for (Control p = from; p != null && p is not Form; p = p.Parent) p.PerformLayout();
        }

        /// <summary>Forget the remembered heights of the columns from this control up.</summary>
        public static void Invalidate(Control from)
        {
            for (Control p = from; p != null && p is not Form; p = p.Parent)
                if (p is VBox box) box.Forget();
        }

        /// <summary>Places the shown children of a column; returns the height used.</summary>
        public static int Column(Control box, int width, int top, int gap, bool fillLast, bool apply, int originY = 0)
        {
            Padding pad = box.Padding;
            int inner = width - pad.Horizontal;
            int y = top;
            bool first = true;
            var shown = new List<Control>();
            foreach (Control c in box.Controls)
            {
                if (c is Label l && string.IsNullOrEmpty(l.Text))
                {
                    if (apply) c.SetBounds(0, 0, 0, 0);     // an empty label must not cover anything with stale bounds
                }
                else if (Shown(c)) shown.Add(c);
            }
            for (int i = 0; i < shown.Count; i++)
            {
                Control c = shown[i];
                int indent = Math.Max(0, c.Margin.Left - 3);
                int w = Math.Max(1, inner - indent);
                if (!first) y += gap + Math.Max(0, c.Margin.Top - 3);
                int h = HeightFor(c, w);
                // The filling child takes the rest (its own height is only its size from the last layout).
                if (apply && fillLast && i == shown.Count - 1) h = Math.Max(Theme.Px(40), box.ClientSize.Height - pad.Bottom - y);
                if (apply) c.SetBounds(pad.Left + indent, y + originY, w, h);
                y += h;
                first = false;
            }
            return y + pad.Bottom;
        }
    }

    /// <summary>A column of controls at full width, as tall as its content.</summary>
    class VBox : Panel, IAutoHeight
    {
        bool pending;
        public int Gap { get; set; } = Theme.Px(10);
        /// <summary>The last child takes the rest of the height (a chart or a list).</summary>
        public bool FillLast { get; set; }
        protected virtual int HeaderHeight => 0;

        public VBox()
        {
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint | ControlStyles.ResizeRedraw, true);
            Padding = Padding.Empty;
            Margin = new Padding(3);
        }

        // The height for the last width asked, until a child changes: a page switch or a refresh of
        // another card then measures nothing again.
        int cachedWidth = -1, cachedHeight;

        internal void Forget() => cachedWidth = -1;

        public virtual int HeightFor(int width)
        {
            if (width != cachedWidth)
            {
                cachedHeight = UiLayout.Column(this, width, Padding.Top + HeaderHeight, Gap, false, false);
                cachedWidth = width;
            }
            return cachedHeight;
        }

        protected override void OnLayout(LayoutEventArgs e) => UiLayout.Column(this, ClientSize.Width, Padding.Top + HeaderHeight, Gap, FillLast, true);

        protected override void OnControlAdded(ControlEventArgs e)
        {
            base.OnControlAdded(e);
            Control c = e.Control;
            if (c is Label l) { l.AutoSize = false; l.MaximumSize = Size.Empty; }
            UiLayout.OwnVisibilityChanged(c);
            c.TextChanged += ChildTextChanged;
            c.VisibleChanged += ChildVisibleChanged;
            c.FontChanged += ChildChanged;
            ChildChanged(this, EventArgs.Empty);
        }

        /// <summary>A label whose new text still fits its height (a value while a slider is dragged,
        /// the 2 s refresh) is only repainted: nothing moves, so nothing is laid out.</summary>
        void ChildTextChanged(object sender, EventArgs e)
        {
            if (sender is Label l && l.Width > 0 && !string.IsNullOrEmpty(l.Text) && l.Height > 0 &&
                UiLayout.HeightFor(l, l.Width) == l.Height)
                return;
            ChildChanged(sender, e);
        }

        void ChildVisibleChanged(object sender, EventArgs e)
        {
            if (UiLayout.OwnVisibilityChanged((Control)sender)) ChildChanged(sender, e);
        }

        protected override void OnControlRemoved(ControlEventArgs e)
        {
            base.OnControlRemoved(e);
            e.Control.TextChanged -= ChildTextChanged;
            e.Control.VisibleChanged -= ChildVisibleChanged;
            e.Control.FontChanged -= ChildChanged;
            ChildChanged(this, EventArgs.Empty);
        }

        /// <summary>Coalesced: one layout pass per message loop turn (the heights are forgotten at once).</summary>
        void ChildChanged(object sender, EventArgs e)
        {
            UiLayout.Invalidate(this);
            if (!IsHandleCreated) { PerformLayout(); return; }
            if (pending) return;
            pending = true;
            BeginInvoke(new Action(() => { pending = false; if (!IsDisposed) UiLayout.Relayout(this); }));
        }
    }

    /// <summary>A white rounded card with an optional title.</summary>
    class Card : VBox
    {
        string title;
        public string Title { get => title; set { title = value; Invalidate(); UiLayout.Relayout(this); } }

        protected override void OnPaddingChanged(EventArgs e) { UiLayout.Invalidate(this); base.OnPaddingChanged(e); }
        protected override int HeaderHeight => string.IsNullOrEmpty(title) ? 0 : Theme.CardTitle.Height + Theme.Px(10);

        public Card()
        {
            BackColor = Theme.Surface;
            Padding = new Padding(Theme.Px(18), Theme.Px(14), Theme.Px(18), Theme.Px(16));
        }

        protected override void OnPaintBackground(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using GraphicsPath path = Theme.Round(new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f), Theme.Px(8));
            using (var b = new SolidBrush(BackColor)) g.FillPath(b, path);
            using (var p = new Pen(Theme.Border)) g.DrawPath(p, path);
            if (!string.IsNullOrEmpty(title))
                TextRenderer.DrawText(g, title, Theme.CardTitle, new Rectangle(Padding.Left, Padding.Top, Width - Padding.Horizontal, Theme.CardTitle.Height + 2),
                                      Theme.Text, TextFormatFlags.Left | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
        }
    }

    /// <summary>A scrolling page of cards.</summary>
    class StackPanel : Panel
    {
        public int Gap { get; set; } = Theme.Px(12);

        public StackPanel()
        {
            AutoScroll = true;
            BackColor = Theme.Background;
            Padding = new Padding(Theme.Px(16));
            SetStyle(ControlStyles.OptimizedDoubleBuffer | ControlStyles.AllPaintingInWmPaint, true);
            TouchScroll.Install();
        }

        protected override void OnLayout(LayoutEventArgs e)
        {
            // When the content becomes taller than the page, leave room for the vertical scroll bar now:
            // otherwise the cards are a bar too wide for a moment and a horizontal scroll bar stays.
            int width = ClientSize.Width;
            if (!VerticalScroll.Visible && UiLayout.Column(this, width, Padding.Top, Gap, false, false) > ClientSize.Height)
                width -= SystemInformation.VerticalScrollBarWidth;
            int total = UiLayout.Column(this, width, Padding.Top, Gap, false, true, AutoScrollPosition.Y);
            if (AutoScrollMinSize.Height != total) AutoScrollMinSize = new Size(0, total);
            base.OnLayout(e);     // ScrollableControl: shows or hides the scroll bar
        }

        protected override void OnControlAdded(ControlEventArgs e)
        {
            base.OnControlAdded(e);
            if (e.Control is Label l) { l.AutoSize = false; l.MaximumSize = Size.Empty; }
            UiLayout.OwnVisibilityChanged(e.Control);
            e.Control.VisibleChanged += (_, _) => { if (UiLayout.OwnVisibilityChanged(e.Control)) PerformLayout(); };
            e.Control.TextChanged += (_, _) => PerformLayout();
        }
    }

    /// <summary>
    /// Drag anywhere on a scrolling page with a finger to scroll it, like a phone (a short flick keeps
    /// it going a little). Touch arrives as mouse messages marked as touch; a press becomes a drag once
    /// the finger moves 10 px up or down, and then the control under the finger gets no click.
    /// Sliders, text boxes, lists and combo boxes keep their own dragging. A mouse is not affected,
    /// unless SWITCHWOA_DRAG_SCROLL=1 is set (for testing).
    /// </summary>
    sealed class TouchScroll : IMessageFilter
    {
        const int WM_MOUSEMOVE = 0x200, WM_LBUTTONDOWN = 0x201, WM_LBUTTONUP = 0x202;
        static TouchScroll instance;
        static readonly bool mouseToo = Environment.GetEnvironmentVariable("SWITCHWOA_DRAG_SCROLL") == "1";

        [DllImport("user32.dll")] static extern IntPtr GetMessageExtraInfo();
        [DllImport("user32.dll")] static extern bool ReleaseCapture();
        [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr hWnd, ref Point point);

        readonly Timer fling = new Timer { Interval = 15 };
        ScrollableControl host, flingHost;
        Point start, last;
        int startScroll;
        long lastTime;
        float velocity;          // px per ms, + when the finger moves down
        bool dragging;

        public static void Install()
        {
            if (instance != null) return;
            instance = new TouchScroll();
            Application.AddMessageFilter(instance);
        }

        TouchScroll() => fling.Tick += (_, _) => Fling();

        /// <summary>MOUSEEVENTF_FROMTOUCH: touch and pen input promoted to mouse messages.</summary>
        static bool FromTouch() => (GetMessageExtraInfo().ToInt64() & 0xFFFFFF00) == 0xFF515700;

        static Point ScreenPoint(Message m)
        {
            long l = m.LParam.ToInt64();
            var p = new Point((short)(l & 0xFFFF), (short)((l >> 16) & 0xFFFF));
            ClientToScreen(m.HWnd, ref p);
            return p;
        }

        static ScrollableControl HostOf(Control c)
        {
            for (; c != null; c = c.Parent)
            {
                if (c is Slider || c is TextBoxBase || c is ListView || c is ComboBox) return null;
                if (c is ScrollableControl s && s.AutoScroll && s.VerticalScroll.Visible) return s;
            }
            return null;
        }

        public bool PreFilterMessage(ref Message m)
        {
            switch (m.Msg)
            {
                case WM_LBUTTONDOWN:
                    fling.Stop();
                    host = null;
                    dragging = false;
                    if (!mouseToo && !FromTouch()) return false;
                    host = HostOf(Control.FromChildHandle(m.HWnd));
                    if (host == null) return false;
                    start = last = ScreenPoint(m);
                    startScroll = -host.AutoScrollPosition.Y;
                    lastTime = Environment.TickCount64;
                    velocity = 0;
                    return false;                       // a tap still reaches the control

                case WM_MOUSEMOVE:
                    if (host == null) return false;
                    if ((m.WParam.ToInt64() & 1) == 0) { host = null; return false; }     // MK_LBUTTON: the finger lifted elsewhere
                    Point p = ScreenPoint(m);
                    if (!dragging)
                    {
                        if (Math.Abs(p.Y - start.Y) < Theme.Px(10)) return false;
                        dragging = true;
                        ReleaseCapture();               // the pressed control lets go: no click when the finger lifts
                    }
                    long now = Environment.TickCount64;
                    float v = (p.Y - last.Y) / (float)Math.Max(1, now - lastTime);
                    velocity = 0.6f * velocity + 0.4f * v;
                    last = p;
                    lastTime = now;
                    ScrollTo(host, startScroll - (p.Y - start.Y));
                    return true;

                case WM_LBUTTONUP:
                    if (host == null) return false;
                    bool swallow = dragging;
                    if (dragging && Math.Abs(velocity) > 0.3f && Environment.TickCount64 - lastTime < 120)
                    {
                        flingHost = host;
                        fling.Start();
                    }
                    host = null;
                    dragging = false;
                    return swallow;                     // after a drag the control under the finger gets no click
            }
            return false;
        }

        static void ScrollTo(ScrollableControl h, int y)
        {
            int max = Math.Max(0, h.DisplayRectangle.Height - h.ClientSize.Height);
            int target = Math.Clamp(y, 0, max);
            if (target != -h.AutoScrollPosition.Y) h.AutoScrollPosition = new Point(0, target);
        }

        void Fling()
        {
            if (flingHost == null || flingHost.IsDisposed || Math.Abs(velocity) < 0.05f) { fling.Stop(); return; }
            ScrollTo(flingHost, -flingHost.AutoScrollPosition.Y - (int)Math.Round(velocity * fling.Interval));
            velocity *= 0.92f;
        }
    }

    /// <summary>A horizontal row that wraps (buttons side by side).</summary>
    class Row : FlowLayoutPanel
    {
        public Row(params Control[] controls)
        {
            WrapContents = true;
            AutoSize = false;
            Margin = new Padding(3);
            Padding = Padding.Empty;
            foreach (Control c in controls)
            {
                c.Margin = new Padding(0, 0, Theme.Px(8), Theme.Px(6));
                Controls.Add(c);
            }
        }

        protected override void OnLayout(LayoutEventArgs e)
        {
            base.OnLayout(e);
            if (Parent != null && UiLayout.HeightFor(this, Width) != Height) BeginInvokeRelayout();
        }

        bool pending;
        void BeginInvokeRelayout()
        {
            if (pending || !IsHandleCreated) return;
            pending = true;
            BeginInvoke(new Action(() => { pending = false; if (!IsDisposed && Parent != null) UiLayout.Relayout(Parent); }));
        }
    }

    /// <summary>A wide control (text box, list) with a button on its right.</summary>
    class FieldRow : Panel, IAutoHeight
    {
        readonly Control main, side;

        public FieldRow(Control main, Control side)
        {
            this.main = main;
            this.side = side;
            Controls.Add(main);
            if (side != null) Controls.Add(side);
        }

        public int HeightFor(int width) => Math.Max(Theme.Px(48), main.Height);

        protected override void OnLayout(LayoutEventArgs e)
        {
            int sideWidth = side == null ? 0 : Math.Max(Theme.Px(110), side.GetPreferredSize(Size.Empty).Width);
            int gap = side == null ? 0 : Theme.Px(8);
            int w = Math.Max(1, ClientSize.Width - sideWidth - gap);
            main.SetBounds(0, (ClientSize.Height - main.Height) / 2, w, main.Height);
            side?.SetBounds(w + gap, 0, sideWidth, ClientSize.Height);
        }
    }

    /// <summary>A rounded button: Primary is filled with the accent colour.</summary>
    class UiButton : Button, IAutoHeight
    {
        bool hover, down;
        public bool Primary { get; set; }
        public string Glyph { get; set; }

        public UiButton()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            FlatStyle = FlatStyle.Flat;
            FlatAppearance.BorderSize = 0;
            Font = Theme.Body;
            Height = Theme.Px(48);
            Cursor = Cursors.Hand;
        }

        int GlyphWidth => Glyph == null || Theme.IconFamily == null ? 0 : Theme.Px(28);

        public int HeightFor(int width) =>
            Math.Max(Theme.Px(48), TextRenderer.MeasureText(Text, Font, new Size(Math.Max(1, width - Theme.Px(32) - GlyphWidth), int.MaxValue),
                                                             TextFormatFlags.WordBreak).Height + Theme.Px(22));

        public override Size GetPreferredSize(Size proposedSize) =>
            new Size(TextRenderer.MeasureText(Text, Font).Width + Theme.Px(40) + GlyphWidth, Theme.Px(48));

        protected override void OnMouseEnter(EventArgs e) { hover = true; Invalidate(); base.OnMouseEnter(e); }
        protected override void OnMouseLeave(EventArgs e) { hover = down = false; Invalidate(); base.OnMouseLeave(e); }
        protected override void OnMouseDown(MouseEventArgs e) { if (e.Button == MouseButtons.Left) { down = true; Invalidate(); } base.OnMouseDown(e); }
        protected override void OnMouseUp(MouseEventArgs e) { down = false; Invalidate(); base.OnMouseUp(e); }
        protected override void OnMouseCaptureChanged(EventArgs e) { if (!Capture && down) { down = false; Invalidate(); } base.OnMouseCaptureChanged(e); }
        protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }
        protected override void OnTextChanged(EventArgs e) { Invalidate(); base.OnTextChanged(e); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            Color fill, border, text;
            if (!Enabled) { fill = Theme.SurfaceAlt; border = Theme.Border; text = Theme.TextDisabled; }
            else if (Primary) { fill = down ? Theme.AccentPressed : hover ? Theme.AccentHover : Theme.Accent; border = fill; text = Color.White; }
            else { fill = down ? Theme.Pressed : hover ? Theme.SurfaceAlt : Theme.Surface; border = Theme.Border; text = Theme.Text; }
            using (GraphicsPath path = Theme.Round(new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f), Theme.Px(6)))
            {
                using (var b = new SolidBrush(fill)) g.FillPath(b, path);
                using (var p = new Pen(border)) g.DrawPath(p, path);
            }
            if (Focused && ShowFocusCues)
                using (GraphicsPath ring = Theme.Round(new RectangleF(2.5f, 2.5f, Width - 5.5f, Height - 5.5f), Theme.Px(5)))
                using (var p = new Pen(Primary && Enabled ? Color.White : Theme.Accent, 1.5f)) g.DrawPath(p, ring);

            var area = new Rectangle(Theme.Px(14), 0, Width - Theme.Px(28), Height);
            if (GlyphWidth > 0)
            {
                Size ts = TextRenderer.MeasureText(Text, Font, new Size(area.Width - GlyphWidth, int.MaxValue), TextFormatFlags.WordBreak);
                int total = Math.Min(area.Width, ts.Width + GlyphWidth);
                int x = area.X + (area.Width - total) / 2;
                TextRenderer.DrawText(g, Glyph, Theme.Icon, new Rectangle(x, 0, GlyphWidth, Height), text,
                                      TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPrefix);
                area = new Rectangle(x + GlyphWidth, 0, total - GlyphWidth, Height);
            }
            TextRenderer.DrawText(g, Text, Font, area, text,
                                  TextFormatFlags.WordBreak | TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPrefix);
        }
    }

    /// <summary>An on/off switch with its text on the left (a CheckBox).</summary>
    class ToggleSwitch : CheckBox, IAutoHeight
    {
        public string Description { get; set; }

        public ToggleSwitch()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            AutoSize = false;
            Font = Theme.Body;
            Height = Theme.Px(48);
            Cursor = Cursors.Hand;
        }

        int TextWidth(int width) => Math.Max(1, width - Theme.Px(44 + 20));

        public int HeightFor(int width)
        {
            int h = TextRenderer.MeasureText(Text, Font, new Size(TextWidth(width), int.MaxValue), TextFormatFlags.WordBreak).Height;
            if (!string.IsNullOrEmpty(Description))
                h += Theme.Px(2) + TextRenderer.MeasureText(Description, Theme.Small, new Size(TextWidth(width), int.MaxValue), TextFormatFlags.WordBreak).Height;
            return Math.Max(Theme.Px(48), h + Theme.Px(14));
        }

        protected override void OnCheckedChanged(EventArgs e) { Invalidate(); base.OnCheckedChanged(e); }
        protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            int tw = TextWidth(Width);
            Size title = TextRenderer.MeasureText(Text, Font, new Size(tw, int.MaxValue), TextFormatFlags.WordBreak);
            Size desc = string.IsNullOrEmpty(Description) ? Size.Empty
                : TextRenderer.MeasureText(Description, Theme.Small, new Size(tw, int.MaxValue), TextFormatFlags.WordBreak);
            int y = (Height - title.Height - (desc.Height > 0 ? desc.Height + Theme.Px(2) : 0)) / 2;
            TextRenderer.DrawText(g, Text, Font, new Rectangle(0, y, tw, title.Height), Enabled ? Theme.Text : Theme.TextDisabled,
                                  TextFormatFlags.WordBreak | TextFormatFlags.Left | TextFormatFlags.NoPrefix);
            if (desc.Height > 0)
                TextRenderer.DrawText(g, Description, Theme.Small, new Rectangle(0, y + title.Height + Theme.Px(2), tw, desc.Height),
                                      Enabled ? Theme.TextSecondary : Theme.TextDisabled, TextFormatFlags.WordBreak | TextFormatFlags.Left | TextFormatFlags.NoPrefix);

            float w = Theme.Px(44), h = Theme.Px(22);
            var track = new RectangleF(Width - w - 1, (Height - h) / 2f, w, h);
            using GraphicsPath path = Theme.Round(track, h / 2);
            Color on = Enabled ? Theme.Accent : Theme.TextDisabled;
            if (Checked)
            {
                using (var b = new SolidBrush(on)) g.FillPath(b, path);
                float d = h - Theme.Px(8);
                using var knob = new SolidBrush(Color.White);
                g.FillEllipse(knob, track.Right - Theme.Px(4) - d, track.Y + Theme.Px(4), d, d);
            }
            else
            {
                using (var b = new SolidBrush(Theme.Surface)) g.FillPath(b, path);
                Color edge = Enabled ? Theme.TextSecondary : Theme.TextDisabled;
                using (var p = new Pen(edge, Math.Max(1f, Theme.K))) g.DrawPath(p, path);
                float d = h - Theme.Px(10);
                using var knob = new SolidBrush(edge);
                g.FillEllipse(knob, track.X + Theme.Px(5), track.Y + Theme.Px(5), d, d);
            }
            if (Focused && ShowFocusCues)
                using (var p = new Pen(Theme.Accent, 1.5f) { DashStyle = DashStyle.Dot }) g.DrawRectangle(p, 0, 0, Width - 1, Height - 1);
        }
    }

    /// <summary>A big choice (a RadioButton) drawn as a card: title, optional description, a dot.</summary>
    class ChoiceButton : RadioButton, IAutoHeight
    {
        public string Description { get; set; }
        /// <summary>A yellow tint (experimental choices).</summary>
        public bool Highlight { get; set; }

        public ChoiceButton()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            AutoSize = false;
            Font = Theme.Body;
            Height = Theme.Px(56);
            Cursor = Cursors.Hand;
        }

        int TextLeft => Theme.Px(48);
        int TextWidth(int width) => Math.Max(1, width - TextLeft - Theme.Px(14));

        public int HeightFor(int width)
        {
            int h = TextRenderer.MeasureText(Text, Font, new Size(TextWidth(width), int.MaxValue), TextFormatFlags.WordBreak).Height;
            if (!string.IsNullOrEmpty(Description))
                h += Theme.Px(3) + TextRenderer.MeasureText(Description, Theme.Small, new Size(TextWidth(width), int.MaxValue), TextFormatFlags.WordBreak).Height;
            return Math.Max(Theme.Px(56), h + Theme.Px(26));
        }

        protected override void OnCheckedChanged(EventArgs e) { Invalidate(); base.OnCheckedChanged(e); }
        protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }
        protected override void OnFontChanged(EventArgs e) { Invalidate(); base.OnFontChanged(e); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            var box = new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f);
            Color fill = Checked ? Theme.AccentSoft : Highlight ? Theme.WarningSoft : Theme.Surface;
            using (GraphicsPath path = Theme.Round(box, Theme.Px(8)))
            {
                using (var b = new SolidBrush(fill)) g.FillPath(b, path);
                using var p = new Pen(Checked && Enabled ? Theme.Accent : Theme.Border, Checked ? Math.Max(2f, 2 * Theme.K) : 1f);
                g.DrawPath(p, path);
            }
            float r = Theme.Px(10);
            float cx = Theme.Px(24), cy = Height / 2f;
            Color dot = Enabled ? (Checked ? Theme.Accent : Theme.TextSecondary) : Theme.TextDisabled;
            using (var p = new Pen(dot, Math.Max(1.5f, 1.5f * Theme.K))) g.DrawEllipse(p, cx - r, cy - r, 2 * r, 2 * r);
            if (Checked)
                using (var b = new SolidBrush(dot)) g.FillEllipse(b, cx - r / 2, cy - r / 2, r, r);

            int tw = TextWidth(Width);
            Size title = TextRenderer.MeasureText(Text, Font, new Size(tw, int.MaxValue), TextFormatFlags.WordBreak);
            Size desc = string.IsNullOrEmpty(Description) ? Size.Empty
                : TextRenderer.MeasureText(Description, Theme.Small, new Size(tw, int.MaxValue), TextFormatFlags.WordBreak);
            int y = (Height - title.Height - (desc.Height > 0 ? desc.Height + Theme.Px(3) : 0)) / 2;
            TextRenderer.DrawText(g, Text, Font, new Rectangle(TextLeft, y, tw, title.Height), Enabled ? Theme.Text : Theme.TextDisabled,
                                  TextFormatFlags.WordBreak | TextFormatFlags.Left | TextFormatFlags.NoPrefix);
            if (desc.Height > 0)
                TextRenderer.DrawText(g, Description, Theme.Small, new Rectangle(TextLeft, y + title.Height + Theme.Px(3), tw, desc.Height),
                                      Enabled ? Theme.TextSecondary : Theme.TextDisabled, TextFormatFlags.WordBreak | TextFormatFlags.Left | TextFormatFlags.NoPrefix);
            if (Focused && ShowFocusCues)
                using (var p = new Pen(Theme.Accent, 1.5f) { DashStyle = DashStyle.Dot }) g.DrawRectangle(p, 3, 3, Width - 7, Height - 7);
        }
    }

    /// <summary>A slider with a big thumb, in place of TrackBar.</summary>
    class Slider : Control, IAutoHeight
    {
        int minimum, maximum = 100, value;
        public int SmallChange { get; set; } = 1;
        public int LargeChange { get; set; } = 10;
        public event EventHandler ValueChanged;

        public int Minimum { get => minimum; set { minimum = value; if (maximum < value) maximum = value; Value = this.value; Invalidate(); } }
        public int Maximum { get => maximum; set { maximum = value; if (minimum > value) minimum = value; Value = this.value; Invalidate(); } }
        public int Value
        {
            get => value;
            set
            {
                int v = Math.Clamp(value, minimum, maximum);
                if (v == this.value) return;
                this.value = v;
                Invalidate();
                ValueChanged?.Invoke(this, EventArgs.Empty);
            }
        }

        public Slider()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                     ControlStyles.ResizeRedraw | ControlStyles.Selectable, true);
            Height = Theme.Px(44);
            TabStop = true;
            Cursor = Cursors.Hand;
        }

        public int HeightFor(int width) => Theme.Px(44);

        int Left0 => Theme.Px(14);
        int Right0 => Width - Theme.Px(14);

        void SetFromX(int x)
        {
            if (Right0 <= Left0) return;
            float f = Math.Clamp((x - Left0) / (float)(Right0 - Left0), 0f, 1f);
            dragFraction = f;
            Value = minimum + (int)Math.Round(f * (maximum - minimum));
            Invalidate();
        }

        // While a finger drags, the thumb stays right under it (the value moves in whole steps).
        float? dragFraction;

        protected override void OnMouseDown(MouseEventArgs e)
        {
            base.OnMouseDown(e);
            if (!Enabled || e.Button != MouseButtons.Left) return;
            Focus();
            Capture = true;
            SetFromX(e.X);
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            if (Capture && (e.Button & MouseButtons.Left) != 0) SetFromX(e.X);
        }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            Capture = false;
            dragFraction = null;
            Invalidate();
        }

        protected override bool IsInputKey(Keys keyData) =>
            (keyData & Keys.KeyCode) is Keys.Left or Keys.Right or Keys.Up or Keys.Down || base.IsInputKey(keyData);

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            switch (e.KeyCode)
            {
                case Keys.Left: case Keys.Down: Value -= SmallChange; break;
                case Keys.Right: case Keys.Up: Value += SmallChange; break;
                case Keys.PageDown: Value -= LargeChange; break;
                case Keys.PageUp: Value += LargeChange; break;
                case Keys.Home: Value = minimum; break;
                case Keys.End: Value = maximum; break;
                default: return;
            }
            e.Handled = true;
        }

        protected override void OnEnabledChanged(EventArgs e) { Invalidate(); base.OnEnabledChanged(e); }
        protected override void OnGotFocus(EventArgs e) { Invalidate(); base.OnGotFocus(e); }
        protected override void OnLostFocus(EventArgs e) { Invalidate(); base.OnLostFocus(e); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            float cy = Height / 2f, t = Theme.Px(4);
            float f = Capture && dragFraction is float d ? d
                    : maximum > minimum ? (value - minimum) / (float)(maximum - minimum) : 0f;
            float x = Left0 + f * (Right0 - Left0);
            Color on = Enabled ? Theme.Accent : Theme.TextDisabled;
            using (GraphicsPath rest = Theme.Round(new RectangleF(Left0, cy - t / 2, Math.Max(1, Right0 - Left0), t), t / 2))
            using (var b = new SolidBrush(Theme.Border)) g.FillPath(b, rest);
            if (x > Left0)
                using (GraphicsPath done = Theme.Round(new RectangleF(Left0, cy - t / 2, x - Left0, t), t / 2))
                using (var b = new SolidBrush(on)) g.FillPath(b, done);
            float r = Theme.Px(12);
            using (var b = new SolidBrush(Color.White)) g.FillEllipse(b, x - r, cy - r, 2 * r, 2 * r);
            using (var p = new Pen(Theme.Border)) g.DrawEllipse(p, x - r, cy - r, 2 * r, 2 * r);
            float inner = Capture ? Theme.Px(8) : Theme.Px(6);
            using (var b = new SolidBrush(on)) g.FillEllipse(b, x - inner, cy - inner, 2 * inner, 2 * inner);
            if (Focused && ShowFocusCues)
                using (var p = new Pen(Theme.Accent, 1.5f) { DashStyle = DashStyle.Dot }) g.DrawRectangle(p, 0, 0, Width - 1, Height - 1);
        }
    }

    /// <summary>[-] value [+], in place of NumericUpDown (its arrows are too small for a finger).</summary>
    class Stepper : Panel, IAutoHeight
    {
        readonly UiButton minus = new UiButton { Text = "−" }, plus = new UiButton { Text = "+" };
        readonly Label shown = new Label { TextAlign = ContentAlignment.MiddleCenter, Font = Theme.BodyBold };
        int minimum, maximum = 100, value;
        public event EventHandler ValueChanged;
        public string Suffix { get; set; } = "";

        public Stepper()
        {
            Controls.Add(minus);
            Controls.Add(shown);
            Controls.Add(plus);
            minus.Click += (_, _) => Value--;
            plus.Click += (_, _) => Value++;
            Sync();
        }

        public int Minimum { get => minimum; set { minimum = value; Value = this.value; } }
        public int Maximum { get => maximum; set { maximum = value; Value = this.value; } }
        public int Value
        {
            get => value;
            set
            {
                int v = Math.Clamp(value, minimum, maximum);
                bool changed = v != this.value;
                this.value = v;
                Sync();
                if (changed) ValueChanged?.Invoke(this, EventArgs.Empty);
            }
        }

        void Sync()
        {
            shown.Text = value + Suffix;
            minus.Enabled = Enabled && value > minimum;
            plus.Enabled = Enabled && value < maximum;
        }

        protected override void OnEnabledChanged(EventArgs e) { base.OnEnabledChanged(e); Sync(); }

        public int HeightFor(int width) => Theme.Px(48);

        protected override void OnLayout(LayoutEventArgs e)
        {
            int b = Theme.Px(56), w = Theme.Px(80);
            minus.SetBounds(0, 0, b, ClientSize.Height);
            shown.SetBounds(b, 0, w, ClientSize.Height);
            plus.SetBounds(b + w, 0, b, ClientSize.Height);
        }

        public override Size GetPreferredSize(Size proposedSize) => new Size(Theme.Px(56 * 2 + 80), Theme.Px(48));
    }

    /// <summary>Navigation: a bar of big icon buttons at the bottom (portrait) or on the left (landscape).</summary>
    class NavBar : Control
    {
        readonly List<(string glyph, string text, string shorter)> items = new List<(string, string, string)>();
        int selected = -1, pressed = -1;
        bool vertical;
        public event EventHandler SelectedIndexChanged;

        public NavBar()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            BackColor = Theme.Surface;
            Cursor = Cursors.Hand;
        }

        /// <param name="shorter">Shown instead where the text does not fit.</param>
        public void Add(string glyph, string text, string shorter = null) { items.Add((glyph, text, shorter ?? text)); Invalidate(); }

        public bool Vertical { get => vertical; set { vertical = value; Invalidate(); } }

        public int SelectedIndex
        {
            get => selected;
            set
            {
                if (value == selected) return;
                selected = value;
                Invalidate();
                SelectedIndexChanged?.Invoke(this, EventArgs.Empty);
            }
        }

        public int BarSize => vertical ? Theme.Px(112) : Theme.Px(72);

        Rectangle ItemRect(int i)
        {
            if (vertical)
            {
                int top = Theme.Px(4), h = Math.Min(Theme.Px(76), (Height - 2 * top) / Math.Max(1, items.Count));     // all of them on a low screen too
                return new Rectangle(0, top + i * h, Width - 1, h);
            }
            int n = Math.Max(1, items.Count);
            int x0 = Width * i / n, x1 = Width * (i + 1) / n;
            return new Rectangle(x0, 1, x1 - x0, Height - 1);
        }

        int Hit(Point p)
        {
            for (int i = 0; i < items.Count; i++) if (ItemRect(i).Contains(p)) return i;
            return -1;
        }

        protected override void OnMouseDown(MouseEventArgs e) { base.OnMouseDown(e); pressed = Hit(e.Location); Invalidate(); }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            int i = Hit(e.Location);
            bool same = i == pressed;
            pressed = -1;
            Invalidate();
            if (same && i >= 0) SelectedIndex = i;
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(BackColor);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using (var line = new Pen(Theme.Border))
            {
                if (vertical) g.DrawLine(line, Width - 1, 0, Width - 1, Height);
                else g.DrawLine(line, 0, 0, Width, 0);
            }
            for (int i = 0; i < items.Count; i++)
            {
                Rectangle r = ItemRect(i);
                bool on = i == selected;
                Color c = on ? Theme.Accent : Theme.TextSecondary;
                int text = Theme.NavLabel.Height + 4, gap = Theme.Px(2);
                int pillW = Theme.Px(56), pillH = Math.Max(Theme.Px(20), Math.Min(Theme.Px(30), r.Height - text - gap - Theme.Px(4)));
                int top = Math.Max(0, Math.Min(Theme.Px(8), (r.Height - pillH - gap - text) / 2));
                var pill = new RectangleF(r.X + (r.Width - pillW) / 2f, r.Y + top, pillW, pillH);
                if (on || i == pressed)
                    using (GraphicsPath path = Theme.Round(pill, pillH / 2f))
                    using (var b = new SolidBrush(on ? Theme.AccentSoft : Theme.Pressed)) g.FillPath(b, path);
                TextRenderer.DrawText(g, items[i].glyph, Theme.Icon, Rectangle.Round(pill), c,
                                      TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPrefix);
                var label = new Rectangle(r.X + 2, (int)pill.Bottom + gap, r.Width - 4, text);
                bool fits = TextRenderer.MeasureText(g, items[i].text, Theme.NavLabelBold, Size.Empty, TextFormatFlags.NoPrefix).Width <= label.Width;
                TextRenderer.DrawText(g, fits ? items[i].text : items[i].shorter, on ? Theme.NavLabelBold : Theme.NavLabel,
                                      label, on ? Theme.Accent : Theme.TextSecondary,
                                      TextFormatFlags.HorizontalCenter | TextFormatFlags.Top | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
            }
        }
    }

    /// <summary>One number on a rounded tile (the overview): Text is the value, ForeColor its colour.</summary>
    class Tile : Control
    {
        public string Title { get; set; }

        public Tile()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            ForeColor = Theme.Text;
            Text = "—";
        }

        protected override void OnTextChanged(EventArgs e) { Invalidate(); base.OnTextChanged(e); }
        protected override void OnForeColorChanged(EventArgs e) { Invalidate(); base.OnForeColorChanged(e); }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using (GraphicsPath path = Theme.Round(new RectangleF(0.5f, 0.5f, Width - 1.5f, Height - 1.5f), Theme.Px(8)))
            {
                using (var b = new SolidBrush(Theme.Surface)) g.FillPath(b, path);
                using var p = new Pen(Theme.Border);
                g.DrawPath(p, path);
            }
            int pad = Theme.Px(14);
            TextRenderer.DrawText(g, Title, Theme.Small, new Rectangle(pad, Theme.Px(10), Width - 2 * pad, Theme.Small.Height + 4), Theme.TextSecondary,
                                  TextFormatFlags.Left | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
            int top = Theme.Px(10) + Theme.Small.Height;
            TextRenderer.DrawText(g, Text, Theme.Value, new Rectangle(pad, top, Width - 2 * pad, Height - top - Theme.Px(6)), ForeColor,
                                  TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
        }
    }
}
