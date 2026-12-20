using System.Text;

namespace XTouch2XAir;

/// <summary>
/// Минимальный OSC: сборка и разбор пакетов. Поддержаны int, float, string, bool
/// и бандлы при разборе. Этого достаточно для X-AIR18.
/// </summary>
public static class Osc
{
    public static byte[] Build(string address, params object[] args)
    {
        using var ms = new MemoryStream(256);
        WriteString(ms, address);

        var tags = new StringBuilder(",");
        foreach (var a in args)
        {
            tags.Append(a switch
            {
                int => 'i',
                bool => 'i',
                float => 'f',
                double => 'f',
                string => 's',
                _ => 'i'
            });
        }
        WriteString(ms, tags.ToString());

        foreach (var a in args)
        {
            switch (a)
            {
                case int i:
                    WriteInt(ms, i);
                    break;
                case bool b:
                    WriteInt(ms, b ? 1 : 0);
                    break;
                case float f:
                    WriteInt(ms, BitConverter.SingleToInt32Bits(f));
                    break;
                case double d:
                    WriteInt(ms, BitConverter.SingleToInt32Bits((float)d));
                    break;
                case string s:
                    WriteString(ms, s);
                    break;
                default:
                    WriteInt(ms, 0);
                    break;
            }
        }
        return ms.ToArray();
    }

    /// <summary>Разбор пакета. Бандлы раскрываются в отдельные сообщения.</summary>
    public static List<(string Address, object[] Args)> Parse(byte[] data)
    {
        var result = new List<(string, object[])>();
        if (data.Length >= 8 && Encoding.ASCII.GetString(data, 0, 8) == "#bundle ")
        {
            int pos = 16;
            while (pos + 4 <= data.Length)
            {
                int len = ReadInt(data, pos);
                pos += 4;
                if (len <= 0 || pos + len > data.Length) break;
                var chunk = new byte[len];
                Buffer.BlockCopy(data, pos, chunk, 0, len);
                result.AddRange(Parse(chunk));
                pos += len;
            }
            return result;
        }

        int p = 0;
        string address = ReadString(data, ref p);
        string tags = p < data.Length ? ReadString(data, ref p) : ",";
        var args = new List<object>();
        for (int t = 1; t < tags.Length; t++)
        {
            switch (tags[t])
            {
                case 'i':
                    args.Add(ReadInt(data, p)); p += 4; break;
                case 'f':
                    args.Add(BitConverter.Int32BitsToSingle(ReadInt(data, p))); p += 4; break;
                case 's':
                    args.Add(ReadString(data, ref p)); break;
                case 'T':
                    args.Add(true); break;
                case 'F':
                    args.Add(false); break;
                default:
                    t = tags.Length; break;
            }
        }
        if (!string.IsNullOrEmpty(address)) result.Add((address, args.ToArray()));
        return result;
    }

    private static void WriteInt(Stream s, int v)
    {
        s.WriteByte((byte)(v >> 24));
        s.WriteByte((byte)(v >> 16));
        s.WriteByte((byte)(v >> 8));
        s.WriteByte((byte)v);
    }

    private static int ReadInt(byte[] d, int pos)
    {
        if (pos + 4 > d.Length) return 0;
        return (d[pos] << 24) | (d[pos + 1] << 16) | (d[pos + 2] << 8) | d[pos + 3];
    }

    private static void WriteString(Stream s, string str)
    {
        var bytes = Encoding.UTF8.GetBytes(str);
        s.Write(bytes, 0, bytes.Length);
        int pad = 4 - (bytes.Length % 4);
        for (int i = 0; i < pad; i++) s.WriteByte(0);
    }

    private static string ReadString(byte[] d, ref int pos)
    {
        int start = pos;
        while (pos < d.Length && d[pos] != 0) pos++;
        var s = Encoding.UTF8.GetString(d, start, pos - start);
        pos++;
        while (pos % 4 != 0) pos++;
        return s;
    }
}
