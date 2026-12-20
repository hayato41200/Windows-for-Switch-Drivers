// One window as a wizard: 1 notice (agreed once), 2 SD card, 3 what to do,
// 4 what to add, 5 hekate, 6 check and start (with the log). The steps on the
// left can be opened in any order once the notice is agreed; "Next" checks only
// what that step needs. The language button (top right) rebuilds the window in
// the other language, keeping the choices (State). Light theme: Shared\Ui.cs.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using System.Windows.Forms;
using Microsoft.Win32;
using SwitchCenter;
using static SwitchCenter.Lang;

namespace SwitchPatcher
{
    sealed class MainForm : Form
    {
        const int StepNotice = 0, StepSd = 1, StepWhat = 2, StepAdd = 3, StepHekate = 4;
        const string Key = @"Software\SwitchWOA\SwitchPatcher";

        /// <summary>The choices carried over when the window is rebuilt in the other language.</summary>
        public sealed class State
        {
            public int Step, Mode;
            public bool Drivers, TestMode, ControlCenter, HekateBoot, HekateInstall;
            public string Image, Firmware, Bl31, Bl33;
            public object[] Editions;
            public int Edition;
        }

        /// <summary>Set when the language button closed the window: Program opens it again in that language.</summary>
        public bool? SwitchToEnglish { get; private set; }
        /// <summary>The choices at that moment.</summary>
        public State Saved { get; private set; }

        readonly ToggleSwitch noticeAgree = new ToggleSwitch();
        readonly UiButton language = new UiButton { Glyph = "\uE774" };     // Globe
        readonly ComboBox diskBox = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly ComboBox partBox = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly Label diskNote = new Label { ForeColor = Theme.Warning };
        readonly ChoiceButton patchRadio = new ChoiceButton { Checked = true };
        readonly ChoiceButton installRadio = new ChoiceButton();
        readonly ChoiceButton newSdRadio = new ChoiceButton();
        readonly TextBox imagePath = new TextBox { ReadOnly = true };
        readonly UiButton browse = new UiButton { Glyph = Glyphs.Folder };
        readonly ComboBox editionBox = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly Label imageNote = Theme.Note("");
        readonly ToggleSwitch drivers = new ToggleSwitch { Checked = true };
        readonly ToggleSwitch testMode = new ToggleSwitch { Checked = true };
        readonly ToggleSwitch controlCenter = new ToggleSwitch { Checked = true };
        readonly TextBox firmwarePath = new TextBox { ReadOnly = true };
        readonly UiButton firmwareBrowse = new UiButton { Glyph = Glyphs.Folder };
        readonly Label firmwareNote = Theme.Note("");
        // 0.7.1: what the folder has, row by row; how to collect it; drop a folder anywhere on the window.
        readonly FirmwareChecklist firmwareList = new FirmwareChecklist();
        readonly UiButton firmwareClear = new UiButton { AutoSize = true };
        readonly UiButton firmwareHelpButton = new UiButton { AutoSize = true };
        readonly Label firmwareHelp = new Label { Visible = false };
        // 0.7.1: or straight from the Switchroot install files (switchroot\install\l4t.00, ...).
        readonly UiButton firmwareFromImage = new UiButton { Primary = true, AutoSize = true };
        readonly Label firmwareStatus = new Label { Font = Theme.Small };
        bool extracting;
        readonly ToggleSwitch hekateBoot = new ToggleSwitch { Checked = false };
        readonly ToggleSwitch hekateInstall = new ToggleSwitch { Checked = true, Margin = new Padding(Theme.Px(24) + 3, 3, 3, 3) };
        readonly TextBox bl31Path = new TextBox { ReadOnly = true };
        readonly UiButton bl31Browse = new UiButton();
        readonly TextBox bl33Path = new TextBox { ReadOnly = true };
        readonly UiButton bl33Browse = new UiButton();
        readonly Label hekateNote = Theme.Note("");
        readonly Label progressLabel = new Label { Font = Theme.BodyBold };
        readonly TextBox logBox = new TextBox { Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical };
        readonly Label summary = new Label();
        readonly Card imageCard = new Card();

        // Wizard chrome
        readonly StepList stepList = new StepList();
        readonly Label stepTitle = new Label { Dock = DockStyle.Top, Font = Theme.PageTitle, ForeColor = Theme.Text, TextAlign = ContentAlignment.BottomLeft };
        readonly Label stepHint = new Label { Dock = DockStyle.Top, ForeColor = Theme.TextSecondary, TextAlign = ContentAlignment.TopLeft };
        readonly UiButton back = new UiButton { Glyph = Glyphs.Back };
        readonly UiButton next = new UiButton { Primary = true };
        readonly List<(Control page, string title, string hint)> steps = new List<(Control, string, string)>();
        int current = -1;
        bool running;

