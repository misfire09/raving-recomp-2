// The sound of the opening movies. The game plays it from "bink-audio" files, which are
// made here from the movies in the player's own copy: Bink audio (DCT), 44.1 to 32 kHz.
using System;
using System.Collections.Generic;
using System.IO;

static class MovieSound
{
    static readonly int[] Critical = { 100, 200, 300, 400, 510, 630, 770, 920, 1080, 1270, 1480, 1720, 2000, 2320, 2700, 3150, 3700, 4400, 5300, 6400, 7700, 9500, 12000, 15500, 24500 };
    static readonly int[] Runs = { 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 32, 64 };
    const int N = 2048, Overlap = N / 16, Rate = 32000;

    // False when the movie has no sound of the one kind the game's movies use.
    public static bool Make(string movie, string target)
    {
        using (var f = new BinaryReader(File.OpenRead(movie)))
        {
            var head = f.ReadBytes(44);
            if (head.Length < 44 || head[0] != 'B' || head[1] != 'I' || head[2] != 'K') throw new InvalidDataException("Not a movie: " + Path.GetFileName(movie));
            int frames = BitConverter.ToInt32(head, 8), tracks = BitConverter.ToInt32(head, 40);
            if (tracks != 1 || frames < 1 || frames > 100000) return false;
            f.ReadInt32(); int rate = f.ReadUInt16(), flags = f.ReadUInt16(); f.ReadInt32();
            if (rate != 44100 || (flags & 0x3000) != 0x3000) return false;
            var at = new uint[frames];
            for (int i = 0; i < frames; ++i) at[i] = f.ReadUInt32() & ~1u;
            var left = new List<float>(); var right = new List<float>();
            var d = new Decoder(rate, new[] { left, right });
            foreach (uint a in at)
            {
                f.BaseStream.Position = a;
                int size = f.ReadInt32();
                if (size > 4 && size < 1 << 20) d.Packet(f.ReadBytes(size));
            }
            Write(target, new FileInfo(movie).Length, left.ToArray(), right.ToArray());
            return true;
        }
    }

    class Decoder
    {
        readonly List<float>[] o; readonly float[][] tail = { new float[Overlap], new float[Overlap] };
        readonly int[] bands; readonly int count; readonly double root; readonly double[] re = new double[2 * N], im = new double[2 * N], cos = new double[N], sin = new double[N];
        byte[] b; int bit; bool first = true;

        public Decoder(int rate, List<float>[] to)
        {
            o = to; root = 1 / (Math.Sqrt(N) * 16384.0);
            int half = (rate + 1) / 2;
            for (count = 1; count < 25 && half > Critical[count - 1]; ++count) { }
            bands = new int[count + 1]; bands[0] = 2; bands[count] = N;
            for (int i = 1; i < count; ++i) bands[i] = (int)((long)Critical[i - 1] * N / half) & ~1;
            for (int i = 0; i < N; ++i) { cos[i] = Math.Cos(Math.PI * i / N); sin[i] = Math.Sin(Math.PI * i / N); }
        }
        uint Bits(int n)
        {
            uint v = 0;
            for (int i = 0; i < n; ++i, ++bit) v |= (uint)(b[bit >> 3] >> (bit & 7) & 1) << i;
            return v;
        }
        double Float() { int power = (int)Bits(5); double v = Bits(23) * Math.Pow(2, power - 23); return Bits(1) != 0 ? -v : v; }

