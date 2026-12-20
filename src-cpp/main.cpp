// main.cpp — окно и связывание частей
#include "app.h"

#include <string>

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "comctl32.lib")

namespace
{
    const wchar_t* kWindowClass = L"XTouch2XAirWindow";
    const wchar_t* kTitle = L"XTouch2XAir — мост X-Touch Mini → X-AIR18";

    enum : int
    {
        IDC_MIDI = 1001,
        IDC_REFRESH,
        IDC_IP,
        IDC_FIND,
        IDC_CONNECT,
        IDC_LAYER,
        IDC_MODE,
        IDC_STATUS,
        IDC_COUNTERS,
        IDC_VERBOSE,
        IDC_OPENLOG,
        IDC_HINT,
        IDC_CLOSE,
        WM_APP_STATE = WM_APP + 1
    };

    HWND g_hwnd = nullptr;
    HWND g_cmbMidi = nullptr;
    HWND g_btnRefresh = nullptr;
    HWND g_editIp = nullptr;
    HWND g_btnFind = nullptr;
    HWND g_btnConnect = nullptr;
    HWND g_lblLayer = nullptr;
    HWND g_lblMode = nullptr;
    HWND g_lblStatus = nullptr;
    HWND g_lblCounters = nullptr;
    HWND g_chkVerbose = nullptr;

    std::vector<MidiDevice> g_inputs;
    MidiInput g_midiIn;
    MidiOutput g_midiOut;
    MixerClient* g_mixer = nullptr;
    Bridge* g_bridge = nullptr;
    Config g_config;
    std::wstring g_baseDir;
    bool g_connected = false;
    bool g_noMidi = false;          // --no-midi: не открывать контроллер
    bool g_autoConnect = false;     // --autoconnect: подключиться при старте

    std::wstring ConfigPath() { return g_baseDir + L"\\config.ini"; }

    bool ClipOk(const std::wstring& text) { return !text.empty(); }

    // ------------------------------------------------------------ вспомогательное
    void SetText(HWND control, const std::wstring& text)
    {
        if (control) SetWindowTextW(control, text.c_str());
    }

    void UpdateLabels()
    {
        if (!g_bridge) return;
        SetText(g_lblLayer, std::wstring(L"Слой: ") + FromUtf8(g_bridge->LayerName()));
        SetText(g_lblMode, std::wstring(L"Режим: ") + FromUtf8(g_bridge->ModeName()));
    }

