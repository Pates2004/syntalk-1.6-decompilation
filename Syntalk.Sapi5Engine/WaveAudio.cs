using System.Runtime.InteropServices;

namespace Syntalk.Sapi5Engine;

internal static class WaveAudio
{
    internal static bool IsInterrupted(ISpTtsEngineSite site) =>
        (site.GetActions() & (Sapi5.ActionAbort | Sapi5.ActionSkip)) != 0;

    internal static ulong WritePcm(byte[] pcm, ISpTtsEngineSite site, float speed, float volume,
        Action<ulong>? sendEvents = null, Func<ulong>? nextEvent = null)
    {
        using var reader = new MemoryStream(pcm, writable: false);

        var buffer = new byte[8192];
        if (speed == 1f && volume == 1f)
            return WriteBlocks(buffer, site, () => reader.Read(buffer, 0, buffer.Length), sendEvents, nextEvent);

        using var sonic = speed != 1f ? new SonicStream(speed, 1f) : null;
        var input = new byte[buffer.Length];
        var samples = new short[buffer.Length / 2];
        var remaining = (long)Math.Round(reader.Length / 2 / (double)speed);
        var flushed = false;
        int ReadSamples()
        {
            if (sonic is null)
            {
                var inputBytes = reader.Read(input, 0, input.Length);
                Buffer.BlockCopy(input, 0, samples, 0, inputBytes);
                return inputBytes / 2;
            }

            var ready = sonic.Read(samples);
            while (ready == 0 && !flushed && !IsInterrupted(site))
            {
                var inputBytes = reader.Read(input, 0, input.Length);
                if (inputBytes == 0)
                {
                    sonic.Flush();
                    flushed = true;
                }
                else
                {
                    Buffer.BlockCopy(input, 0, samples, 0, inputBytes);
                    sonic.Write(samples, inputBytes / 2);
                }
                ready = sonic.Read(samples);
            }
            return ready;
        }

        return WriteBlocks(buffer, site, () =>
        {
            if (remaining == 0) return 0;
            var count = (int)Math.Min(remaining, ReadSamples());
            if (count == 0)
            {
                if (!flushed) return 0;
                var padding = (int)Math.Min(remaining, samples.Length);
                Array.Clear(buffer, 0, padding * 2);
                remaining -= padding;
                return padding * 2;
            }
            for (var index = 0; index < count; index++)
            {
                var sample = (short)Math.Clamp(
                    (int)Math.Round(samples[index] * volume), short.MinValue, short.MaxValue);
                buffer[index * 2] = (byte)sample;
                buffer[index * 2 + 1] = (byte)(sample >> 8);
            }
            remaining -= count;
            return count * 2;
        }, sendEvents, nextEvent);
    }

    internal static ulong WriteSilence(uint milliseconds, ISpTtsEngineSite site)
    {
        var buffer = new byte[8192];
        var remaining = (long)milliseconds * 22050 / 1000 * 2;
        return WriteBlocks(buffer, site, () =>
        {
            var count = (int)Math.Min(buffer.Length, remaining);
            remaining -= count;
            return count;
        });
    }

    private static ulong WriteBlocks(byte[] buffer, ISpTtsEngineSite site, Func<int> read,
        Action<ulong>? sendEvents = null, Func<ulong>? nextEvent = null)
    {
        ulong total = 0;
        var handle = GCHandle.Alloc(buffer, GCHandleType.Pinned);
        try
        {
            while (!IsInterrupted(site))
            {
                var count = read();
                if (count == 0)
                {
                    sendEvents?.Invoke(total);
                    break;
                }
                var offset = 0;
                while (offset < count)
                {
                    if (IsInterrupted(site)) return total;
                    sendEvents?.Invoke(total);
                    if (IsInterrupted(site)) return total;
                    var limit = nextEvent is null ? ulong.MaxValue : nextEvent() - total;
                    var available = (uint)Math.Min((ulong)(count - offset), limit);
                    var result = site.Write(IntPtr.Add(handle.AddrOfPinnedObject(), offset),
                        available, out var written);
                    Sapi5.ThrowIfFailed(result, "ISpTTSEngineSite.Write");
                    if (written == 0) return total;
                    offset += checked((int)written);
                    total += written;
                }
            }
            return total;
        }
        finally { handle.Free(); }
    }
}
