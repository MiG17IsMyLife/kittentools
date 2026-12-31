#include "eaxreverb.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FS 48000.0

void eaxReverbDefaults(EaxReverbParams *p)
{
    memset(p, 0, sizeof(*p));
    p->roomHF = -1.0;
    p->decay = 1.49;
    p->hfRatio = 0.83;
    p->reflLevel = -26.02;
    p->reflDelay = 7.0;
    p->lateLevel = 2.0;
    p->revDelay = 11.0;
    p->size = 7.5;
    p->diffusion = 100.0;
    p->airAbsHF = -0.05;
    p->hfCutoff = 5000.0;
    p->modRate = 0.25;
    p->modDepth = 0.0;
    p->decayHFLimit = 1;
    p->echoDepth = 0.0;
    p->echoRate = 4.0;
    p->roomLF = 0.0;
    p->lfCutoff = 250.0;
    p->lfRatio = 1.0;
    p->reflPanDivergence = 100.0;
    p->revPanDivergence = 100.0;
}

int eaxReverbLoadPresets(const char *ha10kxPath, EaxEnvironment *out, int maxCount)
{
    size_t size = 0;
    uint8_t *data = fx8010ReadKoSymbol(ha10kxPath, "EAXPresets", &size);
    if (data == NULL)
        return 0;
    int count = (int)(size / 0x60);
    if (count > maxCount)
        count = maxCount;
    for (int k = 0; k < count; k++)
    {
        const uint8_t *b = data + k * 0x60;
        int32_t i[24];
        float f[24];
        memcpy(i, b, sizeof(i));
        memcpy(f, b, sizeof(f));
        EaxReverbParams *p = &out[k].params;
        eaxReverbDefaults(p);
        /* room, room HF, room LF (mB), decay, HF ratio, reflections (mB), reflections delay (s),
         * reverb (mB), reverb delay (s), size, diffusion, air absorption (mB, float),
         * echo depth, echo time, modulation depth, modulation time, HF reference */
        p->roomHF = i[1] / 100.0;
        p->roomLF = i[2] / 100.0;
        p->decay = f[3];
        p->hfRatio = f[4];
        p->reflLevel = i[5] / 100.0;
        p->reflDelay = f[6] * 1000.0;
        p->lateLevel = i[7] / 100.0;
        p->revDelay = f[8] * 1000.0;
        p->size = f[9];
        p->diffusion = f[10] * 100.0;
        p->airAbsHF = f[11] / 100.0;
        p->echoDepth = f[12] * 100.0;
        p->echoRate = f[13] > 0 ? 1.0 / f[13] : 4.0;
        p->modDepth = f[14] * 100.0;
        p->modRate = f[15] > 0 ? 1.0 / f[15] : 0.25;
        p->hfCutoff = f[16];
        out[k].room = pow(10.0, i[0] / 2000.0);
    }
    free(data);
    return count;
}

/* CalcShelving: [allpass weight, direct gain, allpass coefficient] */
static void calcShelving(double diffDb, int high, double fc, double out[3])
{
    double G = pow(10.0, 2 * diffDb / 20.0);
    double k1 = 0.5 * (G + 1);
    double k0 = k1 - 1;
    double w = 2 * M_PI * fc / FS;
    double s = sin(w) * sinh(log(2.0) * 0.5 * sqrt(2.0) * w / sin(w));
    if (high)
    {
        s *= G;
        k0 = -k0;
    }
    out[0] = k0;
    out[1] = k1;
    out[2] = (1 - s / sqrt(G)) / (s / sqrt(G) + 1);
}

static void calcHiPass(double gainDb, double fc, double out[2])
{
    double G = pow(10.0, gainDb / 10.0);
    double c = cos(2 * M_PI * fc / FS);
    double l5 = 2 * G + c - 1;
    double l6 = -2 * c * G + c - 1;
    double disc = l6 * l6 - l5 * l5;
    if (disc < 0)
        disc = 0;
    double p = (-l6 - sqrt(disc)) / l5;
    if (p > 0.9987)
        p = 0.9987;
    out[0] = p;
    out[1] = 0.5 + 0.5 * p;
}

static double roomHFCoef(double roomHF, double hfCutoff)
{
    double G = pow(10.0, 0.5 * roomHF / 10.0);
    if (G == 1.0)
        return 0.0;
    double c = cos(2 * M_PI * hfCutoff / FS);
    double l5 = 4 * G * G;
    double d2 = c * 2 * G - 2;
    double inner = l5 * c * c + (8 * G - l5) - 8 * G * c;
    double v = (sqrt(inner > 0 ? inner : 0) + d2) / (2 * G - 2);
    return v < 0 ? 0 : (v > 1 ? 1 : v);
}

