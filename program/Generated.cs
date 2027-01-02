// Turns the recompiler's output into the code the project really builds:
// our own edits, then the passes that make it fast, then our later edits.
// The edits hold only lines we wrote, by line number, so no game code is in them. Where one needs
// what the game does at an address, it says "@800BEB04" and the player's own code goes there.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading.Tasks;

static class Generated
{
    static readonly Encoding Latin1 = Encoding.GetEncoding(28591);
    const RegexOptions M = RegexOptions.Multiline | RegexOptions.CultureInvariant, S = M | RegexOptions.Singleline;

    // before/after: folders with one "diff -n" file for each source file that needs one.
    public static void Finish(string folder, string before, string after)
    {
        var paths = Directory.GetFiles(folder, "*.cpp").Concat(Directory.GetFiles(folder, "functions.h")).ToArray();
        var texts = new Dictionary<string, string>();
        string extra = File.ReadAllText(Path.Combine(folder, "output_extra.cpp"), Latin1).Replace("\r\n", "\n");
        Parallel.ForEach(paths, Few, p =>
        {
            string t = Edit(File.ReadAllText(p, Latin1).Replace("\r\n", "\n"), Path.Combine(before, Path.GetFileName(p) + ".edit"), extra);
            lock (texts) texts[p] = t;
        });

        // Where the game can enter a function again: see Prune.
        var known = new HashSet<string>();
        foreach (Match m in Regex.Matches(texts[Path.Combine(folder, "main_output.cpp")], @"case 0x([0-9A-F]{8}): \w+\(ctx\); break;")) known.Add(m.Groups[1].Value);
        if (known.Count < 10000) throw new InvalidDataException("The list of the game's functions is missing.");
        Parallel.ForEach(paths, Few, p =>
        {
            foreach (Match m in Regex.Matches(texts[p], @"ctx\.(?:lr|pc) = 0x([0-9A-F]{8});")) lock (known) known.Add(m.Groups[1].Value);
        });

        Parallel.ForEach(paths, Few, p =>
        {
            string name = Path.GetFileName(p), t = texts[p];
            if (name == "main_output.cpp") t = Table(t);
            else if (name != "functions.h")
            {
                if (name != "output_extra.cpp") t = Prune(t, known);
                t = Localize(t);
            }
            File.WriteAllText(p, Edit(t, Path.Combine(after, name + ".edit")), Latin1);
        });
    }

    static readonly ParallelOptions Few = new ParallelOptions { MaxDegreeOfParallelism = Math.Max(1, Math.Min(4, Environment.ProcessorCount - 1)) };

    // "d3 2" drops two lines from line 3; "a5 1" adds the one line that follows after line 5.
    public static string Edit(string text, string file, string extra = "")
    {
        if (!File.Exists(file)) return text;
        string[] lines = text.Split('\n'), edit = File.ReadAllText(file, Latin1).Split('\n');
        var o = new StringBuilder(text.Length + 65536);
        int at = 0;
        Action<int> upTo = n =>
        {
            if (n < at || n > lines.Length) throw new InvalidDataException("An edit does not fit: " + Path.GetFileName(file));
            for (; at < n; ++at) o.Append(lines[at]).Append('\n');
        };
        for (int i = 0; i < edit.Length && edit[i] != ""; )
        {
            var w = edit[i].Substring(1).Split(' ');
            int line = int.Parse(w[0]), count = int.Parse(w[1]);
            if (edit[i++][0] == 'd') { upTo(line - 1); at += count; }
            else { upTo(line); for (int k = 0; k < count; ++k) { if (edit[i].StartsWith("@", StringComparison.Ordinal)) o.Append(Original(extra, edit[i++].Substring(1))); else o.Append(edit[i++]).Append('\n'); } }
        }
        upTo(lines.Length);
        --o.Length;      // the last line had no line break of its own
        return o.ToString();
    }

