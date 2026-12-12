#nullable enable
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;

[SuppressMessage("Design", "CA1050:Declare types in namespaces", Justification = "Loaded by name from PowerShell.")]
public sealed class Mozkey472Toggle : IDisposable
{
    private const uint WmInput = 0xff;
    private const uint WmQuit = 0x12;
    private const uint RidInput = 0x10000003;
    private const uint InputSink = 0x100;
    private const uint Remove = 1;
    private const uint Keyboard = 1;
    private const ushort MenuKey = 0x12;
    private const ushort LeftAlt = 0xa4;
    private const ushort Oem3 = 0xc0;
    private static readonly uint DeviceSize = (uint)Marshal.SizeOf<Device>();
    private static readonly uint HeaderSize = (uint)Marshal.SizeOf<Header>();
    private static readonly uint PacketSize = (uint)Marshal.SizeOf<Packet>();
    private IntPtr window;
    private readonly Dictionary<IntPtr, Chord> keyboards = new Dictionary<IntPtr, Chord>();

    public sealed class Transition
    {
        public string Name
        {
            get;
        }
        public DateTime Utc
        {
            get;
        }

        internal Transition(bool down, DateTime utc)
        {
            Name = down ? "toggle.chord" : "toggle.release";
            Utc = utc;
        }
    }

    // Register on the collector thread. Never take over another window's keyboard input.
    public Mozkey472Toggle()
    {
        CheckRegistration();
        window = Native.CreateWindowExW(0, "STATIC", null, 0, 0, 0, 0, 0,
            new IntPtr(-3), IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        if (window == IntPtr.Zero)
        {
            throw Failure("CreateWindowExW");
        }
        var device = new Device { Page = 1, Usage = 6, Flags = InputSink, Target = window };
        if (!Native.RegisterRawInputDevices(ref device, 1, DeviceSize))
        {
            var error = Failure("RegisterRawInputDevices");
            Native.DestroyWindow(window);
            throw error;
        }
    }

    private static void CheckRegistration()
    {
        uint count = 0;
        if (Native.GetRegisteredRawInputDevices(null, ref count, DeviceSize) == uint.MaxValue)
        {
            throw Failure("GetRegisteredRawInputDevices");
        }
        if (count == 0)
        {
            return;
        }
        var devices = new Device[count];
        uint found = Native.GetRegisteredRawInputDevices(devices, ref count, DeviceSize);
        if (found == uint.MaxValue)
        {
            throw Failure("GetRegisteredRawInputDevices");
        }
        foreach (Device device in devices)
        {
            if (device.Page == 1 && device.Usage == 6)
            {
                throw new InvalidOperationException("キーボードは登録済みです。別の PowerShell で診断してください。");
            }
        }
    }

    // A bounded batch leaves time to verify focus and respond to Stop.
    public IReadOnlyList<Transition> Read()
    {
        if (window == IntPtr.Zero)
        {
            throw new ObjectDisposedException(nameof(Mozkey472Toggle));
        }
        var edges = new List<Transition>();
        uint now = Native.GetTickCount();
        DateTime utc = DateTime.UtcNow;
        for (int i = 0; i < 64 && Native.PeekMessageW(out Message msg, window, WmInput, WmInput, 1); ++i)
        {
            if (msg.Id == WmQuit)
            {
                Native.PostQuitMessage((int)msg.WParam.ToUInt32());
                throw new OperationCanceledException();
            }
            Packet packet = ReadKeyboard(msg.LParam);
            if (packet.Header.Type != Keyboard ||
                (packet.Key != MenuKey && packet.Key != LeftAlt && packet.Key != Oem3))
            {
                continue;
            }
            if (!keyboards.TryGetValue(packet.Header.Device, out Chord? chord))
            {
                chord = new Chord();
                keyboards.Add(packet.Header.Device, chord);
            }
            bool? edge = chord.Accept(packet.Key, packet.Flags);
            if (edge.HasValue)
            {
                // MSG.time is a wrapping boot-relative millisecond counter.
                edges.Add(new Transition(edge.Value, utc.AddMilliseconds(unchecked((int)(msg.Time - now)))));
            }
        }
        return edges;
    }

    private static Packet ReadKeyboard(IntPtr input)
    {
        uint size = PacketSize;
        uint bytes = Native.GetRawInputData(input, RidInput, out Packet packet, ref size, HeaderSize);
        if (bytes == uint.MaxValue)
        {
            throw Failure("GetRawInputData");
        }
        if (bytes < HeaderSize + 16 || bytes > PacketSize || packet.Header.Size != bytes)
        {
            throw new InvalidOperationException("Raw Input のデータサイズが正しくありません。");
        }
        return packet;
    }

    private sealed class Chord
    {
        private bool leftAlt;
        private bool backquote;
        private bool active;

        internal bool? Accept(ushort key, ushort flags)
        {
            const ushort extended = 2 | 4;
            bool down = (flags & 1) == 0;
            if ((flags & extended) != 0)
            {
                return null;
            }
            if (key == MenuKey || key == LeftAlt)
            {
                leftAlt = down;
            }
            else if (key == Oem3)
            {
                if (down == backquote)
                {
                    return null;
                }
                backquote = down;
                if (down && leftAlt)
                {
                    active = true;
                    return true;
                }
            }
            if (active && (!leftAlt || !backquote))
            {
                active = false;
                return false;
            }
            return null;
        }
    }

    public void Dispose()
    {
        if (window == IntPtr.Zero)
        {
            return;
        }
        var device = new Device { Page = 1, Usage = 6, Flags = Remove };
        var error = Native.RegisterRawInputDevices(ref device, 1, DeviceSize)
            ? null : Failure("RegisterRawInputDevices");
        if (!Native.DestroyWindow(window))
        {
            throw Failure("DestroyWindow");
        }
        window = IntPtr.Zero;
        if (error != null)
        {
            throw error;
        }
    }

    private static Win32Exception Failure(string operation)
    {
        int code = Marshal.GetLastWin32Error();
        return new Win32Exception(code, $"{operation} に失敗しました (Windows エラー {code})。");
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Device
    {
        public ushort Page, Usage;
        public uint Flags;
        public IntPtr Target;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Message
    {
        public IntPtr Window;
        public uint Id;
        public UIntPtr WParam;
        public IntPtr LParam;
        public uint Time;
        public int X, Y;
        public uint Reserved;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Header
    {
        public uint Type, Size;
        public IntPtr Device;
        public UIntPtr Param;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Packet
    {
        public Header Header;
        public ushort Scan, Flags, Reserved, Key;
        public uint Message, Extra;
        // RAWKEYBOARD is 16 bytes. The RAWINPUT union reserves 24 for RAWMOUSE.
        public uint Padding1, Padding2;
    }

    private static class Native
    {
        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
        internal static extern uint GetRegisteredRawInputDevices([Out] Device[]? devices, ref uint count, uint size);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static extern bool RegisterRawInputDevices(ref Device device, uint count, uint size);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode, SetLastError = true)]
        internal static extern IntPtr CreateWindowExW(uint styleEx, string className, string? name, uint style,
            int x, int y, int width, int height, IntPtr parent, IntPtr menu, IntPtr instance, IntPtr param);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static extern bool DestroyWindow(IntPtr window);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static extern bool PeekMessageW(out Message message, IntPtr window, uint min, uint max, uint flags);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
        internal static extern uint GetRawInputData(IntPtr input, uint command, out Packet packet, ref uint size, uint headerSize);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        internal static extern void PostQuitMessage(int code);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("kernel32.dll", ExactSpelling = true)]
        internal static extern uint GetTickCount();
    }
}
