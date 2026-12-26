// Child processes of the test tools: both pipes are read on threads that never wait for PowerShell, and a process is ended with
// everything it started. Compiled in memory by _process.ps1 (C# 5: Windows PowerShell 5.1 loads it too).
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

// Monotonic, and a suspension of the computer is not part of it.
static class SosAwakeTime
{
    [DllImport("kernel32.dll")] static extern bool QueryUnbiasedInterruptTime(out ulong ticks);
    public static long Milliseconds { get { ulong ticks; QueryUnbiasedInterruptTime(out ticks); return (long)(ticks / 10000); } }
}

// A process and all it starts, also what lost its parent. With endOnClose nothing of it outlives the program that holds this.
public sealed class SosProcessGroup : IDisposable
{
    const uint KillOnClose = 0x2000;
    const int ExtendedLimits = 9;
    const int ProcessIdList = 3;

    [StructLayout(LayoutKind.Sequential)]
    struct Limits
    {
        public long ProcessTime, JobTime;
        public uint Flags;
        public UIntPtr MinimumSet, MaximumSet;
        public uint ActiveProcesses;
        public UIntPtr Affinity;
        public uint Priority, Scheduling;
        public ulong Read, Written, Other, ReadBytes, WrittenBytes, OtherBytes;
        public UIntPtr ProcessMemory, JobMemory, PeakProcess, PeakJob;
    }

    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateJobObject(IntPtr attributes, string name);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool SetInformationJobObject(IntPtr job, int kind, ref Limits limits, int size);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool QueryInformationJobObject(IntPtr job, int kind, IntPtr data, int size, IntPtr needed);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
    [DllImport("kernel32.dll")] static extern bool TerminateJobObject(IntPtr job, uint code);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);

    readonly object gate = new object();
    IntPtr job;

    public SosProcessGroup(IntPtr process, bool endOnClose)
    {
        job = CreateJobObject(IntPtr.Zero, null);
        if (job == IntPtr.Zero) throw new Win32Exception();
        if (endOnClose)
        {
            Limits limits = new Limits { Flags = KillOnClose };
            SetInformationJobObject(job, ExtendedLimits, ref limits, Marshal.SizeOf(typeof(Limits)));
        }
        // A process that has already ended cannot join, and needs no one to stop it.
        AssignProcessToJobObject(job, process);
    }

    public int[] Members()
    {
        lock (gate)
        {
            if (job == IntPtr.Zero) return new int[0];
            int size = 8 + IntPtr.Size * 1024;
            IntPtr data = Marshal.AllocHGlobal(size);
            try
            {
                if (!QueryInformationJobObject(job, ProcessIdList, data, size, IntPtr.Zero)) return new int[0];
                int[] ids = new int[Marshal.ReadInt32(data, 4)];
                for (int index = 0; index < ids.Length; index++) ids[index] = (int)Marshal.ReadIntPtr(data, 8 + index * IntPtr.Size).ToInt64();
                return ids;
            }
            finally { Marshal.FreeHGlobal(data); }
        }
    }

    public void Stop() { lock (gate) if (job != IntPtr.Zero) TerminateJobObject(job, 1); }

    public void Dispose()
    {
        lock (gate)
        {
            if (job != IntPtr.Zero) CloseHandle(job);
            job = IntPtr.Zero;
        }
    }
}

// The text of one stream, whole up to a limit; of a longer one the beginning and the end, with the number of characters between.
public sealed class SosBoundedText
{
    readonly int half;
    readonly StringBuilder head = new StringBuilder();
    readonly Queue<string> tail = new Queue<string>();
    long tailSize;
    long dropped;

    public SosBoundedText(int limit) { half = Math.Max(1, limit / 2); }

    public void Add(string text)
    {
        int room = half - head.Length;
        if (room > 0)
        {
            int count = Math.Min(room, text.Length);
            head.Append(text, 0, count);
            if (count == text.Length) return;
            text = text.Substring(count);
        }
        tail.Enqueue(text);
        tailSize += text.Length;
        while (tailSize - tail.Peek().Length >= half)
        {
            int size = tail.Dequeue().Length;
            tailSize -= size;
            dropped += size;
        }
    }

    public override string ToString()
    {
        StringBuilder all = new StringBuilder(head.ToString());
        if (dropped > 0) all.Append("\n(" + dropped + " characters of output left out here)\n");
        foreach (string text in tail) all.Append(text);
        return all.ToString();
    }
}

public sealed class SosChildProcess : IDisposable
{
    const int BlockCharacters = 32768;
    const int LineCharacters = 1 << 25;
    const long QueueLimit = 8 << 20;

