using System.Text.Json;

namespace XTouch2XAir;

public sealed class MainForm : Form
{
    private readonly ComboBox _cmbMidi = new();
    private readonly Button _btnRefresh = new();
    private readonly TextBox _txtIp = new();
    private readonly Button _btnFind = new();
    private readonly Button _btnConnect = new();
    private readonly Label _lblLayer = new();
    private readonly Label _lblMode = new();
    private readonly Label _lblStatus = new();
    private readonly Label _lblCounters = new();
    private readonly System.Windows.Forms.Timer _uiTimer = new();
    private readonly CheckBox _chkVerbose = new();
    private readonly Button _btnOpenLog = new();

    private Midi.Input? _midiIn;
    private Midi.Output? _midiOut;
    private MixerClient? _mixer;
    private Bridge? _bridge;
    private readonly object _midiLock = new();
    private AppConfig _config = new();
    private readonly Logger _logger =
        new(System.IO.Path.Combine(AppContext.BaseDirectory, "logs"), false);
    private readonly bool _noMidi;
    private readonly bool _autoConnect;

    public MainForm(bool noMidi = false, bool autoConnect = false, bool verbose = false)
    {
        _noMidi = noMidi;
        _autoConnect = autoConnect;
        Text = "XTouch2XAir — мост X-Touch Mini → X-AIR18";
        ClientSize = new Size(520, 264);
        FormBorderStyle = FormBorderStyle.FixedSingle;
        MaximizeBox = false;
        StartPosition = FormStartPosition.CenterScreen;
        Font = new Font("Segoe UI", 9f);

        var lblMidi = new Label { Text = "MIDI устройство:", Location = new Point(12, 16), AutoSize = true };
        _cmbMidi.SetBounds(120, 12, 300, 25);
        _cmbMidi.DropDownStyle = ComboBoxStyle.DropDownList;
        _btnRefresh.SetBounds(428, 11, 50, 27);
        _btnRefresh.Text = "↻";
        _btnRefresh.Click += (_, _) => RefreshMidiList();

        var lblIp = new Label { Text = "IP пульта:", Location = new Point(12, 54), AutoSize = true };
        _txtIp.SetBounds(120, 50, 150, 25);
        _txtIp.Text = "192.168.1.50";
        _btnFind.SetBounds(278, 49, 110, 27);
        _btnFind.Text = "Найти пульт";
        _btnFind.Click += (_, _) => FindMixer();
        _btnConnect.SetBounds(396, 49, 110, 27);
        _btnConnect.Text = "Подключить";
        _btnConnect.Click += (_, _) => ToggleConnection();

        var box = new GroupBox { Text = "Состояние", Bounds = new Rectangle(12, 88, 494, 132) };
        _lblLayer.SetBounds(14, 24, 200, 20);
        _lblLayer.Text = "Слой: A (CH 01-08)";
        _lblMode.SetBounds(230, 24, 240, 20);
        _lblMode.Text = "Режим: Main LR";
        _lblStatus.SetBounds(14, 52, 460, 20);
        _lblStatus.Text = "Статус: не подключено";
        _lblCounters.SetBounds(14, 78, 460, 20);
        _lblCounters.Text = "Пакеты: —";
        var lblHint = new Label
        {
            Bounds = new Rectangle(14, 100, 460, 20),
            ForeColor = Color.Gray,
            Text = "На старте состояние только читается, в пульт ничего не пишется."
        };
        box.Controls.AddRange(new Control[] { _lblLayer, _lblMode, _lblStatus, _lblCounters, lblHint });

        _chkVerbose.SetBounds(14, 228, 240, 24);
        _chkVerbose.Text = "Режим разработчика (подробные журналы)";
        _chkVerbose.Visible = Logger.SupportsDiag;
        _chkVerbose.Checked = verbose && Logger.SupportsDiag;
        _logger.DiagEnabled = _chkVerbose.Checked;
        _chkVerbose.CheckedChanged += (_, _) => _logger.DiagEnabled = _chkVerbose.Checked;

        _btnOpenLog.SetBounds(280, 226, 226, 27);
        _btnOpenLog.Text = "Открыть журнал";
        _btnOpenLog.Click += (_, _) => OpenLog();

        Controls.AddRange(new Control[] { lblMidi, _cmbMidi, _btnRefresh, lblIp, _txtIp, _btnFind,
            _btnConnect, box, _chkVerbose, _btnOpenLog });

        _uiTimer.Interval = 200;
        _uiTimer.Tick += (_, _) => UpdateStatus();

        Load += (_, _) =>
        {
            LoadConfig();
            RefreshMidiList();
            _uiTimer.Start();
            if (_noMidi)
            {
                Text += "  [режим без MIDI]";
                _lblStatus.Text = "Статус: диагностический режим без MIDI";
            }
            if (_autoConnect)
            {
                StartPosition = FormStartPosition.CenterScreen;
                BeginInvoke(() => ToggleConnection());
            }
        };
        FormClosing += (_, _) => { Disconnect(); _logger.Dispose(); };
    }

