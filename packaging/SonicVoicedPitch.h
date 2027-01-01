/* Length-preserving pitch adjustment for a voiced region of SynTalk speech. */

static int syntalkReflect(int index, int count) {
  const int cycle = 2 * (count - 1);
  index %= cycle;
  if (index < 0) index += cycle;
  return index < count ? index : cycle - index;
}

int sonicShiftVoicedRegion(sonicStream stream, short* samples, int count) {
  /* At 22050 Hz the reflected context is 27 ms and each transition is 8 ms. */
  enum { context = 600, transition = 176, readSize = 512 };
  short left[context], right[context], buffer[readSize];
  int index, received, position = -context;
  const int fade = count / 2 < transition ? count / 2 : transition;
  if (!stream || !samples || count < 0 || count > INT_MAX / 4 || stream->numChannels != 1 ||
      stream->speed != 1.0f || stream->rate != 1.0f || stream->volume != 1.0f ||
      stream->numInputSamples || stream->numOutputSamples || stream->numPitchSamples) return 0;
  if (count < 4) return 1;

  for (index = 0; index < context; ++index) {
    left[index] = samples[syntalkReflect(index - context, count)];
    right[index] = samples[syntalkReflect(count + index, count)];
  }
  if (!sonicWriteShortToStream(stream, left, context) ||
      !sonicWriteShortToStream(stream, samples, count) ||
      !sonicWriteShortToStream(stream, right, context) || !sonicFlushStream(stream)) return 0;

  /* Read the complete result so the same stream can process another region. */
  while ((received = sonicReadShortFromStream(stream, buffer, readSize)) != 0) {
    for (index = 0; index < received; ++index, ++position) {
      if (position < 0 || position >= count) continue;
      const int distance = position < count / 2 ? position : count - 1 - position;
      if (distance < fade) {
        const double progress = (double)distance / (fade - 1);
        const double blend = progress * progress * (3.0 - 2.0 * progress);
        samples[position] = (short)lround(samples[position] + blend * (buffer[index] - samples[position]));
      } else {
        samples[position] = buffer[index];
      }
    }
  }
  /* The reflected suffix provides headroom for Sonic's output length rounding. */
  return position >= count - fade;
}
