// The Setup window. Its layout and the order of its pages follow the installer of the
// original PC game: gold strips, a picture on the left, Back, Next and Cancel below.
// The pictures are our own and are drawn here.
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Forms;

[assembly: AssemblyTitle("Raving Recomp")]
[assembly: AssemblyProduct("Raving Recomp")]

class GoldButton : Button
{
    bool down, over;
    public GoldButton() { SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer, true); }
    protected override void OnMouseDown(MouseEventArgs e) { down = true; Invalidate(); base.OnMouseDown(e); }
    protected override void OnMouseUp(MouseEventArgs e) { down = false; Invalidate(); base.OnMouseUp(e); }
    protected override void OnMouseEnter(EventArgs e) { over = true; Invalidate(); base.OnMouseEnter(e); }
    protected override void OnMouseLeave(EventArgs e) { over = down = false; Invalidate(); base.OnMouseLeave(e); }
    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics; var r = ClientRectangle;
        g.Clear(Parent is Strip ? Color.FromArgb(236, 176, 32) : Color.White);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        r.Width -= 1; r.Height -= 1;
        using (var p = Art.Round(r, Height / 4))
        using (var fill = new LinearGradientBrush(ClientRectangle, down ? Color.FromArgb(214, 214, 220) : Color.White, down ? Color.FromArgb(240, 240, 244) : over && Enabled ? Color.FromArgb(255, 232, 160) : Color.FromArgb(206, 208, 216), 90f))
        using (var edge = new Pen(Enabled ? Color.FromArgb(70, 62, 48) : Color.FromArgb(150, 140, 116)))
        { g.FillPath(fill, p); g.DrawPath(edge, p); }
        g.SmoothingMode = SmoothingMode.Default;
        TextRenderer.DrawText(g, Text, Font, new Rectangle(0, down ? 1 : 0, Width, Height), Enabled ? Color.Black : Color.FromArgb(100, 100, 100),
            TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | (ShowKeyboardCues ? 0 : TextFormatFlags.HidePrefix));
        if (Focused && ShowFocusCues) { var f = ClientRectangle; f.Inflate(-4, -4); ControlPaint.DrawFocusRectangle(g, f); }
    }
}

class Strip : Panel
{
    public bool Upper;
    public Strip() { DoubleBuffered = true; }
    protected override void OnPaintBackground(PaintEventArgs e) { Art.Gold(e.Graphics, ClientRectangle, Upper); }
}

class Side : Panel
{
    public Side() { DoubleBuffered = true; }
    protected override void OnPaintBackground(PaintEventArgs e) { Art.Side(e.Graphics, ClientRectangle); }
}

static class Art
{
    public static GraphicsPath Round(Rectangle r, int c)
    {
        var p = new GraphicsPath(); int d = Math.Max(2, c * 2);
        p.AddArc(r.X, r.Y, d, d, 180, 90); p.AddArc(r.Right - d, r.Y, d, d, 270, 90); p.AddArc(r.Right - d, r.Bottom - d, d, d, 0, 90); p.AddArc(r.X, r.Bottom - d, d, d, 90, 90);
        p.CloseFigure(); return p;
    }

    public static void Gold(Graphics g, Rectangle r, bool top)
    {
        if (r.Height < 1 || r.Width < 1) return;
        using (var b = new LinearGradientBrush(new Rectangle(0, -1, 10, r.Height + 2), Color.Black, Color.Black, 90f))
        {
            b.InterpolationColors = new ColorBlend { Colors = new[] { Color.FromArgb(168, 112, 6), Color.FromArgb(252, 200, 60), Color.FromArgb(240, 182, 36), Color.FromArgb(222, 158, 18), Color.FromArgb(150, 100, 8) }, Positions = new[] { 0f, 0.09f, 0.45f, 0.93f, 1f } };
            g.FillRectangle(b, r);
        }
        if (!top) return;
        // A plunger looks over the edge.
        g.SmoothingMode = SmoothingMode.AntiAlias;
        float s = r.Height / 59f; var state = g.Save();
        g.TranslateTransform(r.Width - 96 * s, 62 * s); g.RotateTransform(-24); g.ScaleTransform(s * 1.05f, s * 1.05f);
        Plunger(g, Color.FromArgb(196, 52, 34), Color.FromArgb(176, 120, 66), Color.FromArgb(70, 30, 16), false);
        g.Restore(state); g.SmoothingMode = SmoothingMode.Default;
    }