    // ------------------------------------------------------------------ журнал
    private void Log(string message) => _logger.Info(message);

    private void OpenLog()
    {
        try
        {
            _logger.Dispose();
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo
            {
                FileName = _logger.Folder,
                UseShellExecute = true
            });
        }
        catch (Exception ex) { Log("не удалось открыть папку журналов: " + ex.Message); }
    }

    // --------------------------------------------------------------- настройки
    private sealed class AppConfig
    {
        public string MixerIp { get; set; } = "192.168.1.50";
        public string MidiDevice { get; set; } = "";
    }

    private static string ConfigPath => Path.Combine(AppContext.BaseDirectory, "config.json");

    private void LoadConfig()
    {
        try
        {
            if (File.Exists(ConfigPath))
                _config = JsonSerializer.Deserialize<AppConfig>(File.ReadAllText(ConfigPath)) ?? new AppConfig();
        }
        catch (Exception ex) { Log("config: " + ex.Message); }

        _txtIp.Text = string.IsNullOrWhiteSpace(_config.MixerIp) ? "192.168.1.50" : _config.MixerIp;
    }

    private void SaveConfig()
    {
        try
        {
            _config.MixerIp = _txtIp.Text.Trim();
            _config.MidiDevice = _cmbMidi.SelectedItem?.ToString() ?? "";
            File.WriteAllText(ConfigPath, JsonSerializer.Serialize(_config, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch (Exception ex) { Log("config save: " + ex.Message); }
    }

    // ------------------------------------------------------------------- MIDI
    private void RefreshMidiList()
    {
        _cmbMidi.Items.Clear();
        foreach (var (_, name) in Midi.Inputs()) _cmbMidi.Items.Add(name);

        int index = -1;
        for (int i = 0; i < _cmbMidi.Items.Count; i++)
        {
            string name = _cmbMidi.Items[i]?.ToString() ?? "";
            if (name.Contains("X-TOUCH", StringComparison.OrdinalIgnoreCase)) { index = i; break; }
        }
        if (index < 0 && _cmbMidi.Items.Count > 0) index = 0;
        if (index >= 0) _cmbMidi.SelectedIndex = index;
    }

    private uint FindOutputFor(string inputName)
    {
        var outputs = Midi.Outputs();
        foreach (var (idx, name) in outputs)
            if (name.Contains("X-TOUCH", StringComparison.OrdinalIgnoreCase)) return idx;

        // выход с тем же базовым именем
        string baseName = inputName.Replace(" 0", "").Replace(" 1", "").Replace(" 2", "").Trim();
        foreach (var (idx, name) in outputs)
            if (name.StartsWith(baseName, StringComparison.OrdinalIgnoreCase)) return idx;

        return outputs.Count > 0 ? outputs[0].Index : 0;
    }

    // ------------------------------------------------------------------ поиск
    private void FindMixer()
    {
        try
        {
            using var udp = new System.Net.Sockets.UdpClient(0) { EnableBroadcast = true };
            udp.Client.ReceiveTimeout = 1200;
            var msg = Osc.Build("/xinfo");
            udp.Send(msg, msg.Length, new System.Net.IPEndPoint(System.Net.IPAddress.Broadcast, MixerClient.MixerPort));
            Log("поиск пульта: /xinfo broadcast");

            var remote = new System.Net.IPEndPoint(System.Net.IPAddress.Any, 0);
            var reply = udp.Receive(ref remote);
            var parsed = Osc.Parse(reply);
            string ip = remote.Address.ToString();
            string name = parsed.Count > 0 && parsed[0].Args.Length > 1
                ? parsed[0].Args[1]?.ToString() ?? "?"
                : "?";

            _txtIp.Text = ip;
            Log($"найден пульт {name} @ {ip}");
            Disconnect();
            _lblStatus.Text = $"Статус: найден пульт {name} @ {ip}";
        }
        catch (Exception ex)
        {
            Log("поиск пульта: " + ex.Message);
            _lblStatus.Text = "Статус: пульт не найден (проверьте сеть и IP)";
        }
    }

    // ---------------------------------------------------------- подключение
    private void ToggleConnection()
    {
        if (_mixer != null) { Disconnect(); return; }

        if (!_noMidi && _cmbMidi.SelectedIndex < 0)
        {
            MessageBox.Show(this, "Не выбрано MIDI-устройство.", "XTouch2XAir", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }

        string ip = _txtIp.Text.Trim();
        if (!System.Net.IPAddress.TryParse(ip, out _))
        {
            MessageBox.Show(this, "Некорректный IP-адрес пульта.", "XTouch2XAir", MessageBoxButtons.OK, MessageBoxIcon.Warning);
            return;
        }

        string inputName = _cmbMidi.SelectedItem?.ToString() ?? "";
        int inputIndex = _cmbMidi.SelectedIndex;

        try
        {
            if (!_noMidi)
            {
                _midiIn = new Midi.Input();
                _midiIn.Open((uint)inputIndex);
                _midiIn.ShortMessage += OnMidiMessage;

                _midiOut = new Midi.Output();
                _midiOut.Open(FindOutputFor(inputName));
            }
            else
            {
                Log("режим без MIDI: контроллер не открывается");
            }

            _mixer = new MixerClient();
            _mixer.Log = _logger;
            _bridge = new Bridge(_mixer, SendMidi, _logger);
            _bridge.StateChanged += () => BeginInvoke(UpdateLabels);

            _logger.DiagEnabled = _chkVerbose.Checked;

            Log($"=== сессия: MIDI «{inputName}», пульт {ip}, режим разработчика={(_logger.DiagEnabled ? "да" : "нет")} ===");

            _mixer.Start(ip);
            _mixer.Subscribe();
            _bridge.RequestInitialSync();
            _bridge.RenderAll();

            _btnConnect.Text = "Отключить";
            _lblStatus.Text = $"Статус: подключено к {ip}";
            Log($"подключено: MIDI «{inputName}» / пульт {ip}");
            SaveConfig();
            UpdateLabels();
        }
        catch (Exception ex)
        {
            Log("ошибка подключения: " + ex.Message);
            Disconnect();
            MessageBox.Show(this,
                "Не удалось подключиться.\n\n" + ex.Message +
                "\n\nЕсли MIDI-порт занят, закройте программу, которая использует X-Touch Mini (например, vMix).",
                "XTouch2XAir", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }

    private void Disconnect()
    {
        try { _bridge?.Reset(); } catch { /* ignore */ }
        try { _mixer?.Dispose(); } catch { /* ignore */ }
        try { _midiIn?.Dispose(); } catch { /* ignore */ }
        try { _midiOut?.Dispose(); } catch { /* ignore */ }

        _bridge = null;
        _mixer = null;
        _midiIn = null;
        _midiOut = null;

        if (_btnConnect.IsHandleCreated)
        {
            _btnConnect.Text = "Подключить";
            _lblStatus.Text = "Статус: не подключено";
            _lblCounters.Text = "Пакеты: —";
            _lblLayer.Text = "Слой: A (CH 01-08)";
            _lblMode.Text = "Режим: Main LR";
        }
    }

    private void SendMidi(int status, int d1, int d2)
    {
        lock (_midiLock)
        {
            try { _midiOut?.Send(status, d1, d2); } catch { /* ignore */ }
        }
    }

    private void OnMidiMessage(int status, int d1, int d2)
    {
        try { _bridge?.OnMidi(status, d1, d2); } catch (Exception ex) { Log("MIDI обработка: " + ex.Message); }
    }

    private void UpdateLabels()
    {
        if (_bridge == null) return;
        _lblLayer.Text = "Слой: " + _bridge.LayerName();
        _lblMode.Text = "Режим: " + _bridge.ModeName();
    }

    private void UpdateStatus()
    {
        if (_mixer == null || !_mixer.IsRunning) return;
        var last = _mixer.LastRxUtc;
        string age = last == DateTime.MinValue
            ? "нет данных"
            : $"{Math.Max(0, (DateTime.UtcNow - last).TotalSeconds):0.0} с назад";
        _lblCounters.Text = $"Пакеты: принято {_mixer.RxCount}, отправлено {_mixer.TxCount}; последний ответ {age}";
    }
}