    // The recompiler's lines for one instruction, without the overflow flag, which nothing reads here.
    static string Original(string extra, string address)
    {
        var m = Regex.Match(extra, @"^    // 0x" + address + @": [0-9A-F]{8}\n(.*?)^    \+\+ctx\.inst_count;\n", S);
        if (!m.Success) throw new InvalidDataException("The game's code at " + address + " is missing.");
        return Regex.Replace(m.Groups[1].Value, @"^    ctx\.cr\[0\]\.so = [^\n]*\n| *//[^\n]*", "", M);
    }

    // The dispatcher's cases become a table.
    static string Table(string t)
    {
        var rows = new StringBuilder();
        t = Regex.Replace(t, @"            case (0x[0-9A-F]+): (\w+)\(ctx\); break;\n", m =>
        {
            rows.Append("    {" + m.Groups[1].Value + ", " + m.Groups[2].Value + "},\n"); return "";
        });
        return t + "@@table\n" + rows;
    }

    static readonly Regex Function = new Regex(@"^void (\w+)\(CPUContext& ctx\) \{\n(.*?)^\}\n", S);
    static readonly Regex Case = new Regex(@"^            case 0x([0-9A-F]{8}): goto loc_[0-9A-F]{8};\n", M);

    // Every function can be entered at any of its instructions, which stops the compiler
    // from optimising. The game only enters at the start, after a call and where interrupts are
    // looked at. Functions with a computed jump keep every point.
    static string Prune(string t, HashSet<string> known)
    {
        return Function.Replace(t, m => m.Value.Contains(": 4E800420") ? m.Value
            : Case.Replace(m.Value, c => known.Contains(c.Groups[1].Value) ? c.Value : ""));
    }

    static readonly Regex Unit = new Regex(@"^(loc_([0-9A-F]{8}): ;\n    // 0x[0-9A-F]{8}: [0-9A-F]{8}\n)(.*?)(?=^    \+\+ctx\.inst_count;\n|\z)", S);
    static readonly Regex Poll = new Regex(@"\A    ctx\.pc = (0x[0-9A-F]{8});\n    if \(process_pending_callbacks\(ctx\)\) return;\n    if \(\(ctx\.inst_count % 10000000\) == 0\) \{[^\n]*\}\n", M);
    static readonly Regex Call = new Regex(@"^    ctx\.pc = 0x[0-9A-F]{8}; \w+\(ctx\);( return;)?$", M);
    static readonly Regex Reg = new Regex(@"ctx\.(gpr|fpr|ps1)\[(\d+)\]");
    static readonly Regex Cr = new Regex(@"ctx\.cr\[(\d)\]\.(lt|gt|eq|so)\b");
    static readonly Regex Ps = new Regex(@"ctx\.(ps_\w+)\(([\d, ]+)\)");
    static readonly Regex Psq = new Regex(@"ctx\.(psq_load|psq_store)\((\d+), ");
    static readonly Regex Keep = new Regex(@"ctx\.(mmu\.\w+\(|lr\b|pc\b|gqr\b|inst_count\b|read_timebase\(|dispatch_saved_ctx\b)");
    static readonly Regex HeadEnd = new Regex(@"^    \+\+ctx\.inst_count;\nloc_", M);
    static readonly Regex Head = new Regex(@"\A(?:(    if \(nwii::runtime::g_trace_calls[^\n]*\n)?    if \(ctx\.pc != 0x[0-9A-F]{8}\) \{\n        switch \(ctx\.pc\) \{\n(            case 0x[0-9A-F]{8}: goto loc_[0-9A-F]{8};\n)*            case 0x0: return;[^\n]*\n            default: nwii::runtime::interpret_step\(ctx\); return;\n        \}\n    \}\n)\z", M);
    static readonly Regex OneCall = new Regex(@"\A(?:((?:    ctx\.lr = 0x[0-9A-F]{8};[^\n]*\n)?)(    ctx\.pc = 0x[0-9A-F]{8}; \w+\(ctx\);)( return;)?\n((?:    if \(ctx\.pc != 0x[0-9A-F]{8}\) return;\n)?))\z", M);
    static readonly Regex RegSet = new Regex(@"ctx\.(gpr|fpr|ps1)\[(\d+)\]\s*(?:[-+|&^]|<<|>>)?=(?!=)");
    static readonly Regex RegRef = new Regex(@"&ctx\.(gpr|fpr|ps1)\[(\d+)\]");
    static readonly Regex CrSet = new Regex(@"ctx\.cr\[(\d)\]\.(lt|gt|eq|so)\s*[|&^]?=(?!=)");
    static readonly Regex Goto = new Regex(@"goto loc_([0-9A-F]{8});");

