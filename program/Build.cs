// Builds the game from the player's copy. The window and --prepare only call Run and show what it reports.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

class Failure : Exception { public Failure(string message) : base(message) { } }

static class GameCopy
{
    struct Item { public string Path, Print; public long Size; }
    static Item[] items;

    static Item[] Items
    {
        get
        {
            if (items == null)
                using (var r = new StreamReader(Assembly.GetExecutingAssembly().GetManifestResourceStream("game-files.txt")))
                    items = r.ReadToEnd().Split(new[] { '\n' }, StringSplitOptions.RemoveEmptyEntries).Select(l => l.TrimEnd('\r').Split('\t'))
                        .Select(p => new Item { Path = p[0], Size = long.Parse(p[1]), Print = p[2] }).ToArray();
            return items;
        }
    }
    public static long Size { get { return Items.Sum(i => i.Size); } }

    // The size and three samples: reading all 3.8 GB would take minutes on a hard disk.
    public static string Print(string file)
    {
        const int piece = 65536;
        using (var sha = SHA1.Create())
        using (var f = File.OpenRead(file))
        {
            var data = new MemoryStream(); var b = new byte[piece];
            data.Write(BitConverter.GetBytes(f.Length), 0, 8);
            bool whole = f.Length <= 4 << 20;
            foreach (long at in whole ? new long[] { 0 } : new[] { 0, f.Length / 2, f.Length - piece })
            {
                f.Position = at; int n; long left = whole ? f.Length : piece;
                while (left > 0 && (n = f.Read(b, 0, (int)Math.Min(piece, left))) > 0) { data.Write(b, 0, n); left -= n; }
            }
            data.Position = 0;
            return BitConverter.ToString(sha.ComputeHash(data)).Replace("-", "").ToLowerInvariant();
        }
    }

    // The folder that holds "sys" and "files", from whatever the player pointed at.
    public static string Root(string chosen)
    {
        if (string.IsNullOrWhiteSpace(chosen)) return null;
        try
        {
            string p = Path.GetFullPath(chosen.Trim().Trim('"')), up = Path.GetDirectoryName(p.TrimEnd('\\'));
            return new[] { p, Path.Combine(p, "DATA"), up }.FirstOrDefault(d => d != null && File.Exists(Path.Combine(d, @"sys\main.dol")) && Directory.Exists(Path.Combine(d, "files")));
        }
        catch (Exception e) { if (e is ArgumentException || e is NotSupportedException || e is IOException) return null; throw; }
    }

    // Null when the copy is complete, or else what is wrong, in words for the player.
    public static string Problem(string root)
    {
        if (root == null) return "That folder does not hold an extracted copy of the game. It should have two folders in it named \"sys\" and \"files\".";
        var missing = Items.Where(i => { var f = new FileInfo(Path.Combine(root, i.Path)); return !f.Exists || f.Length != i.Size; }).Select(i => i.Path).ToArray();
        if (missing.Contains(@"sys\main.dol") || missing.Length > Items.Length / 2)
            return "This is a different game or a different version. Raving Recomp needs Rayman Raving Rabbids 2 for the Wii, North American version (disc ID RY2E41).";
        if (missing.Length > 0)
            return "This copy is not complete: " + missing[0] + (missing.Length > 1 ? " and " + (missing.Length - 1) + " more files are" : " is") + " missing or the wrong size. Extract the disc again.";
        var damaged = Items.FirstOrDefault(i => Print(Path.Combine(root, i.Path)) != i.Print);
        if (damaged.Path != null)
            return damaged.Path == @"sys\main.dol" ? "The game's program has been changed. Raving Recomp needs an unmodified copy." : "This file does not match the original disc: " + damaged.Path + ". Extract the disc again.";
        return null;
    }

    public static bool Complete(string root) { return Items.All(i => { var f = new FileInfo(Path.Combine(root, i.Path)); return f.Exists && f.Length == i.Size; }); }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool CreateHardLink(string made, string existing, IntPtr security);

