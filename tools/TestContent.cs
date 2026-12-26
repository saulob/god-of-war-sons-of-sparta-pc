// What the result cache reads of the disk: content ids, content digests and change stamps of many files at once.
// Compiled in memory by _process.ps1 (C# 5: Windows PowerShell 5.1 loads it too).
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32.SafeHandles;

// What one text names: Has per question, Names per name pattern, Words of the set asked for; Id of the bytes it was read from.
public sealed class SosTextFacts
{
    public string Id;
    public bool[] Has;
    public string[][] Names;
    public string[] Words;
}

public static class SosContent
{
    [StructLayout(LayoutKind.Sequential)]
    struct BasicInfo { public long Created, Accessed, Written, Changed; public uint Attributes; }

    [StructLayout(LayoutKind.Sequential)]
    struct StandardInfo { public long Allocated, Size; public uint Links; public byte Deleting, Directory; }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern SafeFileHandle CreateFile(string name, uint access, uint share, IntPtr security, uint disposition, uint flags, IntPtr template);
    [DllImport("kernel32.dll")] static extern bool GetFileInformationByHandleEx(SafeFileHandle file, int kind, out BasicInfo info, int size);
    [DllImport("kernel32.dll")] static extern bool GetFileInformationByHandleEx(SafeFileHandle file, int kind, out StandardInfo info, int size);

    const uint ReadAttributes = 0x80;
    const uint ShareAll = 7;
    const uint OpenExisting = 3;

    static long hashed;
    static long hashedBytes;
    static long stamped;
    static long scanned;

    // How many files this process hashed (and their bytes), only asked the file system about, and searched for names.
    public static long Hashed { get { return Interlocked.Read(ref hashed); } }
    public static long HashedBytes { get { return Interlocked.Read(ref hashedBytes); } }
    public static long Stamped { get { return Interlocked.Read(ref stamped); } }
    public static long Scanned { get { return Interlocked.Read(ref scanned); } }

    public static string Hex(byte[] bytes) { return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant(); }

