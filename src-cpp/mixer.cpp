// mixer.cpp — UDP/OSC клиент к X-AIR18. Локальный сокет эфемерный,
// порт 10024 на этом ПК не занимается (не мешаем X AIR Edit).
#include "app.h"

#include <cstring>

namespace
{
    const int kMixerPort = 10024;
    const ULONGLONG kKeepAliveMs = 8000;
    const ULONGLONG kPollMs = 200;
}

MixerClient::~MixerClient()
{
    Stop();
}

bool MixerClient::Start(const std::string& ip)
{
    Stop();

    _sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (_sock == INVALID_SOCKET)
    {
        g_log.Info("OSC: не удалось создать сокет");
        return false;
    }

    sockaddr_in local = {};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = INADDR_ANY;
    local.sin_port = 0;                      // эфемерный порт
    if (bind(_sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR)
    {
        g_log.Info("OSC: не удалось привязать сокет");
        closesocket(_sock);
        _sock = INVALID_SOCKET;
        return false;
    }

    DWORD timeout = 100;
    setsockopt(_sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

    _target = {};
    _target.sin_family = AF_INET;
    _target.sin_port = htons(kMixerPort);
    if (inet_pton(AF_INET, ip.c_str(), &_target.sin_addr) != 1)
    {
        g_log.Info("OSC: некорректный IP " + ip);
        closesocket(_sock);
        _sock = INVALID_SOCKET;
        return false;
    }

    RxCount = 0;
    TxCount = 0;
    LastRx = 0;
    _running = true;

    _rx = std::thread(&MixerClient::RxLoop, this);
    _tx = std::thread(&MixerClient::TxLoop, this);
    _tick = std::thread(&MixerClient::TickLoop, this);

    g_log.Info("OSC: подключение к " + ip + ":10024");
    return true;
}

void MixerClient::Stop()
{
    if (!_running.exchange(false)) return;

    {
        std::lock_guard<std::mutex> lock(_qmtx);
        _pending.clear();
        _order.clear();
    }
    _cv.notify_all();

    if (_sock != INVALID_SOCKET)
    {
        closesocket(_sock);
        _sock = INVALID_SOCKET;
    }

    if (_rx.joinable()) _rx.join();
    if (_tx.joinable()) _tx.join();
    if (_tick.joinable()) _tick.join();
}

void MixerClient::Enqueue(std::vector<char>&& packet, bool isQuery)
{
    // Путь вытаскиваем из пакета: первая строка OSC-сообщения.
    // Ключ разный для запроса и записи: иначе очередной опрос (запрос по тому же
    // пути каждые 200 мс) вытеснял бы из очереди ещё не отправленную запись
    // (mute/фейдер) — команды «терялись» и срабатывали с 3-5 нажатия.
    std::string path(packet.data(), strnlen(packet.data(), packet.size()));
    if (isQuery) path += "\x01q"; else path += "\x01w";
    {
        std::lock_guard<std::mutex> lock(_qmtx);
        if (_pending.find(path) == _pending.end())
            _order.push_back(path);           // новый путь — в конец очереди
        _pending[path] = std::move(packet);   // старое значение по этому пути заменяется
    }
    _cv.notify_one();
}

void MixerClient::Query(const std::string& path)
{
    g_log.Osc("TX ? " + path);
    Enqueue(osc::BuildQuery(path), true);
}

void MixerClient::Set(const std::string& path, double value)
{
    OscArg a;
    a.type = OscArg::FLOAT;
    a.f = static_cast<float>(value);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "TX %s = %.3f", path.c_str(), value);
    g_log.Osc(buf);
    Enqueue(osc::Build(path, { a }), false);
}

void MixerClient::SetInt(const std::string& path, int value)
{
    OscArg a;
    a.type = OscArg::INT;
    a.i = value;
    char buf[64];
    std::snprintf(buf, sizeof(buf), "TX %s = %d", path.c_str(), value);
    g_log.Osc(buf);
    Enqueue(osc::Build(path, { a }), false);
}

void MixerClient::Subscribe()
{
    Enqueue(osc::BuildQuery("/xremote"), true);
}

bool MixerClient::SendRaw(const std::vector<char>& data)
{
    if (_sock == INVALID_SOCKET) return false;
    int sent = sendto(_sock, data.data(), static_cast<int>(data.size()), 0,
                      reinterpret_cast<const sockaddr*>(&_target), sizeof(_target));
    if (sent > 0) { TxCount++; return true; }
    return false;
}

void MixerClient::TxLoop()
{
    while (_running)
    {
        std::vector<char> packet;
        {
            std::unique_lock<std::mutex> lock(_qmtx);
            _cv.wait_for(lock, std::chrono::milliseconds(50),
                         [this] { return !_pending.empty() || !_running; });
            if (!_running) break;
            if (_pending.empty()) continue;
            const std::string &path = _order.front();
            auto it = _pending.find(path);
            if (it != _pending.end())
            {
                packet = std::move(it->second);
                _pending.erase(it);
            }
            _order.pop_front();
        }
        SendRaw(packet);
        Sleep(1);                             // не чаще одного пакета в 1 мс
    }
}

void MixerClient::RxLoop()
{
    char buffer[4096];
    while (_running)
    {
        sockaddr_in from = {};
        int fromLen = sizeof(from);
        int received = recvfrom(_sock, buffer, sizeof(buffer), 0,
                                reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (received == SOCKET_ERROR)
        {
            if (!_running) break;
            continue;                          // таймаут SO_RCVTIMEO — норма
        }

        LastRx = GetTickCount64();
        RxCount++;

        std::string address;
        std::vector<OscArg> args;
        if (!osc::Parse(buffer, received, address, args)) continue;

        if (!address.empty() && address[0] != '/') continue;

        if (args.empty())
        {
            g_log.Osc("RX " + address + " (без значения)");
            continue;
        }

        switch (args[0].type)
        {
        case OscArg::FLOAT:
            if (OnValue) OnValue(address, args[0].f);
            break;
        case OscArg::INT:
            if (OnValue) OnValue(address, args[0].i);
            break;
        case OscArg::STRING:
            g_log.Osc("RX " + address + " = \"" + args[0].s + "\"");
            break;
        }
    }
}

void MixerClient::TickLoop()
{
    while (_running)
    {
        Sleep(250);
        ULONGLONG now = GetTickCount64();

        if (now - _lastKeepAlive >= kKeepAliveMs)
        {
            _lastKeepAlive = now;
            Subscribe();
        }

        if (now - _lastPoll >= kPollMs)
        {
            _lastPoll = now;
            if (OnPoll) OnPoll();
        }
    }
}
