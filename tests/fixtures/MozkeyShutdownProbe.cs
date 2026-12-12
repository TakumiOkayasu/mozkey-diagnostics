using System;
using System.Reflection;
using System.Runtime.InteropServices;

public static class MozkeyShutdownProbe
{
    public static void Load(string path, Assembly hotkeys, Assembly snapshot, Assembly toggle)
    {
        IntPtr library = NativeLibrary.Load(path);
        DllImportResolver resolve = (name, assembly, flags) => library;
        NativeLibrary.SetDllImportResolver(hotkeys, resolve);
        NativeLibrary.SetDllImportResolver(snapshot, resolve);
        NativeLibrary.SetDllImportResolver(toggle, resolve);
        NativeLibrary.SetDllImportResolver(typeof(MozkeyShutdownProbe).Assembly, resolve);
    }

    [DllImport("win32-fixture")] public static extern void Configure(int mode);
    [DllImport("win32-fixture")] public static extern int RawInputReleased();
    [DllImport("win32-fixture")] public static extern uint RawRegistrationAttempts();
    [DllImport("win32-fixture")] public static extern uint Registrations();
    [DllImport("win32-fixture")] public static extern int PostCalls();
    [DllImport("win32-fixture")] public static extern int UnregisterCalls();
    [DllImport("win32-fixture")] public static extern ulong PostTimeMilliseconds();
    [DllImport("win32-fixture")] public static extern void ResumeWorker();
    [DllImport("win32-fixture")] public static extern void FinishFixture();
}
