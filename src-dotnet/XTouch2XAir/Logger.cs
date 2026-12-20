using System.Text;

namespace XTouch2XAir;

/// <summary>
/// Журналы приложения. Пишет отдельные файлы:
///   logs/app-ГГГГММДД.log  — всегда: подключения, ошибки, смена режимов;
///   logs/midi-...log       — только в режиме разработчика: MIDI в обе стороны;
///   logs/osc-...log        — только в режиме разработчика: OSC в обе стороны.
///
/// Режим разработчика включается сборкой (символ DIAG) и галочкой в окне.
/// В релизной сборке символ не определён — диагностические файлы не создаются.
/// </summary>
public sealed class Logger : IDisposable
{
    private const long MaxFileSize = 4_000_000;

    private readonly object _lock = new();
    private readonly string _dir;
    private readonly string _stamp = DateTime.Now.ToString("yyyyMMdd");
    private StreamWriter? _app;
    private StreamWriter? _midi;
    private StreamWriter? _osc;
    private bool _diag;

    public Logger(string directory, bool diagEnabled)
    {
        _dir = directory;
        System.IO.Directory.CreateDirectory(_dir);
        DiagEnabled = diagEnabled;
    }

    public string Folder => _dir;

    /// <summary>Включает/выключает подробные файлы (сборка без DIAG всегда выключена).</summary>
    public bool DiagEnabled
    {
        get => _diag && SupportsDiag;
        set => _diag = value && SupportsDiag;
    }

    /// <summary>Доступен ли режим разработчика в этой сборке.</summary>
    public static bool SupportsDiag =>
#if DIAG
        true;
#else
        false;
#endif

    public void Info(string message) => Write("app", "INFO", message);
    public void Diag(string message) => Write("app", "DIAG", message, requireDiag: true);
    public void Midi(string message) => Write("midi", "MIDI", message, requireDiag: true);
    public void Osc(string message) => Write("osc", "OSC", message, requireDiag: true);

    private void Write(string kind, string level, string message, bool requireDiag = false)
    {
        if (requireDiag && !DiagEnabled) return;

        lock (_lock)
        {
            try
            {
                var writer = Writer(kind);
                if (writer == null) return;
                writer.WriteLine($"{DateTime.Now:HH:mm:ss.fff}  {level,-4} {message}");
                writer.Flush();
            }
            catch { /* журнал не должен ронять приложение */ }
        }
    }

    private StreamWriter? Writer(string kind)
    {
        StreamWriter? current = kind switch
        {
            "app" => _app,
            "midi" => _midi,
            "osc" => _osc,
            _ => null
        };
        if (current != null) return current;

        string path = System.IO.Path.Combine(_dir, $"{kind}-{_stamp}.log");
        Rotate(path);

        current = new StreamWriter(new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.Read),
            new UTF8Encoding(false)) { AutoFlush = true };

        switch (kind)
        {
            case "app": _app = current; break;
            case "midi": _midi = current; break;
            case "osc": _osc = current; break;
        }
        return current;
    }

    private static void Rotate(string path)
    {
        try
        {
            var info = new FileInfo(path);
            if (!info.Exists || info.Length < MaxFileSize) return;
            string backup = System.IO.Path.ChangeExtension(path, ".1.log");
            if (File.Exists(backup)) File.Delete(backup);
            File.Move(path, backup);
        }
        catch { /* ignore */ }
    }

    public void Dispose()
    {
        lock (_lock)
        {
            foreach (var w in new[] { _app, _midi, _osc })
            {
                try { w?.Dispose(); } catch { /* ignore */ }
            }
            _app = _midi = _osc = null;
        }
    }
}
