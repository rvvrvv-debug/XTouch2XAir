using System.Collections.Concurrent;
using System.Net;
using System.Net.Sockets;

namespace XTouch2XAir;

/// <summary>
/// Клиент OSC к X-AIR18. Работает на эфемерном локальном порту,
/// поэтому не конфликтует с X AIR Edit на этом же компьютере.
/// Исходящие пакеты отправляются с интервалом 2 мс, чтобы не переполнять
/// буфер пульта.
/// </summary>
public sealed class MixerClient : IDisposable
{
    public const int MixerPort = 10024;
    private static readonly TimeSpan KeepAlivePeriod = TimeSpan.FromSeconds(8);
    private static readonly TimeSpan PollFallbackAfter = TimeSpan.FromSeconds(3);

    private UdpClient? _udp;
    private IPEndPoint? _target;
    private readonly BlockingCollection<byte[]> _txQueue = new(new ConcurrentQueue<byte[]>());
    private Thread? _txThread;
    private Thread? _rxThread;
    private Thread? _tickThread;
    private volatile bool _running;
    private DateTime _lastRxUtc = DateTime.MinValue;
    private DateTime _lastKeepAliveUtc = DateTime.MinValue;
    private DateTime _lastPollUtc = DateTime.MinValue;
    private static readonly TimeSpan PollPeriod = TimeSpan.FromMilliseconds(200);

    public long RxCount;
    public long TxCount;
    public bool IsRunning => _running;
    public string TargetIp { get; private set; } = "";

    /// <summary>Пришло значение параметра (float/int) от пульта.</summary>
    public event Action<string, double>? ValueReceived;
    /// <summary>Журнал сеанса.</summary>
    public Logger? Log { get; set; }
    /// <summary>Давно нет приёма — пора опросить пульт (резервный режим).</summary>
    public event Action? PollSuggested;

    public DateTime LastRxUtc => _lastRxUtc;

    public void Start(string ip)
    {
        Stop();
        TargetIp = ip.Trim();
        _target = new IPEndPoint(IPAddress.Parse(TargetIp), MixerPort);
        _udp = new UdpClient(0);          // эфемерный локальный порт!
        _udp.Client.ReceiveTimeout = 150;
        _running = true;
        _lastRxUtc = DateTime.MinValue;

        _txThread = new Thread(TxLoop) { IsBackground = true, Name = "osc-tx" };
        _rxThread = new Thread(RxLoop) { IsBackground = true, Name = "osc-rx" };
        _tickThread = new Thread(TickLoop) { IsBackground = true, Name = "osc-tick" };
        _txThread.Start();
        _rxThread.Start();
        _tickThread.Start();

        Log?.Info($"подключение к {_target}");
    }

    public void Stop()
    {
        if (!_running) return;
        _running = false;
        try { _udp?.Close(); } catch { /* ignore */ }
        _udp = null;
        // дать потокам завершиться
        _txThread?.Join(300);
        _rxThread?.Join(300);
        _tickThread?.Join(300);
        _txThread = _rxThread = _tickThread = null;
        while (_txQueue.TryTake(out _)) { }
    }

    /// <summary>Запрос значения: OSC-сообщение без аргументов.</summary>
    public void Query(string path)
    {
        Log?.Osc("TX ? " + path);
        Enqueue(Osc.Build(path));
    }

    /// <summary>Установка значения.</summary>
    public void Set(string path, double value)
    {
        Log?.Osc($"TX {path} = {value:0.000}");
        Enqueue(Osc.Build(path, (float)value));
    }

    public void SetInt(string path, int value)
    {
        Log?.Osc($"TX {path} = {value}");
        Enqueue(Osc.Build(path, value));
    }

    public void Subscribe() => Enqueue(Osc.Build("/xremote"));

    private void Enqueue(byte[] data) => _txQueue.Add(data);

    private void TxLoop()
    {
        while (_running)
        {
            byte[]? data = null;
            try
            {
                if (!_txQueue.TryTake(out data, 50)) continue;
            }
            catch (InvalidOperationException) { break; }

            try
            {
                var udp = _udp;
                var target = _target;
                if (udp != null && target != null)
                {
                    udp.Send(data, data.Length, target);
                    Interlocked.Increment(ref TxCount);
                }
            }
            catch (Exception ex)
            {
                Log?.Info("OSC отправка: " + ex.Message);
            }
            // ограничение скорости: не чаще одного пакета в 2 мс
            Thread.Sleep(2);
        }
    }

    private void RxLoop()
    {
        while (_running)
        {
            var udp = _udp;
            if (udp == null) break;
            try
            {
                IPEndPoint remote = new(IPAddress.Any, 0);
                byte[] data = udp.Receive(ref remote);
                _lastRxUtc = DateTime.UtcNow;
                Interlocked.Increment(ref RxCount);

                foreach (var (address, args) in Osc.Parse(data))
                {
                    if (args.Length == 0) continue;
                    switch (args[0])
                    {
                        case float f:
                            ValueReceived?.Invoke(address, f);
                            break;
                        case int i:
                            ValueReceived?.Invoke(address, i);
                            break;
                        case double d:
                            ValueReceived?.Invoke(address, d);
                            break;
                        case string s:
                            Log?.Osc($"строка {address} = {s}");
                            break;
                    }
                }
            }
            catch (SocketException) { /* таймаут приёма — норма */ }
            catch (ObjectDisposedException) { break; }
            catch (Exception ex)
            {
                if (_running) Log?.Info("OSC приём: " + ex.Message);
            }
        }
    }

    private void TickLoop()
    {
        while (_running)
        {
            Thread.Sleep(250);
            var now = DateTime.UtcNow;

            if (now - _lastKeepAliveUtc > KeepAlivePeriod)
            {
                _lastKeepAliveUtc = now;
                Subscribe();
            }

            // Резервный опрос идёт всегда: если пульт рассылает изменения сам —
            // ответы на запросы просто дублируют их, зато при отсутствии рассылки
            // обратная связь всё равно приходит не позже чем через 200 мс.
            if (now - _lastPollUtc > PollPeriod)
            {
                _lastPollUtc = now;
                try { PollSuggested?.Invoke(); } catch { /* ignore */ }
            }
        }
    }

    public void Dispose() => Stop();
}
