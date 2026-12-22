using System;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;

[SuppressMessage("Design", "CA1050:Declare types in namespaces", Justification = "PowerShell resolves this Add-Type class by its existing global name.")]
public static class Mozkey472Snapshot
{
    private const string TipTaskWindowClass = "Mozc Immersive Task Message Window";
    private const string TipSnapshotMessage = "Mozkey.472.FocusSnapshot.v2.{D6229DFA-F7EE-4D79-A935-73E69D63799B}";
    private const uint TipSnapshotAcknowledgement = 0x472;
    private const uint TipSnapshotTimeoutMilliseconds = 250;
    private const uint SendBlock = 0x0001;
    private const uint SendAbortIfHung = 0x0002;
    private const uint SendErrorOnExit = 0x0020;
    private static readonly IntPtr MessageOnlyWindow = new IntPtr(-3);

    [StructLayout(LayoutKind.Sequential)]
    public struct GuiThreadInfo
    {
        private const uint MenuMode = 0x00000004;
        private const uint SystemMenuMode = 0x00000008;
        private const uint PopupMenuMode = 0x00000010;

        public uint Size;
        public uint Flags;
        public IntPtr Active;
        public IntPtr Focus;
        public IntPtr Capture;
        public IntPtr MenuOwner;
        public IntPtr MoveSize;
        public IntPtr Caret;
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;

        public bool IsMenuActive => (Flags & (MenuMode | SystemMenuMode | PopupMenuMode)) != 0;
    }

    public static IntPtr GetForegroundWindow()
    {
        return NativeMethods.GetForegroundWindow();
    }

    public static uint GetWindowThreadProcessId(IntPtr window, out uint process)
    {
        return NativeMethods.GetWindowThreadProcessId(window, out process);
    }

    public static bool GetGUIThreadInfo(uint thread, ref GuiThreadInfo info)
    {
        return NativeMethods.GetGUIThreadInfo(thread, ref info);
    }

    public static IntPtr GetKeyboardLayout(uint thread)
    {
        return NativeMethods.GetKeyboardLayout(thread);
    }

    public static bool QueryUnbiasedInterruptTime(out ulong time)
    {
        return NativeMethods.QueryUnbiasedInterruptTime(out time);
    }

    public static bool IsTaskbarWindow(IntPtr window)
    {
        const uint rootOwner = 3;
        var topLevel = NativeMethods.GetAncestor(window, rootOwner);
        var name = ReadClassName(topLevel == IntPtr.Zero ? window : topLevel);
        return name == "Shell_TrayWnd" || name == "Shell_SecondaryTrayWnd";
    }

    public static bool IsPasswordEdit(IntPtr window)
    {
        const int windowStyle = -16;
        const int passwordStyle = 0x20;
        return string.Equals(ReadClassName(window), "Edit", StringComparison.OrdinalIgnoreCase) &&
            (NativeMethods.GetWindowLongW(window, windowStyle) & passwordStyle) != 0;
    }

    private static string ReadClassName(IntPtr window)
    {
        var name = new char[256];
        var length = NativeMethods.GetClassNameW(window, name, name.Length);
        return length > 0 ? new string(name, 0, length) : string.Empty;
    }

    public static string RequestTipSnapshot(IntPtr expectedForegroundWindow, uint focusProcess, uint focusThread)
    {
        return RequestTipSnapshot(expectedForegroundWindow, focusProcess, focusThread, 0, 0);
    }

    public static string RequestTipSnapshot(IntPtr expectedForegroundWindow, uint focusProcess, uint focusThread,
        uint phase, int token)
    {
        if (expectedForegroundWindow == IntPtr.Zero || NativeMethods.GetForegroundWindow() != expectedForegroundWindow)
        {
            return "ForegroundChanged";
        }
        if (focusProcess == 0 || focusThread == 0)
        {
            return "TaskWindowUnavailable";
        }

        uint message = NativeMethods.RegisterWindowMessageW(TipSnapshotMessage);
        if (message == 0)
        {
            return "MessageUnavailable";
        }

        IntPtr candidate = IntPtr.Zero;
        while (true)
        {
            candidate = NativeMethods.FindWindowExW(MessageOnlyWindow, candidate, TipTaskWindowClass, IntPtr.Zero);
            if (candidate == IntPtr.Zero)
            {
                return "TaskWindowUnavailable";
            }

            uint candidateThread = NativeMethods.GetWindowThreadProcessId(candidate, out uint candidateProcess);
            if (candidateThread == focusThread && candidateProcess == focusProcess)
            {
                break;
            }
        }

        if (NativeMethods.GetForegroundWindow() != expectedForegroundWindow)
        {
            return "ForegroundChanged";
        }

        const uint sendFlags = SendBlock | SendAbortIfHung | SendErrorOnExit;
        IntPtr sent = NativeMethods.SendMessageTimeoutW(
            candidate, message, new UIntPtr(phase), new IntPtr(token), sendFlags, TipSnapshotTimeoutMilliseconds, out UIntPtr response
        );
        if (sent == IntPtr.Zero)
        {
            return "SendFailed";
        }

        return response.ToUInt64() == TipSnapshotAcknowledgement ? "Acknowledged" : "NotAcknowledged";
    }

    private static class NativeMethods
    {
        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        internal static extern IntPtr GetForegroundWindow();

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        internal static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static extern bool GetGUIThreadInfo(uint thread, ref GuiThreadInfo info);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        internal static extern IntPtr GetKeyboardLayout(uint thread);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
        internal static extern int GetClassNameW(IntPtr window, [Out] char[] className, int capacity);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        internal static extern int GetWindowLongW(IntPtr window, int index);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        internal static extern IntPtr GetAncestor(IntPtr window, uint flags);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
        internal static extern uint RegisterWindowMessageW(string message);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
        internal static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string className, IntPtr windowTitle);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("user32.dll", ExactSpelling = true)]
        internal static extern IntPtr SendMessageTimeoutW(
            IntPtr window, uint message, UIntPtr wParam, IntPtr lParam, uint flags, uint timeout, out UIntPtr response);

        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        [DllImport("kernel32.dll", ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static extern bool QueryUnbiasedInterruptTime(out ulong time);
    }
}