    void SendMidi(int status, int d1, int d2)
    {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "out %02X ch%d d1=%d d2=%d", status & 0xF0, status & 0x0F, d1, d2);
        g_log.Midi(buf);
        g_midiOut.Send(status, d1, d2);
    }

    void RefreshMidiList()
    {
        SendMessageW(g_cmbMidi, CB_RESETCONTENT, 0, 0);
        g_inputs = MidiInputs();

        int selected = -1;
        for (size_t i = 0; i < g_inputs.size(); i++)
        {
            SendMessageW(g_cmbMidi, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(g_inputs[i].name.c_str()));
            if (g_inputs[i].name.find(L"X-TOUCH") != std::wstring::npos) selected = static_cast<int>(i);
        }
        if (selected < 0 && !g_inputs.empty()) selected = 0;
        if (selected >= 0) SendMessageW(g_cmbMidi, CB_SETCURSEL, selected, 0);
    }

    // Пока подключены, поля ввода и поиск блокируются: адрес пульта менять нельзя.
    void UpdateControlsState()
    {
        BOOL editable = g_connected ? FALSE : TRUE;
        if (g_editIp)     EnableWindow(g_editIp, editable);
        if (g_cmbMidi)    EnableWindow(g_cmbMidi, editable);
        if (g_btnRefresh) EnableWindow(g_btnRefresh, editable);
        if (g_btnFind)    EnableWindow(g_btnFind, editable);
        if (g_btnConnect)
            SetWindowTextW(g_btnConnect, g_connected ? L"Отключить" : L"Подключить");
    }

    void DisconnectMixer();

    void FindMixer()
    {
        SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == INVALID_SOCKET) return;

        BOOL broadcast = TRUE;
        setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast), sizeof(broadcast));
        DWORD timeout = 1200;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

        sockaddr_in dst = {};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(10024);
        dst.sin_addr.s_addr = INADDR_BROADCAST;

        auto packet = osc::BuildQuery("/xinfo");
        sendto(sock, packet.data(), static_cast<int>(packet.size()), 0,
               reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));

        char buffer[512];
        sockaddr_in from = {};
        int fromLen = sizeof(from);
        int received = recvfrom(sock, buffer, sizeof(buffer), 0,
                                reinterpret_cast<sockaddr*>(&from), &fromLen);
        closesocket(sock);

        if (received <= 0)
        {
            SetText(g_lblStatus, L"Статус: пульт не найден (проверьте сеть)");
            g_log.Info("поиск пульта: ответа нет");
            return;
        }

        char ip[64] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        SetWindowTextW(g_editIp, FromUtf8(ip).c_str());

        std::string address;
        std::vector<OscArg> args;
        osc::Parse(buffer, received, address, args);

        std::wstring model = args.size() > 2 && args[2].type == OscArg::STRING
                                 ? FromUtf8(args[2].s) : L"?";
        SetText(g_lblStatus, std::wstring(L"Статус: найден ") + model + L" @ " + FromUtf8(ip));
        g_log.Info(std::string("поиск пульта: найден ") + ip);
    }

    void ConnectMixer()
    {
        if (g_connected) { DisconnectMixer(); return; }

        int index = static_cast<int>(SendMessageW(g_cmbMidi, CB_GETCURSEL, 0, 0));
        if (!g_noMidi && (index < 0 || index >= static_cast<int>(g_inputs.size())))
        {
            SetText(g_lblStatus, L"Статус: MIDI-устройство не найдено — нажмите «Обновить»");
            g_log.Info("MIDI-устройство не выбрано или не найдено");
            return;
        }

        wchar_t ipText[64] = {};
        GetWindowTextW(g_editIp, ipText, 64);
        std::string ip = ToUtf8(ipText);

        unsigned inputIndex = g_inputs.empty() ? 0 : g_inputs[index].index;

        if (g_noMidi)
        {
            g_log.Info("режим без MIDI: контроллер не открывается");
        }
        else if (!g_midiIn.Open(inputIndex))
        {
            SetText(g_lblStatus, L"Статус: MIDI-порт занят другой программой");
            g_log.Info("не удалось открыть MIDI-вход (порт занят)");
            return;
        }

        unsigned outIndex = 0;
        {
            auto outputs = MidiOutputs();
            for (const auto& d : outputs)
                if (d.name.find(L"X-TOUCH") != std::wstring::npos) { outIndex = d.index; break; }
        }
        if (!g_noMidi && !g_midiOut.Open(outIndex))
        {
            g_midiIn.Close();
            SetText(g_lblStatus, L"Статус: не удалось открыть MIDI-выход");
            g_log.Info("не удалось открыть MIDI-выход");
            return;
        }

        g_mixer = new MixerClient();
        if (!g_mixer->Start(ip))
        {
            delete g_mixer; g_mixer = nullptr;
            g_midiOut.Close(); g_midiIn.Close();
            SetText(g_lblStatus, L"Статус: не удалось открыть сокет");
            g_log.Info("не удалось открыть сетевой сокет");
            return;
        }

        Bridge::SetEncoderStep(g_config.stepDb, g_config.unitsPerDetent);
        Bridge::SetGainParams(g_config.gainStepDb, g_config.gainTimeoutSec,
                              g_config.gainMinDb, g_config.gainMaxDb);
        g_bridge = new Bridge(*g_mixer);
        g_bridge->OnMidiOut = SendMidi;
        g_bridge->OnStateChanged = [] { PostMessageW(g_hwnd, WM_APP_STATE, 0, 0); };

        g_midiIn.OnMessage = [](int status, int d1, int d2) {
            if (g_bridge) g_bridge->OnMidi(status, d1, d2);
        };

        g_mixer->OnValue = [](const std::string& path, double value) {
            if (g_bridge) g_bridge->OnOscValue(path, value);
        };
        g_mixer->OnPoll = [] {
            if (g_bridge) g_bridge->PollVisible();
        };

        g_log.Info(std::string("=== сессия: MIDI, пульт ") + ip + ", режим разработчика=" +
                   (g_log.DiagEnabled ? "да" : "нет") + " ===");

        g_mixer->Subscribe();
        g_bridge->RequestInitialSync();
        g_bridge->RenderAll();

        g_connected = true;
        UpdateControlsState();
        SetText(g_lblStatus, std::wstring(L"Статус: подключено к ") + FromUtf8(ip));
        UpdateLabels();

        g_config.mixerIp = ip;
        g_config.Save(ConfigPath());
    }


        void DisconnectMixer()
    {
        if (g_mixer)
        {
            g_mixer->OnValue = nullptr;
            g_mixer->OnPoll = nullptr;
            g_mixer->Stop();
            delete g_mixer;
            g_mixer = nullptr;
        }
        delete g_bridge;
        g_bridge = nullptr;

        g_midiIn.OnMessage = nullptr;
        g_midiIn.Close();
        g_midiOut.Close();

        g_connected = false;
        UpdateControlsState();
        SetText(g_lblStatus, L"Статус: не подключено");
        SetText(g_lblCounters, L"Пакеты: —");
        SetText(g_lblLayer, L"Слой: A (CH 01-08)");
        SetText(g_lblMode, L"Режим: Main LR");
    }

    // ---------------------------------------------------------------- трей
    #define WM_TRAYICON (WM_APP + 2)
    enum
    {
        IDM_SHOW = 40001,
        IDM_TOGGLE = 40002,
        IDM_FIND = 40003,
        IDM_LOG = 40004,
        IDM_EXIT = 40005
    };

    NOTIFYICONDATAW g_nid = {};
    bool g_trayVisible = false;
    bool g_exitRequested = false;

    void TrayAdd()
    {
        if (g_trayVisible) return;

        ZeroMemory(&g_nid, sizeof(g_nid));
        g_nid.cbSize = sizeof(g_nid);
        g_nid.hWnd = g_hwnd;
        g_nid.uID = 1;
        g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        g_nid.uCallbackMessage = WM_TRAYICON;
        g_nid.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        if (!g_nid.hIcon) g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wcscpy_s(g_nid.szTip, L"XTouch2XAir — мост X-Touch Mini → X-AIR18");

        BOOL ok = Shell_NotifyIconW(NIM_ADD, &g_nid);
        if (!ok)
        {
            char buf[256];
            std::snprintf(buf, sizeof(buf), "ОШИБКА: Shell_NotifyIcon(NIM_ADD) не удался, err=%lu, cbSize=%u, hIcon=%p, hWnd=%p, g_hwnd=%p, isWindow=%d",
                          GetLastError(), (unsigned)g_nid.cbSize, (void*)g_nid.hIcon, (void*)g_nid.hWnd, (void*)g_hwnd, (int)IsWindow(g_hwnd));
            g_log.Info(buf);
        }
        g_trayVisible = ok ? true : false;
        if (!ok)
        {
            // Не смогли добавить значок — возвращаем окно, иначе приложение
            // станет недоступным (свернули в трей, а значка нет).
            ShowWindow(g_hwnd, SW_SHOWMINIMIZED);
        }
    }

    void TrayRemove()
    {
        if (!g_trayVisible) return;
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_trayVisible = false;
    }

    void ShowMainWindow()
    {
        TrayRemove();
        ShowWindow(g_hwnd, SW_SHOW);
        ShowWindow(g_hwnd, SW_RESTORE);
        SetForegroundWindow(g_hwnd);
    }

    // Свёрнутое окно убираем в трей: мост продолжает работать, не мешая другим.
    void HideToTray()
    {
        ShowWindow(g_hwnd, SW_HIDE);
        // Добавление значка откладываем на следующее сообщение: внутри обработчика
        // WM_CLOSE Shell_NotifyIcon может вернуть ERROR_ACCESS_DENIED.
        PostMessageW(g_hwnd, WM_APP + 10, 0, 0);
    }

    void TrayMenu()
    {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, IDM_SHOW, L"Показать окно");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_TOGGLE, g_connected ? L"Отключить" : L"Подключить");
        AppendMenuW(menu, MF_STRING | (g_connected ? MF_GRAYED : 0), IDM_FIND, L"Найти пульт");
        AppendMenuW(menu, MF_STRING, IDM_LOG, L"Открыть журнал");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Выход");

        POINT pt;
        GetCursorPos(&pt);
        SetForegroundWindow(g_hwnd);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_hwnd, nullptr);
        PostMessageW(g_hwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void ExitApplication()
    {
        g_exitRequested = true;
        TrayRemove();
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    }

    void OpenLogFolder()
    {
        std::wstring folder = g_baseDir + L"\\logs";
        ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    // --------------------------------------------------------------- создание UI
    HFONT g_fontMain = nullptr;
    HFONT g_fontHint = nullptr;

    HFONT MakeFont(int size, bool bold)
    {
        NONCLIENTMETRICSW metrics = { sizeof(metrics) };
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);

        // GetDC нужно освобождать, иначе каждый вызов течёт контекст устройства
        int dpi = 96;
        HDC screen = GetDC(nullptr);
        if (screen)
        {
            dpi = GetDeviceCaps(screen, LOGPIXELSY);
            ReleaseDC(nullptr, screen);
        }

        LOGFONTW lf = metrics.lfMessageFont;
        lf.lfHeight = -MulDiv(size, dpi, 72);
        lf.lfWeight = bold ? FW_BOLD : FW_NORMAL;
        return CreateFontIndirectW(&lf);
    }

    void CreateControls(HWND hwnd)
    {
        HINSTANCE inst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
        g_fontMain = MakeFont(9, false);
        HFONT font = g_fontMain;

        auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style,
                        int x, int y, int cx, int cy, int id) -> HWND
        {
            HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                                     x, y, cx, cy, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                     inst, nullptr);
            if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            return h;
        };

        make(L"STATIC", L"MIDI устройство:", SS_LEFT, 12, 16, 104, 20, 0);
        g_cmbMidi = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 120, 12, 300, 200, IDC_MIDI);
        g_btnRefresh = make(L"BUTTON", L"↻", BS_PUSHBUTTON, 428, 11, 50, 27, IDC_REFRESH);

        make(L"STATIC", L"IP пульта:", SS_LEFT, 12, 54, 104, 20, 0);
        g_editIp = make(L"EDIT", L"192.168.1.50", ES_AUTOHSCROLL, 120, 50, 150, 25, IDC_IP);
        g_btnFind = make(L"BUTTON", L"Найти пульт", BS_PUSHBUTTON, 278, 49, 110, 27, IDC_FIND);
        g_btnConnect = make(L"BUTTON", L"Подключить", BS_PUSHBUTTON, 396, 49, 110, 27, IDC_CONNECT);

        HWND box = make(L"BUTTON", L"Состояние", BS_GROUPBOX, 12, 88, 494, 120, 0);
        g_lblLayer = make(L"STATIC", L"Слой: A (CH 01-08)", SS_LEFT, 22, 108, 200, 20, IDC_LAYER);
        g_lblMode = make(L"STATIC", L"Режим: Main LR", SS_LEFT, 240, 108, 250, 20, IDC_MODE);
        g_lblStatus = make(L"STATIC", L"Статус: не подключено", SS_LEFT, 22, 132, 470, 20, IDC_STATUS);
        g_lblCounters = make(L"STATIC", L"Пакеты: —", SS_LEFT, 22, 156, 470, 20, IDC_COUNTERS);
        ShowWindow(g_lblCounters, SW_HIDE);    // только для режима разработчика
        HWND hint = make(L"STATIC", L"На старте состояние только читается, в пульт ничего не пишется.",
                         SS_LEFT, 22, 180, 470, 20, IDC_HINT);
        g_fontHint = MakeFont(9, false);
        SendMessageW(hint, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontHint), TRUE);
        EnableWindow(hint, FALSE);

        g_chkVerbose = make(L"BUTTON", L"Режим разработчика",
                            BS_AUTOCHECKBOX, 14, 218, 200, 24, IDC_VERBOSE);
        EnableWindow(g_chkVerbose, TRUE);   // доступен в обеих сборках

        make(L"BUTTON", L"Открыть журнал", BS_PUSHBUTTON, 240, 216, 150, 27, IDC_OPENLOG);
        make(L"BUTTON", L"Закрыть", BS_PUSHBUTTON, 398, 216, 108, 27, IDC_CLOSE);
        (void)box;
    }

    // ------------------------------------------------------------------- окно
    LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg)
        {
        case WM_CREATE:
            g_hwnd = hwnd;
            CreateControls(hwnd);
            UpdateControlsState();
            if (g_chkVerbose && g_log.DiagEnabled)
                SendMessageW(g_chkVerbose, BM_SETCHECK, BST_CHECKED, 0);
            if (g_log.DiagEnabled && g_lblCounters) ShowWindow(g_lblCounters, SW_SHOW);
            SetTimer(hwnd, 1, 200, nullptr);
            SetTimer(hwnd, 2, 150, nullptr);   // индикация режима (часто)
            SetTimer(hwnd, 3, 1200, nullptr);  // индикация mute (реже)
            return 0;

        case WM_COMMAND:
            switch (LOWORD(wParam))
            {
            case IDC_REFRESH: RefreshMidiList(); return 0;
            case IDC_FIND: FindMixer(); return 0;
            case IDC_CONNECT: ConnectMixer(); return 0;
            case IDC_OPENLOG: OpenLogFolder(); return 0;
            case IDC_CLOSE: ExitApplication(); return 0;
            case IDM_SHOW: ShowMainWindow(); return 0;
            case IDM_TOGGLE: ConnectMixer(); return 0;
            case IDM_FIND: if (!g_connected) FindMixer(); return 0;
            case IDM_LOG: OpenLogFolder(); return 0;
            case IDM_EXIT: ExitApplication(); return 0;
            case IDC_VERBOSE:
                g_log.DiagEnabled = (SendMessageW(g_chkVerbose, BM_GETCHECK, 0, 0) == BST_CHECKED);
                if (g_lblCounters) ShowWindow(g_lblCounters, g_log.DiagEnabled ? SW_SHOW : SW_HIDE);
                return 0;
            }
            return 0;

        case WM_APP + 10:
            TrayAdd();
            return 0;

        case WM_TRAYICON:
            if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) { ShowMainWindow(); return 0; }
            if (lParam == WM_RBUTTONUP) { TrayMenu(); return 0; }
            return 0;

        case WM_SYSCOMMAND:
            // свёрнутое окно уходит в трей, мост продолжает работать
            if ((wParam & 0xFFF0) == SC_MINIMIZE) { HideToTray(); return 0; }
            break;

        case WM_APP_STATE:
            UpdateLabels();
            return 0;

        case WM_TIMER:
            if (wParam == 2)
            {
                if (g_bridge) { g_bridge->Tick(); g_bridge->RepaintMode(); }
                return 0;
            }
            if (wParam == 3)
            {
                if (g_bridge) g_bridge->RepaintMutes();
                return 0;
            }
            if (g_mixer && g_connected && g_log.DiagEnabled)
            {
                ULONGLONG last = g_mixer->LastRx;
                wchar_t buf[160];
                if (last == 0)
                    std::swprintf(buf, 160, L"Пакеты: принято %ld, отправлено %ld; ответа ещё нет",
                                  g_mixer->RxCount, g_mixer->TxCount);
                else
                    std::swprintf(buf, 160, L"Пакеты: принято %ld, отправлено %ld; последний ответ %.1f с назад",
                                  g_mixer->RxCount, g_mixer->TxCount,
                                  (GetTickCount64() - last) / 1000.0);
                SetWindowTextW(g_lblCounters, buf);
            }
            return 0;

        case WM_CLOSE:
            if (!g_exitRequested)            // крестик прячет в трей
            {
                HideToTray();
                return 0;
            }
            KillTimer(hwnd, 1);
            KillTimer(hwnd, 2);
            KillTimer(hwnd, 3);
            DisconnectMixer();
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            TrayRemove();
            if (g_fontMain) { DeleteObject(g_fontMain); g_fontMain = nullptr; }
            if (g_fontHint) { DeleteObject(g_fontHint); g_fontHint = nullptr; }
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

