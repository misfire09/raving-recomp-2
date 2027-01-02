// Draws icon\setup.ico, a plunger on a yellow splash. Replace that file to use another icon.
using System; using System.Collections.Generic; using System.Drawing; using System.Drawing.Drawing2D; using System.Drawing.Imaging; using System.IO; using System.Reflection;
static class MakeIcon
{
    static void Main(string[] a)
    {
        var sizes = new[] { 16, 24, 32, 48, 64, 256 }; var images = new List<byte[]>();
        foreach (int n in sizes)
            using (var b = new Bitmap(n, n, PixelFormat.Format32bppArgb)) using (var g = Graphics.FromImage(b)) using (var m = new MemoryStream())
            {
                g.SmoothingMode = SmoothingMode.AntiAlias; g.ScaleTransform(n / 100f, n / 100f);
                using (var y = new SolidBrush(Color.FromArgb(250, 196, 20))) using (var edge = new Pen(Color.FromArgb(40, 34, 24), n < 32 ? 6 : 4))
                { var r = new Rectangle(4, 4, 92, 92); g.FillEllipse(y, r); g.DrawEllipse(edge, r); }
                g.TranslateTransform(60, 52); g.RotateTransform(35); g.ScaleTransform(0.72f, 0.72f);
                typeof(Art).GetMethod("Plunger", BindingFlags.NonPublic | BindingFlags.Static).Invoke(null, new object[] { g, Color.FromArgb(206, 54, 34), Color.FromArgb(190, 132, 74), Color.FromArgb(50, 24, 14), false });
                b.Save(m, ImageFormat.Png); images.Add(m.ToArray());
            }
        using (var w = new BinaryWriter(File.Create(a[0])))
        {
            w.Write((short)0); w.Write((short)1); w.Write((short)sizes.Length); int at = 6 + 16 * sizes.Length;
            for (int i = 0; i < sizes.Length; ++i) { w.Write((byte)sizes[i]); w.Write((byte)sizes[i]); w.Write((short)0); w.Write((short)1); w.Write((short)32); w.Write(images[i].Length); w.Write(at); at += images[i].Length; }
            foreach (var i in images) w.Write(i);
        }
    }
}