    // Cup upwards, its middle near (0, -32); the stick runs down from there.
    static void Plunger(Graphics g, Color cup, Color stick, Color line, bool cutOut)
    {
        using (var outline = new GraphicsPath(FillMode.Winding))
        using (var body = new GraphicsPath())
        using (var handle = new GraphicsPath())
        {
            handle.AddArc(-6, 98, 12, 12, 0, 180); handle.AddLine(-6, 100, -6, -14); handle.AddLine(6, -14, 6, 100); handle.CloseFigure();
            body.AddBezier(-34, -42, -30, -14, -16, -14, -12, -6); body.AddLine(-12, -6, 12, -6); body.AddBezier(12, -6, 16, -14, 30, -14, 34, -42);
            body.AddBezier(34, -42, 20, -54, -20, -54, -34, -42); body.CloseFigure();
            using (var pen = new Pen(line, 2.4f) { LineJoin = LineJoin.Round })
            using (var a = new SolidBrush(cup)) using (var b = new SolidBrush(stick))
            {
                g.FillPath(b, handle); if (!cutOut) g.DrawPath(pen, handle);
                g.FillPath(a, body); if (!cutOut) { g.DrawPath(pen, body); g.DrawBezier(pen, -34, -42, -20, -31, 20, -31, 34, -42); }
            }
        }
    }

    public static void Side(Graphics g, Rectangle r)
    {
        if (r.Height < 1 || r.Width < 1) return;
        using (var b = new LinearGradientBrush(new Rectangle(0, -1, r.Width, r.Height + 2), Color.FromArgb(74, 88, 108), Color.FromArgb(34, 46, 62), 65f)) g.FillRectangle(b, r);
        g.SmoothingMode = SmoothingMode.AntiAlias;
        float s = r.Width / 151f; g.ScaleTransform(s, s);
        var rnd = new Random(7);
        for (int i = 0; i < 46; ++i)                       // worn paint
            using (var b = new SolidBrush(Color.FromArgb(9, i % 3 == 0 ? Color.Black : Color.White)))
            { float w = 16 + rnd.Next(70); g.FillEllipse(b, rnd.Next(-30, 150), rnd.Next(-20, 400), w, w * (0.5f + (float)rnd.NextDouble())); }

        // The name on a splash of yellow paint.
        using (var paint = new SolidBrush(Color.FromArgb(250, 196, 20)))
        {
            var p = new GraphicsPath(FillMode.Winding);
            p.AddClosedCurve(new[] { new PointF(8, 46), new PointF(20, 30), new PointF(42, 33), new PointF(58, 20), new PointF(80, 28), new PointF(104, 19), new PointF(122, 31), new PointF(142, 34), new PointF(139, 58), new PointF(146, 78), new PointF(136, 98), new PointF(112, 99), new PointF(92, 108), new PointF(66, 101), new PointF(38, 107), new PointF(14, 98), new PointF(10, 76), new PointF(4, 62) }, 0.55f);
            foreach (var d in new[] { new[] { 28, 98, 30 }, new[] { 84, 100, 19 }, new[] { 120, 94, 36 } })
            { p.AddRectangle(new RectangleF(d[0], d[1], 7, d[2])); p.AddEllipse(d[0] - 1, d[1] + d[2] - 5, 9, 11); }
            g.FillPath(paint, p); p.Dispose();
        }
        Word(g, "RAVING", 75, 53, 31, -5); Word(g, "RECOMP", 77, 84, 27, -3);

        // A shape to cut out, with scissors at work.
        var state = g.Save();
        g.TranslateTransform(66, 208); g.RotateTransform(-33); g.ScaleTransform(1.25f, 1.25f);
        Plunger(g, Color.White, Color.White, Color.White, true);
        using (var cut = new Pen(Color.White, 1.1f) { DashPattern = new[] { 4f, 3f } })
        {
            g.DrawBezier(cut, -40, -43, -36, -10, -20, -10, -17, -1); g.DrawLine(cut, -17, -1, -11, -1); g.DrawLine(cut, -11, -1, -11, 104); g.DrawArc(cut, -11, 93, 22, 22, 0, 180);
            g.DrawLine(cut, 11, 104, 11, -1); g.DrawLine(cut, 11, -1, 17, -1); g.DrawBezier(cut, 17, -1, 20, -10, 36, -10, 40, -43); g.DrawBezier(cut, 40, -43, 24, -61, -24, -61, -40, -43);
        }
        using (var pen = new Pen(Color.White, 1.5f))        // scissors
        {
            g.TranslateTransform(12, 62); g.RotateTransform(12);
            g.DrawEllipse(pen, 8, 9, 7, 7); g.DrawEllipse(pen, -1, 14, 7, 7);
            g.DrawLine(pen, 9, 10, -3, -5); g.DrawLine(pen, 3, 14, 3, -5);
        }
        g.Restore(state);
        using (var f = new Font("Tahoma", 8.5f, GraphicsUnit.Pixel)) using (var c = new StringFormat { Alignment = StringAlignment.Center }) using (var b = new SolidBrush(Color.FromArgb(214, 222, 232)))
            g.DrawString("A free fan project.\nNot made or approved by\nUbisoft or Nintendo.", f, b, new RectangleF(0, 354, 151, 40), c);
        g.ResetTransform(); g.SmoothingMode = SmoothingMode.Default;
    }