    // Keeps the registers of short functions and tight loops in local variables, which the
    // compiler can hold in the PC's registers.
    static string Localize(string t)
    {
        string n = Function.Replace(t, m => Convert(m.Groups[1].Value, m.Groups[2].Value) ?? m.Value).Replace("std::fma(", "exact_fma(");
        const string include = "#include \"functions.h\"\n";
        int i = n.IndexOf(include, StringComparison.Ordinal);
        return n == t || i < 0 ? n : n.Insert(i + include.Length, "#include \"runtime/local_regs.h\"\n");
    }

    struct Key { public string Kind; public int N; }
    static string Kind(string bank) { return bank == "gpr" ? "g" : bank == "fpr" ? "f" : "p"; }
    static Key K(string kind, string n) { return new Key { Kind = kind, N = int.Parse(n) }; }

    static string Local(string x, HashSet<Key> used, HashSet<Key> written)
    {
        if (x.Contains("ps_cmp")) return null;
        x = Ps.Replace(x, m =>
        {
            var regs = m.Groups[2].Value.Split(',').Select(r => r.Trim()).ToArray();
            foreach (var r in regs) { used.Add(K("f", r)); used.Add(K("p", r)); }
            written.Add(K("f", regs[0])); written.Add(K("p", regs[0]));
            return "local::" + m.Groups[1].Value + "(" + string.Join(", ", regs.Select(r => "f_" + int.Parse(r) + ", p_" + int.Parse(r))) + ")";
        });
        x = Psq.Replace(x, m =>
        {
            string r = m.Groups[2].Value;
            used.Add(K("f", r)); used.Add(K("p", r));
            if (m.Groups[1].Value == "psq_load") { written.Add(K("f", r)); written.Add(K("p", r)); }
            return "local::" + m.Groups[1].Value + "(ctx, f_" + r + ", p_" + r + ", ";
        });
        foreach (Match m in RegSet.Matches(x)) written.Add(K(Kind(m.Groups[1].Value), m.Groups[2].Value));
        foreach (Match m in RegRef.Matches(x)) written.Add(K(Kind(m.Groups[1].Value), m.Groups[2].Value));
        x = Reg.Replace(x, m => { var k = K(Kind(m.Groups[1].Value), m.Groups[2].Value); used.Add(k); return k.Kind + "_" + k.N; });
        foreach (Match m in CrSet.Matches(x)) written.Add(K("c" + m.Groups[2].Value, m.Groups[1].Value));
        x = Cr.Replace(x, m => { var k = K("c" + m.Groups[2].Value, m.Groups[1].Value); used.Add(k); return k.Kind + "_" + k.N; });
        foreach (string name in new[] { "ctr", "xer" })
            if (x.Contains("ctx." + name))
            {
                used.Add(K(name, "0"));
                if (Regex.IsMatch(x, @"ctx\." + name + @"\s*(=(?!=)|--|[|&]=)")) written.Add(K(name, "0"));
                x = Regex.Replace(x, @"ctx\." + name + @"\b", name + "_0");
            }
        return Keep.Replace(x, "").Contains("ctx.") ? null : x;
    }

    static string Slot(Key k)
    {
        if (k.Kind == "ctr" || k.Kind == "xer") return "ctx." + k.Kind;
        if (k.Kind[0] == 'c') return "ctx.cr[" + k.N + "]." + k.Kind.Substring(1);
        return "ctx." + (k.Kind == "g" ? "gpr" : k.Kind == "f" ? "fpr" : "ps1") + "[" + k.N + "]";
    }
    static string Type(string kind)
    {
        return kind == "g" || kind == "ctr" || kind == "xer" ? "uint32_t" : kind == "f" || kind == "p" ? "double" : "bool";
    }
    static List<Key> Sorted(HashSet<Key> keys)
    {
        var l = keys.ToList();
        l.Sort((a, b) => { int c = string.CompareOrdinal(a.Kind, b.Kind); return c != 0 ? c : a.N.CompareTo(b.N); });
        return l;
    }

