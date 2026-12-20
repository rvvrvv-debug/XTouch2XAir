// midi.cpp — доступ к MIDI через winmm (как и Windows работает с X-Touch Mini)
#include "app.h"

#include <algorithm>

namespace
{
    const int kMaxName = 64;

    std::wstring WideName(const wchar_t* text)
    {
        if (!text) return L"";
        std::wstring s(text);
        // в MIDIINCAPS имя может быть обрезано, но не мусором
        return s;
    }
}

std::vector<MidiDevice> MidiInputs()
{
    std::vector<MidiDevice> list;
    UINT count = midiInGetNumDevs();
    for (UINT i = 0; i < count; i++)
    {
        MIDIINCAPSW caps = {};
        if (midiInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
        {
            MidiDevice d;
            d.index = i;
            d.name = WideName(caps.szPname);
            list.push_back(d);
        }
    }
    return list;
}

std::vector<MidiDevice> MidiOutputs()
{
    std::vector<MidiDevice> list;
    UINT count = midiOutGetNumDevs();
    for (UINT i = 0; i < count; i++)
    {
        MIDIOUTCAPSW caps = {};
        if (midiOutGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR)
        {
            MidiDevice d;
            d.index = i;
            d.name = WideName(caps.szPname);
            list.push_back(d);
        }
    }
    return list;
}

// X-Touch Mini объявляет вход и выход отдельными устройствами, поэтому
// выход ищем по имени, а не по индексу входа.
unsigned FindOutputIndex(const std::wstring& inputName)
{
    auto outs = MidiOutputs();
    for (const auto& d : outs)
        if (d.name.find(L"X-TOUCH") != std::wstring::npos) return d.index;

    for (const auto& d : outs)
        if (d.name.size() && inputName.find(d.name.substr(0, std::min<size_t>(6, d.name.size()))) != std::wstring::npos)
            return d.index;

    return outs.empty() ? 0 : outs[0].index;
}

// ---------------------------------------------------------------- ввод MIDI
namespace
{
    MidiInput* g_activeInput = nullptr;

    void CALLBACK MidiInCallback(HMIDIIN, UINT msg, DWORD_PTR, DWORD_PTR param1, DWORD_PTR)
    {
        if (msg != MIM_DATA) return;
        int packed = static_cast<int>(param1);
        int status = packed & 0xFF;
        int d1 = (packed >> 8) & 0xFF;
        int d2 = (packed >> 16) & 0xFF;
        if (g_activeInput && g_activeInput->OnMessage) g_activeInput->OnMessage(status, d1, d2);
    }
}

bool MidiInput::Open(unsigned deviceIndex)
{
    g_activeInput = this;
    MMRESULT rc = midiInOpen(&_handle, deviceIndex, reinterpret_cast<DWORD_PTR>(MidiInCallback),
                             0, CALLBACK_FUNCTION);
    if (rc != MMSYSERR_NOERROR) { _handle = nullptr; return false; }
    midiInStart(_handle);
    return true;
}

void MidiInput::Close()
{
    if (!_handle) return;
    midiInStop(_handle);
    midiInReset(_handle);
    midiInClose(_handle);
    _handle = nullptr;
    if (g_activeInput == this) g_activeInput = nullptr;
}

// --------------------------------------------------------------- вывод MIDI
bool MidiOutput::Open(unsigned deviceIndex)
{
    MMRESULT rc = midiOutOpen(&_handle, deviceIndex, 0, 0, CALLBACK_NULL);
    if (rc != MMSYSERR_NOERROR) { _handle = nullptr; return false; }
    return true;
}

void MidiOutput::Close()
{
    if (!_handle) return;
    midiOutReset(_handle);
    midiOutClose(_handle);
    _handle = nullptr;
}

void MidiOutput::Send(int status, int d1, int d2)
{
    if (!_handle) return;
    DWORD msg = static_cast<DWORD>((status & 0xFF) | ((d1 & 0xFF) << 8) | ((d2 & 0xFF) << 16));
    midiOutShortMsg(_handle, msg);
}