    public static bool SameDrive(string a, string b) { return string.Equals(Path.GetPathRoot(Path.GetFullPath(a)), Path.GetPathRoot(Path.GetFullPath(b)), StringComparison.OrdinalIgnoreCase); }

    // On the same drive the files are linked and take no more space. Neither copy depends on the other.
    public static void Bring(string root, string target, Action<double> progress, CancellationToken stop)
    {
        long done = 0, all = Size; var b = new byte[1 << 20];
        foreach (var i in Items)
        {
            string from = Path.Combine(root, i.Path), to = Path.Combine(target, i.Path);
            Directory.CreateDirectory(Path.GetDirectoryName(to));
            if (string.Equals(Path.GetFullPath(from), Path.GetFullPath(to), StringComparison.OrdinalIgnoreCase)) continue;
            File.Delete(to);
            if (!CreateHardLink(to, from, IntPtr.Zero))
                using (var r = File.OpenRead(from))
                using (var w = File.Create(to))
                    for (int n; (n = r.Read(b, 0, b.Length)) > 0; ) { stop.ThrowIfCancellationRequested(); w.Write(b, 0, n); done += n; progress((double)done / all); }
            else { done += i.Size; progress((double)done / all); }
            stop.ThrowIfCancellationRequested();
        }
    }

    // Only when a release is put together.
    public static void WriteList(string root, string target)
    {
        var files = Directory.GetFiles(Path.Combine(root, "files"), "*", SearchOption.AllDirectories)
            .Concat(new[] { "main.dol", "boot.bin", "bi2.bin", "fst.bin", "apploader.img" }.Select(n => Path.Combine(root, "sys", n)));
        File.WriteAllLines(target, files.Select(f => f.Substring(root.TrimEnd('\\').Length + 1) + "\t" + new FileInfo(f).Length + "\t" + Print(f)).OrderBy(l => l, StringComparer.Ordinal));
    }
}

class Builder
{
    public string Game, Data;                         // the player's copy; the one folder for everything that is made
    public Action<string, double> Report = (what, part) => { };
    public CancellationToken Stop;

    const string Work = "setup-files", Mark = "built.txt";
    public const string Program = "game.exe";
    static readonly string Here = AppDomain.CurrentDomain.BaseDirectory, Parts = Path.Combine(Here, "build-files");
    string log;

    // What the launcher passes, or else "data" beside this program.
    public static string Folder(string given)
    {
        if (string.IsNullOrWhiteSpace(given)) given = Environment.GetEnvironmentVariable("RECOMPLAUNCHER_DATA");
        return Path.GetFullPath(string.IsNullOrWhiteSpace(given) ? Path.Combine(Here, "data") : given).TrimEnd('\\', '/');
    }

    public static string Version { get { return Assembly.GetExecutingAssembly().GetName().Version.ToString(2); } }
    // Changes whenever anything the game is made from changes. build.py writes it.
    static string Id { get { return File.ReadAllText(Path.Combine(Parts, "build-id.txt")).Trim(); } }
    // The version that was built in this folder, or null.
    public static string Built(string data)
    {
        string mark = Path.Combine(data, Mark);
        return !File.Exists(mark) || !File.Exists(Path.Combine(data, Program)) ? null : File.ReadAllLines(mark)[0];
    }
    // Is the finished game this release's, with nothing missing?
    public static bool Current(string data)
    {
        return Built(data) != null && File.ReadAllLines(Path.Combine(data, Mark)).Contains("Build " + Id)
            && File.Exists(Path.Combine(data, "control-text.txt")) && Directory.Exists(Path.Combine(data, "bink-audio")) && GameCopy.Complete(Path.Combine(data, "DATA"));
    }