        public MainForm(State state = null)
        {
            Text = "SwitchPatcher " + Application.ProductVersion.Split('+')[0];
            Theme.StyleForm(this);
            StartPosition = FormStartPosition.CenterScreen;
            Rectangle area = Screen.PrimaryScreen?.WorkingArea ?? new Rectangle(0, 0, 1280, 800);
            ClientSize = new Size(Math.Min(Theme.Px(1000), area.Width - 40), Math.Min(Theme.Px(720), area.Height - 60));
            MinimumSize = new Size(Theme.Px(760), Theme.Px(540));

            var refresh = new UiButton { Text = T("再読み込み", "Refresh"), Glyph = Glyphs.Refresh };
            refresh.Click += async (_, _) => await LoadDisks();
            diskBox.SelectedIndexChanged += (_, _) => ShowPartitions();
            Theme.StyleCombo(diskBox);
            Theme.StyleCombo(partBox);
            Theme.StyleCombo(editionBox);
            patchRadio.Text = T("入っている Windows にパッチを当てる", "Patch the Windows on the SD");
            patchRadio.Description = T("今の Windows はそのまま。ドライバー・テストモード・コントロールセンターなどを足します。",
                                       "The Windows stays as it is; drivers, test signing, the control center and so on are added.");
            installRadio.Text = T("Windows のイメージを入れる", "Install a Windows image");
            installRadio.Description = T("Windows の区画を消して、イメージから入れ直します。", "Erases the Windows partition and installs from an image.");
            newSdRadio.Text = T("新しい SD に Windows を入れる", "Install Windows on a new SD");
            newSdRadio.Description = T("SD 全体を消して、区画を作ってから入れます。", "Erases the whole SD and makes the partitions first.");
            patchRadio.CheckedChanged += (_, _) => UpdateEnabled();
            installRadio.CheckedChanged += (_, _) => UpdateEnabled();
            newSdRadio.CheckedChanged += (_, _) => UpdateEnabled();
            browse.Text = T("選ぶ…", "Browse...");
            browse.Click += async (_, _) => await ChooseImage();
            drivers.Text = T("Switch のドライバー（最新のリリース）", "Switch drivers (latest release)");
            testMode.Text = T("テストモードとテスト証明書（ドライバーに必要）", "Test signing and the test certificate (needed by the drivers)");
            controlCenter.Text = T("コントロールセンター（ログインしたときに起動）", "Control center (starts at login)");
            firmwareBrowse.Text = T("選ぶ…", "Browse...");
            firmwareBrowse.Click += (_, _) => ChooseFirmware();
            firmwareNote.Text = T("いちばん簡単なのは、ダウンロードして展開した Switchroot Linux（Ubuntu など）のインストールファイルを選ぶ方法です。必要なファイルを自動で取り出します（Linux を起動しなくてかまいません）。自分で集めたフォルダーを選ぶか、このウィンドウにドラッグしてもかまいません。どれも任意で、あるものだけ入れます。",
                                  "The easiest way: choose the install files of your downloaded and unpacked Switchroot Linux (Ubuntu and others); the files needed are taken out automatically, without starting Linux. You can also choose a folder you collected yourself, or drag either onto this window. Each is optional; only what is there is added.");
            firmwareFromImage.Text = T("インストールファイルから取り出す…", "Take from the install files...");
            firmwareFromImage.Click += async (_, _) => await ChooseInstallFiles();
            firmwareBrowse.Text = T("フォルダーを選ぶ…", "Choose folder...");
            firmwareClear.Text = T("外す", "Remove");
            firmwareClear.Click += (_, _) => SetFirmware(null, true);
            firmwareHelpButton.Text = T("集め方を見る", "How to collect them");
            firmwareHelpButton.Click += (_, _) =>
            {
                firmwareHelp.Visible = !firmwareHelp.Visible;
                firmwareHelpButton.Text = firmwareHelp.Visible ? T("集め方を閉じる", "Hide how to collect them") : T("集め方を見る", "How to collect them");
            };
            firmwareHelp.Font = Theme.Small;
            firmwareHelp.ForeColor = Theme.Text;
            firmwareHelp.Text = T(
                "■ インストールファイルから（おすすめ）\n" +
                "1. Switchroot の Linux（Ubuntu など）をダウンロードして、PC で展開します（SD に入れる前のファイルでかまいません）。\n" +
                "2. 「インストールファイルから取り出す」で、展開したフォルダーの switchroot\\install\\l4t.00 を選びます（展開したフォルダーをドラッグしても大丈夫です）。l4t.00、l4t.01… がすべてそろっている必要があります。\n" +
                "3. USB・Wi-Fi・Bluetooth・GPU のファイルを取り出して使います。本体の MAC アドレスは入っていないので、なしで使うか、下の方法で wifi-mac.txt を用意します。\n" +
                "\nGPU について:\n" +
                "GPU は最初はオフです。Switch で起動したあと、コントロールセンターの「画面」ページで「GPU で画面を描く」と「GPU モード（実験的）」をオンにして再起動します。\n" +
                "\n■ 自分で集めたフォルダーから\n" +
                "1. Switchroot Linux を起動して、/lib/firmware の次のファイルを 1 つのフォルダーにコピーします。\n" +
                "    ・tegra21x_xusb_firmware（USB）\n" +
                "    ・brcm/ の brcmfmac4356A3-pcie.bin と .txt（Wi-Fi）、BCM4356A3.hcd（Bluetooth）\n" +
                "    ・GPU を使うなら nvidia/gm20b フォルダー（nvidia フォルダーごと。.zst のままでは使えないので、展開したもの）\n" +
                "2. 本体の MAC アドレスを使うなら、Switchroot で見た Wi-Fi の MAC アドレス（xx:xx:xx:xx:xx:xx）を 1 行だけ書いた wifi-mac.txt を、同じフォルダーに置きます。\n" +
                "3. そのフォルダーを PC に持ってきて選びます。firmware、brcm、lib/firmware などのサブフォルダーに入ったままでも見つけます。\n" +
                "\n足りないものは、あとからでも入れられます（Wi-Fi・Bluetooth・GPU は、コントロールセンターの「ドライバー」ページからも入れられます）。",
                "■ From the install files (recommended)\n" +
                "1. Download Switchroot Linux (Ubuntu and others) and unpack it on the PC (the files before they go on the SD).\n" +
                "2. Press \"Take from the install files\" and choose switchroot\\install\\l4t.00 in the unpacked folder (or drag the unpacked folder here). All of l4t.00, l4t.01, ... must be there.\n" +
                "3. The USB, Wi-Fi, Bluetooth and GPU files are taken out and used. The console's MAC address is not in them: go without it, or add a wifi-mac.txt as below.\n" +
                "\nAbout the GPU:\n" +
                "It is off at first. On the Switch, turn on \"Draw the screen with the GPU\" and \"GPU mode (experimental)\" on the control center's Display page, then restart.\n" +
                "\n■ From a folder you collected\n" +
                "1. Start Switchroot Linux and copy these files from /lib/firmware into one folder:\n" +
                "    - tegra21x_xusb_firmware (USB)\n" +
                "    - from brcm/: brcmfmac4356A3-pcie.bin and .txt (Wi-Fi), BCM4356A3.hcd (Bluetooth)\n" +
                "    - for the GPU, the nvidia/gm20b folder (the whole nvidia folder, unpacked: .zst files cannot be used)\n" +
                "2. For the console's own MAC address, put a wifi-mac.txt in the same folder with one line: the Wi-Fi MAC address shown in Switchroot (xx:xx:xx:xx:xx:xx).\n" +
                "3. Bring the folder to this PC and choose it. Files inside sub-folders such as firmware, brcm or lib/firmware are found too.\n" +
                "\nAnything missing can be added later (Wi-Fi, Bluetooth and the GPU also from the control center's Drivers page).");
            hekateBoot.Text = T("hekate から起動できるようにする", "Boot from hekate");
            hekateBoot.Description = T("UEFI と hekate の起動項目を ESP に置きます。", "Puts the UEFI and a hekate menu entry on the ESP.");
            hekateInstall.Text = T("hekate も入れる・新しくする（公式の最新リリースから）", "Also add or update hekate (latest official release)");
            hekateBoot.CheckedChanged += (_, _) => UpdateEnabled();
            bl31Browse.Text = T("bl31…", "bl31...");
            bl31Browse.Click += (_, _) => ChooseFile(bl31Path, T("bl31.bin（自分で用意したもの）", "bl31.bin (your own)"), "bl31.bin|*.bin|*.*|*.*");
            bl33Browse.Text = T("bl33…", "bl33...");
            bl33Browse.Click += (_, _) => ChooseFile(bl33Path, T("bl33.bin（hekate 用の Switch UEFI）", "bl33.bin (the Switch UEFI for hekate)"), "bl33.bin|*.bin|*.*|*.*");
            hekateNote.Text = T("bl31.bin は配布していません。自分で用意したファイル（LineageOS の Switch 版から取り出したもの）を選んでください。SD にすでにあれば空のままでかまいません（新しい SD では必要）。bl33.bin は空ならリリースのものを使います。",
                                "bl31.bin is not distributed: choose your own file (taken from LineageOS for the Switch). Leave it empty if the SD already has one (a new SD needs it). bl33.bin: empty = the release's.");
            imageNote.Text = T("ARM64 の Windows のイメージ（.iso・.wim・.esd）を選ぶと、エディションを選べます。", "Choose an ARM64 Windows image (.iso, .wim, .esd), then an edition.");
            foreach (TextBox t in new[] { imagePath, firmwarePath, bl31Path, bl33Path }) { t.Font = Theme.Body; t.BackColor = Theme.SurfaceAlt; }
            Theme.StyleLog(logBox);

            // 1. Notice: read once, agreed with a switch (remembered per user).
            var notice = new StackPanel();
            var noticeCard = new Card { Title = T("使う前に読んでください", "Please read before use") };
            noticeCard.Controls.Add(new Label { Text = T(
                "・SD カードの中身が消えることがあります。「Windows のイメージを入れる」は Windows の区画を、「新しい SD に Windows を入れる」は SD 全体を消します。大事なデータは先にバックアップしてください。\n\n" +
                "・このツールとドライバーは無保証です（GNU GPL v2）。Switch や SD カード、データに問題が起きても責任を負えません。自分の責任で使ってください。\n\n" +
                "・Windows のイメージとライセンスは含まれていません。自分で用意してください。\n\n" +
                "・Wi-Fi・Bluetooth・USB・GPU のファームウェアと bl31.bin は配布していません。自分の Switchroot Linux などから用意したものを使ってください。\n\n" +
                "・hekate は、公式の最新リリースを GitHub から取ってきて入れます。hekate は hekate のライセンスに従います。\n\n" +
                "・これは個人の非公式プロジェクトです。任天堂、Microsoft、NVIDIA とは関係ありません。",
                "- The SD card can be erased. \"Install a Windows image\" erases the Windows partition and \"Install Windows on a new SD\" erases the whole SD. Back up anything important first.\n\n" +
                "- This tool and the drivers come with no warranty (GNU GPL v2). We cannot be responsible for problems with your Switch, SD card or data. Use them at your own risk.\n\n" +
                "- No Windows image or licence is included. Bring your own.\n\n" +
                "- Firmware for Wi-Fi, Bluetooth, USB and the GPU, and bl31.bin, are not distributed. Use your own copies, e.g. from your Switchroot Linux.\n\n" +
                "- hekate is downloaded from its latest official release on GitHub and stays under its own licence.\n\n" +
                "- This is an unofficial personal project, not affiliated with Nintendo, Microsoft or NVIDIA.") });
            var agreeCard = new Card();
            noticeAgree.Text = T("内容を理解しました", "I have read and understood this");
            noticeAgree.Checked = NoticeAccepted;
            noticeAgree.CheckedChanged += (_, _) => { NoticeAccepted = noticeAgree.Checked; UpdateButtons(); };
            agreeCard.Controls.Add(noticeAgree);
            notice.Controls.Add(noticeCard);
            notice.Controls.Add(agreeCard);
            AddStep(notice, T("はじめに", "Before you start"), T("SwitchPatcher で何が起きるかと、注意することです。", "What SwitchPatcher does, and what to watch out for."));

            // 2. SD card
            var sd = new StackPanel();
            var sdCard = new Card { Title = T("SD カード", "SD card") };
            sdCard.Controls.Add(new FieldRow(diskBox, refresh));
            sdCard.Controls.Add(diskNote);
            var partCard = new Card { Title = T("Windows の区画", "Windows partition") };
            partCard.Controls.Add(partBox);
            partCard.Controls.Add(Theme.Note(T("新しい SD に入れるときは、区画を作るので選ばなくてかまいません。", "Not needed for a new SD: the partitions are made.")));
            sd.Controls.Add(sdCard);
            sd.Controls.Add(partCard);
            AddStep(sd, T("SD カード", "SD card"), T("Switch の SD カードを PC に挿して、選んでください。", "Insert the Switch's SD card into this PC and choose it."));

            // 3. What to do
            var what = new StackPanel();
            var whatCard = new Card { Title = T("すること", "What to do"), Gap = Theme.Px(8) };
            whatCard.Controls.Add(patchRadio);
            whatCard.Controls.Add(installRadio);
            whatCard.Controls.Add(newSdRadio);
            imageCard.Title = T("Windows のイメージ", "Windows image");
            imageCard.Controls.Add(new FieldRow(imagePath, browse));
            imageCard.Controls.Add(editionBox);
            imageCard.Controls.Add(imageNote);
            what.Controls.Add(whatCard);
            what.Controls.Add(imageCard);
            AddStep(what, T("すること", "What to do"), T("SD の Windows に、何をするかを選んでください。", "Choose what to do with the Windows on the SD."));

            // 4. What to add
            var add = new StackPanel();
            var addCard = new Card { Title = T("入れるもの", "What to add") };
            addCard.Controls.Add(drivers);
            addCard.Controls.Add(testMode);
            addCard.Controls.Add(controlCenter);
            var fwCard = new Card { Title = T("ファームウェア（任意）", "Firmware (optional)") };
            fwCard.Controls.Add(firmwareNote);
            fwCard.Controls.Add(new FieldRow(firmwarePath, firmwareBrowse));
            fwCard.Controls.Add(firmwareList);
            fwCard.Controls.Add(new Row(firmwareFromImage, firmwareHelpButton, firmwareClear));
            fwCard.Controls.Add(firmwareStatus);
            fwCard.Controls.Add(firmwareHelp);
            add.Controls.Add(addCard);
            add.Controls.Add(fwCard);
            AddStep(add, T("入れるもの", "What to add"), T("SD の Windows に入れるものを選んでください。", "Choose what to add to the Windows on the SD."));

            // 5. hekate
            var hek = new StackPanel();
            var hekCard = new Card { Title = "hekate" };
            hekCard.Controls.Add(hekateBoot);
            hekCard.Controls.Add(hekateInstall);
            var bl31Row = new FieldRow(bl31Path, bl31Browse) { Margin = hekateInstall.Margin };
            var bl33Row = new FieldRow(bl33Path, bl33Browse) { Margin = hekateInstall.Margin };
            hekCard.Controls.Add(bl31Row);
            hekCard.Controls.Add(bl33Row);
            hekateNote.Margin = hekateInstall.Margin;
            hekCard.Controls.Add(hekateNote);
            hek.Controls.Add(hekCard);
            AddStep(hek, "hekate", T("hekate から Windows を起動するときに使います。使わないなら、オフのままで次へ進んでください。",
                                     "For booting Windows from hekate. If you do not use it, leave it off and go next."));

            // 6. Check and start
            var run = new Panel { BackColor = Theme.Background, Padding = new Padding(Theme.Px(16)) };
            var summaryCard = new Card { Title = T("これから行うこと", "What will be done"), Dock = DockStyle.Top };
            summaryCard.Controls.Add(summary);
            var logCard = new Card { Title = T("進み具合", "Progress"), Dock = DockStyle.Fill, FillLast = true };
            logBox.Height = Theme.Px(120);
            logCard.Controls.Add(progressLabel);
            logCard.Controls.Add(logBox);
            run.Controls.Add(logCard);
            run.Controls.Add(new Panel { Dock = DockStyle.Top, Height = Theme.Px(12), BackColor = Theme.Background });
            run.Controls.Add(summaryCard);
            run.Layout += (_, _) =>
            {
                if (summaryCard.Width <= 0) return;
                // The summary takes what it needs, but leaves the log at least a third of the page.
                int h = summaryCard.HeightFor(summaryCard.Width);
                summaryCard.Height = Math.Min(h, Math.Max(Theme.Px(120), run.ClientSize.Height * 2 / 3));
            };
            summary.TextChanged += (_, _) => run.PerformLayout();
            AddStep(run, T("確認と開始", "Check and start"), T("内容を確かめて「開始」を押してください。", "Check the plan, then press Start."));

            // Chrome: steps on the left; title, page and the Back / Next bar on the right.
            var right = new Panel { Dock = DockStyle.Fill, BackColor = Theme.Background };
            var pageHost = new Panel { Dock = DockStyle.Fill, BackColor = Theme.Background };
            foreach (var s in steps) { s.page.Dock = DockStyle.Fill; s.page.Visible = false; pageHost.Controls.Add(s.page); }
            var head = new Panel { Dock = DockStyle.Top, Height = Theme.Px(96), Padding = new Padding(Theme.Px(20), Theme.Px(10), Theme.Px(20), 0), BackColor = Theme.Background };
            stepTitle.Height = Theme.Px(48);
            stepHint.Height = Theme.Px(38);
            head.Controls.Add(stepHint);
            head.Controls.Add(stepTitle);
            language.Text = English ? "日本語" : "English";
            language.Click += (_, _) =>
            {
                if (running) return;
                Saved = Save();
                SwitchToEnglish = !English;
                Close();
            };
            head.Controls.Add(language);
            language.BringToFront();
            head.Layout += (_, _) =>
            {
                int w = Math.Max(Theme.Px(130), language.GetPreferredSize(Size.Empty).Width);
                language.SetBounds(head.ClientSize.Width - Theme.Px(20) - w, Theme.Px(16), w, Theme.Px(44));
            };
            var bar = new BottomBar { Dock = DockStyle.Bottom, Height = Theme.Px(76) };
            back.Text = T("戻る", "Back");
            back.Click += (_, _) => { if (current > 0) Go(current - 1); };
            next.Click += async (_, _) => await NextOrStart();
            bar.Controls.Add(back);
            bar.Controls.Add(next);
            bar.Layout += (_, _) =>
            {
                int w = Theme.Px(150), h = Theme.Px(48), pad = Theme.Px(20), y = (bar.ClientSize.Height - h) / 2;
                next.SetBounds(bar.ClientSize.Width - pad - w, y, w, h);
                back.SetBounds(bar.ClientSize.Width - pad - 2 * w - Theme.Px(10), y, w, h);
            };
            right.Controls.Add(pageHost);
            right.Controls.Add(head);
            right.Controls.Add(bar);
            stepList.Dock = DockStyle.Left;
            stepList.Width = Theme.Px(250);
            stepList.AppTitle = "SwitchPatcher";
            stepList.AppVersion = Application.ProductVersion.Split('+')[0];
            stepList.StepClicked += (_, i) => { if (!running && (i == StepNotice || NoticeAccepted)) Go(i); };
            Controls.Add(right);
            Controls.Add(stepList);

            if (state != null) Restore(state);
            UpdateEnabled();
            if (state == null && LastFirmwareFolder is string last && Directory.Exists(last) && SwitchFirmware.Find(last).Any) SetFirmware(last, false);
            else if (state == null) SetFirmware(null, false);
            Go(state?.Step ?? StepNotice);   // 0.7.2: always starts with the notice; the agreement stays remembered
            Shown += async (_, _) => await LoadDisks();
            FormClosing += (_, e) =>
            {
                if (running && e.CloseReason == CloseReason.UserClosing &&
                    MessageBox.Show(this, T("作業の途中です。閉じると、SD の Windows が途中の状態で残ります。閉じますか？", "Work is in progress; closing leaves the SD half done. Close anyway?"),
                                    Text, MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes)
                    e.Cancel = true;
            };
        }

        /// <summary>The notice was agreed once on this PC user (HKCU).</summary>
        static bool NoticeAccepted
        {
            get
            {
                using RegistryKey k = Registry.CurrentUser.OpenSubKey(Key);
                return k?.GetValue("NoticeAccepted") is int v && v == 1;
            }
            set
            {
                using RegistryKey k = Registry.CurrentUser.CreateSubKey(Key);
                k.SetValue("NoticeAccepted", value ? 1 : 0, RegistryValueKind.DWord);
            }
        }

        public State Save() => new State
        {
            Step = current, Mode = patchRadio.Checked ? 0 : installRadio.Checked ? 1 : 2,
            Drivers = drivers.Checked, TestMode = testMode.Checked, ControlCenter = controlCenter.Checked,
            HekateBoot = hekateBoot.Checked, HekateInstall = hekateInstall.Checked,
            Image = imagePath.Text, Firmware = firmwarePath.Text, Bl31 = bl31Path.Text, Bl33 = bl33Path.Text,
            Editions = editionBox.Items.Cast<object>().ToArray(), Edition = editionBox.SelectedIndex,
        };

        void Restore(State s)
        {
            (s.Mode == 1 ? installRadio : s.Mode == 2 ? newSdRadio : patchRadio).Checked = true;
            drivers.Checked = s.Drivers;
            testMode.Checked = s.TestMode;
            controlCenter.Checked = s.ControlCenter;
            hekateBoot.Checked = s.HekateBoot;
            hekateInstall.Checked = s.HekateInstall;
            imagePath.Text = s.Image;
            bl31Path.Text = s.Bl31;
            bl33Path.Text = s.Bl33;
            editionBox.Items.AddRange(s.Editions);
            if (s.Edition >= 0 && s.Edition < editionBox.Items.Count) editionBox.SelectedIndex = s.Edition;
            SetFirmware(string.IsNullOrEmpty(s.Firmware) ? null : s.Firmware, false);
        }

        void AddStep(Control page, string title, string hint)
        {
            steps.Add((page, title, hint));
            stepList.Steps.Add(title);
        }

        void Go(int index)
        {
            if (index < 0 || index >= steps.Count) return;
            current = index;
            for (int i = 0; i < steps.Count; i++) steps[i].page.Visible = i == index;
            stepTitle.Text = $"{index + 1}. {steps[index].title}";
            stepHint.Text = steps[index].hint;
            stepList.Current = index;
            if (index == steps.Count - 1) RefreshSummary();
            UpdateButtons();
        }

        void UpdateButtons()
        {
            bool last = current == steps.Count - 1;
            back.Enabled = !running && current > 0;
            next.Text = last ? T("開始", "Start") : T("次へ", "Next");
            next.Glyph = last ? null : Glyphs.Forward;
            next.Enabled = !running && (current != StepNotice || NoticeAccepted);
            next.Invalidate();
            language.Enabled = !running;
            stepList.Locked = running;
        }

        /// <summary>Next checks only what this step needs; the last step starts.</summary>
        async Task NextOrStart()
        {
            if (current == steps.Count - 1) { await Run(); return; }
            if (current == StepSd && diskBox.SelectedItem is not DiskInfo)
            {
                MessageBox.Show(this, T("SD カードを選んでください。", "Choose the SD card."), Text);
                return;
            }
            if (current == StepWhat && !patchRadio.Checked && editionBox.SelectedItem is not ImageEdition)
            {
                MessageBox.Show(this, T("Windows のイメージと、ARM64 のエディションを選んでください。", "Choose a Windows image and an ARM64 edition."), Text);
                return;
            }
            Go(current + 1);
        }

        void Log(string line)
        {
            if (InvokeRequired) { BeginInvoke(new Action<string>(Log), line); return; }
            logBox.AppendText(line + Environment.NewLine);
        }

        void Progress(string text)
        {
            if (InvokeRequired) { BeginInvoke(new Action<string>(Progress), text); return; }
            progressLabel.Text = text;
        }

        void UpdateEnabled()
        {
            bool idle = !running;
            imageCard.Visible = !patchRadio.Checked;
            imagePath.Enabled = browse.Enabled = editionBox.Enabled = idle && !patchRadio.Checked;
            diskBox.Enabled = patchRadio.Enabled = installRadio.Enabled = newSdRadio.Enabled = idle;
            partBox.Enabled = idle && !newSdRadio.Checked;      // a new SD gets its partitions made
            drivers.Enabled = testMode.Enabled = controlCenter.Enabled = hekateBoot.Enabled = idle;
            firmwareBrowse.Enabled = firmwareFromImage.Enabled = idle && !extracting;
            hekateInstall.Enabled = bl31Path.Enabled = bl31Browse.Enabled = bl33Path.Enabled = bl33Browse.Enabled = idle && hekateBoot.Checked;
            if (current >= 0) UpdateButtons();
        }

        void ChooseFile(TextBox box, string title, string filter)
        {
            using var dlg = new OpenFileDialog { Title = title, Filter = filter };
            if (dlg.ShowDialog(this) != DialogResult.OK) return;
            try
            {
                if (box == bl31Path) Hekate.CheckBl31(dlg.FileName); else Hekate.CheckBl33(dlg.FileName);
                box.Text = dlg.FileName;
            }
            catch (Exception e) when (e is InvalidDataException || e is IOException)
            {
                MessageBox.Show(this, e.Message, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
            }
        }

        async Task LoadDisks()
        {
            diskBox.Items.Clear();
            partBox.Items.Clear();
            try
            {
                List<DiskInfo> disks = await Disks.ListAsync();
                foreach (DiskInfo d in disks) diskBox.Items.Add(d);
                // Prefer a disk that looks like the Switch SD: an SD/USB disk with an ESP and Windows on it.
                DiskInfo best = disks.FirstOrDefault(d => d.LooksLikeSd && d.Esp != null && d.Partitions.Any(p => p.HasWindows))
                             ?? disks.FirstOrDefault(d => d.LooksLikeSd);
                if (best != null) diskBox.SelectedItem = best;
                else if (disks.Count == 0) diskNote.Text = T("SD カードが見つかりません。挿してから「再読み込み」を押してください。", "No SD card found. Insert it and press Refresh.");
            }
            catch (InvalidOperationException e)
            {
                diskNote.Text = e.Message;
            }
        }

        void ShowPartitions()
        {
            partBox.Items.Clear();
            if (diskBox.SelectedItem is not DiskInfo d) return;
            foreach (PartInfo p in d.Partitions.Where(p => !p.IsEsp && (p.FileSystem == "NTFS" || p.FileSystem == ""))) partBox.Items.Add(p);
            PartInfo best = d.Partitions.FirstOrDefault(p => p.HasWindows) ??
                            d.Partitions.Where(p => !p.IsEsp && p.FileSystem == "NTFS").OrderByDescending(p => p.Size).FirstOrDefault();
            if (best != null) partBox.SelectedItem = best;
            var notes = new List<string>();
            if (!d.LooksLikeSd) notes.Add(T($"注意: このディスクの接続は {d.Bus} です。SD カードか、もう一度確かめてください。", $"Note: this disk is on {d.Bus}. Make sure it is the SD card."));
            if (d.Style != "GPT") notes.Add(T("この SD は GPT ではありません。今の版は GPT の SD だけに対応しています。", "This SD is not GPT; this version supports GPT SD cards only."));
            if (d.Esp == null) notes.Add(T("この SD には ESP（EFI システム区画）がありません。", "This SD has no EFI system partition."));
            if (d.Style != "GPT" || d.Esp == null)
                notes.Add(T("新しい SD なら、「新しい SD に Windows を入れる」を選んでください。", "For a new SD, choose \"Install Windows on a new SD\"."));
            diskNote.Text = string.Join("\n", notes);
        }

        async Task ChooseImage()
        {
            using var dialog = new OpenFileDialog
            {
                Title = T("Windows のイメージ（ARM64）", "Windows image (ARM64)"),
                Filter = T("Windows のイメージ", "Windows image") + " (*.iso;*.wim;*.esd)|*.iso;*.wim;*.esd",
            };
            if (dialog.ShowDialog(this) != DialogResult.OK) return;
            imagePath.Text = dialog.FileName;
            editionBox.Items.Clear();
            imageNote.Text = T("エディションを読んでいます…", "Reading the editions...");
            string iso = null;
            try
            {
                string image = dialog.FileName;
                if (image.EndsWith(".iso", StringComparison.OrdinalIgnoreCase))
                {
                    iso = image;
                    image = Images.FindInstallImage(await Images.MountIso(iso) + @":\");
                }
                foreach (ImageEdition e in await Images.ListEditions(image)) if (e.IsArm64) editionBox.Items.Add(e);
                if (editionBox.Items.Count > 0) editionBox.SelectedIndex = 0;
                imageNote.Text = editionBox.Items.Count > 0 ? T($"ARM64 のエディション: {editionBox.Items.Count} 個", $"ARM64 editions: {editionBox.Items.Count}")
                                                            : T("このイメージには ARM64 のエディションがありません。", "This image has no ARM64 edition.");
            }
            catch (Exception e) when (e is InvalidOperationException || e is FileNotFoundException || e is System.Text.Json.JsonException)
            {
                imageNote.Text = T("読めませんでした: ", "Could not read it: ") + e.Message;
            }
            finally
            {
                if (iso != null) await Images.DismountIso(iso);
            }
        }

        void ChooseFirmware()
        {
            using var dlg = new FolderBrowserDialog
            {
                Description = T("自分の Switchroot Linux からコピーしたファームウェアのフォルダーを選んでください。", "Choose the folder with firmware copied from your own Switchroot Linux."),
                UseDescriptionForTitle = true,
            };
            if (firmwarePath.Text.Length > 0) dlg.InitialDirectory = firmwarePath.Text;
            if (dlg.ShowDialog(this) != DialogResult.OK) return;
            SetFirmware(dlg.SelectedPath, true);
        }

        /// <summary>Use this folder's firmware (null: none). The list shows what it has; a folder with
        /// nothing usable is not taken, but its list still shows why. Remembered for the next start.</summary>
        void SetFirmware(string folder, bool remember)
        {
            if (folder == null)
            {
                firmwarePath.Text = "";
                firmwareList.SetFolder(null);
                if (remember) LastFirmwareFolder = null;      // "Remove": not offered at the next start either
                firmwareClear.Visible = false;
                return;
            }
            FirmwareSet f = SwitchFirmware.Find(folder);
            firmwareList.SetFolder(f);
            if (!f.Any)
            {
                firmwarePath.Text = "";
                firmwareClear.Visible = false;
                MessageBox.Show(this, T("このフォルダーには、使えるファームウェアがありません。一覧の「見つかりません」のファイルを入れてから、もう一度選んでください。",
                                        "This folder has no usable firmware. Add the files marked \"not found\" in the list and choose it again."), Text);
                return;
            }
            firmwarePath.Text = folder;
            firmwareClear.Visible = true;
            if (remember) LastFirmwareFolder = folder;
        }

        static string LastFirmwareFolder
        {
            get
            {
                using RegistryKey k = Registry.CurrentUser.OpenSubKey(Key);
                return k?.GetValue("FirmwareFolder") as string;
            }
            set
            {
                using RegistryKey k = Registry.CurrentUser.CreateSubKey(Key);
                if (value == null) k.DeleteValue("FirmwareFolder", false);
                else k.SetValue("FirmwareFolder", value);
            }
        }

        // Drag and drop from Explorer. SwitchPatcher runs as administrator, and Windows blocks OLE drag
        // and drop from the (not elevated) Explorer into it; the old WM_DROPFILES works once its
        // messages are let through the filter.
        [System.Runtime.InteropServices.DllImport("shell32.dll")] static extern void DragAcceptFiles(IntPtr hWnd, bool accept);
        [System.Runtime.InteropServices.DllImport("shell32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode)]
        static extern uint DragQueryFile(IntPtr hDrop, uint index, System.Text.StringBuilder file, uint size);
        [System.Runtime.InteropServices.DllImport("shell32.dll")] static extern void DragFinish(IntPtr hDrop);
        [System.Runtime.InteropServices.DllImport("user32.dll")] static extern bool ChangeWindowMessageFilterEx(IntPtr hWnd, uint msg, uint action, IntPtr info);
        const int WM_DROPFILES = 0x233, WM_COPYDATA = 0x4A, WM_COPYGLOBALDATA = 0x49;

        protected override void OnHandleCreated(EventArgs e)
        {
            base.OnHandleCreated(e);
            foreach (uint m in new uint[] { WM_DROPFILES, WM_COPYDATA, WM_COPYGLOBALDATA }) ChangeWindowMessageFilterEx(Handle, m, 1, IntPtr.Zero);   // MSGFLT_ALLOW
            DragAcceptFiles(Handle, true);
        }

        protected override void WndProc(ref Message m)
        {
            if (m.Msg != WM_DROPFILES) { base.WndProc(ref m); return; }
            var name = new System.Text.StringBuilder(1024);
            string path = DragQueryFile(m.WParam, 0, name, (uint)name.Capacity) > 0 ? name.ToString() : null;
            DragFinish(m.WParam);
            if (path == null || running) return;
            Go(StepAdd);
            // Switchroot's install files (l4t.00, or a folder with switchroot\install\), else a firmware
            // folder, or a file in one.
            if (SwitchrootImage.FindFirstPart(path) is string l4t) { _ = ExtractFromImage(l4t); return; }
            string folder = Directory.Exists(path) ? path : Path.GetDirectoryName(path);
            if (folder == null) return;
            SetFirmware(folder, true);
        }

        async System.Threading.Tasks.Task ChooseInstallFiles()
        {
            using var dlg = new OpenFileDialog
            {
                Title = T("Switchroot のインストールファイル（switchroot\\install\\l4t.00）", "Switchroot install files (switchroot\\install\\l4t.00)"),
                Filter = "l4t.00|l4t.00|" + T("すべてのファイル", "All files") + "|*.*",
            };
            if (dlg.ShowDialog(this) != DialogResult.OK) return;
            string l4t = SwitchrootImage.FindFirstPart(dlg.FileName);
            if (l4t == null)
            {
                MessageBox.Show(this, T("Switchroot のインストールファイル（l4t.00）ではありません。展開したフォルダーの switchroot\\install\\l4t.00 を選んでください。",
                                        "These are not Switchroot install files (l4t.00). Choose switchroot\\install\\l4t.00 in the unpacked folder."), Text);
                return;
            }
            await ExtractFromImage(l4t);
        }

        /// <summary>Takes the firmware out of the install files into a folder of this user's and uses that.
        /// A wifi-mac.txt in the folder used so far is carried over (the image has no MAC address).</summary>
        async System.Threading.Tasks.Task ExtractFromImage(string l4t00)
        {
            if (extracting || running) return;
            extracting = true;
            firmwareFromImage.Enabled = firmwareBrowse.Enabled = false;
            firmwareStatus.ForeColor = Theme.TextSecondary;
            firmwareStatus.Text = T("インストールファイルから取り出しています…", "Taking the files out of the install files...");
            string outDir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), @"SwitchWOA\SwitchPatcher\switchroot-firmware");
            string oldMac = firmwarePath.Text.Length > 0 ? Path.Combine(firmwarePath.Text, "wifi-mac.txt") : null;
            byte[] mac = oldMac != null && File.Exists(oldMac) && !oldMac.StartsWith(outDir, StringComparison.OrdinalIgnoreCase) ? File.ReadAllBytes(oldMac) : null;
            try
            {
                if (mac == null && firmwarePath.Text.Equals(outDir, StringComparison.OrdinalIgnoreCase) && File.Exists(Path.Combine(outDir, "wifi-mac.txt")))
                    mac = File.ReadAllBytes(Path.Combine(outDir, "wifi-mac.txt"));
                List<string> files = await System.Threading.Tasks.Task.Run(() => SwitchrootImage.Extract(l4t00, outDir, null));
                if (mac != null) File.WriteAllBytes(Path.Combine(outDir, "wifi-mac.txt"), mac);
                firmwareStatus.ForeColor = Theme.Success;
                firmwareStatus.Text = T($"{Path.GetDirectoryName(l4t00)} から {files.Count} 個のファイルを取り出しました。",
                                        $"Took {files.Count} files out of {Path.GetDirectoryName(l4t00)}.");
                SetFirmware(outDir, true);
            }
            catch (Exception e) when (e is IOException || e is InvalidDataException || e is UnauthorizedAccessException)
            {
                firmwareStatus.ForeColor = Theme.Danger;
                firmwareStatus.Text = T("取り出せませんでした: ", "Could not take the files out: ") + e.Message;
            }
            finally
            {
                extracting = false;
                firmwareFromImage.Enabled = firmwareBrowse.Enabled = !running;
            }
        }

        /// <summary>The options from the steps, or why they cannot be used yet (and the step to fix it).</summary>
        bool TryOptions(out PatchOptions o, out DiskInfo disk, out PartInfo part, out string problem, out int step)
        {
            o = null;
            problem = null;
            step = StepSd;
            bool newSd = newSdRadio.Checked;
            disk = diskBox.SelectedItem as DiskInfo;
            part = partBox.SelectedItem as PartInfo;
            if (disk == null || (!newSd && part == null))
            {
                problem = T("SD カードと Windows の区画を選んでください。", "Choose the SD card and its Windows partition.");
                return false;
            }
            o = new PatchOptions
            {
                Disk = disk, Windows = part, InitializeDisk = newSd, InstallImage = !patchRadio.Checked,
                Drivers = drivers.Checked, TestMode = testMode.Checked, ControlCenter = controlCenter.Checked,
                FirmwareFolder = firmwarePath.Text.Length > 0 ? firmwarePath.Text : null,
                HekateBoot = hekateBoot.Checked, HekateInstall = hekateBoot.Checked && hekateInstall.Checked,
                Bl31 = hekateBoot.Checked && bl31Path.Text.Length > 0 ? bl31Path.Text : null,
                Bl33 = hekateBoot.Checked && bl33Path.Text.Length > 0 ? bl33Path.Text : null,
            };
            if (o.HekateBoot && o.Bl31 == null && (newSd || disk.Esp == null))
            {
                problem = T("新しい SD には bl31.bin がないので、bl31.bin（自分で用意したもの）を選んでください。", "A new SD has no bl31.bin: choose your own bl31.bin.");
                step = StepHekate;
                return false;
            }
            if (o.InstallImage)
            {
                if (editionBox.SelectedItem is not ImageEdition e)
                {
                    problem = T("Windows のイメージと、ARM64 のエディションを選んでください。", "Choose a Windows image and an ARM64 edition.");
                    step = StepWhat;
                    return false;
                }
                o.ImagePath = imagePath.Text;
                o.ImageIndex = e.Index;
            }
            if (!newSd && (disk.Esp == null || disk.Style != "GPT"))
            {
                problem = diskNote.Text;
                return false;
            }
            return true;
        }

        List<string> PlanSteps(PatchOptions o, DiskInfo disk, PartInfo part)
        {
            bool newSd = o.InitializeDisk;
            var list = new List<string>();
            if (newSd)
            {
                list.Add(T($"・SD 全体（{disk.Size / 1e9:0.0} GB）を消して、GPT・ESP（260 MB）・Windows の区画（NTFS、残り全部）を作る",
                           $"- Erase the whole SD ({disk.Size / 1e9:0.0} GB) and make GPT, an ESP (260 MB) and a Windows partition (NTFS, the rest)"));
                list.Add(T($"・次を入れる: {editionBox.SelectedItem}", $"- Install: {editionBox.SelectedItem}"));
            }
            else if (o.InstallImage)
            {
                list.Add(T($"・Windows の区画（#{part.Number}、{part.Size / 1e9:0.0} GB）を消して、次を入れる: {editionBox.SelectedItem}",
                           $"- Erase the Windows partition (#{part.Number}, {part.Size / 1e9:0.0} GB) and install: {editionBox.SelectedItem}"));
                list.Add(T("・ESP の起動ファイルを PC に保存してから、起動の設定を作り直す（bcdboot）", "- Save the ESP boot files to the PC, then rebuild the boot files (bcdboot)"));
            }
            if (o.InstallImage) list.Add(T("・初回起動で Microsoft アカウントとネットワークを求めないようにする", "- First boot without a Microsoft account or network"));
            if (o.Drivers) list.Add(T("・Switch のドライバーを入れる", "- Add the Switch drivers"));
            if (o.TestMode) list.Add(T("・テスト証明書を入れて、テストモードを有効にする（BCD は先に PC に保存する）", "- Add the test certificate and turn on test signing (the BCD is saved to the PC first)"));
            if (o.ControlCenter) list.Add(T("・コントロールセンターを C:\\SwitchWOA\\SwitchCenter に置く", "- Put the control center in C:\\SwitchWOA\\SwitchCenter"));
            if (o.FirmwareFolder != null) list.Add(T("・フォルダーのファームウェアを入れる（USB は ESP、Wi-Fi・Bluetooth・GPU は Windows の中）", "- Add the firmware from the folder (USB on the ESP, Wi-Fi, Bluetooth and GPU inside Windows)"));
            if (o.HekateInstall) list.Add(T("・hekate の最新の公式リリースを ESP に入れる（bootloader フォルダー、ペイロード）", "- Put the latest official hekate release on the ESP (bootloader folder, payload)"));
            if (o.HekateBoot)
                list.Add(T($"・ESP の switchroot\\switchwoa に UEFI（bl33.bin{(o.Bl33 != null ? "、選んだファイル" : "、リリースのもの")}）{(o.Bl31 != null ? "と bl31.bin" : "")}を置き、hekate_ipl.ini に Windows の項目（id={Hekate.EntryId}）を足す",
                           $"- Put the UEFI (bl33.bin, {(o.Bl33 != null ? "your file" : "the release's")}){(o.Bl31 != null ? " and bl31.bin" : "")} in switchroot\\switchwoa on the ESP and add a Windows entry (id={Hekate.EntryId}) to hekate_ipl.ini"));
            return list;
        }

        void RefreshSummary()
        {
            if (!TryOptions(out PatchOptions o, out DiskInfo disk, out PartInfo part, out string problem, out int step))
            {
                summary.ForeColor = Theme.Warning;
                summary.Text = problem + "\n" + T($"（「{step + 1}. {steps[step].title}」で直せます）", $"(fix it in \"{step + 1}. {steps[step].title}\")");
                return;
            }
            List<string> list = PlanSteps(o, disk, part);
            summary.ForeColor = Theme.Text;
            summary.Text = list.Count == 0 ? T("することがありません。", "Nothing to do.") : $"{disk}\n\n" + string.Join("\n", list);
        }

        async Task Run()
        {
            if (!NoticeAccepted) { Go(StepNotice); return; }
            if (!TryOptions(out PatchOptions o, out DiskInfo disk, out PartInfo part, out string problem, out int step))
            {
                MessageBox.Show(this, problem, Text);
                Go(step);
                return;
            }
            bool newSd = o.InitializeDisk;
            List<string> plan = PlanSteps(o, disk, part);
            if (plan.Count == 0) return;
            if (MessageBox.Show(this, $"{disk}\n\n" + string.Join("\n", plan) + T("\n\n始めますか？", "\n\nStart?"), Text,
                                MessageBoxButtons.OKCancel, o.InstallImage ? MessageBoxIcon.Warning : MessageBoxIcon.Question) != DialogResult.OK) return;
            if (newSd ? !ConfirmErase(disk.Size, T("SD 全体", "the whole SD")) : o.InstallImage && !ConfirmErase(part.Size, T("Windows の区画", "the Windows partition"))) return;

            // The release can be read only by invited GitHub accounts: sign in first if needed.
            try { await ReleaseClient.FetchAsync(null); }
            catch (SignInRequiredException)
            {
                using var signIn = new GitHubSignInForm();
                if (signIn.ShowDialog(this) != DialogResult.OK)
                {
                    MessageBox.Show(this, T("GitHub にサインインしないと、リリースを読めません。", "The release cannot be read without a GitHub sign-in."), Text,
                                    MessageBoxButtons.OK, MessageBoxIcon.Warning);
                    return;
                }
            }
            catch (Exception) { /* network problems are reported by the run below */ }

            running = true;
            UpdateEnabled();
            logBox.Clear();
            progressLabel.ForeColor = Theme.Text;
            try
            {
                await Task.Run(() => Patcher.RunAsync(o, Log, Progress));
                Progress(T("完了", "Done"));
                progressLabel.ForeColor = Theme.Success;
            }
            catch (Exception e)
            {
                Log("");
                Log(T("中止しました: ", "Stopped: ") + e.Message);
                Progress(T("中止しました", "Stopped"));
                progressLabel.ForeColor = Theme.Danger;
            }
            finally
            {
                running = false;
                UpdateEnabled();
                await LoadDisks();
            }
        }

        /// <summary>Erasing needs the size typed back, so a wrong choice is hard to confirm by accident.</summary>
        bool ConfirmErase(long size, string what)
        {
            string expected = $"{size / 1e9:0.0}";
            using var f = new Form
            {
                Text = Text, FormBorderStyle = FormBorderStyle.FixedDialog, StartPosition = FormStartPosition.CenterParent,
                ClientSize = new Size(Theme.Px(480), Theme.Px(200)), MinimizeBox = false, MaximizeBox = false,
            };
            Theme.StyleForm(f);
            var label = new Label
            {
                AutoSize = true, MaximumSize = new Size(Theme.Px(450), 0), Location = new Point(Theme.Px(16), Theme.Px(16)),
                Text = T($"{what}の中身は、すべて消えます。\n消してよければ、大きさ「{expected}」（GB）を入力してください。",
                         $"Everything on {what} will be erased.\nType its size \"{expected}\" (GB) to continue."),
            };
            var box = new TextBox { Location = new Point(Theme.Px(16), Theme.Px(84)), Width = Theme.Px(180), Font = Theme.Body };
            var ok = new UiButton { Text = T("消して続ける", "Erase and continue"), Primary = true, DialogResult = DialogResult.OK };
            var cancel = new UiButton { Text = T("キャンセル", "Cancel"), DialogResult = DialogResult.Cancel };
            ok.SetBounds(Theme.Px(480 - 16 - 150 - 10 - 120), Theme.Px(136), Theme.Px(150), Theme.Px(48));
            cancel.SetBounds(Theme.Px(480 - 16 - 120), Theme.Px(136), Theme.Px(120), Theme.Px(48));
            f.Controls.AddRange(new Control[] { label, box, ok, cancel });
            f.AcceptButton = ok;
            f.CancelButton = cancel;
            return f.ShowDialog(this) == DialogResult.OK && box.Text.Trim() == expected;
        }
    }

    /// <summary>The bar under a wizard page, with a line on top.</summary>
    sealed class BottomBar : Panel
    {
        public BottomBar() { BackColor = Theme.Surface; DoubleBuffered = true; }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            using var line = new Pen(Theme.Border);
            e.Graphics.DrawLine(line, 0, 0, Width, 0);
        }
    }

    /// <summary>The wizard steps on the left: a numbered circle (a tick when passed) and the name.</summary>
    sealed class StepList : Control
    {
        public readonly List<string> Steps = new List<string>();
        public string AppTitle, AppVersion;
        public event EventHandler<int> StepClicked;
        int current, hover = -1;
        bool locked;

        public int Current { get => current; set { current = value; Invalidate(); } }
        public bool Locked { get => locked; set { locked = value; Cursor = value ? Cursors.Default : Cursors.Hand; Invalidate(); } }

        public StepList()
        {
            SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
            BackColor = Theme.Surface;
            Cursor = Cursors.Hand;
        }

        int Top0 => Theme.Px(100);
        int ItemHeight => Theme.Px(56);

        Rectangle ItemRect(int i) => new Rectangle(Theme.Px(10), Top0 + i * ItemHeight, Width - Theme.Px(20), ItemHeight - Theme.Px(6));

        int Hit(Point p)
        {
            for (int i = 0; i < Steps.Count; i++) if (ItemRect(i).Contains(p)) return i;
            return -1;
        }

        protected override void OnMouseMove(MouseEventArgs e)
        {
            base.OnMouseMove(e);
            int h = Hit(e.Location);
            if (h != hover) { hover = h; Invalidate(); }
        }

        protected override void OnMouseLeave(EventArgs e) { base.OnMouseLeave(e); hover = -1; Invalidate(); }

        protected override void OnMouseUp(MouseEventArgs e)
        {
            base.OnMouseUp(e);
            int i = Hit(e.Location);
            if (i >= 0 && !locked) StepClicked?.Invoke(this, i);
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            Graphics g = e.Graphics;
            g.Clear(BackColor);
            g.SmoothingMode = SmoothingMode.AntiAlias;
            using (var line = new Pen(Theme.Border)) g.DrawLine(line, Width - 1, 0, Width - 1, Height);
            int pad = Theme.Px(20);
            TextRenderer.DrawText(g, AppTitle, Theme.CardTitle, new Point(pad, Theme.Px(28)), Theme.Text);
            TextRenderer.DrawText(g, AppVersion, Theme.Small, new Point(pad, Theme.Px(28) + Theme.CardTitle.Height + Theme.Px(2)), Theme.TextSecondary);
            for (int i = 0; i < Steps.Count; i++)
            {
                Rectangle r = ItemRect(i);
                bool on = i == current, done = i < current;
                if (on || (i == hover && !locked))
                    using (GraphicsPath p = Theme.Round(r, Theme.Px(6)))
                    using (var b = new SolidBrush(on ? Theme.AccentSoft : Theme.SurfaceAlt)) g.FillPath(b, p);
                float d = Theme.Px(28);
                var circle = new RectangleF(r.X + Theme.Px(10), r.Y + (r.Height - d) / 2f, d, d);
                if (on || done)
                    using (var b = new SolidBrush(Theme.Accent)) g.FillEllipse(b, circle);
                else
                    using (var p = new Pen(Theme.TextSecondary, Math.Max(1.5f, 1.5f * Theme.K))) g.DrawEllipse(p, circle);
                string mark = done && Theme.IconFamily != null ? Glyphs.Check : (i + 1).ToString();
                Font markFont = done && Theme.IconFamily != null ? new Font(Theme.IconFamily, 10f) : Theme.BodyBold;
                TextRenderer.DrawText(g, mark, markFont, Rectangle.Round(circle), on || done ? Color.White : Theme.TextSecondary,
                                      TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding);
                if (markFont != Theme.BodyBold) markFont.Dispose();
                var text = new Rectangle((int)circle.Right + Theme.Px(12), r.Y, r.Right - (int)circle.Right - Theme.Px(16), r.Height);
                TextRenderer.DrawText(g, Steps[i], on ? Theme.BodyBold : Theme.Body, text, on ? Theme.Accent : Theme.Text,
                                      TextFormatFlags.Left | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis | TextFormatFlags.NoPrefix);
            }
        }
    }
}