/* CalcPans: amplitudes for speaker slots 1..8 (C, RF, RS, RR, CR, LR, LS, LF) */
static void calcPans(double azimuth, double divergence, double out[9])
{
    static const double deg[10] = {0, 0, 30, 90, 150, 180, 210, 270, 330, 360};
    static const int split[12][2] = {{1, 0}, {2, 0}, {2, 3}, {3, 0}, {3, 4}, {4, 0},
                                     {5, 0}, {6, 0}, {6, 7}, {7, 0}, {7, 8}, {8, 0}};
    double theta = (double)(((int)(360 + azimuth)) % 360);
    double focus = 1 - divergence / 100;
    double focused = focus - 0.707 > 0 ? (focus - 0.707) / 0.293 : 0;
    double diffuse = 1 - focus / 0.707 > 0 ? 1 - focus / 0.707 : 0;
    double wide = 1 - focused > 0 ? 1 - focused : 0;
    int hi = 9;
    for (int i = 2; i < 10; i++)
    {
        if (theta <= deg[i])
        {
            hi = i;
            break;
        }
    }
    int lo = hi - 1;
    double smear[9] = {0}, pair[9] = {0}, total = 0, psum = 0;
    for (int k = 0; k < 12; k++)
    {
        double dist = fabs(theta - 30 * k);
        if (360 - dist < dist)
            dist = 360 - dist;
        if (dist < 0)
            dist = 0;
        double w = dist < 30 ? 1.0 : (dist < 60 ? 1 - (dist - 30) / 30 : 0.0);
        int n = split[k][1] ? 2 : 1;
        smear[split[k][0]] += w / n;
        if (split[k][1])
            smear[split[k][1]] += w / n;
        total += w;
    }
    for (int i = 1; i < 9; i++)
    {
        if (i == hi)
            pair[i] = (theta - deg[i - 1]) / (deg[i] - deg[i - 1]);
        else if (i == lo)
            pair[i] = (deg[i + 1] - theta) / (deg[i + 1] - deg[i]);
        psum += pair[i];
    }
    if (hi == 9)
    {
        pair[1] = ((theta != 0 ? theta : 360) - 330) / 30;
        psum += pair[1];
    }
    if (total <= 0)
        total = 1;
    for (int i = 1; i < 9; i++)
    {
        double e = wide * (1 - diffuse) / total * smear[i] + diffuse * 0.125;
        if (psum != 0)
            e += focused * (1 - diffuse) / psum * pair[i];
        out[i] = sqrt(e);
    }
}

typedef struct
{
    double cos2, tanx;
    double lens[8];
    double gain[8], pole[4], shelf[4][3];
    double norm;
    int cluster[4], refTap;
} ReverbState;

static void clusterTaps(const EaxReverbParams *p, ReverbState *s)
{
    int i9 = (int)(48 * p->reflDelay + 0.5);
    if (i9 < 0x30)
        i9 = 0x30;
    double rd = p->revDelay;
    if (rd > 20)
        rd = (rd - 20) * 0.85 + 20;
    int i8 = (int)((rd > 2.5 ? rd : 2.5) * 48 + 0.5);
    if (i8 < 0x20)
        i8 = 0x20;
    i8 += i9;
    double f1 = 1 - p->echoDepth / 100 * 0.99;
    s->cluster[0] = i8;
    s->cluster[1] = (int)(f1 * 23.17 * 48 + 0.5) + i8;
    s->cluster[2] = (int)(f1 * 51.1 * 48 + 0.5) + i8;
    s->cluster[3] = (int)(f1 * 75.7 * 48 + 0.5) + i8;
    s->refTap = i9;
}