    // Windows lets nobody write to a program that is running.
    static bool Running(string folder)
    {
        string program = Path.Combine(folder, Program);
        if (!File.Exists(program)) return false;
        try { using (File.Open(program, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) return false; }
        catch (IOException) { return true; }
        catch (UnauthorizedAccessException) { return true; }
    }
    const string Close = "Raving Recomp is open. Close the game and try again.";

    public static string Problem(string game, string data)
    {
        if (!File.Exists(Path.Combine(Parts, "build-files.txt"))) return "The folder \"build-files\" is missing. Extract the whole zip first, then start RavingRecomp.exe from there.";
        if (data.Any(c => c > 126)) return "Move Raving Recomp to a folder whose name has only plain English letters. The game can't start from the other ones.";
        if (data.Length > 120) return "Move Raving Recomp to a folder with a shorter name.";
        if ((data + "\\").StartsWith(game.TrimEnd('\\') + "\\", StringComparison.OrdinalIgnoreCase)) return "Move Raving Recomp out of your copy of the game.";
        if (Running(data)) return Close;
        try
        {
            if (new DriveInfo(Path.GetPathRoot(data)).AvailableFreeSpace < Need(game, data)) return "There is not enough room on that drive. Building the game needs " + Gigabytes(Need(game, data)) + ".";
        }
        catch (Exception e) { if (e is IOException || e is ArgumentException) return "Raving Recomp can't use that drive."; throw; }
        return null;
    }
    // Compiling takes 2.5 GB for a while, given back at the end.
    public static long Need(string game, string data) { return (GameCopy.SameDrive(game, data) ? 0 : GameCopy.Size) + (5L << 29); }
    public static string Gigabytes(long n) { return (n / 1073741824.0).ToString("0.0", System.Globalization.CultureInfo.InvariantCulture) + " GB"; }

    string In(params string[] p) { return Path.Combine(new[] { Data }.Concat(p).ToArray()); }

    public void Run()
    {
        string work = In(Work);
        Directory.CreateDirectory(In("logs"));
        log = In(@"logs\setup.log");
        FileStream only;                              // Windows lets go of it however this program ends
        try { only = new FileStream(In("setup.lock"), FileMode.Create, FileAccess.Write, FileShare.None, 1, FileOptions.DeleteOnClose); }
        catch (IOException) { throw new Failure("Raving Recomp is already building the game. Wait until it is done."); }
        using (only)
        {
            SetThreadExecutionState(0x80000001);      // no sleep while it works
            File.WriteAllText(log, "Raving Recomp " + Version + ", build " + Id + "\r\n");
            try
            {
                Clear(work); Directory.CreateDirectory(work);
                Step("Getting the tools ready", 0, 5, p => Unpack(work, p));
                Step("Bringing in your game files", 5, 15, p => GameCopy.Bring(Game, In("DATA"), p, Stop));
                Step("Reading the game's program", 15, 18, p =>
                {
                    Do(work, @"tools\nwiirecomp.exe", "recompile.toml");
                    Generated.Finish(Path.Combine(work, "generated"), Path.Combine(work, @"edits\before"), Path.Combine(work, @"edits\after"));
                });
                Step("Recompiling the game for this PC", 18, 90, p => Compile(work, p));
                Step("Putting the program together", 90, 93, p => Link(work));
                Step("Preparing the text and sound", 93, 98, p => TextAndSound(work, p));
                Step("Finishing", 98, 100, p => Swap(work));
            }
            catch (Exception e) { Note(e.ToString()); throw; }
            finally
            {
                SetThreadExecutionState(0x80000000);
                try { Clear(work); } catch (IOException) { } catch (UnauthorizedAccessException) { }
            }
        }
    }
    [DllImport("kernel32.dll")] static extern uint SetThreadExecutionState(uint flags);

    // Everything is made in setup-files\new first, so a game that is there keeps working until here.
    // If one file can't be replaced, all the old ones come back. built.txt goes first and comes
    // last, so a mix left by a power cut never counts as finished.
    void Swap(string work)
    {
        if (Running(Data)) throw new Failure(Close);
        string made = Path.Combine(work, "new"), old = Path.Combine(work, "old"), mark = In(Mark);
        string before = File.Exists(mark) ? File.ReadAllText(mark) : null;
        var undo = new Stack<Action>();
        try
        {
            File.Delete(mark);
            foreach (var f in Directory.GetFiles(made, "*", SearchOption.AllDirectories))
            {
                string name = f.Substring(made.Length + 1), to = In(name), kept = Path.Combine(old, name);
                Directory.CreateDirectory(Path.GetDirectoryName(to)); Directory.CreateDirectory(Path.GetDirectoryName(kept));
                if (File.Exists(to)) { File.Move(to, kept); undo.Push(() => File.Move(kept, to)); }
                File.Move(f, to); undo.Push(() => File.Delete(to));
            }
            File.WriteAllText(mark, Version + "\r\nBuild " + Id + "\r\n");
        }
        catch (Exception e)
        {
            while (undo.Count > 0) undo.Pop()();
            if (before != null) File.WriteAllText(mark, before);
            if (!(e is IOException || e is UnauthorizedAccessException)) throw;
            Note(e.ToString()); throw new Failure("A file could not be replaced. Close the game and everything that uses its folder, then try again. " + e.Message);
        }
    }

    void Step(string what, double from, double to, Action<Action<double>> act)
    {
        Stop.ThrowIfCancellationRequested();
        var watch = Stopwatch.StartNew();
        Report(what, from);
        act(p => Report(what, from + (to - from) * p));
        Note(what + ": " + watch.Elapsed.TotalSeconds.ToString("0.0") + " s");
    }
    void Note(string line) { if (log != null) lock (this) File.AppendAllText(log, line + "\r\n"); }

    // The tools work on the files beside them, so they get a folder of links (or copies).
    void Unpack(string work, Action<double> progress)
    {
        var files = File.ReadAllLines(Path.Combine(Parts, "build-files.txt")); int done = 0;
        foreach (var name in files)
        {
            Stop.ThrowIfCancellationRequested();
            string from = Path.Combine(Parts, name), to = Path.Combine(work, name);
            if (!File.Exists(from)) throw new Failure("A file is missing: build-files\\" + name + ". Extract the zip again. If it is gone again, look in your antivirus program.");
            Directory.CreateDirectory(Path.GetDirectoryName(to));
            if (!GameCopy.CreateHardLink(to, from, IntPtr.Zero)) File.Copy(from, to);
            progress((double)++done / files.Length);
        }
        Directory.CreateDirectory(Path.Combine(work, "temp"));
        Directory.CreateDirectory(Path.Combine(work, "generated"));
        Directory.CreateDirectory(Path.Combine(work, "made"));
        Directory.CreateDirectory(Path.Combine(work, @"new\bink-audio"));
    }

    // Runs one of our tools without a window and fails with what it said.
    string Do(string folder, string tool, string arguments)
    {
        Stop.ThrowIfCancellationRequested();
        var said = new StringBuilder();
        using (var p = new Process())
        {
            p.StartInfo = new ProcessStartInfo(Path.Combine(folder, tool), arguments)
            { WorkingDirectory = folder, UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true };
            // Settings of a compiler the player already has would change the program.
            foreach (var v in new[] { "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "LIBRARY_PATH", "COMPILER_PATH", "CCC_OVERRIDE_OPTIONS", "CL", "LINK" }) p.StartInfo.EnvironmentVariables.Remove(v);
            p.StartInfo.EnvironmentVariables["TEMP"] = p.StartInfo.EnvironmentVariables["TMP"] = Path.Combine(folder, "temp");
            DataReceivedEventHandler hear = (s, e) => { if (e.Data != null) lock (said) if (said.Length < 20000) said.AppendLine(e.Data); };
            p.OutputDataReceived += hear; p.ErrorDataReceived += hear;
            p.Start();
            try { p.PriorityClass = ProcessPriorityClass.BelowNormal; } catch (InvalidOperationException) { }
            p.BeginOutputReadLine(); p.BeginErrorReadLine();
            using (Stop.Register(() => { try { p.Kill(); } catch (Exception) { } })) p.WaitForExit();
            Stop.ThrowIfCancellationRequested();
            if (p.ExitCode != 0)
            {
                Note(tool + " " + arguments + "\r\nended with " + p.ExitCode + "\r\n" + said);
                throw new Failure("The game could not be built. The details are in " + log);
            }
        }
        return said.ToString();
    }

    void Compile(string work, Action<double> progress)
    {
        // Largest first, so no long file is left for the end. Each compiler needs up to 1 GB.
        var files = new DirectoryInfo(Path.Combine(work, "generated")).GetFiles("*.cpp").OrderByDescending(f => f.Length).ToArray();
        string flags = File.ReadAllText(Path.Combine(work, "compile.txt")).Trim();
        int most = (int)Math.Max(1, Math.Min(Environment.ProcessorCount - 1, Memory() / (5L << 28)));
        Note("Compilers at a time: " + most);
        double done = 0, all = files.Sum(f => f.Length);
        try
        {
            Parallel.ForEach(System.Collections.Concurrent.Partitioner.Create(files, System.Collections.Concurrent.EnumerablePartitionerOptions.NoBuffering),
                new ParallelOptions { MaxDegreeOfParallelism = most, CancellationToken = Stop }, f =>
            {
                string name = Path.GetFileNameWithoutExtension(f.Name);
                Do(work, @"toolchain\bin\clang++.exe", flags + " -c generated/" + name + ".cpp -o made/" + name + ".o");
                lock (files) { done += f.Length; progress(done / all); }
            });
        }
        catch (AggregateException e)
        {
            Stop.ThrowIfCancellationRequested();
            throw e.Flatten().InnerExceptions.FirstOrDefault(x => x is Failure) ?? e;
        }
    }

    void Link(string work)
    {
        // A fixed order makes the same program on every PC, which online play checks.
        var made = Directory.GetFiles(Path.Combine(work, "made"), "*.o").Select(Path.GetFileName).OrderBy(n => n, StringComparer.Ordinal);
        File.WriteAllText(Path.Combine(work, "link.rsp"), string.Join("\n", made.Select(n => "made/" + n)) + "\n");
        Do(work, @"toolchain\bin\clang++.exe", "@link.rsp " + File.ReadAllText(Path.Combine(work, "link.txt")).Trim());
        File.Move(Path.Combine(work, "RavingRecomp.exe"), Path.Combine(work, "new", Program));
        Note("Program: " + GameCopy.Print(Path.Combine(work, "new", Program)));
    }

    void TextAndSound(string work, Action<double> progress)
    {
        int missing = GameText.Make(In(@"DATA\files\Rayman4.bf"), Path.Combine(work, "control-text.recipe"), Path.Combine(work, @"new\control-text.txt"));
        if (missing > 0) throw new Failure("Some of the game's text could not be read. Extract the disc again.");
        var movies = Directory.GetFiles(In(@"DATA\files\videos"), "INTRO*.bik"); int done = 0;
        Parallel.ForEach(movies, new ParallelOptions { MaxDegreeOfParallelism = Math.Max(1, Math.Min(4, Environment.ProcessorCount - 1)) }, m =>
        {
            if (!Stop.IsCancellationRequested) MovieSound.Make(m, Path.Combine(work, @"new\bink-audio", Path.GetFileName(m) + ".nwa"));
            lock (movies) progress((double)++done / movies.Length);
        });
    }

    // Tools of a run that was just stopped may need a moment to end.
    static void Clear(string folder)
    {
        for (int i = 0; Directory.Exists(folder); ++i)
            try { Directory.Delete(folder, true); }
            catch (Exception e) { if (i == 10 || !(e is IOException || e is UnauthorizedAccessException)) throw; Thread.Sleep(300); }
    }

    [StructLayout(LayoutKind.Sequential)]
    struct MemoryStatus { public int Length, Load; public long Total, Free, TotalPage, FreePage, TotalVirtual, FreeVirtual, Extended; }
    [DllImport("kernel32.dll")] static extern bool GlobalMemoryStatusEx(ref MemoryStatus s);
    static long Memory() { var s = new MemoryStatus { Length = 64 }; return GlobalMemoryStatusEx(ref s) ? s.Free : 0; }
}
