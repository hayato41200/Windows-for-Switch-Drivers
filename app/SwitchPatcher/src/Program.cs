// SwitchPatcher: see docs\Design-SwitchPatcher-ja.md.
using System;
using System.Text;
using System.Windows.Forms;
using SwitchCenter;

namespace SwitchPatcher
{
    static class Program
    {
        [STAThread]
        static void Main()
        {
            Encoding.RegisterProvider(CodePagesEncodingProvider.Instance);   // dism and bcdedit print in the OEM code page
            Application.EnableVisualStyles();
            Application.SetHighDpiMode(HighDpiMode.SystemAware);
            Lang.Load();
            // The language button closes the window; it opens again in the other language with the same choices.
            MainForm.State state = null;
            while (true)
            {
                using var form = new MainForm(state);
                Application.Run(form);
                if (form.SwitchToEnglish is not bool english) break;
                Lang.Set(english);
                state = form.Saved;
            }
        }
    }
}
