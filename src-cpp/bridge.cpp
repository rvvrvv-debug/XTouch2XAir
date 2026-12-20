// bridge.cpp — логика соответствия X-Touch Mini и X-AIR18
#include "app.h"

#include <algorithm>
#include <cmath>

namespace
{
    const double kStepDb = 0.5;
    const int kModeMain = 0;
    const int kModeAuxFx = 7;

    std::string ChPath(int ch, const char* tail)
    {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "/ch/%02d/%s", ch, tail);
        return buf;
    }

    std::string ChFader(int ch) { return ChPath(ch, "mix/fader"); }
    std::string ChOn(int ch) { return ChPath(ch, "mix/on"); }

    std::string ChSend(int ch, int bus)
    {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "/ch/%02d/mix/%02d/level", ch, bus);
        return buf;
    }

    const char* kAuxFader = "/rtn/aux/mix/fader";
    [[maybe_unused]] const char* kAuxOn = "/rtn/aux/mix/on";   // понадобится для mute возвратов

    std::string FxFader(int i) { char b[32]; std::snprintf(b, sizeof(b), "/rtn/%d/mix/fader", i); return b; }
    [[maybe_unused]] std::string FxOn(int i) { char b[32]; std::snprintf(b, sizeof(b), "/rtn/%d/mix/on", i); return b; }
}

std::string Bridge::GainPath(int ch)
{
    char b[40];
    std::snprintf(b, sizeof(b), "/headamp/%02d/gain", ch);
    return b;
}

std::string Bridge::PhantomPath(int ch)
{
    char b[40];
    std::snprintf(b, sizeof(b), "/headamp/%02d/phantom", ch);
    return b;
}

// Кривая фейдера X-AIR/X32: 0 = -бесконечность, 1.0 = +10 дБ, 0.75 = 0 дБ.
// Ниже -30 дБ шаг становится круче (по 10 дБ на ступень), как у пульта.
double Bridge::PosToDb(double pos)
{
    if (pos >= 0.5)    return 40.0 * pos - 30.0;
    if (pos >= 0.25)   return 80.0 * pos - 50.0;
    if (pos >= 0.125)  return 160.0 * pos - 70.0;
    if (pos >= 0.0625) return 320.0 * pos - 90.0;
    if (pos > 0.0)     return 640.0 * pos - 110.0;
    return -200.0;                              // -бесконечность
}

double Bridge::DbToPos(double db)
{
    if (db < -110.0) return 0.0;
    if (db < -70.0)  return (db + 110.0) / 640.0;
    if (db < -50.0)  return (db + 90.0) / 320.0;
    if (db < -30.0)  return (db + 70.0) / 160.0;
    if (db < -10.0)  return (db + 50.0) / 80.0;
    return (db + 30.0) / 40.0;
}

const char* Bridge::ModeName() const
{
    if (_mode == kModeMain) return "Main LR";
    if (_mode == kModeAuxFx) return "Aux + FX";
    static char buf[16];
    std::snprintf(buf, sizeof(buf), "Bus %d", _mode);
    return buf;
}

const char* Bridge::LayerName() const
{
    return _layer == 0 ? "A (CH 01-08)" : "B (CH 09-16)";
}

std::string Bridge::ParamPath(int layer, int idx)
{
    int ch = Channel(layer, idx);
    if (_mode == kModeMain) return ChFader(ch);
    if (_mode >= 1 && _mode <= 6) return ChSend(ch, _mode);
    if (idx == 0) return kAuxFader;
    if (idx >= 1 && idx <= 4) return FxFader(idx);
    return {};                                  // энкодеры 6..8 в этом режиме свободны
}

