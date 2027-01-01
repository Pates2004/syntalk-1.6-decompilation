/* Band-limited interpolation for pitch changes in Sonic. */

#define SYNTALK_RESAMPLE_TAPS 64
#define SYNTALK_RESAMPLE_PHASES 64
#define SYNTALK_RESAMPLE_HISTORY (SYNTALK_RESAMPLE_TAPS / 2 - 1)

typedef struct {
  int oldRate;
  int newRate;
  /* The extra row interpolates the last fractional interval in this window. */
  double weights[SYNTALK_RESAMPLE_PHASES + 1][SYNTALK_RESAMPLE_TAPS];
} SyntalkResampler;

static void syntalkPrepareResampler(SyntalkResampler* table, int oldRate,
                                    int newRate) {
  const double pi = 3.14159265358979323846;
  const double cutoff = newRate < oldRate ? 0.96 * newRate / oldRate : 0.96;
  const double radius = SYNTALK_RESAMPLE_TAPS / 2.0;
  int phase, tap;
  if (table->oldRate == oldRate && table->newRate == newRate) return;
  for (phase = 0; phase <= SYNTALK_RESAMPLE_PHASES; ++phase) {
    double sum = 0.0;
    const double center = radius - 1.0 + (double)phase / SYNTALK_RESAMPLE_PHASES;
    for (tap = 0; tap < SYNTALK_RESAMPLE_TAPS; ++tap) {
      const double distance = tap - center;
      const double angle = pi * distance / radius;
      const double window = 0.42 + 0.5 * cos(angle) + 0.08 * cos(2 * angle);
      const double sinc = distance == 0 ? cutoff : sin(pi * cutoff * distance) / (pi * distance);
      const double weight = window * sinc;
      table->weights[phase][tap] = weight;
      sum += weight;
    }
    for (tap = 0; tap < SYNTALK_RESAMPLE_TAPS; ++tap) {
      table->weights[phase][tap] /= sum;
    }
  }
  table->oldRate = oldRate;
  table->newRate = newRate;
}

static short syntalkResample(const SyntalkResampler* table, const short* input,
                             int channels, int phaseNumerator) {
  const int phase = phaseNumerator / table->newRate;
  const int remainder = phaseNumerator % table->newRate;
  double total = 0.0;
  int tap;
  if (!remainder) {
    for (tap = 0; tap < SYNTALK_RESAMPLE_TAPS; ++tap) {
      total += input[tap * channels] * table->weights[phase][tap];
    }
  } else {
    double nextPhase = 0.0;
    const double position = (double)remainder / table->newRate;
    for (tap = 0; tap < SYNTALK_RESAMPLE_TAPS; ++tap) {
      const short sample = input[tap * channels];
      total += sample * table->weights[phase][tap];
      nextPhase += sample * table->weights[phase + 1][tap];
    }
    total += (nextPhase - total) * position;
  }
  return (short)CLAMP(lround(total), SHRT_MIN, SHRT_MAX);
}
