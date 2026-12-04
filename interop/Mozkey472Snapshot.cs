using System;
using System.Runtime.InteropServices;

public static class Mozkey472Snapshot
{
  [StructLayout(LayoutKind.Sequential)]
  public struct GuiThreadInfo
  {
    public uint Size, Flags;
    public IntPtr Active, Focus, Capture, MenuOwner, MoveSize, Caret;
    public int Left, Top, Right, Bottom;
  }

  [DllImport("user32.dll")]
  public static extern IntPtr GetForegroundWindow();

  [DllImport("user32.dll")]
  public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);

  [DllImport("user32.dll", SetLastError = true)]
  public static extern bool GetGUIThreadInfo(uint thread, ref GuiThreadInfo info);

  [DllImport("user32.dll")]
  public static extern IntPtr GetKeyboardLayout(uint thread);

  [DllImport("kernel32.dll", SetLastError = true)]
  public static extern bool QueryUnbiasedInterruptTime(out ulong time);
}