void Bridge::OnMidi(int status, int d1, int d2)
{
    int type = status & 0xF0;
    int incomingChannel = status & 0x0F;

    // Контроллер может быть настроен на любой MIDI-канал (у нас — 11-й).
    // LED-команды он принимает только на своём канале, поэтому канал берём
    // из входящих сообщений.
    if (incomingChannel != _midiChannel)
    {
        _midiChannel = incomingChannel;
        char msg[64];
        std::snprintf(msg, sizeof(msg), "канал MIDI: %d (взят с контроллера)", _midiChannel + 1);
        g_log.Info(msg);
        RenderAll();
    }

    char buf[96];
    std::snprintf(buf, sizeof(buf), "in  %02X ch%d d1=%d d2=%d", status & 0xF0, status & 0x0F, d1, d2);
    g_log.Midi(buf);

    if (type == 0xB0)                           // CC: энкодеры
    {
        if (d1 >= 1 && d1 <= 8) { SetLayer(0); HandleEncoder(0, d1 - 1, d2); }
        else if (d1 >= 11 && d1 <= 18) { SetLayer(1); HandleEncoder(1, d1 - 11, d2); }
        // CC 9 / CC 10 — фейдер, игнорируем
        return;
    }

    if (type == 0x80 || (type == 0x90 && d2 == 0))   // отпускание: контроллер гасит LED сам
    {
        ReassertButtonLed(d1);
        return;
    }

    if (type == 0x90 && d2 > 0)                 // Note On: кнопки
    {
        if (d1 >= 8 && d1 <= 15) { SetLayer(0); SetModeByButton(d1 - 8); }
        else if (d1 >= 32 && d1 <= 39) { SetLayer(1); SetModeByButton(d1 - 32); }
        else if (d1 >= 16 && d1 <= 23) { SetLayer(0); ToggleMute(0, d1 - 16); }
        else if (d1 >= 40 && d1 <= 47) { SetLayer(1); ToggleMute(1, d1 - 40); }
        else if (d1 <= 7) { SetLayer(0); EnterGain(0, d1); }
        else if (d1 >= 24 && d1 <= 31) { SetLayer(1); EnterGain(1, d1 - 24); }
    }
}

// Контроллер при отпускании кнопки сам выключает её подсветку, затирая наше
// состояние. Поэтому после отпускания отправляем LED заново.
void Bridge::ReassertButtonLed(int note)
{
    if (note >= 8 && note <= 15) { RenderModeButtons(); return; }        // верхние, слой A
    if (note >= 32 && note <= 39) { RenderModeButtons(); return; }       // верхние, слой B
    if (note >= 16 && note <= 23) { RenderMuteButton(0, note - 16); return; }
    if (note >= 40 && note <= 47) { RenderMuteButton(1, note - 40); return; }
}

void Bridge::SetLayer(int layer)
{
    if (_layer == layer) return;
    _layer = layer;
    char buf[48];
    std::snprintf(buf, sizeof(buf), "слой -> %s", LayerName());
    g_log.Info(buf);

    // Контроллер при переключении слоя гасит светодиоды — возвращаем состояние.
    RenderAll();
    if (OnStateChanged) OnStateChanged();
}

void Bridge::SetModeByButton(int buttonIndex)
{
    int newMode = buttonIndex == 7 ? kModeMain : (buttonIndex == 6 ? kModeAuxFx : buttonIndex + 1);
    if (newMode == _mode) return;               // повторное нажатие ничего не меняет

    _mode = newMode;
    g_log.Info(std::string("режим: ") + ModeName());
    RenderAll();
    if (OnStateChanged) OnStateChanged();
}

// Один физический щелчок энкодера = несколько единиц CC (обычно 3-4),
// поэтому шаг считается на единицу, а не на щелчок.
static double g_stepDb = 0.5;
static double g_unitsPerDetent = 4.0;

static double g_gainStepDb = 0.5;
static double g_gainTimeout = 4.0;      // секунд до возврата в фейдер
static double g_gainMin = -12.0;        // mic (+48 В)
static double g_gainMax = 60.0;
static double g_gainLineMin = -18.0;    // line
static double g_gainLineMax = 18.0;
static const ULONGLONG g_blinkPeriodMs = 80;

void Bridge::SetGainParams(double stepDb, double timeoutSec, double minDb, double maxDb)
{
    g_gainStepDb = stepDb > 0 ? stepDb : 0.5;
    g_gainTimeout = timeoutSec >= 1 ? timeoutSec : 4.0;
    g_gainMin = minDb;
    g_gainMax = maxDb > minDb ? maxDb : minDb + 1;
    g_gainLineMin = -18.0;
    g_gainLineMax = 18.0;
}

void Bridge::SetEncoderStep(double stepDb, double unitsPerDetent)
{
    g_stepDb = stepDb > 0 ? stepDb : 0.5;
    g_unitsPerDetent = unitsPerDetent >= 1 ? unitsPerDetent : 4.0;
}

