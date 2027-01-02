// The program players start. Without arguments it shows the window until the game is built, and
// from then on starts the game.
//   --prepare [--game=<folder>] [--data <folder>]   builds the game without a window
//   --play [--data <folder>]                        starts the game that was built
// Exit codes: 0 done, 1 could not be done, 2 unknown arguments, 20 the game is not built yet.
// --play ends with the game's own code.
using System;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

static class Start
{
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();
    [DllImport("kernel32.dll")] static extern bool SetStdHandle(int which, IntPtr handle);

    // "--name value" or "--name=value"
    static string Value(string[] a, string name)
    {
        for (int i = 0; i < a.Length; ++i)
            if (a[i].StartsWith(name + "=", StringComparison.Ordinal)) return a[i].Substring(name.Length + 1);
            else if (a[i] == name && i + 1 < a.Length) return a[i + 1];
        return null;
    }

    static readonly StreamWriter Out = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false)) { AutoFlush = true };
    static void Say(string line) { lock (Out) Out.WriteLine(line.Replace("\r", "").Replace("\n", " ")); }

    [STAThread]
    static int Main(string[] a)
    {
        try
        {
            string data = Builder.Folder(Value(a, "--data"));
            if (a.Contains("--prepare")) return Prepare(Value(a, "--game"), data);
            if (a.Contains("--play")) return Play(data);
            if (a.Length > 0 && !(a[0].StartsWith("--data", StringComparison.Ordinal))) { Say("Unknown option: " + a[0] + ". Use --prepare, --play or no option."); return 2; }
            if (Builder.Current(data)) return Play(data);
            SetProcessDPIAware();
            Application.EnableVisualStyles(); Application.SetCompatibleTextRenderingDefault(false);
            var window = new Setup(data);
            Application.Run(window);
            return window.Play ? Play(data) : 0;
        }
        catch (Exception e)
        {
            Say(e is Failure ? e.Message : "Something went wrong: " + e.Message);
            if (a.Length == 0) MessageBox.Show(e.Message, "Raving Recomp", MessageBoxButtons.OK, MessageBoxIcon.Error);
            return 1;
        }
    }

    static int Prepare(string game, string data)
    {
        Say("progress 0.01 Checking your copy");
        if (File.Exists(Path.Combine(data, "built.txt")) && Builder.Current(data)) { Say("progress 1 Already built"); return 0; }
        // Without a copy from the player, the files that the last build kept are used.
        bool kept = string.IsNullOrWhiteSpace(game);
        string root = GameCopy.Root(kept ? Path.Combine(data, "DATA") : game), wrong = kept && root == null ? "Choose the folder with your extracted copy of the game." : GameCopy.Problem(root);
        if (wrong != null) { Say("wrong-input game " + wrong); return 1; }
        wrong = Builder.Problem(root, data);
        if (wrong != null) { Say(wrong); return 1; }
        string last = "";
        var builder = new Builder { Game = root, Data = data };
        builder.Report = (what, part) =>
        {
            string line = "progress " + Math.Min(0.99, 0.01 + part / 100).ToString("0.00", CultureInfo.InvariantCulture) + " " + what;
            lock (Out) { if (line != last) Say(line); last = line; }
        };
        builder.Run();
        Say("progress 1 Ready to play");
        return 0;
    }

    static int Play(string data)
    {
        string program = Path.Combine(data, Builder.Program);
        if (Builder.Built(data) == null) { Say("The game is not built yet. Set it up again."); return 20; }
        KeepLogs(data);
        // The game writes its own log only when its output isn't going somewhere already.
        foreach (int which in new[] { -10, -11, -12 }) SetStdHandle(which, IntPtr.Zero);
        int code;
        using (var p = Process.Start(new ProcessStartInfo(program, "\"" + Path.Combine(data, "DATA") + "\"") { WorkingDirectory = data, UseShellExecute = false, CreateNoWindow = true }))
        {
            p.WaitForExit(); code = p.ExitCode;
        }
        // For online play the game starts itself anew and ends, so wait for that one too.
        for (Process next; (next = Running(program)) != null; ) using (next)
            try { var held = next.Handle; next.WaitForExit(); code = next.ExitCode; }    // without the handle its code is lost
            catch (InvalidOperationException) { code = 0; }
        KeepLogs(data);
        return code;
    }

    static Process Running(string program)
    {
        return Process.GetProcessesByName(Path.GetFileNameWithoutExtension(program)).FirstOrDefault(p =>
        {
            try { return string.Equals(p.MainModule.FileName, program, StringComparison.OrdinalIgnoreCase); }
            catch (Exception) { return false; }              // another user's program, or one that just ended
        });
    }

    // Launchers look for *.log in the folder "logs"; the game writes *.txt beside itself.
    static void KeepLogs(string data)
    {
        string logs = Path.Combine(data, "logs");
        foreach (var name in new[] { "game-log-old", "game-log", "online-log-before", "online-log" })
            try
            {
                string from = Path.Combine(data, name + ".txt");
                if (File.Exists(from)) { Directory.CreateDirectory(logs); File.Copy(from, Path.Combine(logs, name + ".log"), true); }
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
    }
}
