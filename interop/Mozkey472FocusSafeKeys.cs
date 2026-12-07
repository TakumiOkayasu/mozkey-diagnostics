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
    private const string HotkeyRecoveryMessage = "同じショートカットを登録し直せない場合は、記録を始めた PowerShell を閉じてください。";
    private static readonly TimeSpan ShutdownTimeout = TimeSpan.FromSeconds(1);

    [StructLayout(LayoutKind.Sequential)]
    private struct Message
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
    [DllImport("user32.dll", ExactSpelling = true, SetLastError = true)]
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

    private readonly Thread worker;
    private readonly ConcurrentQueue<Press> queue;
    private readonly object shutdownLock = new object();
    private volatile Exception? error;
    private volatile bool stopRequested;
    private uint threadId;
    private Win32Exception? unregisterError;

    public Mozkey472FocusSafeKeys(int[] numbers)
    {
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
            threadId = GetCurrentThreadId();

            // Create this thread's message queue before accepting a stop request.
            PeekMessageW(out Message message, IntPtr.Zero, 0, 0, 0);

            foreach (int number in numbers)
            {
                if (!RegisterHotKey(IntPtr.Zero, number, Modifiers, VkF1 + (uint)number - 1))
                {
                    int win32Error = Marshal.GetLastWin32Error();
                    throw new InvalidOperationException(string.Format(
                        CultureInfo.CurrentCulture,
                        "Ctrl+Shift+F{0} を登録できませんでした (Windows エラー {1})。同じショートカットを使うアプリを閉じて、記録をやり直してください。",
                        number,
                        win32Error));
                }
                ++registered;
            }

            ready.SetResult(true);
            int result;

            while ((result = GetMessageW(out message, IntPtr.Zero, 0, 0)) > 0)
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

            if (result < 0)
            {
                throw new InvalidOperationException("ショートカットの入力を読み取れませんでした (Windows エラー " + Marshal.GetLastWin32Error() + ")。");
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
                if (!UnregisterHotKey(IntPtr.Zero, numbers[i]) && unregisterError is null)
                {
                    int code = Marshal.GetLastWin32Error();
                    unregisterError = CreateShutdownException("ショートカットを解除できませんでした", code);
                }
            }

            if (!ready.Task.IsCompleted && error is Exception startupError)
            {
                ready.SetException(unregisterError is Win32Exception releaseError
                    ? new AggregateException("ショートカットの設定に失敗しました。", startupError, releaseError)
                    : startupError);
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
        if (worker.Join(ShutdownTimeout))
        {
            if (unregisterError is Win32Exception releaseError)
            {
                throw releaseError;
            }

            return;
        }

        if (postError is int sendError)
        {
            throw CreateShutdownException("ショートカットの監視を止める通知を送れませんでした", sendError);
        }

        throw new TimeoutException(string.Format(
            CultureInfo.CurrentCulture, "ショートカットの監視が{0}秒以内に止まりませんでした。{1}",
            ShutdownTimeout.TotalSeconds, HotkeyRecoveryMessage));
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
            return PostThreadMessageW(threadId, WmStop, UIntPtr.Zero, IntPtr.Zero)
                ? (int?)null
                : Marshal.GetLastWin32Error();
        }
        finally
        {
            Monitor.Exit(shutdownLock);
        }
    }

    private static Win32Exception CreateShutdownException(string message, int code)
    {
        return new Win32Exception(code, string.Format(
            CultureInfo.CurrentCulture, "{0} (Windows エラー {1})。{2}", message, code, HotkeyRecoveryMessage));
    }
}