void Bridge::HandleEncoder(int layer, int idx, int raw)
{
    int key = layer * 8 + idx;
    {
        std::lock_guard<std::mutex> lock(_mtx);
        auto it = _devPos.find(key);
        if (it == _devPos.end())
        {
            _devPos[key] = raw;                 // первое касание: только запоминаем
            return;
        }

        int delta = raw - it->second;
        it->second = raw;
        if (delta == 0)
        {
            // Энкодер упирается в край и шлёт ТО ЖЕ значение на каждый щелчок.
            // При mute кольцо стоит в 0, поэтому вращение вниз выглядит как
            // серия нулей — считаем её шагом вниз. Стоит на 127 — шаг вверх.
            if (raw == 0) delta = -1;
            else if (raw == 127) delta = +1;
            else return;
        }
        if (delta > 64) delta -= 128;
        if (delta < -64) delta += 128;
        if (delta == 0) return;

        bool inGain = InGain(layer, idx);
        std::string path = inGain ? GainPath(Channel(layer, idx)) : ParamPath(layer, idx);
        if (path.empty()) return;

        auto value = _values.find(path);
        if (value == _values.end())
        {
            _mixer.Query(path);                 // значение не читали — сначала спросим
            return;
        }

        if (inGain)
        {
            double perUnit = g_gainStepDb / g_unitsPerDetent;
            double lo, hi;
            GainRange(Channel(layer, idx), lo, hi);
            double gainDb = lo + value->second * (hi - lo) + delta * perUnit;
            gainDb = std::clamp(gainDb, lo, hi);
            double norm = (gainDb - lo) / (hi - lo);
            value->second = norm;
            _recent[path] = GetTickCount64();
            _gainUntil[key] = GetTickCount64() + static_cast<ULONGLONG>(g_gainTimeout * 1000);

            char gbuf[128];
            std::snprintf(gbuf, sizeof(gbuf), "gain %s #%d: дельта %+d -> %.1f дБ (%.3f)",
                          LayerName(), idx + 1, delta, gainDb, norm);
            g_log.Diag(gbuf);
            _mixer.Set(path, norm);
        }
        else
        {
            double perUnit = g_stepDb / g_unitsPerDetent;
            // Сначала зажимаем ТЕКУЩЕЕ значение в рабочий диапазон: позиция 0 — это
            // «-бесконечность» (-200), и прибавлять к ней дБ бессмысленно — посыл
            // с нуля никогда не поднялся бы.
            double db = std::clamp(PosToDb(value->second), -110.0, 10.0) + delta * perUnit;
            db = std::clamp(db, -110.0, 10.0);
            double newPos = std::clamp(DbToPos(db), 0.0, 1.0);
            value->second = newPos;
            _recent[path] = GetTickCount64();

            char buf[128];
            std::snprintf(buf, sizeof(buf), "энкодер %s #%d: дельта %+d -> %.1f дБ (%s)",
                          LayerName(), idx + 1, delta, db, path.c_str());
            g_log.Diag(buf);
            _mixer.Set(path, newPos);
        }
    }
    RenderRing(layer, idx);
}

// ---------------------------------------------------------------- режим gain
// Внутренние проверки вызываются под _mtx, собственных блокировок не делают.
bool Bridge::InGain(int layer, int idx)
{
    auto it = _gainUntil.find(layer * 8 + idx);
    return it != _gainUntil.end() && GetTickCount64() < it->second;
}

void Bridge::StartBlink(int key)
{
    BlinkState st;
    st.next = GetTickCount64();
    st.remaining = 6;                            // три вспышки (гас/показал)
    _blink[key] = st;
}

void Bridge::EnterGain(int layer, int idx)
{
    int key = layer * 8 + idx;
    bool wasInGain;
    {
        std::lock_guard<std::mutex> lock(_mtx);
        wasInGain = InGain(layer, idx);
        _gainUntil[key] = GetTickCount64() + static_cast<ULONGLONG>(g_gainTimeout * 1000);
        if (!wasInGain)
        {
            StartBlink(key);
            std::string gp = GainPath(Channel(layer, idx));
            if (_values.find(gp) == _values.end()) _mixer.Query(gp);
        }
    }
    if (!wasInGain)
    {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "gain-режим: %s #%d", LayerName(), idx + 1);
        g_log.Info(buf);
    }
    RenderRing(layer, idx);
}

void Bridge::ExitGain(int layer, int idx)
{
    int key = layer * 8 + idx;
    {
        std::lock_guard<std::mutex> lock(_mtx);
        if (_gainUntil.erase(key) == 0) return;
        StartBlink(key);
    }
    RenderRing(layer, idx);
}

// Значение для кольца: -1 = не знаем (не трогаем), иначе 0..127.
// Вызывается под _mtx.
// Диапазон gain канала: mic (48 В включён) -12..+60, line -18..+18.
// Вызывается под _mtx.
void Bridge::GainRange(int ch, double& lo, double& hi)
{
    (void)ch;
    lo = g_gainMin;      // -12 дБ
    hi = g_gainMax;      // +60 дБ
}

