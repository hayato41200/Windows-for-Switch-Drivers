// The firmware the user can bring, one row each: what it is for, the file to look
// for, and whether the chosen folder has it (shown before a folder is chosen too,
// so the list says what to collect). The checks are SwitchFirmware.Find's.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Windows.Forms;
using SwitchCenter;
using static SwitchCenter.Lang;

namespace SwitchPatcher
{
    sealed class FirmwareChecklist : Control, IAutoHeight
    {
        enum State { Unknown, Found, Missing }

        sealed class Item
        {
            public string Title, Use, File, Note;
            public State State;
        }

        readonly List<Item> items = new List<Item>();
        readonly List<string> problems = new List<string>();
        static readonly Color Good = Color.FromArgb(15, 123, 15);

        public FirmwareChecklist()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            SetFolder(null);
        }

        /// <summary>The rows for a folder's firmware, or for no folder yet (null).</summary>
        public void SetFolder(FirmwareSet f)
        {
            items.Clear();
            problems.Clear();
            State S(bool found) => f == null ? State.Unknown : found ? State.Found : State.Missing;
            items.Add(new Item
            {
                Title = T("USB", "USB"), Use = T("USB のキーボード・マウス・メモリに必要", "Needed for USB keyboards, mice and storage"),
                File = "tegra21x_xusb_firmware", State = S(f?.Xusb != null),
            });
            items.Add(new Item
            {
                Title = "Wi-Fi", Use = T("無線 LAN につなぐ", "Wireless network"),
                File = "brcmfmac4356A3-pcie.bin + .txt", State = S(f?.Wifi == true),
                Note = f?.Wifi == true ? (SwitchFirmware.IsTestedWifi(f.WifiBin) ? T("動作を確かめた版", "the tested version") : T("動作を確かめた版とは違う", "not the tested version")) : null,
            });
            items.Add(new Item
            {
                Title = "Bluetooth", Use = T("コントローラーやイヤホンをつなぐ", "Controllers and headphones"),
                File = "BCM4356A3.hcd", State = S(f?.BtHcd != null),
            });
            items.Add(new Item
            {
                Title = T("本体の MAC アドレス", "The console's MAC address"), Use = T("Wi-Fi で本体と同じアドレスを使う（なければ別のアドレス）", "Wi-Fi uses the console's own address (otherwise another one)"),
                File = "wifi-mac.txt", State = S(f?.Mac != null),
                Note = f?.Mac != null ? f.Mac.Substring(0, 8) + ":xx:xx:xx" : null,
            });
            items.Add(new Item
            {
                Title = T("GPU（実験的・最初はオフ）", "GPU (experimental, off at first)"), Use = T("コントロールセンターの設定でオンにするまで使われません", "Not used until you turn it on in the control center"),
                File = @"nvidia\gm20b", State = S(f?.Gpu != null),
            });
            if (f != null) problems.AddRange(f.Problems);
            Invalidate();
            UiLayout.Relayout(this);
        }

        int RowHeight => Theme.BodyBold.Height + Theme.Small.Height + Theme.Px(18);
        int ProblemHeight => Theme.Small.Height + Theme.Px(6);

        public int HeightFor(int width) => items.Count * RowHeight + (problems.Count > 0 ? Theme.Px(6) + problems.Count * ProblemHeight : 0);

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(Theme.BackOf(this));
            g.SmoothingMode = SmoothingMode.AntiAlias;
            int y = 0, mark = Theme.Px(26), textLeft = Theme.Px(40);
            using var line = new Pen(Theme.Border);
            for (int i = 0; i < items.Count; i++)
            {
                Item it = items[i];
                var row = new Rectangle(0, y, Width, RowHeight);
                if (i > 0) g.DrawLine(line, textLeft, y, Width, y);

                // The mark: a green tick, a grey dash, or an empty circle before a folder is chosen.
                var circle = new RectangleF(Theme.Px(2), y + (RowHeight - mark) / 2f, mark, mark);
                if (it.State == State.Found)
                {
                    using (var b = new SolidBrush(Good)) g.FillEllipse(b, circle);
                    DrawMark(g, Glyphs.Check, "✓", circle, Color.White);
                }
                else
                {
                    using var p = new Pen(it.State == State.Missing ? Theme.TextDisabled : Theme.Border, Math.Max(1.5f, 1.5f * Theme.K));
                    g.DrawEllipse(p, circle);
                    if (it.State == State.Missing) DrawMark(g, null, "–", circle, Theme.TextSecondary);
                }

                // Title and its status on the first line, what it is for and the file on the second.
                int w = Width - textLeft;
                string status = it.State switch
                {
                    State.Found => T("あり", "found") + (it.Note != null ? T("（", " (") + it.Note + T("）", ")") : ""),
                    State.Missing => T("見つかりません", "not found"),
                    _ => "",
                };
                int top = y + Theme.Px(8);
                Size statusSize = TextRenderer.MeasureText(status, Theme.Small);
                TextRenderer.DrawText(g, it.Title, Theme.BodyBold, new Rectangle(textLeft, top, w - statusSize.Width - Theme.Px(8), Theme.BodyBold.Height),
                                      Theme.Text, TextFormatFlags.Left | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
                if (status.Length > 0)
                    TextRenderer.DrawText(g, status, Theme.Small, new Rectangle(Width - statusSize.Width, top + (Theme.BodyBold.Height - statusSize.Height) / 2, statusSize.Width, statusSize.Height),
                                          it.State == State.Found ? Good : Theme.TextSecondary, TextFormatFlags.Right | TextFormatFlags.NoPrefix);
                TextRenderer.DrawText(g, it.Use + "  ·  " + it.File, Theme.Small, new Rectangle(textLeft, top + Theme.BodyBold.Height + Theme.Px(2), w, Theme.Small.Height),
                                      Theme.TextSecondary, TextFormatFlags.Left | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
                y += row.Height;
            }
            if (problems.Count > 0)
            {
                y += Theme.Px(6);
                foreach (string p in problems)
                {
                    TextRenderer.DrawText(g, "⚠ " + T("使えないもの: ", "Not usable: ") + p, Theme.Small, new Rectangle(0, y, Width, ProblemHeight),
                                          Theme.Warning, TextFormatFlags.Left | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
                    y += ProblemHeight;
                }
            }
        }

        static void DrawMark(Graphics g, string glyph, string fallback, RectangleF r, Color c)
        {
            bool icon = glyph != null && Theme.IconFamily != null;
            using Font f = icon ? new Font(Theme.IconFamily, 9f) : new Font(Theme.BodyBold.FontFamily, 10f, FontStyle.Bold);
            TextRenderer.DrawText(g, icon ? glyph : fallback, f, Rectangle.Round(r), c,
                                  TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix);
        }
    }
}
