// app.h — общие объявления моста X-Touch Mini <-> X-AIR18 (Win32 + C++)
#pragma once

#define WIN32_LEAN_AND_MEAN
#define _WINSOCK_DEPRECATED_NO_WARNINGS

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <commctrl.h>
#include <shellapi.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <map>
#include <deque>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

// ------------------------------------------------------------------ журнал
// Режим разработчика включается сборкой: /DDIAG. В релизе его нет.
struct Logger
{
    void Init(const std::wstring& baseDir);
    void Shutdown();

    void Info(const std::string& text);
    void Diag(const std::string& text);
    void Midi(const std::string& text);
    void Osc(const std::string& text);

    bool DiagEnabled = false;
    std::wstring Folder;

private:
    void Write(const char* kind, const char* level, const std::string& text, bool needDiag);
    FILE* Open(const char* kind);

    std::mutex _mtx;
    std::string _stamp;
    FILE* _app = nullptr;
    FILE* _midi = nullptr;
    FILE* _osc = nullptr;
};

extern Logger g_log;

// --------------------------------------------------------------------- OSC
struct OscArg
{
    enum Type { INT, FLOAT, STRING } type = INT;
    int i = 0;
    float f = 0;
    std::string s;
};

namespace osc
{
    std::vector<char> Build(const std::string& address, const std::vector<OscArg>& args);
    std::vector<char> BuildQuery(const std::string& address);
    bool Parse(const char* data, int len, std::string& address, std::vector<OscArg>& args);
}

// -------------------------------------------------------------------- MIDI
struct MidiInput
{
    bool Open(unsigned deviceIndex);
    void Close();
    // вызывается из потока winmm
    void (*OnMessage)(int status, int d1, int d2) = nullptr;

private:
    HMIDIIN _handle = nullptr;
};

struct MidiOutput
{
    bool Open(unsigned deviceIndex);
    void Close();
    void Send(int status, int d1, int d2);

private:
    HMIDIOUT _handle = nullptr;
};

struct MidiDevice
{
    unsigned index = 0;
    std::wstring name;
};

std::vector<MidiDevice> MidiInputs();
std::vector<MidiDevice> MidiOutputs();

// ------------------------------------------------------------------ пульт
class MixerClient
{
public:
    ~MixerClient();

    bool Start(const std::string& ip);
    void Stop();

    void Query(const std::string& path);
    void Set(const std::string& path, double value);
    void SetInt(const std::string& path, int value);
    void Subscribe();

    long RxCount = 0;
    long TxCount = 0;
    ULONGLONG LastRx = 0;

    // приём значения от пульта (вызывается из потока приёма)
    void (*OnValue)(const std::string& path, double value) = nullptr;
    // «пора опросить» — раз в 200 мс
    void (*OnPoll)(void) = nullptr;

private:
    void TxLoop();
    void RxLoop();
    void TickLoop();
    void Enqueue(std::vector<char>&& packet, bool isQuery);
    bool SendRaw(const std::vector<char>& data);

    SOCKET _sock = INVALID_SOCKET;
    sockaddr_in _target = {};
    std::atomic<bool> _running{ false };
    std::thread _tx, _rx, _tick;

    std::mutex _qmtx;
    std::condition_variable _cv;
    // пакеты хранятся по пути: новое значение вытесняет старое,
    // поэтому быстрый поворот энкодера не копит очередь устаревших значений.
    // _order задаёт порядок отправки (FIFO), иначе пути в конце алфавита
    // (например /headamp/...) могли «голодать» под потоком /ch/...
    std::map<std::string, std::vector<char>> _pending;
    std::deque<std::string> _order;

    ULONGLONG _lastKeepAlive = 0;
    ULONGLONG _lastPoll = 0;
};

// ------------------------------------------------------------------ логика
class Bridge
{
public:
    Bridge(MixerClient& mixer) : _mixer(mixer) {}

    void OnMidi(int status, int d1, int d2);
    void OnOscValue(const std::string& path, double value);

    // шаг энкодера: stepDb дБ на щелчок, unitsPerDetent — сколько единиц CC
    // контроллер присылает за один щелчок
    static void SetEncoderStep(double stepDb, double unitsPerDetent);

    // параметры режима gain (нажатие на энкодер)
    static void SetGainParams(double stepDb, double timeoutSec, double minDb, double maxDb);

    /// Периодическая работа: выход из режима gain по таймауту и мигание колец.
    void Tick();

    void RequestInitialSync();
    void PollVisible();
    void RenderAll();
    // перерисовать только светодиоды кнопок обоих слоёв
    void RepaintButtons();
    void RepaintMode();
    void RepaintMutes();

    void (*OnMidiOut)(int status, int d1, int d2) = nullptr;
    void (*OnStateChanged)(void) = nullptr;

    const char* ModeName() const;
    const char* LayerName() const;

private:
    std::string ParamPath(int layer, int idx);
    void HandleEncoder(int layer, int idx, int raw);
    void ToggleMute(int layer, int idx);
    void SetModeByButton(int buttonIndex);
    void SetLayer(int layer);

    void EnterGain(int layer, int idx);
    void ExitGain(int layer, int idx);
    bool InGain(int layer, int idx);
    static std::string GainPath(int ch);
    static std::string PhantomPath(int ch);
    void GainRange(int ch, double& lo, double& hi);
    int RingValue(int layer, int idx);
    void StartBlink(int key);
    void ReassertButtonLed(int note);
    void RenderRing(int layer, int idx);
    void RenderMuteButton(int layer, int idx);
    void RenderModeButtons();
    bool IsMuted(int layer, int idx);

    static int Channel(int layer, int idx) { return layer * 8 + idx + 1; }
    static double PosToDb(double pos);
    static double DbToPos(double db);

    MixerClient& _mixer;
    std::mutex _mtx;

    std::map<std::string, double> _values;
    std::map<int, int> _devPos;                  // ключ = layer*8 + idx
    std::map<std::string, ULONGLONG> _recent;    // защита от эха опроса
    std::map<int, ULONGLONG> _gainUntil;         // ключ -> до какого времени gain
    struct BlinkState { ULONGLONG next = 0; int remaining = 0; };
    std::map<int, BlinkState> _blink;            // мигание колец при смене режима

    int _layer = 0;
    int _mode = 0;                               // 0 = Main, 1..6 = Bus, 7 = Aux+FX
    int _midiChannel = -1;                       // -1 = ещё не знаем, берём из входящих
};

// --------------------------------------------------------------- настройки
struct Config
{
    std::string mixerIp = "192.168.1.50";
    std::wstring midiDevice;
    double stepDb = 0.5;
    double unitsPerDetent = 4.0;
    double gainStepDb = 0.5;
    double gainTimeoutSec = 4.0;
    double gainMinDb = -12.0;
    double gainMaxDb = 60.0;
    void Load(const std::wstring& path);
    void Save(const std::wstring& path) const;
};

std::string ToUtf8(const std::wstring& text);
std::wstring FromUtf8(const std::string& text);