    static byte[] ReadAll(string path)
    {
        using (FileStream stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        using (MemoryStream copy = new MemoryStream((int)stream.Length))
        {
            stream.CopyTo(copy);
            return copy.ToArray();
        }
    }

    static string BlobId(byte[] content)
    {
        byte[] header = Encoding.ASCII.GetBytes("blob " + content.Length + "\0");
        using (SHA1 sha = SHA1.Create())
        {
            sha.TransformBlock(header, 0, header.Length, null, 0);
            sha.TransformFinalBlock(content, 0, content.Length);
            Interlocked.Increment(ref hashed);
            Interlocked.Add(ref hashedBytes, content.Length);
            return Hex(sha.Hash);
        }
    }

    // The id git gives this content, whatever git last recorded about the file.
    public static string BlobId(string path) { return BlobId(ReadAll(path)); }

    static readonly Dictionary<string, Regex> patterns = new Dictionary<string, Regex>();

    static Regex Compiled(string pattern)
    {
        Regex regex;
        lock (patterns)
            if (!patterns.TryGetValue(pattern, out regex)) patterns[pattern] = regex = new Regex(pattern, RegexOptions.Compiled | RegexOptions.CultureInvariant);
        return regex;
    }

    // What a pattern matches in a text (its first group where it has one), in lower case, each once.
    static string[] Names(string text, string pattern)
    {
        HashSet<string> found = new HashSet<string>();
        for (Match match = Compiled(pattern).Match(text); match.Success; match = match.NextMatch())
            found.Add((match.Groups.Count > 1 ? match.Groups[1] : match).Value.ToLowerInvariant());
        string[] names = new string[found.Count];
        found.CopyTo(names);
        return names;
    }

    // The entries of names (a case-insensitive set) that a text holds as whole words of letters, digits and underscores.
    static string[] Words(string text, HashSet<string> names)
    {
        HashSet<string> found = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        int start = -1;
        for (int index = 0; index <= text.Length; index++)
        {
            char value = index < text.Length ? text[index] : ' ';
            bool word = (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') || (value >= '0' && value <= '9') || value == '_';
            if (word) { if (start < 0) start = index; continue; }
            if (start < 0) continue;
            string name = text.Substring(start, index - start);
            if (names.Contains(name)) found.Add(name);
            start = -1;
        }
        string[] list = new string[found.Count];
        found.CopyTo(list);
        return list;
    }

    static void ForEach(int count, int workers, Action<int> work)
    {
        try { Parallel.For(0, count, new ParallelOptions { MaxDegreeOfParallelism = Math.Max(1, workers) }, work); }
        catch (AggregateException error) { throw error.Flatten().InnerExceptions[0]; }
    }

    // One id per path below root; null for a file that is not there. One that cannot be read throws.
    public static string[] BlobIds(string root, string[] paths, int workers)
    {
        string[] ids = new string[paths.Length];
        ForEach(paths.Length, workers, delegate(int index)
        {
            try { ids[index] = BlobId(Path.Combine(root, paths[index])); }
            catch (FileNotFoundException) { }
            catch (DirectoryNotFoundException) { }
        });
        return ids;
    }

    public static SosTextFacts Facts(string text, HashSet<string> words, string[] questions, string[] names)
    {
        SosTextFacts facts = new SosTextFacts { Has = new bool[questions.Length], Names = new string[names.Length][], Words = Words(text, words) };
        for (int index = 0; index < questions.Length; index++) facts.Has[index] = Compiled(questions[index]).IsMatch(text);
        for (int index = 0; index < names.Length; index++) facts.Names[index] = Names(text, names[index]);
        return facts;
    }

    // The facts of many files, each read once: Id is made from the same bytes as the text.
    public static SosTextFacts[] ReadFacts(string root, string[] paths, HashSet<string> words, string[] questions, string[] names, int workers)
    {
        SosTextFacts[] all = new SosTextFacts[paths.Length];
        ForEach(paths.Length, workers, delegate(int index)
        {
            byte[] content = ReadAll(Path.Combine(root, paths[index]));
            string text;
            using (StreamReader reader = new StreamReader(new MemoryStream(content), Encoding.UTF8, true)) text = reader.ReadToEnd();
            all[index] = Facts(text, words, questions, names);
            all[index].Id = BlobId(content);
            Interlocked.Increment(ref scanned);
        });
        return all;
    }

    public static string TextDigest(string text) { using (SHA256 sha = SHA256.Create()) return Hex(sha.ComputeHash(new UTF8Encoding(false).GetBytes(text))); }

    static string Digest(string path)
    {
        using (SHA256 sha = SHA256.Create())
        using (FileStream stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1 << 20))
        {
            string text = Hex(sha.ComputeHash(stream));
            Interlocked.Increment(ref hashed);
            Interlocked.Add(ref hashedBytes, stream.Length);
            return text;
        }
    }

    // SHA-256 of a file's content, 'missing' or 'unreadable'.
    public static string FileDigest(string path)
    {
        try { return Digest(path); }
        catch (FileNotFoundException) { return "missing"; }
        catch (DirectoryNotFoundException) { return "missing"; }
        catch (IOException) { return "unreadable"; }
        catch (UnauthorizedAccessException) { return "unreadable"; }
    }

    // Size, write time and NTFS change time. The last moves with every change of content, attributes, name or times and no
    // ordinary tool sets it back; it is 0 where the file system keeps none.
    public static string Stamp(string path)
    {
        BasicInfo basic;
        StandardInfo standard;
        Interlocked.Increment(ref stamped);
        using (SafeFileHandle file = CreateFile(path, ReadAttributes, ShareAll, IntPtr.Zero, OpenExisting, 0, IntPtr.Zero))
        {
            if (file.IsInvalid) return "missing";
            if (!GetFileInformationByHandleEx(file, 0, out basic, Marshal.SizeOf(typeof(BasicInfo)))) return "missing";
            if (!GetFileInformationByHandleEx(file, 1, out standard, Marshal.SizeOf(typeof(StandardInfo)))) return "missing";
        }
        return standard.Size + "|" + basic.Written + "|" + basic.Changed;
    }

    public static string[] Stamps(string root, string[] paths, int workers)
    {
        string[] stamps = new string[paths.Length];
        ForEach(paths.Length, workers, delegate(int index) { stamps[index] = Stamp(Path.Combine(root, paths[index])); });
        return stamps;
    }

    // The files below a folder, from the listing of the file system alone; what another process removes meanwhile is left out.
    public static FileInfo[] Files(string folder)
    {
        List<FileInfo> files = new List<FileInfo>();
        try { foreach (FileInfo file in new DirectoryInfo(folder).EnumerateFiles("*", SearchOption.AllDirectories)) files.Add(file); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return files.ToArray();
    }

    public static long[] FolderSizes(string[] folders, int workers)
    {
        long[] sizes = new long[folders.Length];
        ForEach(folders.Length, workers, delegate(int index) { foreach (FileInfo file in Files(folders[index])) sizes[index] += file.Length; });
        return sizes;
    }

    // Every file below a folder as "path|what it is", in ordinal order: its content digest, or its stamp when byContent is false
    // and the file system keeps change times.
    public static string[] Describe(string folder, bool byContent, int workers)
    {
        string prefix = folder.TrimEnd('\\', '/');
        string[] files = Directory.GetFiles(folder, "*", SearchOption.AllDirectories);
        string[] lines = new string[files.Length];
        ForEach(files.Length, workers, delegate(int index)
        {
            string stamp = byContent ? "|0" : Stamp(files[index]);
            string what = stamp.EndsWith("|0") ? Digest(files[index]) : stamp;
            if (what == "missing") throw new IOException(files[index] + " cannot be read");
            lines[index] = files[index].Substring(prefix.Length + 1) + "|" + what;
        });
        Array.Sort(lines, StringComparer.Ordinal);
        return lines;
    }
}

// The lines of a program's output for its verdict and report: all of them up to a limit, then the first, the last and every line
// that decides something. The complete output is in the log of the group.
public sealed class SosKeptLines
{
    readonly int half;
    readonly long halfSize;
    readonly Regex telling;
    readonly List<string> head = new List<string>();
    readonly Queue<KeyValuePair<long, string>> tail = new Queue<KeyValuePair<long, string>>();
    readonly List<KeyValuePair<long, string>> kept = new List<KeyValuePair<long, string>>();
    long headSize, tailSize, keptSize, count;

    public SosKeptLines(int limit, long characters, string pattern)
    {
        half = Math.Max(1, limit / 2);
        halfSize = Math.Max(1, characters / 2);
        telling = new Regex(pattern, RegexOptions.CultureInvariant);
    }

    public long Count { get { return count; } }

    public void AddRange(string[] lines) { foreach (string line in lines) Add(line); }

    public void Add(string line)
    {
        long number = count++;
        if (number == head.Count && head.Count < half && (headSize + line.Length <= halfSize || head.Count == 0))
        {
            head.Add(line);
            headSize += line.Length;
            return;
        }
        tail.Enqueue(new KeyValuePair<long, string>(number, line));
        tailSize += line.Length;
        while (tail.Count > half || (tailSize > halfSize && tail.Count > 1))
        {
            KeyValuePair<long, string> old = tail.Dequeue();
            tailSize -= old.Value.Length;
            if (kept.Count < half && keptSize + old.Value.Length <= halfSize && telling.IsMatch(old.Value))
            {
                kept.Add(old);
                keptSize += old.Value.Length;
            }
        }
    }

    public string[] ToArray()
    {
        List<string> all = new List<string>(head);
        long next = head.Count;
        foreach (IEnumerable<KeyValuePair<long, string>> part in new IEnumerable<KeyValuePair<long, string>>[] { kept, tail })
            foreach (KeyValuePair<long, string> line in part)
            {
                if (line.Key > next) all.Add("(" + (line.Key - next) + " lines left out here)");
                all.Add(line.Value);
                next = line.Key + 1;
            }
        return all.ToArray();
    }
}
