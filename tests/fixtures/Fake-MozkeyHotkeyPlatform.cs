#nullable enable

using System;
using System.Collections.Concurrent;
using System.Threading;
using Hotkeys = Mozkey472FocusSafeKeys;

public sealed class FakeMozkeyHotkeyPlatform : Hotkeys.IHotkeyPlatform
{
    private const uint WmHotkey = 0x0312;
    private const uint WmStop = 0x8000;

    // Let an unbounded join fail the test instead of hanging the test process.
    private const int WatchdogMilliseconds = 5000;

    private readonly BlockingCollection<Hotkeys.Message> messages = new BlockingCollection<Hotkeys.Message>();
    private readonly ConcurrentDictionary<int, byte> registered = new ConcurrentDictionary<int, byte>();
    private readonly ManualResetEventSlim waitingAfterPress = new ManualResetEventSlim();
    private readonly ManualResetEventSlim unregistered = new ManualResetEventSlim();
    private readonly ManualResetEventSlim allowStop;
    private readonly int? postError;
    private uint ownerThread;
    private int reads;

    public FakeMozkeyHotkeyPlatform(int? postError, bool delayStop)
    {
        this.postError = postError;
        allowStop = new ManualResetEventSlim(!delayStop);
    }

    public int RegisteredCount => registered.Count;
    public int StopPosts
    {
        get; private set;
    }
    public DateTimeOffset PressedAt
    {
        get; private set;
    }

    public Hotkeys Start(int[] numbers)
    {
        return new Hotkeys(numbers, this);
    }

    public void Press(int number)
    {
        if (!registered.ContainsKey(number))
        {
            throw new InvalidOperationException("The requested hotkey was not registered.");
        }

        PressedAt = DateTimeOffset.UtcNow;
        messages.Add(new Hotkeys.Message { Id = WmHotkey, WParam = new UIntPtr((uint)number) });
        if (!waitingAfterPress.Wait(WatchdogMilliseconds))
        {
            throw new TimeoutException("The worker did not read the hotkey and return to its message wait.");
        }
    }

    public void Resume()
    {
        allowStop.Set();
        // Wake a worker which did not receive a stop message.
        messages.Add(default);
    }

    public bool WaitUntilUnregistered()
    {
        return unregistered.Wait(1000);
    }

    public void Finish()
    {
        allowStop.Set();
        messages.CompleteAdding();
    }

    uint Hotkeys.IHotkeyPlatform.OpenQueue()
    {
        ownerThread = (uint)Environment.CurrentManagedThreadId;
        return ownerThread;
    }

    int? Hotkeys.IHotkeyPlatform.Register(int number)
    {
        return registered.TryAdd(number, 0) ? (int?)null : 1409;
    }

    void Hotkeys.IHotkeyPlatform.Unregister(int number)
    {
        if (ownerThread == (uint)Environment.CurrentManagedThreadId && registered.TryRemove(number, out _) && registered.IsEmpty)
        {
            unregistered.Set();
        }
    }

    bool Hotkeys.IHotkeyPlatform.TryRead(out Hotkeys.Message message)
    {
        if (++reads == 2)
        {
            waitingAfterPress.Set();
        }

        if (!messages.TryTake(out message, WatchdogMilliseconds))
        {
            return false;
        }

        if (message.Id == WmStop)
        {
            allowStop.Wait(WatchdogMilliseconds);
        }

        return true;
    }

    int? Hotkeys.IHotkeyPlatform.PostStop(uint threadId)
    {
        if (threadId != ownerThread)
        {
            throw new InvalidOperationException("The stop message did not target the registration thread.");
        }

        ++StopPosts;
        if (!postError.HasValue)
        {
            messages.Add(new Hotkeys.Message { Id = WmStop });
        }

        return postError;
    }
}
