namespace XTouch2XAir;

/// <summary>
/// Логика моста: раскладка X-Touch Mini по каналам X-AIR18.
///
/// Слой A = CH 01..08, слой B = CH 09..16.
/// Режимы: Main LR (кнопка 8), Bus 1..6 (кнопки 1..6), Aux+FX (кнопка 7).
/// Нижние кнопки всегда мьютят канал на Main.
/// В пульт ничего не пишем, пока пользователь сам не тронет элемент.
/// </summary>
public sealed class Bridge
{
    private const double StepDb = 0.5;
    private const int ModeMain = 0;
    private const int ModeAuxFx = 7;

    private readonly MixerClient _mixer;
    private readonly Action<int, int, int> _sendMidi;     // status, data1, data2
    private readonly Logger _logger;
    private readonly object _lock = new();

    private readonly Dictionary<string, double> _values = new();
    private readonly Dictionary<(int Layer, int Idx), int> _devPos = new();
    private readonly Dictionary<string, DateTime> _recentWrites = new();

    private int _layer;   // 0 = A, 1 = B
    private int _mode = ModeMain;

    public int Layer => _layer;
    public int Mode => _mode;
    private void Dbg(string message) => _logger.Diag(message);

    public event Action? StateChanged;

    public Bridge(MixerClient mixer, Action<int, int, int> sendMidi, Logger log)
    {
        _mixer = mixer;
        _sendMidi = sendMidi;
        _logger = log;
        _mixer.ValueReceived += OnOscValue;
        _mixer.PollSuggested += PollVisible;
    }

    // ---------------------------------------------------------------- пути OSC
    private static string ChFader(int ch) => $"/ch/{ch:00}/mix/fader";
    private static string ChOn(int ch) => $"/ch/{ch:00}/mix/on";
    private static string ChSend(int ch, int bus) => $"/ch/{ch:00}/mix/{bus:00}/level";
    private const string AuxFader = "/rtn/aux/mix/fader";
    private const string AuxOn = "/rtn/aux/mix/on";
    private static string FxFader(int i) => $"/rtn/{i}/mix/fader";
    private static string FxOn(int i) => $"/rtn/{i}/mix/on";

    private static int Channel(int layer, int idx) => layer * 8 + idx + 1;

    /// <summary>Путь параметра, которым управляет энкодер в текущем режиме.</summary>
    private string? ParamPath(int layer, int idx)
    {
        int ch = Channel(layer, idx);
        if (_mode == ModeMain) return ChFader(ch);
        if (_mode is >= 1 and <= 6) return ChSend(ch, _mode);
        // Aux + FX
        if (idx == 0) return AuxFader;
        if (idx is >= 1 and <= 4) return FxFader(idx);
        return null;
    }

    // ---------------------------------------------------------------- вход MIDI
    public void OnMidi(int status, int d1, int d2)
    {
        _logger.Midi($"in  {status & 0xF0:X2} ch{status & 0x0F} d1={d1} d2={d2}");
        int type = status & 0xF0;
        if (type == 0xB0)            // Control Change — энкодеры и фейдер
        {
            if (d1 is >= 1 and <= 8) { SetLayer(0); HandleEncoder(0, d1 - 1, d2); }
            else if (d1 is >= 11 and <= 18) { SetLayer(1); HandleEncoder(1, d1 - 11, d2); }
            // CC 9 / CC 10 (фейдер) и всё остальное — игнорируем
        }
        else if (type == 0x90 && d2 > 0)     // Note On — кнопки
        {
            if (d1 is >= 8 and <= 15) { SetLayer(0); SetModeByButton(d1 - 8); }
            else if (d1 is >= 32 and <= 39) { SetLayer(1); SetModeByButton(d1 - 32); }
            else if (d1 is >= 16 and <= 23) { SetLayer(0); ToggleMute(0, d1 - 16); }
            else if (d1 is >= 40 and <= 47) { SetLayer(1); ToggleMute(1, d1 - 40); }
            // нажатия на энкодеры (Note 0..7 / 24..31) — игнорируем
        }
        // Note Off и прочее — игнорируем
    }

    private void SetLayer(int layer)
    {
        if (_layer == layer) return;
        _layer = layer;
        Dbg($"слой -> {LayerName()}");
        StateChanged?.Invoke();
    }

