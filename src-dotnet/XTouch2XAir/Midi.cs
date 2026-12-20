using System.Runtime.InteropServices;

namespace XTouch2XAir;

/// <summary>
/// Доступ к MIDI-устройствам через winmm — тот же API, которым Windows
/// работает с X-Touch Mini. Устройства выбираются по индексу, название
/// только для показа пользователю.
/// </summary>
public static class Midi
{
    private const int MIM_DATA = 0x3C3;
    private const uint CALLBACK_FUNCTION = 0x00030000;

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct MIDIINCAPSW
    {
        public ushort wMid;
        public ushort wPid;
        public uint vDriverVersion;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string szPname;
        public uint dwSupport;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct MIDIOUTCAPSW
    {
        public ushort wMid;
        public ushort wPid;
        public uint vDriverVersion;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string szPname;
        public ushort wTechnology;
        public ushort wVoices;
        public ushort wNotes;
        public ushort wChannelMask;
        public uint dwSupport;
    }

    [DllImport("winmm.dll")] private static extern uint midiInGetNumDevs();
    [DllImport("winmm.dll")] private static extern uint midiOutGetNumDevs();
    [DllImport("winmm.dll", CharSet = CharSet.Unicode)]
    private static extern uint midiInGetDevCapsW(UIntPtr uDeviceID, ref MIDIINCAPSW caps, uint cbCaps);
    [DllImport("winmm.dll", CharSet = CharSet.Unicode)]
    private static extern uint midiOutGetDevCapsW(UIntPtr uDeviceID, ref MIDIOUTCAPSW caps, uint cbCaps);

    [DllImport("winmm.dll")] private static extern uint midiInOpen(out IntPtr handle, uint deviceId,
        MidiInProc callback, IntPtr instance, uint flags);
    [DllImport("winmm.dll")] private static extern uint midiInStart(IntPtr handle);
    [DllImport("winmm.dll")] private static extern uint midiInStop(IntPtr handle);
    [DllImport("winmm.dll")] private static extern uint midiInReset(IntPtr handle);
    [DllImport("winmm.dll")] private static extern uint midiInClose(IntPtr handle);

    [DllImport("winmm.dll")] private static extern uint midiOutOpen(out IntPtr handle, uint deviceId,
        IntPtr callback, IntPtr instance, uint flags);
    [DllImport("winmm.dll")] private static extern uint midiOutClose(IntPtr handle);
    [DllImport("winmm.dll")] private static extern uint midiOutShortMsg(IntPtr handle, uint message);
    [DllImport("winmm.dll")] private static extern uint midiOutReset(IntPtr handle);

    private delegate void MidiInProc(IntPtr handle, uint msg, IntPtr instance, IntPtr param1, IntPtr param2);

    public static List<(uint Index, string Name)> Inputs()
    {
        var list = new List<(uint, string)>();
        uint count = midiInGetNumDevs();
        for (uint i = 0; i < count; i++)
        {
            var caps = new MIDIINCAPSW();
            if (midiInGetDevCapsW(new UIntPtr(i), ref caps, (uint)Marshal.SizeOf<MIDIINCAPSW>()) == 0)
                list.Add((i, caps.szPname ?? $"IN {i}"));
        }
        return list;
    }

    public static List<(uint Index, string Name)> Outputs()
    {
        var list = new List<(uint, string)>();
        uint count = midiOutGetNumDevs();
        for (uint i = 0; i < count; i++)
        {
            var caps = new MIDIOUTCAPSW();
            if (midiOutGetDevCapsW(new UIntPtr(i), ref caps, (uint)Marshal.SizeOf<MIDIOUTCAPSW>()) == 0)
                list.Add((i, caps.szPname ?? $"OUT {i}"));
        }
        return list;
    }

    /// <summary>Приём коротких сообщений (CC/Note/PC). SysEx игнорируется.</summary>
    public sealed class Input : IDisposable
    {
        private IntPtr _handle = IntPtr.Zero;
        private MidiInProc? _proc;               // держим ссылку, иначе сборщик мусора убьёт делегат

        public event Action<int, int, int>? ShortMessage;

        public void Open(uint deviceIndex)
        {
            _proc = OnMidiIn;
            uint rc = midiInOpen(out _handle, deviceIndex, _proc, IntPtr.Zero, CALLBACK_FUNCTION);
            if (rc != 0) throw new InvalidOperationException($"midiInOpen: код {rc}");
            midiInStart(_handle);
        }

        private void OnMidiIn(IntPtr handle, uint msg, IntPtr instance, IntPtr param1, IntPtr param2)
        {
            if (msg != MIM_DATA) return;
            int packed = param1.ToInt32();
            int status = packed & 0xFF;
            int d1 = (packed >> 8) & 0xFF;
            int d2 = (packed >> 16) & 0xFF;
            ShortMessage?.Invoke(status, d1, d2);
        }

        public void Dispose()
        {
            if (_handle == IntPtr.Zero) return;
            try
            {
                midiInStop(_handle);
                midiInReset(_handle);
                midiInClose(_handle);
            }
            catch { /* ignore */ }
            _handle = IntPtr.Zero;
        }
    }

    /// <summary>Отправка коротких сообщений.</summary>
    public sealed class Output : IDisposable
    {
        private IntPtr _handle = IntPtr.Zero;

        public void Open(uint deviceIndex)
        {
            uint rc = midiOutOpen(out _handle, deviceIndex, IntPtr.Zero, IntPtr.Zero, 0);
            if (rc != 0) throw new InvalidOperationException($"midiOutOpen: код {rc}");
        }

        public void Send(int status, int d1, int d2)
        {
            if (_handle == IntPtr.Zero) return;
            uint msg = (uint)((status & 0xFF) | ((d1 & 0xFF) << 8) | ((d2 & 0xFF) << 16));
            midiOutShortMsg(_handle, msg);
        }

        public void Dispose()
        {
            if (_handle == IntPtr.Zero) return;
            try
            {
                midiOutReset(_handle);
                midiOutClose(_handle);
            }
            catch { /* ignore */ }
            _handle = IntPtr.Zero;
        }
    }
}