int Bridge::RingValue(int layer, int idx)
{
    if (InGain(layer, idx))
    {
        auto g = _values.find(GainPath(Channel(layer, idx)));
        if (g == _values.end()) return -1;
        // /headamp/NN/gain приходит нормированным 0..1 (линейно -12..+60 дБ)
        return static_cast<int>(std::lround(std::clamp(g->second, 0.0, 1.0) * 127.0));
    }

    std::string path = ParamPath(layer, idx);
    if (path.empty()) return 0;                  // Aux+FX: энкодеры 6..8 погашены

    auto it = _values.find(path);
    if (it == _values.end()) return -1;

    bool muted = _mode != kModeAuxFx && IsMuted(layer, idx);
    if (muted) return 0;
    return static_cast<int>(std::lround(std::clamp(it->second, 0.0, 1.0) * 127.0));
}

// Периодическая работа: таймауты gain и мигание колец.
void Bridge::Tick()
{
    ULONGLONG now = GetTickCount64();
    std::vector<int> exited;

    {
        std::lock_guard<std::mutex> lock(_mtx);

        for (auto it = _gainUntil.begin(); it != _gainUntil.end();)
        {
            if (now >= it->second) { exited.push_back(it->first); it = _gainUntil.erase(it); }
            else ++it;
        }

        for (auto it = _blink.begin(); it != _blink.end();)
        {
            if (it->second.remaining <= 0) { it = _blink.erase(it); continue; }
            if (now < it->second.next) { ++it; continue; }

            int key = it->first;
            int layer = key / 8, idx = key % 8;
            int cc = layer == 0 ? 1 + idx : 11 + idx;

            int value = (it->second.remaining % 2 == 0) ? 0 : RingValue(layer, idx);
            if (value < 0) value = 0;

            _devPos[key] = value;
            if (OnMidiOut) OnMidiOut(0xB0 | (_midiChannel < 0 ? 0 : _midiChannel), cc, value);

            it->second.remaining--;
            it->second.next = now + g_blinkPeriodMs;
            ++it;
        }
    }

    for (int key : exited)
    {
        {
            std::lock_guard<std::mutex> lock(_mtx);
            StartBlink(key);
        }
        int layer = key / 8, idx = key % 8;
        char buf[64];
        std::snprintf(buf, sizeof(buf), "gain-режим завершён: %s #%d", LayerName(), idx + 1);
        g_log.Diag(buf);
        RenderRing(layer, idx);
    }
}

void Bridge::ToggleMute(int layer, int idx)
{
    int ch = Channel(layer, idx);
    std::string onPath = ChOn(ch);
    bool send = false;
    int newOn = 0;

    {
        std::lock_guard<std::mutex> lock(_mtx);
        auto it = _values.find(onPath);
        if (it == _values.end())
        {
            _mixer.Query(onPath);               // состояние неизвестно — сначала спросим
            return;
        }
        newOn = it->second > 0.5 ? 0 : 1;
        it->second = newOn;
        _recent[onPath] = GetTickCount64();
        send = true;
    }

    if (send)
    {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "mute CH%02d -> %s", ch, newOn == 0 ? "MUTE" : "ON");
        g_log.Diag(buf);
        _mixer.SetInt(onPath, newOn);
    }

    RenderMuteButton(layer, idx);
    RenderRing(layer, idx);
}

void Bridge::OnOscValue(const std::string& path, double value)
{
    bool known = false;
    double previous = 0;

    {
        std::lock_guard<std::mutex> lock(_mtx);
        auto it = _values.find(path);
        if (it != _values.end()) { known = true; previous = it->second; }
    }

    if (path.rfind("/ch/", 0) != 0 && path.rfind("/bus/", 0) != 0 &&
        path.rfind("/rtn/", 0) != 0 && path.rfind("/lr/", 0) != 0 &&
        path.rfind("/headamp/", 0) != 0)
    {
        g_log.Info("неизвестный путь от пульта: " + path);
        return;
    }

    if (!known)
    {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "RX %s = %.3f (первое значение)", path.c_str(), value);
        g_log.Osc(buf);
    }
    else if (std::fabs(previous - value) > 0.0005)
    {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "RX %s: %.3f -> %.3f", path.c_str(), previous, value);
        g_log.Osc(buf);
    }

    {
        std::lock_guard<std::mutex> lock(_mtx);
        auto recent = _recent.find(path);
        if (recent != _recent.end() && GetTickCount64() - recent->second < 1000)
            return;                             // эхо нашей же записи — не трогаем кольца
        _values[path] = value;
    }

    // Только при реальном изменении: иначе опрос 5 раз в секунду будет
    // перезаписывать кольца и сбивать счётчики энкодеров.
    if (known && std::fabs(previous - value) <= 0.0005)
        return;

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