    /// <summary>Кнопки верхнего ряда 1..8 -> режим.</summary>
    private void SetModeByButton(int buttonIndex)
    {
        int newMode = buttonIndex switch
        {
            7 => ModeMain,
            6 => ModeAuxFx,
            _ => buttonIndex + 1      // 0..5 -> Bus 1..6
        };

        if (newMode == _mode) return;
        _mode = newMode;
        _logger.Info($"режим: {ModeName()}");
        RenderAll();
        StateChanged?.Invoke();
    }

    public string ModeName() => _mode switch
    {
        ModeMain => "Main LR",
        ModeAuxFx => "Aux + FX",
        _ => $"Bus {_mode}"
    };

    public string LayerName() => _layer == 0 ? "A (CH 01-08)" : "B (CH 09-16)";

    // ------------------------------------------------------------- энкодеры
    private void HandleEncoder(int layer, int idx, int raw)
    {
        var key = (layer, idx);
        lock (_lock)
        {
            if (!_devPos.TryGetValue(key, out int prev))
            {
                // Первое касание после запуска: только запоминаем положение.
                _devPos[key] = raw;
                return;
            }

            int delta = raw - prev;
            _devPos[key] = raw;
            if (delta == 0) return;
            if (Math.Abs(delta) > 64) return;          // переход через край диапазона

            string? path = ParamPath(layer, idx);
            if (path == null) return;

            if (!_values.TryGetValue(path, out double pos))
                return;                                 // значение ещё не читали — в пульт не пишем

            double db = Math.Clamp(PosToDb(pos) + delta * StepDb, -60.0, 10.0);
            double newPos = Math.Clamp(DbToPos(db), 0.0, 1.0);
            Dbg($"энкодер {LayerName()} #{idx + 1}: дельта {delta:+0;-0;0} -> {db:0.0} дБ ({path})");
            _values[path] = newPos;
            _recentWrites[path] = DateTime.UtcNow;
            _mixer.Set(path, newPos);
        }
        RenderRing(layer, idx);
    }

    private void ToggleMute(int layer, int idx)
    {
        int ch = Channel(layer, idx);
        string onPath = ChOn(ch);
        lock (_lock)
        {
            if (!_values.TryGetValue(onPath, out double cur))
            {
                _mixer.Query(onPath);                   // состояние неизвестно — сначала спросим
                return;
            }
            int newOn = cur > 0.5 ? 0 : 1;
            Dbg($"mute CH{ch:00} -> {(newOn == 0 ? "MUTE" : "ON")}");
            _values[onPath] = newOn;
            _recentWrites[onPath] = DateTime.UtcNow;
            _mixer.SetInt(onPath, newOn);
        }
        RenderMuteButton(layer, idx);
        RenderRing(layer, idx);
    }

    // ---------------------------------------------------------------- приём OSC
    private void OnOscValue(string path, double value)
    {
        bool known;
        double previous;
        lock (_lock)
        {
            known = _values.TryGetValue(path, out previous);
        }

        if (!path.StartsWith("/ch/") && !path.StartsWith("/bus/") &&
            !path.StartsWith("/rtn/") && !path.StartsWith("/lr/"))
        {
            _logger.Info($"неизвестный путь от пульта: {path} = {value:0.###}");
            return;
        }

        if (!known) _logger.Osc($"RX {path} = {value:0.000} (первое значение)");
        else if (Math.Abs(previous - value) > 0.0005) _logger.Osc($"RX {path}: {previous:0.000} -> {value:0.000}");

        lock (_lock)
        {
            // 400 мс после нашей записи игнорируем ответы: они могут нести
            // старое значение и дёргать кольцо.
            if (_recentWrites.TryGetValue(path, out var t) &&
                (DateTime.UtcNow - t).TotalMilliseconds < 400)
                return;
            _values[path] = value;
        }

        // обновляем только то, что могло измениться
        for (int layer = 0; layer < 2; layer++)
        {
            for (int idx = 0; idx < 8; idx++)
            {
                if (ParamPath(layer, idx) == path) RenderRing(layer, idx);
                if (ChOn(Channel(layer, idx)) == path)
                {
                    RenderMuteButton(layer, idx);
                    RenderRing(layer, idx);
                }
            }
        }
    }

