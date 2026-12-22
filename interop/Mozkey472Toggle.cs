#nullable enable
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;
using System.Text.RegularExpressions;

[SuppressMessage("Design", "CA1050:Declare types in namespaces", Justification = "Loaded by name from PowerShell.")]
public sealed class Mozkey472Toggle : IDisposable
{
    private const uint WmInput = 0xff;
    private const uint WmQuit = 0x12;
    private const uint RidInput = 0x10000003;
    private const uint InputSink = 0x100;
    private const uint Remove = 1;
    private const uint Keyboard = 1;
    private static readonly uint DeviceSize = (uint)Marshal.SizeOf<Device>();
    private static readonly uint HeaderSize = (uint)Marshal.SizeOf<Header>();
    private static readonly uint PacketSize = (uint)Marshal.SizeOf<Packet>();
    private readonly Operation operation = new Operation();
    private readonly Dictionary<int, string> models = new Dictionary<int, string>();
    private IntPtr window;
    private uint promptTick;

    public sealed class Operation
    {
        private const int KeyLimit = 2;
        private readonly HashSet<(IntPtr Device, ushort Key, ushort Scan, ushort Flags)> distinctPresses =
            new HashSet<(IntPtr, ushort, ushort, ushort)>();
        private readonly Dictionary<IntPtr, int> sources = new Dictionary<IntPtr, int>();
        private int presses;
        private int releases;

        public bool Complete
        {
            get;
            private set;
        }

        public Transition? Accept(ushort virtualKey, ushort scanCode, ushort flags, DateTime utc)
        {
            return Accept(virtualKey, scanCode, flags, utc, IntPtr.Zero);
        }

        public Transition? Accept(ushort virtualKey, ushort scanCode, ushort flags, DateTime utc, IntPtr device)
        {
            const ushort keyBreak = 0x01;
            if (Complete)
            {
                return null;
            }
            bool down = (flags & keyBreak) == 0;
            if (down)
            {
                // A repeated make is still part of this operation.
                distinctPresses.Add((device, virtualKey, scanCode, flags));
                if (releases > 0 || distinctPresses.Count > KeyLimit)
                {
                    Complete = true;
                    return null;
                }
                presses++;
            }
            else
            {
                // Two remapped keys may report identical make packets.
                releases++;
                Complete = releases >= Math.Min(presses, KeyLimit);
            }
            int source = 0;
            if (device != IntPtr.Zero && !sources.TryGetValue(device, out source))
            {
                source = sources.Count + 1;
                sources.Add(device, source);
            }
            return new Transition(down, virtualKey, scanCode, flags, utc, source);
        }
    }

    public sealed class Transition
    {
        public string Name
        {
            get;
        }

        public string Details
        {
            get;
        }

        public DateTime Utc
        {
            get;
        }

        public int Source
        {
            get;
        }
        public string Model { get; internal set; } = "unknown";

        internal Transition(bool down, ushort virtualKey, ushort scanCode, ushort flags, DateTime utc, int source)
        {
            Name = down ? "toggle.down" : "toggle.up";
            Details = $"vk=0x{virtualKey:X2} scan=0x{scanCode:X2} flags=0x{flags:X2}";
            Utc = utc;
            Source = source;
        }
    }

    // Do not queue keystrokes while the collector prepares the instruction.
    public void Start()
    {
        if (window != IntPtr.Zero || operation.Complete)
        {
            throw new InvalidOperationException("この操作の記録は開始済みです。");
        }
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
            window = IntPtr.Zero;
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

    public void MarkPrompt()
    {
        promptTick = Native.GetTickCount();
    }

    // A bounded batch leaves time to verify focus and respond to Stop.
    public IReadOnlyList<Transition> Read()
    {
        if (operation.Complete)
        {
            return Array.Empty<Transition>();
        }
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
            // Registration precedes the final focus check. Ignore older input
            // before it can consume the operation, including across tick wrap.
            if (unchecked((int)(msg.Time - promptTick)) < 0)
            {
                continue;
            }
            Packet packet = ReadKeyboard(msg.LParam);
            if (packet.Header.Type != Keyboard)
            {
                continue;
            }
            // MSG.time is a wrapping boot-relative millisecond counter.
            DateTime received = utc.AddMilliseconds(unchecked((int)(msg.Time - now)));
            Transition? edge = operation.Accept(packet.Key, packet.Scan, packet.Flags, received, packet.Header.Device);
            if (edge != null)
            {
                if (edge.Source != 0)
                {
                    if (!models.TryGetValue(edge.Source, out var model))
                    {
                        model = ReadModel(packet.Header.Device);
                        models.Add(edge.Source, model);
                    }
                    edge.Model = model;
                }
                edges.Add(edge);
            }
            if (operation.Complete)
            {
                Dispose();
                break;
            }
        }
        return edges;
    }

    // An interface path can contain a serial number. Keep only the model IDs.
    public static string ModelFromPath(string path)
    {
        var match = Regex.Match(path, @"VID_([0-9A-Fa-f]{4})&PID_([0-9A-Fa-f]{4})(?=[&#]|$)",
            RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
        return match.Success ? match.Value.ToUpperInvariant() : "unknown";
    }

    private static string ReadModel(IntPtr device)
    {
        const uint deviceName = 0x20000007;
        uint count = 0;
        if (Native.GetRawInputDeviceInfoW(device, deviceName, null, ref count) != 0 || count == 0 || count > 32768)
        {
            return "unknown";
        }
        var buffer = new char[count];
        uint length = Native.GetRawInputDeviceInfoW(device, deviceName, buffer, ref count);
        return length > buffer.Length ? "unknown" : ModelFromPath(new string(buffer, 0, (int)length).TrimEnd('\0'));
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
        internal static extern uint GetRawInputDeviceInfoW(IntPtr device, uint command,
            [Out, MarshalAs(UnmanagedType.LPArray, ArraySubType = UnmanagedType.U2)] char[]? data, ref uint size);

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
