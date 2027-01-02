// Makes control-text.txt, the game's lines about the Wii Remote reworded for a PC,
// from the player's own copy. What we carry holds our words only: each line says
// which pieces of the original to keep and what goes between them.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

static class GameText
{
    static readonly Encoding Latin1 = Encoding.GetEncoding(28591);
    const int Files = 0x4444; const uint Mask = 0x66cc98b3;

    public static ulong Hash(string s)
    {
        ulong h = 14695981039346656037;
        foreach (char c in s) h = (h ^ (byte)c) * 1099511628211;
        return h;
    }

    // Every piece of text in the game's text files, with line breaks written as \n.
    static IEnumerable<string> Lines(string archive)
    {
        using (var f = new BinaryReader(File.OpenRead(archive)))
        {
            f.BaseStream.Position = 0x44;
            var table = f.ReadBytes(Files * 96);
            for (int i = 0; i + 4 <= table.Length; i += 4) BitConverter.GetBytes(BitConverter.ToUInt32(table, i) ^ Mask).CopyTo(table, i);
            for (int i = 0; i < Files; ++i)
            {
                uint at = BitConverter.ToUInt32(table, i * 8);
                int name = Files * 8 + i * 88 + 20;
                if (at == 0 || at == 0xffffffff || table[name] != 'f' || table[name + 1] != 'd') continue;
                f.BaseStream.Position = at;
                byte[] data = Unpack(f.ReadBytes((int)Math.Min(f.ReadUInt32(), 64u << 20)));
                for (int s = 0, e = 0; e < data.Length; ++e)
                    if (data[e] == 0) { if (e - s >= 4 && e - s < 4096) yield return Latin1.GetString(data, s, e - s).Replace("\n", "\\n"); s = e + 1; }
            }
        }
    }

    static byte[] Unpack(byte[] r)
    {
        var o = new MemoryStream();
        for (int i = 0; i + 8 <= r.Length; )
        {
            uint full = BitConverter.ToUInt32(r, i), packed = BitConverter.ToUInt32(r, i + 4);
            if (full == 0 || full > 0x3e800 || packed > full + full / 16 + 128 || i + 8 + packed > r.Length) break;
            if (full == packed) o.Write(r, i + 8, (int)full); else { var b = Lzo(r, i + 8, (int)packed, (int)full); o.Write(b, 0, b.Length); }
            i += 8 + (int)packed;
        }
        return o.Length > 0 ? o.ToArray() : r;
    }

    // LZO1X. Out-of-range input ends in an exception, never in a write outside the arrays.
    static byte[] Lzo(byte[] s, int i, int size, int full)
    {
        var d = new byte[full]; int o = 0, end = i + size, t, state = 0;
        Func<int, int> more = b => { int n = b; while (s[i] == 0) { n += 255; ++i; } return n + s[i++]; };
        Action<int> literal = n => { Buffer.BlockCopy(s, i, d, o, n); i += n; o += n; };
        Action<int, int> copy = (back, n) => { for (int k = 0; k < n; ++k, ++o) d[o] = d[o - back]; };
        if (s[i] > 17) { t = s[i++] - 17; literal(t); state = t < 4 ? t : 4; }
        while (i < end)
        {
            t = s[i++]; int back, n, next;
            if (t >= 64) { next = t & 3; back = 1 + ((t >> 2) & 7) + (s[i++] << 3); n = (t >> 5) + 1; }
            else if (t >= 32) { n = ((t & 31) != 0 ? t & 31 : more(31)) + 2; next = s[i] & 3; back = 1 + (s[i] >> 2) + (s[i + 1] << 6); i += 2; }
            else if (t >= 16)
            {
                int high = (t & 8) << 11; n = ((t & 7) != 0 ? t & 7 : more(7)) + 2;
                next = s[i] & 3; back = high + (s[i] >> 2) + (s[i + 1] << 6); i += 2;
                if (back == 0) break;
                back += 0x4000;
            }
            else if (state == 0) { literal((t != 0 ? t : more(15)) + 3); state = 4; continue; }
            else { next = t & 3; back = 1 + (t >> 2) + (s[i++] << 2) + (state == 4 ? 0x800 : 0); n = state == 4 ? 3 : 2; }
            copy(back, n); literal(next); state = next;
        }
        if (o != full) throw new InvalidDataException("A text file of the game is damaged.");
        return d;
    }

    // Returns how many lines could not be made.
    public static int Make(string archive, string recipe, string target)
    {
        var lines = File.ReadAllLines(recipe, Latin1);
        var wanted = new Dictionary<ulong, string>();
        foreach (var l in lines) if (l.Contains('\t')) wanted[ulong.Parse(l.Split('\t')[0], System.Globalization.NumberStyles.HexNumber)] = null;
        int missing = wanted.Count;
        foreach (var s in Lines(archive))
        {
            string have;
            if (wanted.TryGetValue(Hash(s), out have) && have == null) { wanted[Hash(s)] = s; if (--missing == 0) break; }
        }
        var o = new StringBuilder();
        foreach (var l in lines)
        {
            var p = l.Split('\t');
            if (p.Length != 3) { o.Append(l + "\n"); continue; }
            string from = wanted[ulong.Parse(p[0], System.Globalization.NumberStyles.HexNumber)];
            if (from != null) o.Append(from + "|" + Fill(p[1], from) + "|" + Fill(p[2], from) + "\n");
        }
        File.WriteAllText(target, o.ToString(), Latin1);
        return missing;
    }

    static string Fill(string recipe, string from)
    {
        return string.Concat(recipe.Split('\x01').Select(t =>
        {
            if (t.Length == 0 || t[0] != '\x02') return t;
            var n = t.Substring(1).Split(','); return from.Substring(int.Parse(n[0]), int.Parse(n[1]));
        }));
    }

    // Makes the recipe from our control-text.txt. Runs only when a release is put together.
    public static void MakeRecipe(string controlText, string target)
    {
        var o = new StringBuilder();
        foreach (var l in File.ReadAllLines(controlText, Latin1))
        {
            var p = l.Split('|');
            o.Append(l.StartsWith("#") || p.Length != 3 ? l : Hash(p[0]).ToString("x16") + "\t" + Recipe(p[1], p[0]) + "\t" + Recipe(p[2], p[0])).Append('\n');
        }
        File.WriteAllText(target, o.ToString(), Latin1);
    }

    static string Recipe(string text, string from)
    {
        var parts = new List<string>(); string own = "";
        for (int i = 0; i < text.Length; )
        {
            int best = 0, at = 0;
            for (int j = 0; j < from.Length; ++j)
            {
                int n = 0;
                while (i + n < text.Length && j + n < from.Length && text[i + n] == from[j + n]) ++n;
                if (n > best) { best = n; at = j; }
            }
            if (best < 4) { own += text[i++]; continue; }
            if (own != "") parts.Add(own);
            own = ""; parts.Add("\x02" + at + "," + best); i += best;
        }
        if (own != "") parts.Add(own);
        return string.Join("\x01", parts);
    }
}