    readonly Process process;
    readonly SosProcessGroup group;
    readonly Reader output;
    readonly Reader error;
    readonly long started = SosAwakeTime.Milliseconds;
    readonly EventWaitHandle activity = new EventWaitHandle(false, EventResetMode.AutoReset);
    readonly Queue<string> lines;
    long queued;
    volatile bool closed;
    long exitedAt = -1;
    int[] held = new int[0];

    // With takeLines the lines of both streams wait for TakeLines; without, the text of each is kept up to textLimit characters.
    public SosChildProcess(ProcessStartInfo info, bool takeLines, bool endOnClose, int textLimit)
    {
        info.UseShellExecute = false;
        info.CreateNoWindow = true;
        info.RedirectStandardOutput = true;
        info.RedirectStandardError = true;
        if (takeLines) lines = new Queue<string>();
        process = Process.Start(info);
        try { group = new SosProcessGroup(process.Handle, endOnClose); }
        catch
        {
            try { process.Kill(); } catch (InvalidOperationException) { } catch (Win32Exception) { }
            process.Dispose();
            throw;
        }
        output = new Reader(this, process.StandardOutput, textLimit);
        error = new Reader(this, process.StandardError, textLimit);
        output.Start();
        error.Start();
    }

    public Process Process { get { return process; } }
    public bool HasExited { get { return process.HasExited; } }
    public int ExitCode { get { return process.ExitCode; } }
    public bool OutputEnded { get { return output.Ended && error.Ended; } }
    public double Seconds { get { return (SosAwakeTime.Milliseconds - started) / 1000.0; } }
    public string Output { get { return output.Text; } }
    public string Error { get { return error.Text; } }
    public int[] Members { get { return group.Members(); } }

    // The processes that still held the pipes after the program itself had ended.
    public int[] Held { get { return held; } }

    public string[] TakeLines()
    {
        if (lines == null) return new string[0];
        lock (lines)
        {
            string[] taken = lines.ToArray();
            lines.Clear();
            queued = 0;
            Monitor.PulseAll(lines);
            return taken;
        }
    }

    public bool LinesWaiting { get { if (lines == null) return false; lock (lines) return lines.Count > 0; } }

    public void WaitActivity(int milliseconds) { activity.WaitOne(milliseconds); }

    // True when the program ended and its output was read. What it started and left holding the pipes gets drainMilliseconds.
    public bool Finished(int drainMilliseconds)
    {
        if (!process.HasExited) return false;
        if (OutputEnded) return !LinesWaiting;
        if (LinesWaiting) return false;
        if (exitedAt < 0) exitedAt = SosAwakeTime.Milliseconds;
        if (SosAwakeTime.Milliseconds - exitedAt < drainMilliseconds) return false;
        held = group.Members();
        Close();
        return !LinesWaiting;
    }

    // False at the limit, and nothing is ended then. The limit holds although a descendant keeps the pipes open.
    public bool Wait(int milliseconds, int drainMilliseconds)
    {
        long end = SosAwakeTime.Milliseconds + milliseconds;
        while (!process.HasExited)
        {
            long left = end - SosAwakeTime.Milliseconds;
            if (left <= 0) return false;
            process.WaitForExit((int)Math.Min(left, 500));
        }
        while (!Finished(drainMilliseconds)) activity.WaitOne(20);
        return true;
    }

    // Ends the program and everything it started. True when none of it is left.
    public bool Stop(int milliseconds)
    {
        group.Stop();
        try { if (!process.HasExited) process.Kill(); } catch (InvalidOperationException) { } catch (Win32Exception) { }
        long end = SosAwakeTime.Milliseconds + milliseconds;
        while (SosAwakeTime.Milliseconds < end && !(process.HasExited && group.Members().Length == 0)) Thread.Sleep(10);
        while (SosAwakeTime.Milliseconds < end && !OutputEnded && !LinesWaiting) activity.WaitOne(10);
        return process.HasExited && group.Members().Length == 0;
    }

    void Close()
    {
        closed = true;
        if (lines != null) lock (lines) Monitor.PulseAll(lines);
        output.Stop();
        error.Stop();
    }

    public void Dispose()
    {
        if (!OutputEnded) Close();
        group.Dispose();
        process.Dispose();
        activity.Dispose();
    }

    void Keep(string line)
    {
        lock (lines)
        {
            while (queued > QueueLimit && !closed) Monitor.Wait(lines);
            lines.Enqueue(line);
            queued += line.Length + 1;
        }
        Signal();
    }