static int cmpDouble(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void delayLengths(const EaxReverbParams *p, ReverbState *s)
{
    const double lim[4] = {11280 / FS, 11568 / FS, 11760 / FS, 16374 / FS};
    double size3 = p->size * p->size * p->size * 0.0625;
    double sz = size3 > 0.8 ? 0.8 : (size3 < 0.0625 ? 0.0625 : size3);
    double L[4] = {(sz / 0.8) * 0.0793664, 0, 0, 0};
    double e = p->echoDepth / 100, d4 = sz, lc = 0.25;
    if (e != 0)
    {
        lc = p->echoRate != 0 ? 1 / p->echoRate : 0.25;
        double v = (1.284 - lc * 1.216) * e + (0.165 - lc * 1.32);
        v = v > 1 ? 1 : (v < 0 ? 0 : v);
        double pw = pow(v, log(0.2) / log(0.5));
        L[0] = (1 - pw) * lc * 0.6 + lc * 0.891 * pw;
        if (fabs(L[0] - lc) < 0.006)
            L[0] = lc - 0.006;
        d4 = 4 * lc;
    }
    double v5 = ((1 - d4 / L[0]) * 27 - 7) / 54;
    double r10 = pow(v5 + sqrt(v5 * v5 + 0.0109739), 1.0 / 3.0);
    double ratio = (0.222222 / r10 - r10) - 0.333333;
    for (int i = 1; i < 4; i++)
        L[i] = L[i - 1] * ratio;
    if (e != 0)
    {
        double v2 = (1 - e) * sz - 0.5 * lc;
        if (d4 < v2)
        {
            L[3] += lc;
            d4 += lc;
            while (d4 < v2)
            {
                d4 += 2 * lc;
                L[2] += lc;
                L[3] += lc;
            }
        }
    }
    qsort(L, 4, sizeof(double), cmpDouble);
    for (int i = 3; i >= 2; i--)
    {
        if (lim[i] < L[i])
        {
            double excess = L[i] - lim[i];
            L[i] = lim[i];
            for (int k = 1; k < i; k++)
                L[k] += excess / (i - 1);
        }
    }
    qsort(L, 4, sizeof(double), cmpDouble);
    for (int i = 0; i < 4; i++)
        if (L[i] > lim[i])
            L[i] = lim[i];
    L[1] -= 288 / FS;
    clusterTaps(p, s);
    const double ap[4] = {117 / FS, 292 / FS, 442 / FS, 1052 / FS};
    for (int i = 0; i < 4; i++)
    {
        s->lens[i] = e != 0 ? L[i] - ap[i] : L[i];
        s->lens[4 + i] = ap[i];
    }
}

static double hfDecay(const EaxReverbParams *p)
{
    double tHF = (p->hfRatio > 0.1 ? p->hfRatio : 0.1) * p->decay;
    if (p->decayHFLimit && p->airAbsHF != 0)
    {
        double limit = -60 / (p->airAbsHF * 340);
        if (limit < tHF)
            tHF = limit;
    }
    return tHF;
}

int eaxReverbSupported(const EaxReverbParams *params)
{
    return hfDecay(params) <= params->decay;
}

static void fdnCoeffs(const EaxReverbParams *p, ReverbState *s)
{
    double decay = p->decay;
    double tHF = hfDecay(p);
    double f7 = p->lfRatio < 200 / (100 + decay) ? p->lfRatio : 200 / (100 + decay);
    double f6 = tHF / decay > 0.1 ? tHF / decay : 0.1;
    double c = cos(2 * M_PI * p->hfCutoff / FS);
    double l44 = 0, l4c = 0;
    for (int i = 0; i < 8; i++)
    {
        double dl = s->lens[i] + (i == 1 ? 288 / FS : 0);
        double d5 = dl * -60 / decay;
        if (i < 4)
        {
            double d4 = (dl + s->lens[4 + i]) * -60 / (decay * f7);
            double g = pow(10.0, d5 / 20);
            if (d4 <= d5)
            {
                s->gain[i] = g;
                calcShelving(d4 - d5, 0, p->lfCutoff, s->shelf[i]);
            }
            else
            {
                s->gain[i] = pow(10.0, (2 * d4 - d5) / 20);
                calcShelving(d5 - d4, 1, p->lfCutoff, s->shelf[i]);
            }
            l4c += g * g;
            double G = pow(g, 2 - 2 / f6);
            double a = (G - 1) / (1 - c);
            if (a == 0)
            {
                s->pole[i] = 0;
            }
            else
            {
                double b = a * -2 - 2;
                double disc = b * b - 4 * a * a;
                double r = sqrt(disc > 0 ? disc : 0);
                double pole = (r - b) / (2 * a);
                if (fabs(pole) > 1)
                    pole = (-b - r) / (2 * a);
                s->pole[i] = pole;
            }
        }
        else
        {
            double g = pow(10.0, d5 / 20);
            s->gain[i] = g;
            l44 += g * g;
        }
    }
    double den = 4 * 0.25 * l44 * 0.25;
    double num = 1 - l44 * 0.25 * l4c * 0.25;
    s->norm = den != 0 ? sqrt(num / den > 0 ? num / den : 0) : 1.0;
}

void eaxReverbApply(Fx8010Program *prog, const EaxReverbParams *p)
{
    ReverbState s;
    memset(&s, 0, sizeof(s));
    double d = p->diffusion / 100;
    d = d > 1 ? 1 : (d < 0 ? 0 : d);
    double x = (pow(d, 8) * 0.5 + d * 0.5) * M_PI * 0.25;
    s.cos2 = cos(x) * cos(x);
    s.tanx = tan(x);
    delayLengths(p, &s);
    fdnCoeffs(p, &s);

    /* UpdateDecayCoefficients / UpdateDelayLengths */
    static const struct
    {
        uint16_t data;
        int base;
    } fdn[8] = {{0xae, 23056}, {0xb0, 34353}, {0xb2, 45938}, {0xb4, 57715},
                {0x66, 177}, {0x68, 295}, {0x6a, 588}, {0xb8, 74106}};
    for (int i = 0; i < 8; i++)
    {
        /* x87 precision matters: 117 / 48000 * 48000 truncates to 116 */
        int samples = (int)((long double)FS * s.lens[i] + fdn[i].base) - 1;
        fx8010SetTramAddress(prog, (uint16_t)(0x8000 | fdn[i].data), samples);
        fx8010SetGprFloat(prog, (uint16_t)(0x800c + i), s.cos2 * s.gain[i]);
        if (i < 4)
        {
            fx8010SetGprFloat(prog, (uint16_t)(0x8028 + i), s.pole[i] < 0.985 ? s.pole[i] : 0.985);
            fx8010SetGprFloat(prog, (uint16_t)(0x8014 + i), s.shelf[i][0]);
            fx8010SetGprFloat(prog, (uint16_t)(0x8018 + i), s.shelf[i][1]);
            fx8010SetGprFloat(prog, (uint16_t)(0x801c + i), s.shelf[i][2]);
        }
    }
    fx8010SetGprFloat(prog, 0x8057, p->diffusion / 100 * 0.618034);
    for (uint16_t v = 0x802c; v <= 0x802f; v++) /* FDN rotation */
        fx8010SetGprFloat(prog, v, s.tanx);

    /* WriteReverbLevel / WriteRefAndClusterDelayTaps */
    double late = 0.5 * s.norm * pow(10.0, p->lateLevel / 20) * 0.1 * s.cos2;
    static const uint16_t clusterData[4] = {0x9e, 0xa0, 0xa2, 0xa4};
    for (int i = 0; i < 4; i++)
    {
        fx8010SetTramAddress(prog, (uint16_t)(0x8000 | clusterData[i]), s.cluster[i] - 1);
        fx8010SetGprFloat(prog, (uint16_t)(0x8035 + i), late);
    }
    fx8010SetTramAddress(prog, 0x809c, s.refTap - 1);
    fx8010SetGprFloat(prog, 0x8053, pow(10.0, p->reflLevel / 20) * 0.1);

    /* SetEarlyAPDelays / WriteEarlyAPDelays / SetEarlyGerzonGain */
    double r = p->revDelay / 50 < 1 ? p->revDelay / 50 : 1.0;
    double k = r > 0.6 ? r : 0.6;
    static const double apMul[4] = {6.91, 10.04, 12.63, 27.826};
    static const uint16_t apData[4] = {0x8a, 0x8c, 0x8e, 0xbc};
    static const int apBase[4] = {0x4ff, 0x67a, 0x88b, 0x125a6};
    for (int i = 0; i < 4; i++)
    {
        int a = (int)((k * apMul[i] + 1) * 48 + 0.5);
        if (i == 3 && a < 0x20)
            a = 0x20;
        fx8010SetTramAddress(prog, (uint16_t)(0x8000 | apData[i]), a + apBase[i]);
        fx8010SetGpr(prog, (uint16_t)(0x8049 + i), 0x7fffffff);
    }
    fx8010SetGprFloat(prog, 0x804d, (r < 1 ? r * 0.4 + 0.6 : 1.0) * 0.414214);

    /* _SetRoomHF / _SetRoomLF */
    fx8010SetGprFloat(prog, 0x8054, roomHFCoef(p->roomHF, p->hfCutoff));
    double hp[2];
    calcHiPass(p->roomLF, p->lfCutoff, hp);
    fx8010SetGprFloat(prog, 0x8055, hp[0]);
    fx8010SetGprFloat(prog, 0x8056, hp[1]);

    /* _SetReflPan / _SetRevPan */
    double refl[9], rev[9];
    calcPans(p->reflPanAzimuth, p->reflPanDivergence, refl);
    calcPans(p->revPanAzimuth, p->revPanDivergence, rev);
    for (int i = 0; i < 8; i++)
    {
        fx8010SetGprFloat(prog, (uint16_t)(0x8039 + i), 0.5 * sqrt(0.5) * 0.913 * refl[i + 1]);
        fx8010SetGprFloat(prog, (uint16_t)(0x8041 + i), sqrt(0.5) * 0.913 * rev[i + 1]);
    }

    /* _SetModRate / _SetModDepth */
    double step = 2 * sin(M_PI * p->modRate / FS);
    fx8010SetGprFloat(prog, 0x8033, step < 0.999999 ? step : 0.999999);
    double depth = p->modDepth / 100 * 4;
    depth = p->modRate <= 0.25 ? depth * 4 : depth / p->modRate;
    if (depth > 1)
        depth = 1;
    fx8010SetGpr(prog, 0x8034, (int32_t)lround(depth * 284 * 2048));
}