    static void Word(Graphics g, string text, float x, float y, float size, float turn)
    {
        var state = g.Save(); g.TranslateTransform(x, y); g.RotateTransform(turn);
        using (var p = new GraphicsPath()) using (var c = new StringFormat { Alignment = StringAlignment.Center, LineAlignment = StringAlignment.Center })
        using (var family = new FontFamily("Arial"))
        {
            for (int i = 0; i < text.Length; ++i)          // letters that can't stand still
                using (var l = new GraphicsPath()) using (var m = new Matrix())
                {
                    l.AddString(text[i].ToString(), family, (int)FontStyle.Bold, size + (i % 2 == 0 ? 2 : -2), new PointF(0, 0), c);
                    m.Translate((i - (text.Length - 1) / 2f) * size * 0.70f, i % 2 == 0 ? -1 : 1.5f); m.Rotate(new[] { -5, 4, -3, 6, -4, 5 }[i % 6]);
                    l.Transform(m); p.AddPath(l, false);
                }
            using (var dark = new Pen(Color.FromArgb(24, 26, 32), size * 0.24f) { LineJoin = LineJoin.Round }) g.DrawPath(dark, p);
            g.FillPath(Brushes.White, p);
        }
        g.Restore(state);
    }
}

class Setup : Form
{
    enum Page { Welcome, Licence, Game, Ready, Working, Done }

    readonly float s;
    readonly Font plain, bold, title;
    readonly Side side = new Side();
    readonly Strip top = new Strip { Upper = true }, bottom = new Strip();
    readonly Panel area = new Panel { BackColor = Color.White };
    readonly GoldButton back = new GoldButton { Text = "< &Back" }, next = new GoldButton { Text = "&Next >" }, cancel = new GoldButton { Text = "Cancel" };
    readonly TextBox game = new TextBox();
    readonly CheckBox agree = new CheckBox { Text = "I &accept these terms" }, play = new CheckBox { Text = "&Play Raving Recomp now", Checked = true };
    readonly ProgressBar bar = new ProgressBar { Maximum = 1000 };
    Label doing, note; Page page; CancellationTokenSource stop; string root; bool failed;
    readonly string data;                                    // the one folder for everything that is made
    readonly bool update;                                    // there is a game of another release in it

