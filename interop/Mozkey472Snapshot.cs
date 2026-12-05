using System;
using System.Diagnostics.CodeAnalysis;
using System.Runtime.InteropServices;

[SuppressMessage("Design", "CA1050:Declare types in namespaces", Justification = "PowerShell resolves this Add-Type class by its existing global name.")]
public static class Mozkey472Snapshot
{
    [StructLayout(LayoutKind.Sequential)]
    public struct GuiThreadInfo
    {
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
        [DllImport("kernel32.dll", ExactSpelling = true, SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        internal static extern bool QueryUnbiasedInterruptTime(out ulong time);
    }
}