        public void Packet(byte[] data)
        {
            b = data; bit = 32;                                  // the first word is the size of the sound
            while (b.Length * 8 - bit >= 64) { Block(); bit = (bit + 31) & ~31; }
        }
        void Block()
        {
            bit += 2;
            var c = new double[N]; var quant = new double[count];
            for (int ch = 0; ch < 2; ++ch)
            {
                Array.Clear(c, 0, N);
                c[0] = Float() * root; c[1] = Float() * root;
                for (int i = 0; i < count; ++i) quant[i] = Math.Exp(Math.Min(Bits(8), 95) * 0.15289164787221953823) * root;
                int k = 0; double q = quant[0];
                for (int i = 2; i < N; )
                {
                    int j = Math.Min(N, i + (Bits(1) != 0 ? Runs[Bits(4)] * 8 : 8)), width = (int)Bits(4);
                    if (width == 0) { i = j; while (bands[k] < i) q = quant[k++]; continue; }
                    for (; i < j; ++i)
                    {
                        if (bands[k] == i) q = quant[k++];
                        uint v = Bits(width);
                        if (v != 0) c[i] = Bits(1) != 0 ? -q * v : q * v;
                    }
                }
                var x = Cosine(c);
                if (!first) for (int i = 0; i < Overlap; ++i) x[i] = (tail[ch][i] * (Overlap * 2 - ch - 2 * i) + x[i] * (ch + 2 * i)) / (Overlap * 2);
                Array.Copy(x, N - Overlap, tail[ch], 0, Overlap);
                for (int i = 0; i < N - Overlap; ++i) o[ch].Add(x[i]);
            }
            first = false;
        }

        // x[n] = c0 + sum of c[k] cos(pi k (2n + 1) / 2N), through one transform of twice the length.
        float[] Cosine(double[] c)
        {
            const int L = 2 * N;
            for (int i = 0, r = 0; i < L; ++i)
            {
                if (r < N) { double a = Math.PI * r / L; re[i] = c[r] * Math.Cos(a); im[i] = c[r] * Math.Sin(a); } else re[i] = im[i] = 0;
                int m = L >> 1; while (m >= 1 && (r & m) != 0) { r ^= m; m >>= 1; } r |= m;
            }
            for (int half = 1; half < L; half <<= 1)
                for (int k = 0, step = N / half; k < half; ++k)
                {
                    double wr = cos[k * step], wi = sin[k * step];
                    for (int i = k; i < L; i += 2 * half)
                    {
                        int j = i + half; double tr = re[j] * wr - im[j] * wi, ti = re[j] * wi + im[j] * wr;
                        re[j] = re[i] - tr; im[j] = im[i] - ti; re[i] += tr; im[i] += ti;
                    }
                }
            var x = new float[N];
            for (int i = 0; i < N; ++i) x[i] = (float)re[i];
            return x;
        }
    }

    static void Write(string target, long source, float[] left, float[] right)
    {
        // 320 steps out for 441 in, each with its own short low-pass filter.
        const int Up = 320, Down = 441, Reach = 24;
        const double Cut = 0.97 * Up / Down;
        var filter = new double[Up][];
        for (int p = 0; p < Up; ++p)
        {
            filter[p] = new double[2 * Reach]; double sum = 0;
            for (int i = 0; i < 2 * Reach; ++i)
            {
                double t = i - Reach + 1 - (double)p / Up, a = Math.PI * t * Cut;
                sum += filter[p][i] = (Math.Abs(a) < 1e-9 ? 1 : Math.Sin(a) / a) * (0.5 + 0.5 * Math.Cos(Math.PI * t / Reach));
            }
            for (int i = 0; i < 2 * Reach; ++i) filter[p][i] /= sum;
        }
        long count = ((long)left.Length * Up + Down - 1) / Down;
        using (var w = new BinaryWriter(new BufferedStream(File.Create(target), 1 << 20)))
        {
            w.Write(new[] { 'N', 'W', 'A', '1' }); w.Write((uint)Rate); w.Write((ulong)source); w.Write((ulong)count);
            for (long n = 0; n < count; ++n)
            {
                long at = n * Down; int p = (int)(at % Up), i0 = (int)(at / Up) - Reach + 1; double l = 0, r = 0;
                for (int i = Math.Max(0, -i0); i < 2 * Reach && i0 + i < left.Length; ++i) { l += left[i0 + i] * filter[p][i]; r += right[i0 + i] * filter[p][i]; }
                w.Write(Sample(l)); w.Write(Sample(r));
            }
        }
    }
    static short Sample(double v) { return (short)Math.Max(-32768, Math.Min(32767, Math.Round(v * 32768))); }
}