    public Setup(string data)
    {
        this.data = data; update = Builder.Built(data) != null;
        using (var g = CreateGraphics()) s = g.DpiX / 96f;
        plain = new Font("Tahoma", 11 * s, GraphicsUnit.Pixel); bold = new Font(plain, FontStyle.Bold); title = new Font("Tahoma", 17 * s, FontStyle.Bold, GraphicsUnit.Pixel);
        Text = "Raving Recomp Setup"; Font = plain; AutoScaleMode = AutoScaleMode.None; BackColor = Color.White;
        FormBorderStyle = FormBorderStyle.FixedSingle; MaximizeBox = false; StartPosition = FormStartPosition.CenterScreen;
        ClientSize = new Size(P(690), P(496));
        Icon = Icon.ExtractAssociatedIcon(Assembly.GetExecutingAssembly().Location);
        Put(this, top, 0, 0, 690, 59); Put(this, side, 0, 59, 151, 396); Put(this, area, 151, 59, 539, 396); Put(this, bottom, 0, 455, 690, 41);
        Put(bottom, back, 418, 7, 78, 27); Put(bottom, next, 498, 7, 78, 27); Put(bottom, cancel, 596, 7, 78, 27);
        AcceptButton = next; CancelButton = cancel;
        next.Click += (o, e) => Next(); back.Click += (o, e) => Show(page - 1); cancel.Click += (o, e) => Close();
        agree.CheckedChanged += (o, e) => next.Enabled = page != Page.Licence || agree.Checked;
        Show(Page.Welcome);
    }

    int P(double v) { return (int)Math.Round(v * s); }
    T Put<T>(Control on, T c, int x, int y, int w, int h) where T : Control { c.SetBounds(P(x), P(y), P(w), P(h)); on.Controls.Add(c); return c; }
    Label Say(string text, int y, int h, Font f = null) { return Put(area, new Label { Text = text, Font = f ?? plain, UseMnemonic = false }, 28, y, 484, h); }

