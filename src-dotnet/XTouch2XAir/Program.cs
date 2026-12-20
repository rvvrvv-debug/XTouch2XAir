namespace XTouch2XAir;

internal static class Program
{
    private const string MutexName = @"Local\XTouch2XAirBridge";

    [STAThread]
    private static void Main(string[] args)
    {
        bool noMidi = args.Any(a => a.Equals("--no-midi", StringComparison.OrdinalIgnoreCase));
        bool autoConnect = args.Any(a => a.Equals("--autoconnect", StringComparison.OrdinalIgnoreCase));
        bool verbose = args.Any(a => a.Equals("--verbose", StringComparison.OrdinalIgnoreCase));
        using var mutex = new Mutex(true, MutexName, out bool createdNew);
        if (!createdNew)
        {
            MessageBox.Show(
                "XTouch2XAir уже запущен.\nВторой экземпляр не нужен: он будет бороться за MIDI-порт.",
                "XTouch2XAir", MessageBoxButtons.OK, MessageBoxIcon.Information);
            return;
        }

        System.Globalization.CultureInfo.DefaultThreadCurrentCulture =
            System.Globalization.CultureInfo.InvariantCulture;

        ApplicationConfiguration.Initialize();
        Application.Run(new MainForm(noMidi, autoConnect, verbose));
    }
}
