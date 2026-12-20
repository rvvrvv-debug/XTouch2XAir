// config.cpp — настройки в config.ini рядом с exe
#include "app.h"

void Config::Load(const std::wstring& path)
{
    wchar_t buf[512] = {};

    GetPrivateProfileStringW(L"bridge", L"ip", L"192.168.1.50", buf, 512, path.c_str());
    mixerIp = ToUtf8(buf);

    GetPrivateProfileStringW(L"bridge", L"midi", L"", buf, 512, path.c_str());
    midiDevice = buf;

    GetPrivateProfileStringW(L"bridge", L"step_db", L"0.5", buf, 512, path.c_str());
    stepDb = _wtof(buf);
    if (stepDb <= 0) stepDb = 0.5;

    GetPrivateProfileStringW(L"bridge", L"gain_step_db", L"0.5", buf, 512, path.c_str());
    gainStepDb = _wtof(buf);
    if (gainStepDb <= 0) gainStepDb = 0.5;

    GetPrivateProfileStringW(L"bridge", L"gain_timeout_s", L"4", buf, 512, path.c_str());
    gainTimeoutSec = _wtof(buf);
    if (gainTimeoutSec < 1) gainTimeoutSec = 4.0;

    GetPrivateProfileStringW(L"bridge", L"gain_min_db", L"-12", buf, 512, path.c_str());
    gainMinDb = _wtof(buf);

    GetPrivateProfileStringW(L"bridge", L"gain_max_db", L"60", buf, 512, path.c_str());
    gainMaxDb = _wtof(buf);
    if (gainMaxDb <= gainMinDb) gainMaxDb = gainMinDb + 1;

    GetPrivateProfileStringW(L"bridge", L"units_per_detent", L"4", buf, 512, path.c_str());
    unitsPerDetent = _wtof(buf);
    if (unitsPerDetent < 1) unitsPerDetent = 4.0;
}

void Config::Save(const std::wstring& path) const
{
    WritePrivateProfileStringW(L"bridge", L"ip", FromUtf8(mixerIp).c_str(), path.c_str());
    WritePrivateProfileStringW(L"bridge", L"midi", midiDevice.c_str(), path.c_str());
}