    void Show(Page p)
    {
        page = p;
        area.SuspendLayout();
        foreach (var c in area.Controls.Cast<Control>().ToArray()) { area.Controls.Remove(c); if (!(c == game || c == agree || c == play || c == bar)) c.Dispose(); }
        back.Visible = p <= Page.Ready; back.Enabled = p > Page.Welcome; next.Enabled = true; next.Visible = p != Page.Working; cancel.Visible = p != Page.Done; cancel.Enabled = true;
        next.Text = p == Page.Welcome && update ? "&Update" : p == Page.Ready ? "&Build" : p == Page.Done ? "&Finish" : "&Next >";
        note = null;
        switch (p)
        {
            case Page.Welcome:
                if (update)
                {
                    Say("Update Raving Recomp", 28, 26, title);
                    Say("Built: version " + Builder.Built(data) + "\nThis release: version " + Builder.Version, 72, 36, bold);
                    Say("Click Update to build the new version. Your saved games and settings stay, and the game files that are already there are used.", 116, 50);
                    Say("Close the game first. If the update can't be finished, the version you have stays as it is.", 172, 34);
                    note = Say("", 216, 80); note.ForeColor = Color.FromArgb(176, 24, 16);
                    break;
                }
                Say("Welcome to Setup for Raving Recomp", 28, 26, title);
                Say("This builds the game on your computer. To continue, click Next.", 76, 34);
                Say("Raving Recomp is Rayman Raving Rabbids 2 for the Wii, rebuilt to run on a PC. No part of the game comes with it. It uses your own copy and recompiles it here, on this PC.", 116, 52);
                Say("You need:", 184, 18, bold);
                Say("\u2022  your own copy of the game, North American version, extracted to a folder\n\u2022  " + Builder.Gigabytes(5L << 29) + " of free space while it is built, plus " + Builder.Gigabytes(GameCopy.Size) + " if your copy is on a different drive\n\u2022  some time: the PC compiles the whole game", 206, 80);
                break;
            case Page.Licence:
                Say("License Agreement", 28, 26, title);
                Say("Please read the following carefully.", 62, 18);
                Put(area, new TextBox { Multiline = true, ReadOnly = true, ScrollBars = ScrollBars.Vertical, BackColor = Color.White, Text = Resource("licence.txt"), AccessibleName = "License agreement" }, 28, 88, 484, 250);
                Put(area, agree, 28, 350, 484, 22); next.Enabled = agree.Checked;
                break;
            case Page.Game:
                Say("Your Copy of the Game", 28, 26, title);
                Say("Show Setup where your extracted copy of Rayman Raving Rabbids 2 is. Choose the folder with \"sys\" and \"files\" in it. Setup only reads it and never changes it.", 66, 48);
                Say("Game folder:", 126, 18); Row(game, 146, "Choose the folder with your extracted copy of the game.");
                Say("If your copy is a disc image", 222, 18, bold);
                Say("Open Dolphin, right-click the game and choose Properties. On the Filesystem tab, right-click the disc at the top and choose Extract Entire Disc. Then choose that folder here.", 242, 60);
                break;
            case Page.Ready:
                Say("Ready to Build the Game", 28, 26, title);
                Say("Click Build to begin. To review or change any of your settings, click Back.", 66, 34);
                Say("Your copy of the game:", 112, 18, bold); Say(root, 130, 32);
                Say("The game, your saves and settings go to:", 170, 18, bold); Say(data, 188, 32);
                Say("Your game files:", 228, 18, bold);
                Say(GameCopy.SameDrive(root, data) ? "Linked, not copied, where the drive allows it, so they take no more space." : "Copied to that folder (" + Builder.Gigabytes(GameCopy.Size) + ").", 246, 32);
                note = Say("", 290, 60); note.ForeColor = Color.FromArgb(176, 24, 16);
                break;
            case Page.Working:
                Say("Setup Status", 28, 26, title);
                Say("Raving Recomp is building the game from your copy.", 66, 18);
                doing = Say("", 132, 18); bar.Value = 0; Put(area, bar, 28, 154, 484, 20);
                Say("Recompiling takes the longest. You can keep using the PC, but it will be busy.", 190, 34);
                break;
            case Page.Done:
                Say(failed ? "Setup Did Not Finish" : "Setup Complete", 28, 26, title);
                note = Say("", 76, 160);
                if (!failed) { note.Text = "The game is ready. To play, start RavingRecomp.exe. This window doesn't come back."; Put(area, play, 28, 128, 484, 22); }
                break;
        }
        area.ResumeLayout();
        if (p == Page.Game) game.Select(); else if (next.Visible && next.Enabled) next.Select();
    }

    void Row(TextBox box, int y, string ask)
    {
        Put(area, box, 28, y, 396, 22);
        var b = Put(area, new GoldButton { Text = "B&rowse..." }, 434, y - 3, 78, 27);
        note = Say("", y + 32, 44); note.ForeColor = Color.FromArgb(176, 24, 16);
        b.Click += (o, e) =>
        {
            using (var d = new FolderBrowserDialog { Description = ask, SelectedPath = Directory.Exists(box.Text) ? box.Text : "" })
                if (d.ShowDialog(this) == DialogResult.OK)
                    box.Text = d.SelectedPath;
        };
    }