// Аварийное завершение: фиксируем причину в журнале, чтобы после падения
// было что разбирать, и закрываем файлы.
LONG WINAPI CrashFilter(EXCEPTION_POINTERS* info)
{
    char buf[256];
    std::snprintf(buf, sizeof(buf), "АВАРИЙНОЕ ЗАВЕРШЕНИЕ: код 0x%08X, адрес 0x%p",
                  info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionCode : 0,
                  info && info->ExceptionRecord ? info->ExceptionRecord->ExceptionAddress : nullptr);
    g_log.Info(buf);
    timeEndPeriod(1);
    g_log.Shutdown();
    return EXCEPTION_EXECUTE_HANDLER;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    // каталог рядом с exe
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring exePath(path);
    size_t slash = exePath.find_last_of(L'\\');
    g_baseDir = slash == std::wstring::npos ? L"." : exePath.substr(0, slash);

    g_log.Init(g_baseDir);
    g_log.DiagEnabled = false;          // включается галочкой «Режим разработчика»
    SetUnhandledExceptionFilter(CrashFilter);
    g_log.Info("запуск приложения");

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\XTouch2XAirBridge");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        MessageBoxW(nullptr, L"XTouch2XAir уже запущен.", L"XTouch2XAir", MB_ICONINFORMATION);
        return 0;
    }

    timeBeginPeriod(1);                       // точность Sleep(1) = 1 мс, иначе ~15.6 мс

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        MessageBoxW(nullptr, L"Не удалось инициализировать сеть (Winsock).", L"XTouch2XAir", MB_ICONERROR);
        g_log.Info("ОШИБКА: WSAStartup не удался");
        g_log.Shutdown();
        return 1;
    }
    InitCommonControls();

    g_config.Load(ConfigPath());

    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        for (int i = 1; i < argc; i++)
        {
            if (_wcsicmp(argv[i], L"--no-midi") == 0) g_noMidi = true;
            else if (_wcsicmp(argv[i], L"--autoconnect") == 0) g_autoConnect = true;
            else if (_wcsicmp(argv[i], L"--verbose") == 0) g_log.DiagEnabled = true;
        }
        if (argv) LocalFree(argv);
    }

    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kWindowClass;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    RECT rc = { 0, 0, 520, 258 };
    AdjustWindowRectEx(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0);

    HWND hwnd = CreateWindowExW(0, kWindowClass, kTitle,
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 0;

    RefreshMidiList();
    SetWindowTextW(g_editIp, FromUtf8(g_config.mixerIp).c_str());

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    if (g_autoConnect) PostMessageW(hwnd, WM_COMMAND, IDC_CONNECT, 0);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_log.Shutdown();
    WSACleanup();
    if (mutex) CloseHandle(mutex);
    return 0;
}
