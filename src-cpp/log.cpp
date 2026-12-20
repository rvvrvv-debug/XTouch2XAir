// log.cpp — журналы приложения. Раскладка: logs\app|midi|osc-ГГГГММДД.log
#include "app.h"

#include <cstring>
#include <share.h>

#include <filesystem>
#include <cstdarg>

Logger g_log;

namespace
{
    std::string Timestamp()
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%03d",
                      st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        return buf;
    }

    std::wstring Today()
    {
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t buf[16];
        std::swprintf(buf, 16, L"%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
        return buf;
    }

    const long kMaxSize = 4 * 1000 * 1000;
}

void Logger::Init(const std::wstring& baseDir)
{
    Folder = baseDir + L"\\logs";
    std::filesystem::create_directories(Folder);

    SYSTEMTIME st;
    GetLocalTime(&st);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d", st.wYear, st.wMonth, st.wDay);
    _stamp = buf;
}

void Logger::Shutdown()
{
    std::lock_guard<std::mutex> lock(_mtx);
    if (_app) { std::fclose(_app); _app = nullptr; }
    if (_midi) { std::fclose(_midi); _midi = nullptr; }
    if (_osc) { std::fclose(_osc); _osc = nullptr; }
}

FILE* Logger::Open(const char* kind)
{
    std::wstring name = Folder + L"\\" + FromUtf8(kind) + L"-" + Today() + L".log";

    // ротация по размеру
    FILE* probe = nullptr;
    if (_wfopen_s(&probe, name.c_str(), L"rb") == 0 && probe)
    {
        std::fseek(probe, 0, SEEK_END);
        long size = std::ftell(probe);
        std::fclose(probe);
        if (size > kMaxSize)
        {
            std::wstring backup = Folder + L"\\" + FromUtf8(kind) + L"-" + Today() + L".1.log";
            DeleteFileW(backup.c_str());
            MoveFileW(name.c_str(), backup.c_str());
        }
    }

    // _SH_DENYWR: файл можно читать, пока приложение пишет (иначе не открыть
    // журнал блокнотом и не разобрать лог на ходу)
    FILE* f = _wfsopen(name.c_str(), L"ab", _SH_DENYWR);
    return f;
}

void Logger::Write(const char* kind, const char* level, const std::string& text, bool needDiag)
{
    if (needDiag && !DiagEnabled) return;

    std::lock_guard<std::mutex> lock(_mtx);

    FILE** slot = nullptr;
    if (std::strcmp(kind, "app") == 0) slot = &_app;
    else if (std::strcmp(kind, "midi") == 0) slot = &_midi;
    else if (std::strcmp(kind, "osc") == 0) slot = &_osc;
    if (!slot) return;

    if (!*slot) *slot = Open(kind);
    if (!*slot) return;

    std::string line = Timestamp() + "  " + level + "  " + text + "\r\n";
    std::fwrite(line.data(), 1, line.size(), *slot);
    std::fflush(*slot);
}

void Logger::Info(const std::string& text) { Write("app", "INFO", text, false); }
void Logger::Diag(const std::string& text) { Write("app", "DIAG", text, true); }
void Logger::Midi(const std::string& text) { Write("midi", "MIDI", text, true); }
void Logger::Osc(const std::string& text) { Write("osc", "OSC ", text, true); }

std::string ToUtf8(const std::wstring& text)
{
    if (text.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(need > 0 ? need - 1 : 0, '\0');
    if (need > 1) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, out.data(), need, nullptr, nullptr);
    return out;
}

std::wstring FromUtf8(const std::string& text)
{
    if (text.empty()) return {};
    int need = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring out(need > 0 ? need - 1 : 0, L'\0');
    if (need > 1) MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), need);
    return out;
}