    async void Next()
    {
        if (page == Page.Done)
        {
            Play = !failed && play.Checked;
            Close(); return;
        }
        if (page == Page.Welcome && update) { StartUpdate(); return; }
        if (page == Page.Game)
        {
            string chosen = game.Text, wrong = null; next.Enabled = back.Enabled = false; note.ForeColor = Color.Black; note.Text = "Checking your copy...";
            try { wrong = await Task.Run(() => { root = GameCopy.Root(chosen); return GameCopy.Problem(root); }); }
            catch (Exception e) { if (!(e is IOException || e is UnauthorizedAccessException)) throw; wrong = "Setup could not read that folder. " + e.Message; }
            if (IsDisposed) return;
            next.Enabled = back.Enabled = true; note.ForeColor = Color.FromArgb(176, 24, 16); note.Text = wrong ?? "";
            if (wrong != null) { game.Select(); return; }
        }
        if (page == Page.Ready && (note.Text = Builder.Problem(root, data) ?? "") != "") return;
        if (page == Page.Ready) { Install(); return; }
        Show(page + 1);
    }

    public bool Play;                                        // start the game once this window is gone

    async void StartUpdate()
    {
        string wrong = null, damaged = null, files = Path.Combine(data, "DATA");
        next.Enabled = false; note.ForeColor = Color.Black; note.Text = "Checking the game files...";
        try { wrong = await Task.Run(() => { damaged = GameCopy.Problem(GameCopy.Root(files)); return Builder.Problem(files, data); }); }
        catch (Exception e) { if (!(e is IOException || e is UnauthorizedAccessException)) throw; wrong = "The game files could not be read. " + e.Message; }
        if (IsDisposed) return;
        next.Enabled = true; note.ForeColor = Color.FromArgb(176, 24, 16); note.Text = wrong ?? "";
        if (wrong != null) return;
        if (damaged == null) { root = files; Install(); return; }
        Show(Page.Game); note.Text = "The game files that were kept are missing or changed. Show Setup your own copy again.";
    }

    async void Install()
    {
        Show(Page.Working);
        stop = new CancellationTokenSource();
        var builder = new Builder { Game = root, Data = data, Stop = stop.Token };
        builder.Report = (what, part) => BeginInvoke((Action)(() => { if (page != Page.Working) return; if (!stop.IsCancellationRequested) doing.Text = what + "..."; bar.Value = Math.Max(bar.Value, Math.Min(1000, (int)(part * 10))); }));
        string wrong = null;
        try { await Task.Run(() => builder.Run()); }
        catch (OperationCanceledException) { wrong = "You stopped before the game was finished. To build it later, start RavingRecomp.exe again."; }
        catch (Failure e) { wrong = e.Message; }
        catch (Exception e) { wrong = "Something went wrong: " + e.Message + "\n\nThe details are in " + Path.Combine(data, @"logs\setup.log"); }
        stop = null; failed = wrong != null;
        if (failed && Builder.Built(data) != null) wrong += "\n\nThe version you had is still there.";
        Show(Page.Done);
        if (failed) note.Text = wrong;
    }

    protected override void OnFormClosing(FormClosingEventArgs e)
    {
        base.OnFormClosing(e);
        if (page == Page.Done || e.CloseReason != CloseReason.UserClosing) { if (stop != null) stop.Cancel(); return; }
        if (stop != null && stop.IsCancellationRequested) { e.Cancel = true; return; }
        bool leave = MessageBox.Show(this, "Are you sure you want to cancel the setup?", "Exit Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) == DialogResult.Yes;
        if (stop == null) { e.Cancel = !leave && page != Page.Done; return; }
        e.Cancel = true;                                     // the page after this says that it stopped
        if (leave) { stop.Cancel(); cancel.Enabled = false; doing.Text = "Stopping..."; }
    }

    public static string Resource(string name)
    {
        using (var r = new StreamReader(Assembly.GetExecutingAssembly().GetManifestResourceStream(name))) return r.ReadToEnd().Replace("\r\n", "\n").Replace("\n", "\r\n");
    }
}
