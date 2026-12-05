using System;
using System.Collections.Concurrent;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;

public sealed class Mozkey472FocusSafeKeys : IDisposable
{
    // Private message for this worker thread.
    private const uint WmStop = 0x8000;
    private const uint WmHotkey = 0x0312;
    // No repeat, Ctrl, Shift.
    private const uint Modifiers = 0x4000 | 0x0002 | 0x0004;
    private const uint VkF1 = 0x70;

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

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool RegisterHotKey(IntPtr window, int id, uint modifiers, uint key);

    [DllImport("user32.dll")]
    private static extern bool UnregisterHotKey(IntPtr window, int id);

    [DllImport("user32.dll")]
    private static extern bool PeekMessageW(out Message message, IntPtr window, uint min, uint max, uint remove);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern int GetMessageW(out Message message, IntPtr window, uint min, uint max);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool PostThreadMessageW(uint thread, uint message, UIntPtr wParam, IntPtr lParam);

    [DllImport("kernel32.dll")]
    private static extern uint GetCurrentThreadId();

    private readonly Thread worker;
    private readonly ConcurrentQueue<Press> queue;
    private volatile Exception error;
    private uint threadId;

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
                    throw new InvalidOperationException(string.Format("Ctrl+Shift+F{0} を登録できませんでした（Windows エラー {1}）。同じショートカットを使うアプリを閉じて、採取をやり直してください。", number, Marshal.GetLastWin32Error()));
                }
                ++registered;
            }

            ready.SetResult(true);
            int result;

            while ((result = GetMessageW(out message, IntPtr.Zero, 0, 0)) > 0)
            {
                if (message.Id == WmStop)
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
                throw new InvalidOperationException("採取キーを読み取れませんでした（Windows エラー " + Marshal.GetLastWin32Error() + "）。");
            }
        }
        catch (Exception ex)
        {
            error = ex;
        }
        finally
        {
            for (int i = 0; i < registered; ++i)
            {
                UnregisterHotKey(IntPtr.Zero, numbers[i]);
            }

            if (error != null)
            {
                ready.TrySetException(error);
            }
        }
    }

    public Press Read()
    {
        if (queue.TryDequeue(out Press press))
        {
            return press;
        }

        if (error != null)
        {
            throw error;
        }

        return null;
    }

    public void Dispose()
    {
        if (worker.IsAlive && !PostThreadMessageW(threadId, WmStop, UIntPtr.Zero, IntPtr.Zero))
        {
            if (!worker.Join(1000))
            {
                throw new InvalidOperationException("採取キーの待機を終了できませんでした（Windows エラー " + Marshal.GetLastWin32Error() + "）。PowerShell を閉じてください。");
            }
        }

        worker.Join();
    }
}
