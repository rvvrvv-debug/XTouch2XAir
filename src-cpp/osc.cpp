// osc.cpp — сборка и разбор OSC-пакетов (X-AIR18)
#include "app.h"

#include <cstring>

namespace
{
    void PutInt(std::vector<char>& out, int value)
    {
        out.push_back(static_cast<char>((value >> 24) & 0xFF));
        out.push_back(static_cast<char>((value >> 16) & 0xFF));
        out.push_back(static_cast<char>((value >> 8) & 0xFF));
        out.push_back(static_cast<char>(value & 0xFF));
    }

    void PutString(std::vector<char>& out, const std::string& text)
    {
        out.insert(out.end(), text.begin(), text.end());
        out.push_back('\0');
        while (out.size() % 4 != 0) out.push_back('\0');
    }

    int ReadInt(const char* data, int len, int pos)
    {
        if (pos + 4 > len) return 0;
        return (static_cast<unsigned char>(data[pos]) << 24) |
               (static_cast<unsigned char>(data[pos + 1]) << 16) |
               (static_cast<unsigned char>(data[pos + 2]) << 8) |
               static_cast<unsigned char>(data[pos + 3]);
    }

    bool ReadString(const char* data, int len, int& pos, std::string& out)
    {
        int start = pos;
        while (pos < len && data[pos] != '\0') pos++;
        if (pos >= len) return false;
        out.assign(data + start, pos - start);
        pos++;
        while (pos % 4 != 0) pos++;
        return pos <= len;
    }
}

std::vector<char> osc::Build(const std::string& address, const std::vector<OscArg>& args)
{
    std::vector<char> out;
    out.reserve(64 + args.size() * 8);

    PutString(out, address);

    std::string tags = ",";
    for (const auto& a : args) tags += (a.type == OscArg::INT ? 'i' : (a.type == OscArg::FLOAT ? 'f' : 's'));
    PutString(out, tags);

    for (const auto& a : args)
    {
        switch (a.type)
        {
        case OscArg::INT:
            PutInt(out, a.i);
            break;
        case OscArg::FLOAT:
        {
            float value = a.f;
            int bits;
            std::memcpy(&bits, &value, 4);
            PutInt(out, bits);
            break;
        }
        case OscArg::STRING:
            PutString(out, a.s);
            break;
        }
    }
    return out;
}

std::vector<char> osc::BuildQuery(const std::string& address)
{
    return Build(address, {});
}

bool osc::Parse(const char* data, int len, std::string& address, std::vector<OscArg>& args)
{
    args.clear();
    int pos = 0;
    if (!ReadString(data, len, pos, address)) return false;

    std::string tags;
    if (pos < len && !ReadString(data, len, pos, tags)) return false;
    if (tags.empty() || tags[0] != ',') return false;

    for (size_t i = 1; i < tags.size(); i++)
    {
        switch (tags[i])
        {
        case 'i':
        {
            OscArg a; a.type = OscArg::INT; a.i = ReadInt(data, len, pos); pos += 4;
            args.push_back(a);
            break;
        }
        case 'f':
        {
            int bits = ReadInt(data, len, pos); pos += 4;
            OscArg a; a.type = OscArg::FLOAT;
            std::memcpy(&a.f, &bits, 4);
            args.push_back(a);
            break;
        }
        case 's':
        {
            OscArg a; a.type = OscArg::STRING;
            if (!ReadString(data, len, pos, a.s)) return false;
            args.push_back(a);
            break;
        }
        case 'T': case 'F': case 'N':
            break;      // флаги не используются
        default:
            i = tags.size();
            break;
        }
    }
    return true;
}