void Bridge::RequestInitialSync()
{
    for (int ch = 1; ch <= 16; ch++)
    {
        _mixer.Query(ChFader(ch));
        _mixer.Query(ChOn(ch));
        _mixer.Query(GainPath(ch));
        _mixer.Query(PhantomPath(ch));
        for (int bus = 1; bus <= 6; bus++) _mixer.Query(ChSend(ch, bus));
    }
    _mixer.Query(kAuxFader);
    for (int i = 1; i <= 4; i++) _mixer.Query(FxFader(i));

    g_log.Info("запрошена синхронизация с пульта (чтение)");
}

void Bridge::PollVisible()
{
    for (int idx = 0; idx < 8; idx++)
    {
        int ch = Channel(_layer, idx);
        _mixer.Query(ChFader(ch));
        _mixer.Query(ChOn(ch));
        if (_mode >= 1 && _mode <= 6) _mixer.Query(ChSend(ch, _mode));
        if (InGain(_layer, idx)) { _mixer.Query(GainPath(ch)); _mixer.Query(PhantomPath(ch)); }
    }
    if (_mode == kModeAuxFx)
    {
        _mixer.Query(kAuxFader);
        for (int i = 1; i <= 4; i++) _mixer.Query(FxFader(i));
    }
}

void Bridge::RenderAll()
{
    for (int layer = 0; layer < 2; layer++)
        for (int idx = 0; idx < 8; idx++) RenderRing(layer, idx);

    for (int layer = 0; layer < 2; layer++)
        for (int idx = 0; idx < 8; idx++) RenderMuteButton(layer, idx);

    RenderModeButtons();
}

// Контроллер не сообщает о переключении слоя, поэтому LEDs кнопок
// перерисовываем периодически — иначе после переключения горит «старый» режим.
void Bridge::RepaintButtons()
{
    RenderModeButtons();
    RepaintMutes();
}

// Только индикация режима — два коротких сообщения, можно обновлять часто.
void Bridge::RepaintMode() { RenderModeButtons(); }

// Светодиоды mute — их 32, обновляем реже.
void Bridge::RepaintMutes()
{
    for (int layer = 0; layer < 2; layer++)
        for (int idx = 0; idx < 8; idx++)
            RenderMuteButton(layer, idx);
}

void Bridge::RenderRing(int layer, int idx)
{
    int cc = layer == 0 ? 1 + idx : 11 + idx;
    int value;

    {
        std::lock_guard<std::mutex> lock(_mtx);
        value = RingValue(layer, idx);
        if (value < 0) return;                   // значение неизвестно — не трогаем
        _devPos[layer * 8 + idx] = value;        // контроллер запомнит это как положение
    }

    if (OnMidiOut) OnMidiOut(0xB0 | (_midiChannel < 0 ? 0 : _midiChannel), cc, value);
}

void Bridge::RenderMuteButton(int layer, int idx)
{
    int note = layer == 0 ? 16 + idx : 40 + idx;
    bool muted;
    {
        std::lock_guard<std::mutex> lock(_mtx);
        muted = IsMuted(layer, idx);
    }
    if (OnMidiOut) OnMidiOut(0x90 | (_midiChannel < 0 ? 0 : _midiChannel), note, muted ? 127 : 0);
}

void Bridge::RenderModeButtons()
{
    int active = _mode == kModeMain ? 7 : (_mode == kModeAuxFx ? 6 : _mode - 1);
    for (int b = 0; b < 8; b++)
    {
        int velocity = (b == active) ? 127 : 0;
        int ch = _midiChannel < 0 ? 0 : _midiChannel;
        if (OnMidiOut) OnMidiOut(0x90 | ch, 8 + b, velocity);
        if (OnMidiOut) OnMidiOut(0x90 | ch, 32 + b, velocity);
    }
}

bool Bridge::IsMuted(int layer, int idx)
{
    std::string onPath = ChOn(Channel(layer, idx));
    auto it = _values.find(onPath);
    return it != _values.end() && it->second < 0.5;
}