    static string Convert(string name, string body)
    {
        if (body.Contains(": 4E800420")) return null;                        // computed jumps
        var end = HeadEnd.Match(body);
        if (!end.Success) return null;
        string head = body.Substring(0, end.Index), code = body.Substring(end.Index);
        if (!Head.IsMatch(head)) return null;
        var units = Unit.Matches(code).Cast<Match>().Select(m => new[] { m.Groups[1].Value, m.Groups[2].Value, m.Groups[3].Value }).ToArray();
        if (Unit.Replace(code, "").Replace("    ++ctx.inst_count;\n", "").Trim() != "") return null;
        var calls = units.Select(u => Call.IsMatch(u[2]) || u[2].Contains("ctx.pc = ctx.ctr")).ToArray();
        var where = new Dictionary<string, int>();
        for (int i = 0; i < units.Length; ++i) where[units[i][1]] = i;
        bool leaf = !calls.Any(c => c), tight = false;
        for (int i = 0; i < units.Length && !tight; ++i)
            if (Poll.IsMatch(units[i][2]))
                foreach (Match m in Goto.Matches(units[i][2]))
                {
                    int j;
                    if (where.TryGetValue(m.Groups[1].Value, out j) && j <= i && !calls.Skip(j).Take(i + 1 - j).Any(c => c)) tight = true;
                }
        if (!tight && !(leaf && units.Length >= 12)) return null;
        var used = new HashSet<Key>(); var written = new HashSet<Key>();
        var o = new StringBuilder();
        foreach (var u in units)
        {
            string x = u[2];
            var poll = Poll.Match(x);
            if (poll.Success) x = x.Substring(poll.Length);
            if (Regex.IsMatch(x, @"ctx\.(gpr|cr|fpr|ps1)\[[a-z]"))           // all registers at once
            {
                if (x.Contains("return") || x.Contains("goto")) return null;
                x = "    FLUSH_\n" + x + "    RELOAD_\n";
            }
            else if (Call.IsMatch(x))
            {
                var m = OneCall.Match(x);
                if (!m.Success) return null;
                string back = m.Groups[3].Value, check = m.Groups[4].Value;
                if (back == "" && check == "") return null;
                x = m.Groups[1].Value + "    FLUSH_\n" + m.Groups[2].Value + back + "\n" + check + (back != "" ? "" : "    RELOAD_\n");
            }
            else
            {
                if (x.Contains("(ctx)") || x.Contains("(ctx,")) return null;
                x = Local(x, used, written);
                if (x == null) return null;
                x = Regex.Replace(x, @"\breturn;", "{ FLUSH_ return; }");
            }
            if (poll.Success)
                x = "    if ((++polls_ & NWII_LOOP_POLL_MASK) == 0) {\n        FLUSH_\n        ctx.pc = " + poll.Groups[1].Value
                    + ";\n        if (process_pending_callbacks(ctx)) return;\n        RELOAD_\n    }\n" + x;
            o.Append(u[0]).Append(x);
        }
        var order = Sorted(used);
        string decl = string.Concat(order.Select(k => "    " + Type(k.Kind) + " " + k.Kind + "_" + k.N + " = " + Slot(k) + ";\n"));
        string flush = string.Join(" ", Sorted(written).Select(k => Slot(k) + " = " + k.Kind + "_" + k.N + ";"));
        string reload = string.Join(" ", order.Select(k => k.Kind + "_" + k.N + " = " + Slot(k) + ";"));
        return "void " + name + "(CPUContext& ctx) {\n    // registers in locals\n" + decl + "    [[maybe_unused]] uint32_t polls_ = 0;\n#define FLUSH_ " + flush
            + "\n#define RELOAD_ " + reload + "\n" + head + o + "#undef FLUSH_\n#undef RELOAD_\n}\n";
    }
}