    // ---------------------------------------------------------------- чтение
    /// <summary>Первичная синхронизация: только чтение, никаких записей в пульт.</summary>
    public void RequestInitialSync()
    {
        for (int ch = 1; ch <= 16; ch++)
        {
            _mixer.Query(ChFader(ch));
            _mixer.Query(ChOn(ch));
            for (int bus = 1; bus <= 6; bus++) _mixer.Query(ChSend(ch, bus));
        }
        _mixer.Query(AuxFader);
        _mixer.Query(AuxOn);
        for (int i = 1; i <= 4; i++)
        {
            _mixer.Query(FxFader(i));
            _mixer.Query(FxOn(i));
        }
        _logger.Info("запрошена синхронизация с пульта (чтение)");
    }

    /// <summary>Резервный опрос видимых параметров (если пульт не рассылает изменения).</summary>
    public void PollVisible()
    {
        for (int idx = 0; idx < 8; idx++)
        {
            int ch = Channel(_layer, idx);
            _mixer.Query(ChFader(ch));
            _mixer.Query(ChOn(ch));
            if (_mode is >= 1 and <= 6) _mixer.Query(ChSend(ch, _mode));
        }
        if (_mode == ModeAuxFx)
        {
            _mixer.Query(AuxFader);
            for (int i = 1; i <= 4; i++) _mixer.Query(FxFader(i));
        }
    }

    // ---------------------------------------------------------------- отрисовка
    public void RenderAll()
    {
        for (int layer = 0; layer < 2; layer++)
            for (int idx = 0; idx < 8; idx++) RenderRing(layer, idx);

        for (int layer = 0; layer < 2; layer++)
            for (int idx = 0; idx < 8; idx++) RenderMuteButton(layer, idx);

        RenderModeButtons();
    }

    private void RenderRing(int layer, int idx)
    {
        int cc = layer == 0 ? 1 + idx : 11 + idx;
        int value;

        lock (_lock)
        {
            string? path = ParamPath(layer, idx);
            if (path == null)
            {
                value = 0;                                  // в режиме Aux+FX энкодеры 6..8 не работают
            }
            else if (!_values.TryGetValue(path, out double pos))
            {
                return;                                     // значение неизвестно — кольцо не трогаем
            }
            else
            {
                bool muted = _mode != ModeAuxFx && IsMuted(layer, idx);
                value = muted ? 0 : (int)Math.Round(Math.Clamp(pos, 0, 1) * 127.0);
            }
        }
        _sendMidi(0xB0, cc, value);
    }

    private void RenderMuteButton(int layer, int idx)
    {
        int note = layer == 0 ? 16 + idx : 40 + idx;
        bool muted;
        lock (_lock) { muted = IsMuted(layer, idx); }
        _sendMidi(0x90, note, muted ? 127 : 0);
    }

    private void RenderModeButtons()
    {
        int active = _mode switch
        {
            ModeMain => 7,
            ModeAuxFx => 6,
            _ => _mode - 1
        };

        for (int b = 0; b < 8; b++)
        {
            int velocity = b == active ? 127 : 0;
            _sendMidi(0x90, 8 + b, velocity);      // слой A
            _sendMidi(0x90, 32 + b, velocity);     // слой B
        }
    }

    private bool IsMuted(int layer, int idx)
    {
        string onPath = ChOn(Channel(layer, idx));
        return _values.TryGetValue(onPath, out double on) && on < 0.5;
    }

    // ------------------------------------------------------------ шкала фейдера
    /// <summary>Позиция фейдера 0..1 -> дБ (0 дБ при 0.75).</summary>
    public static double PosToDb(double pos) =>
        pos >= 0.5 ? 40.0 * pos - 30.0 : 80.0 * pos - 50.0;

    /// <summary>дБ -> позиция фейдера 0..1.</summary>
    public static double DbToPos(double db) =>
        db >= -10.0 ? (db + 30.0) / 40.0 : (db + 50.0) / 80.0;

    public void Reset()
    {
        lock (_lock)
        {
            _values.Clear();
            _devPos.Clear();
        }
        _mode = ModeMain;
        _layer = 0;
    }
}
