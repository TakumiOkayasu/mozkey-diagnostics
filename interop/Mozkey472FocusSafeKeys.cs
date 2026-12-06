#nullable enable

using System;
using System.Collections.Concurrent;
using System.ComponentModel;
using System.Diagnostics.CodeAnalysis;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;

[SuppressMessage("Design", "CA1050:Declare types in namespaces", Justification = "PowerShell resolves this Add-Type class by its existing global name.")]
public sealed class Mozkey472FocusSafeKeys : IDisposable
{
    // Private message for this worker thread.
    private const uint WmStop = 0x8000;
    private const uint WmHotkey = 0x0312;
    // No repeat, Ctrl, Shift.
    private const uint Modifiers = 0x4000 | 0x0002 | 0x0004;
    private const uint VkF1 = 0x70;
    private const int ShutdownTimeoutMilliseconds = 1000;
    private const string HotkeyRecoveryMessage = "同じホットキーを再登録できない場合は、採取を開始した PowerShell を閉じてください。";

    [StructLayout(LayoutKind.Sequential)]
    internal struct Message
    {
        public IntPtr Window;
        public uint Id;
        public UIntPtr WParam;
        public IntPtr LParam;
        public uint Time;
        public int X;
        public int Y;
        // Keep space for the reserved lPrivate field documented by Microsoft Learn.
        public uint Private;
    }

    public sealed class Press
    {
        public int Number
        {
            get;
            private set;
        }

        public DateTimeOffset ReceivedAt
        {
            get;
            private set;
        }

        internal Press(int number)
        {
            Number = number;
            ReceivedAt = DateTimeOffset.UtcNow;
        }
    }

    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool RegisterHotKey(IntPtr window, int id, uint modifiers, uint key);

    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("user32.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool UnregisterHotKey(IntPtr window, int id);

    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("user32.dll", ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool PeekMessageW(out Message message, IntPtr window, uint min, uint max, uint remove);

    // GetMessageW also returns -1 on failure.
    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
    private static extern int GetMessageW(out Message message, IntPtr window, uint min, uint max);

    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool PostThreadMessageW(uint thread, uint message, UIntPtr wParam, IntPtr lParam);

    [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
    [DllImport("kernel32.dll", ExactSpelling = true)]
    private static extern uint GetCurrentThreadId();

    internal interface IHotkeyPlatform
    {
        uint OpenQueue();
        int? Register(int number);
        void Unregister(int number);
        bool TryRead(out Message message);
        int? PostStop(uint threadId);
    }

    private sealed class Win32HotkeyPlatform : IHotkeyPlatform
    {
        public uint OpenQueue()
        {
            uint id = GetCurrentThreadId();
            // Create this thread's message queue before accepting a stop request.
            PeekMessageW(out _, IntPtr.Zero, 0, 0, 0);
            return id;
        }

        public int? Register(int number)
        {
            return RegisterHotKey(IntPtr.Zero, number, Modifiers, VkF1 + (uint)number - 1)
                ? (int?)null
                : Marshal.GetLastWin32Error();
        }

        public void Unregister(int number)
        {
            UnregisterHotKey(IntPtr.Zero, number);
        }

        public bool TryRead(out Message message)
        {
            int result = GetMessageW(out message, IntPtr.Zero, 0, 0);
            if (result < 0)
            {
                throw new InvalidOperationException("採取キーを読み取れませんでした（Windows エラー " + Marshal.GetLastWin32Error() + "）。");
            }

            return result > 0;
        }

        public int? PostStop(uint threadId)
        {
            return PostThreadMessageW(threadId, WmStop, UIntPtr.Zero, IntPtr.Zero)
                ? (int?)null
                : Marshal.GetLastWin32Error();
        }
    }

    private readonly IHotkeyPlatform platform;
    private readonly Thread worker;
    private readonly ConcurrentQueue<Press> queue;
    private readonly object shutdownLock = new object();
    private volatile Exception? error;
    private volatile bool stopRequested;
    private uint threadId;

    public Mozkey472FocusSafeKeys(int[] numbers)
        : this(numbers, new Win32HotkeyPlatform())
    {
    }

    internal Mozkey472FocusSafeKeys(int[] numbers, IHotkeyPlatform platform)
    {
        this.platform = platform;
        var ready = new TaskCompletionSource<bool>();
        worker = new Thread(() => Listen(numbers, ready)) { IsBackground = true };
        queue = new ConcurrentQueue<Press>();
        worker.Start();
        ready.Task.GetAwaiter().GetResult();
    }

    private void Listen(int[] numbers, TaskCompletionSource<bool> ready)
    {
        int registered = 0;

        try
        {
            threadId = platform.OpenQueue();

            foreach (int number in numbers)
            {
                if (platform.Register(number) is int win32Error)
                {
                    throw new InvalidOperationException(string.Format(
                        CultureInfo.CurrentCulture,
                        "Ctrl+Shift+F{0} を登録できませんでした（Windows エラー {1}）。同じショートカットを使うアプリを閉じて、採取をやり直してください。",
                        number,
                        win32Error));
                }
                ++registered;
            }

            ready.SetResult(true);

            while (platform.TryRead(out Message message))
            {
                if (stopRequested || message.Id == WmStop)
                {
                    return;
                }

                if (message.Id == WmHotkey)
                {
                    queue.Enqueue(new Press((int)message.WParam.ToUInt32()));
                }
            }
        }
        catch (Exception ex)
        {
            error = ex;
        }
        finally
        {
            // Stop posting to this ID before Windows can reuse it.
            lock (shutdownLock)
            {
                threadId = 0;
            }

            for (int i = 0; i < registered; ++i)
            {
                platform.Unregister(numbers[i]);
            }

            if (error is Exception startupError)
            {
                ready.TrySetException(startupError);
            }
        }
    }

    public Press? Read()
    {
        if (queue.TryDequeue(out Press? press))
        {
            return press;
        }

        if (error is Exception listenerError)
        {
            throw listenerError;
        }

        return null;
    }

    public void Dispose()
    {
        int? postError = RequestStop();
        if (worker.Join(ShutdownTimeoutMilliseconds))
        {
            return;
        }

        if (postError is int win32Error)
        {
            throw new Win32Exception(win32Error, string.Format(
                CultureInfo.CurrentCulture,
                "採取キーの終了メッセージを送信できませんでした (Windows エラー {0})。{1}",
                win32Error,
                HotkeyRecoveryMessage));
        }

        throw new TimeoutException("採取キーの待機が1秒以内に終了しませんでした。" + HotkeyRecoveryMessage);
    }

    private int? RequestStop()
    {
        if (!Monitor.TryEnter(shutdownLock))
        {
            return null;
        }

        try
        {
            if (threadId == 0)
            {
                return null;
            }

            stopRequested = true;
            return platform.PostStop(threadId);
        }
        finally
        {
            Monitor.Exit(shutdownLock);
        }
    }
}
