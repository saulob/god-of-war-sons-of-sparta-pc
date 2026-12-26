// The program tests\runner_performance_tests.ps1 starts: it prints, hangs, fails and leaves processes and files behind on request.
using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Threading;

static class Child
{
    static void Lines(TextWriter writer, string name, int count)
    {
        for (int index = 1; index <= count; index++) writer.WriteLine(name + " " + index + " " + new string('x', 60));
        writer.Flush();
    }

    static Process Start(string arguments)
    {
        return Process.Start(new ProcessStartInfo(Process.GetCurrentProcess().MainModule.FileName, arguments) { UseShellExecute = false, CreateNoWindow = true });
    }

    static int Main(string[] args)
    {
        int count = args.Length > 1 ? int.Parse(args[1]) : 0;
        StreamWriter output = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false), 4096);
        StreamWriter error = new StreamWriter(Console.OpenStandardError(), new UTF8Encoding(false), 4096);
        string temp = Path.GetTempPath();
        switch (args[0])
        {
            case "--version": output.WriteLine("clang version 1"); output.Flush(); return 0;
            case "out": Lines(output, "out", count); return 0;
            case "err": Lines(error, "err", count); return 0;
            case "both":
                Thread other = new Thread(delegate() { Lines(error, "err", count); });
                other.Start();
                Lines(output, "out", count);
                other.Join();
                return 7;
            case "raw": output.Write(new string('r', count)); output.Flush(); return 0;
            case "sleep": Thread.Sleep(count * 1000); return 0;
            case "hold":
                output.WriteLine("PID " + Start("sleep " + count).Id);
                output.Flush();
                return 0;
            case "hang":
                File.WriteAllText(Path.Combine(temp, "left by a hung program.txt"), "x");
                output.WriteLine("begun PID " + Start("sleep " + count).Id + " in " + temp);
                output.Flush();
                Thread.Sleep(count * 1000);
                return 0;
            case "lock":
                using (File.Open(args[2], FileMode.Create, FileAccess.Write, FileShare.None))
                {
                    output.WriteLine("locked");
                    output.Flush();
                    Thread.Sleep(count * 1000);
                }
                return 0;
            case "residue":
                output.WriteLine("  [fail] the first cause");
                output.Flush();
                File.WriteAllText(Path.Combine(temp, "residue.txt"), "x");
                return 1;
        }
        return 2;
    }
}