    void Signal() { try { activity.Set(); } catch (ObjectDisposedException) { } }

    sealed class Reader
    {
        [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
        [DllImport("kernel32.dll")] static extern IntPtr OpenThread(uint access, bool inherit, uint id);
        [DllImport("kernel32.dll")] static extern bool CancelSynchronousIo(IntPtr thread);
        [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);

        readonly SosChildProcess owner;
        readonly StreamReader stream;
        readonly SosBoundedText text;
        readonly StringBuilder partial = new StringBuilder();
        readonly Thread thread;
        bool afterReturn;
        volatile uint id;
        volatile bool ended;

        public Reader(SosChildProcess owner, StreamReader stream, int textLimit)
        {
            this.owner = owner;
            this.stream = stream;
            text = owner.lines == null ? new SosBoundedText(textLimit) : null;
            thread = new Thread(Run, 262144) { IsBackground = true };
        }

        public bool Ended { get { return ended; } }
        public string Text { get { if (text == null) return ""; lock (text) return text.ToString(); } }

        public void Start() { thread.Start(); }

        void Run()
        {
            id = GetCurrentThreadId();
            char[] block = new char[BlockCharacters];
            try
            {
                for (int count = Next(block); count > 0; count = Next(block)) Take(block, count);
                if (partial.Length > 0) owner.Keep(partial.ToString());
            }
            catch (IOException) { }
            catch (ObjectDisposedException) { }
            catch (OperationCanceledException) { }
            ended = true;
            owner.Signal();
        }

        int Next(char[] block) { return owner.closed ? 0 : stream.Read(block, 0, block.Length); }

        void Take(char[] block, int count)
        {
            if (text != null) { lock (text) text.Add(new string(block, 0, count)); return; }
            int start = 0;
            for (int index = 0; index < count; index++)
            {
                char value = block[index];
                if (value != '\n' && value != '\r') { afterReturn = false; continue; }
                if (value == '\n' && afterReturn) { afterReturn = false; start = index + 1; continue; }
                partial.Append(block, start, index - start);
                start = index + 1;
                afterReturn = value == '\r';
                owner.Keep(partial.ToString());
                partial.Length = 0;
            }
            partial.Append(block, start, count - start);
            // Output without a line end is handed on in pieces instead of being held whole; a worker's record is far shorter.
            if (partial.Length >= LineCharacters) { owner.Keep(partial.ToString()); partial.Length = 0; }
        }

        public void Stop()
        {
            for (int turn = 0; turn < 40 && !ended; turn++)
            {
                IntPtr handle = OpenThread(1, false, id);
                if (handle != IntPtr.Zero)
                {
                    CancelSynchronousIo(handle);
                    CloseHandle(handle);
                }
                thread.Join(25);
            }
        }
    }
}

// The processes that have a file open, by the Restart Manager of Windows: what a removal that failed names.
public static class SosFileUsers
{
    [StructLayout(LayoutKind.Sequential)]
    struct Unique { public int Id; public System.Runtime.InteropServices.ComTypes.FILETIME Start; }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Info
    {
        public Unique Process;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)] public string Name;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string Service;
        public int Kind;
        public uint Status, Session;
        [MarshalAs(UnmanagedType.Bool)] public bool Restartable;
    }

    [DllImport("rstrtmgr.dll", CharSet = CharSet.Unicode)] static extern int RmStartSession(out uint session, int flags, StringBuilder key);
    [DllImport("rstrtmgr.dll")] static extern int RmEndSession(uint session);
    [DllImport("rstrtmgr.dll", CharSet = CharSet.Unicode)]
    static extern int RmRegisterResources(uint session, uint files, string[] names, uint applications, IntPtr first, uint services, IntPtr second);
    [DllImport("rstrtmgr.dll")] static extern int RmGetList(uint session, out uint needed, ref uint count, [In, Out] Info[] list, ref uint reasons);

    public static string[] Find(string path)
    {
        uint session;
        if (RmStartSession(out session, 0, new StringBuilder(64)) != 0) return new string[0];
        try
        {
            if (RmRegisterResources(session, 1, new[] { path }, 0, IntPtr.Zero, 0, IntPtr.Zero) != 0) return new string[0];
            uint needed, count = 16, reasons = 0;
            Info[] list = new Info[count];
            if (RmGetList(session, out needed, ref count, list, ref reasons) != 0) return new string[0];
            string[] found = new string[count];
            for (int index = 0; index < count; index++) found[index] = list[index].Name + " (PID " + list[index].Process.Id + ")";
            return found;
        }
        finally { RmEndSession(session); }
    }
}
