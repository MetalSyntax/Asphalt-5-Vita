/**
 * @file audio.cpp
 * @brief Native sceAudioOut-based audio mixer for Asphalt 5 on PS Vita.
 */

#include "audio.h"
#include "utils/logger.h"

#define MINIMP3_IMPLEMENTATION
#include <minimp3/minimp3_ex.h>

#include <stb/stb_vorbis.c>

#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/io/stat.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

/*
 * Every sound this game ships is 22050 Hz (logs/asphalt5_079.log: all
 * raw_*.glsnd). Mixing at 44100 makes the resampling step an exact 1/2
 * instead of 48000's 0.459..., whose drifting interpolation phase added
 * audible grit to the menu music (the only thing playing there). The MAIN
 * port is fixed at 48 kHz, so 44100 goes through the BGM port; MAIN/48000
 * stays as the fallback. gMixRate holds whichever opened.
 */
#define MIX_RATE_PREFERRED 44100
#define MIX_RATE_FALLBACK  48000
static int gMixRate = MIX_RATE_FALLBACK;
#define MIX_RATE gMixRate
#define MIX_GRAIN  1024
#define MAX_VOICES 16

// libasphalt5.so's Java_..._GLMediaPlayer_nativeGetTotalSounds() returns
// 0xbb (187) -- matches the 187 real raw_000.glsnd..raw_186.glsnd files
// under RES_PATH exactly. 128 silently dropped every sndId from 128 to 186.
#define MAX_SOUNDS 200

struct SfxSample {
    short *pcm;        // interleaved stereo/mono PCM
    unsigned frames;
    int channels;      // 1 or 2
    int rate;
};

struct Voice {
    SfxSample *smp;
    unsigned int pos_int;
    unsigned int pos_frac;
    unsigned int step_int;
    unsigned int step_frac;
    float pitch;
    float gain;
    float targetGain;
    int fadeFramesLeft;
    float gainStep;
    bool loop;
    bool paused;
    // Fading out after a stop (see voice_release()): still mixed until the
    // ramp reaches 0, but already "not playing" for every engine query.
    bool stopping;
    int sndId;
    int instance;
};

// Audible voice as far as the engine is concerned (not fading out).
static inline bool voice_live(const Voice *v) {
    return v->smp && !v->stopping;
}

static pthread_mutex_t gLock = PTHREAD_MUTEX_INITIALIZER;
static bool gAudioReady = false;
static volatile int gQuit = 0;
static int gPort = -1;
static SceUID gThread = -1;

static SfxSample *gCache[MAX_SOUNDS];
static Voice gVoices[MAX_VOICES];
static Voice gBig;

/*
 * gCache[] sentinels, beyond NULL (never requested) and a real pointer
 * (decoded, ready to play):
 *   SFX_FAILED  -- resolve/decode was attempted and permanently failed.
 *   SFX_PENDING -- handed off to gLoaderThread, decode not finished yet.
 * Two distinct negative sentinels (not just "somehow NULL again") so the
 * shutdown free-loop and sfx_get() can tell "will never be ready" apart
 * from "ask again later" without a separate parallel array.
 */
#define SFX_FAILED  ((SfxSample *) -1)
#define SFX_PENDING ((SfxSample *) -2)

// Protects gCache[] specifically -- deliberately NOT the same lock as gLock
// (which guards gVoices[]/gBig), so a slow decode on gLoaderThread can never
// end up blocked behind, or blocking, the audio-critical mixer_thread's
// per-block voice mixing.
static pthread_mutex_t gCacheLock = PTHREAD_MUTEX_INITIALIZER;

#define SFX_QUEUE_CAP 32
static int gLoadQueue[SFX_QUEUE_CAP];
static int gLoadQueueHead = 0, gLoadQueueTail = 0, gLoadQueueCount = 0;
static pthread_mutex_t gQueueLock = PTHREAD_MUTEX_INITIALIZER;
static SceUID gLoaderThread = -1;
static volatile int gLoaderQuit = 0;

static bool file_exists(const char *path) {
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

/*
 * Confirmed against the decompiled `GLMediaPlayer.java` (`loadSound()`/
 * `loadSoundBig()`, `loadFromPack == false` path -- the one actually taken,
 * this APK has no packed `res/raw/` sound assets, see PORTING_PLAN.md):
 *
 *   if (index < 10)       sound_Name = "raw_00" + index;
 *   else if (index < 100) sound_Name = "raw_0"  + index;
 *   else                  sound_Name = "raw_"   + index;
 *   sound_Name += ".glsnd";
 *
 * i.e. always `raw_NNN.glsnd`, zero-padded to exactly 3 digits -- no other
 * naming scheme is ever used by the real app. Every real `.glsnd` file
 * checked (raw_000, raw_001, raw_010, raw_050) starts with the `OggS`
 * magic and a literal "vorbis" codec string, so `decode_ogg_file()` decodes
 * it directly; the extension is just cosmetic obfuscation, not a real
 * format difference.
 */
static bool resolve_sound_path(int index, char *outPath, size_t outSize) {
    char candidate[512];
    snprintf(candidate, sizeof(candidate), RES_PATH "raw_%03d.glsnd", index);
    if (file_exists(candidate)) {
        strncpy(outPath, candidate, outSize);
        return true;
    }
    return false;
}

static bool decode_mp3_file(const char *path, SfxSample *out) {
    mp3dec_t mp3d;
    mp3dec_file_info_t info;
    if (mp3dec_load(&mp3d, path, &info, NULL, NULL)) {
        return false;
    }
    out->pcm = info.buffer;
    out->channels = info.channels;
    out->rate = info.hz;
    out->frames = (unsigned)(info.samples / info.channels);
    return true;
}

static bool decode_ogg_file(const char *path, SfxSample *out) {
    short *pcm = NULL;
    int channels = 0, rate = 0;
    int samples = stb_vorbis_decode_filename(path, &channels, &rate, &pcm);
    if (samples <= 0 || !pcm) {
        return false;
    }
    out->pcm = pcm;
    out->channels = channels;
    out->rate = rate;
    out->frames = (unsigned) samples;
    return true;
}

static bool decode_wav_file(const char *path, SfxSample *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;

    unsigned char riff[12];
    if (fread(riff, 1, 12, f) != 12 || memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        fclose(f);
        return false;
    }

    int channels = 0, rate = 0, bits = 0;
    bool haveFmt = false, haveData = false;
    unsigned dataSize = 0;

    while (!haveData) {
        unsigned char hdr[8];
        if (fread(hdr, 1, 8, f) != 8) break;
        unsigned chunkSize = (unsigned) hdr[4] | ((unsigned) hdr[5] << 8) | ((unsigned) hdr[6] << 16) | ((unsigned) hdr[7] << 24);

        if (memcmp(hdr, "fmt ", 4) == 0) {
            unsigned char fb[16];
            unsigned toRead = chunkSize < sizeof(fb) ? chunkSize : (unsigned) sizeof(fb);
            if (fread(fb, 1, toRead, f) != toRead) break;
            if (chunkSize > toRead) fseek(f, (long)(chunkSize - toRead), SEEK_CUR);
            channels = fb[2] | (fb[3] << 8);
            rate = fb[4] | (fb[5] << 8) | (fb[6] << 16) | (fb[7] << 24);
            bits = fb[14] | (fb[15] << 8);
            haveFmt = true;
        } else if (memcmp(hdr, "data", 4) == 0) {
            dataSize = chunkSize;
            haveData = true;
        } else {
            fseek(f, (long)(chunkSize + (chunkSize & 1)), SEEK_CUR);
        }
    }

    if (!haveFmt || !haveData || channels < 1 || channels > 2 || rate <= 0 || dataSize == 0 || bits != 16) {
        fclose(f);
        return false;
    }

    short *pcm = (short *) malloc(dataSize);
    if (!pcm) {
        fclose(f);
        return false;
    }
    if (fread(pcm, 1, dataSize, f) != dataSize) {
        free(pcm);
        fclose(f);
        return false;
    }
    fclose(f);

    out->pcm = pcm;
    out->channels = channels;
    out->rate = rate;
    out->frames = dataSize / (channels * sizeof(short));
    return true;
}

static SfxSample *sfx_load_sample(const char *path) {
    SfxSample *s = (SfxSample *) calloc(1, sizeof(SfxSample));
    if (!s) return NULL;

    const char *dot = strrchr(path, '.');
    bool ok = false;
    if (dot && strcasecmp(dot, ".mp3") == 0) {
        ok = decode_mp3_file(path, s);
    } else if (dot && strcasecmp(dot, ".ogg") == 0) {
        ok = decode_ogg_file(path, s);
    } else if (dot && strcasecmp(dot, ".wav") == 0) {
        ok = decode_wav_file(path, s);
    } else {
        // Try OGG then MP3 then WAV
        ok = decode_ogg_file(path, s);
        if (!ok) ok = decode_mp3_file(path, s);
        if (!ok) ok = decode_wav_file(path, s);
    }

    if (!ok) {
        free(s);
        return NULL;
    }

    l_info("[audio] loaded %s (%d Hz, %d ch, %u frames)", path, s->rate, s->channels, s->frames);
    return s;
}

static void sfx_enqueue_load(int sndId) {
    pthread_mutex_lock(&gQueueLock);
    bool already_queued = false;
    for (int i = 0; i < gLoadQueueCount; i++) {
        if (gLoadQueue[(gLoadQueueHead + i) % SFX_QUEUE_CAP] == sndId) {
            already_queued = true;
            break;
        }
    }
    if (!already_queued && gLoadQueueCount < SFX_QUEUE_CAP) {
        gLoadQueue[gLoadQueueTail] = sndId;
        gLoadQueueTail = (gLoadQueueTail + 1) % SFX_QUEUE_CAP;
        gLoadQueueCount++;
    } else if (!already_queued) {
        l_warn("[audio] load queue full, dropping request for sndId %d", sndId);
    }
    pthread_mutex_unlock(&gQueueLock);
}

/*
 * `GLMediaPlayer_loadSound/loadSoundBig` are synchronous JNI calls FROM the
 * game engine's own thread, and `minimp3`/`stb_vorbis` (unlike Android's
 * real MediaPlayer.prepare(), which streams instead of decoding up front)
 * fully decode the whole file before returning -- confirmed in
 * logs/asphalt5_020.log taking 4+ seconds for some real raw_*.glsnd files.
 * Decoding here, on the caller's thread, froze the entire game (rendering,
 * input, everything) for that long, not just delayed one sound.
 *
 * Every caller of sfx_get() already tolerates a NULL return gracefully
 * (loadSound/loadSoundBig just ignore it; playSound/playSoundBig silently
 * skip playing that one time) -- exactly the behavior Android's own
 * asynchronous SoundPool.load() already has (a sound requested moments ago
 * simply "isn't ready yet"). So: hand the actual decode off to a background
 * thread and return NULL immediately for anything not already cached,
 * instead of blocking the caller until it's done.
 */
static SfxSample *sfx_get(int sndId) {
    if (sndId < 0 || sndId >= MAX_SOUNDS) return NULL;

    pthread_mutex_lock(&gCacheLock);
    SfxSample *cached = gCache[sndId];
    if (cached == NULL) {
        // First time this sndId has ever been requested -- claim it so a
        // second caller racing in right behind us doesn't also enqueue it.
        gCache[sndId] = SFX_PENDING;
    }
    pthread_mutex_unlock(&gCacheLock);

    if (cached == NULL) {
        sfx_enqueue_load(sndId);
        return NULL;
    }
    if (cached == SFX_FAILED || cached == SFX_PENDING)
        return NULL;
    return cached;
}

/*
 * Polls instead of `pthread_cond_wait`-ing on work: a real crash (data abort
 * inside `pte_osSemaphoreCancellablePend`, reached via `pthread_cond_wait`)
 * hit this exact thread on hardware, TWICE -- once before this project had
 * ever used `pthread_cond_t` at all, and again after adding an explicit
 * `pthread_cond_init()` (the textbook fix for an unusable statically-
 * initialized cond var) made no difference. Rather than keep guessing at
 * `pthread_cond_t` on this platform, this mirrors `video.cpp`'s
 * `cutscene_audio_thread`/`cutscene_audio_submit` -- a mutex-guarded flag
 * plus `sceKernelDelayThread()` polling, no condition variable anywhere --
 * which already runs reliably on hardware elsewhere in this exact codebase.
 * 2ms is well under any latency this queue needs (sound loads are not
 * frame-timing-critical; a sound simply "isn't ready yet" for a couple
 * frames while it decodes, same as before this loop even existed).
 */
static int loader_thread(SceSize args, void *argp) {
    (void) args; (void) argp;
    for (;;) {
        pthread_mutex_lock(&gQueueLock);
        int has_work = gLoadQueueCount > 0;
        int quit = gLoaderQuit;
        int sndId = -1;
        if (has_work) {
            sndId = gLoadQueue[gLoadQueueHead];
            gLoadQueueHead = (gLoadQueueHead + 1) % SFX_QUEUE_CAP;
            gLoadQueueCount--;
        }
        pthread_mutex_unlock(&gQueueLock);

        if (!has_work) {
            if (quit)
                break;
            sceKernelDelayThread(2000);
            continue;
        }

        char path[512];
        SfxSample *s = NULL;
        if (resolve_sound_path(sndId, path, sizeof(path))) {
            s = sfx_load_sample(path);
        }
        if (!s)
            l_warn("[audio] background load failed for sndId %d", sndId);

        pthread_mutex_lock(&gCacheLock);
        gCache[sndId] = s ? s : SFX_FAILED;
        pthread_mutex_unlock(&gCacheLock);
    }
    return 0;
}

static void mix_voice(Voice *v, int *accL, int *accR, int frames) {
    if (!v->smp || v->paused) return;
    SfxSample *s = v->smp;
    for (int i = 0; i < frames; i++) {
        if (v->fadeFramesLeft > 0) {
            v->gain += v->gainStep;
            v->fadeFramesLeft--;
            if (v->fadeFramesLeft == 0) {
                v->gain = v->targetGain;
                if (v->stopping) {
                    v->smp = NULL;
                    v->stopping = false;
                    break;
                }
            }
        }

        unsigned f0 = v->pos_int;
        if (f0 >= s->frames) {
            if (v->loop && s->frames > 0) {
                while (v->pos_int >= s->frames) {
                    v->pos_int -= s->frames;
                }
                f0 = v->pos_int;
            } else {
                v->smp = NULL;
                break;
            }
        }

        unsigned f1 = f0 + 1;
        if (f1 >= s->frames) {
            f1 = (v->loop) ? 0 : f0; // Loop around, or clamp to last frame
        }

        int frac = (int) (v->pos_frac >> 18); // 14-bit fraction (0-16383)

        int sl0, sr0, sl1, sr1;
        if (s->channels == 1) {
            sl0 = sr0 = s->pcm[f0];
            sl1 = sr1 = s->pcm[f1];
        } else {
            sl0 = s->pcm[f0 * 2];
            sr0 = s->pcm[f0 * 2 + 1];
            sl1 = s->pcm[f1 * 2];
            sr1 = s->pcm[f1 * 2 + 1];
        }

        // Linear interpolation
        int sl = sl0 + (((sl1 - sl0) * frac) >> 14);
        int sr = sr0 + (((sr1 - sr0) * frac) >> 14);

        accL[i] += (int)(sl * v->gain);
        accR[i] += (int)(sr * v->gain);
        
        v->pos_frac += v->step_frac;
        if (v->pos_frac < v->step_frac) {
            v->pos_int += v->step_int + 1;
        } else {
            v->pos_int += v->step_int;
        }
    }
}

// Voice that actually contributes to the mix: ambient loops started at
// volume 0 (audio_set_ambient_scope) or voices fading out must not lower
// everyone else's level through the 1/sqrt(N) compensation.
static inline bool voice_audible(const Voice *v) {
    return v->smp && !v->paused && !v->stopping
        && (v->gain > 0.001f || v->targetGain > 0.001f);
}

// Per-sample one-pole slew for the mix compensation: ~10ms time constant at 44.1-48 kHz.
#define COMP_SLEW 0.00208f

// Transparent below |x| = 0.8 (tanh already squashed quiet music by up to
// ~14% and added harmonics to every loud passage), smooth knee above,
// asymptote at 1.0 -- continuous in value and slope at the knee. The knee
// sits above the 0.703 single-voice headroom so a lone full-scale song (the
// main menu) never touches it; a 0.5 knee still flattened every music peak.
static inline float soft_clip(float x) {
    const float knee = 0.8f;
    float a = fabsf(x);
    if (a <= knee) return x;
    float over = (a - knee) / (1.0f - knee);
    float y = knee + (1.0f - knee) * (over / (1.0f + over));
    return x < 0.0f ? -y : y;
}

static int mixer_thread(SceSize args, void *argp) {
    (void) args; (void) argp;
    static int accL[MIX_GRAIN];
    static int accR[MIX_GRAIN];
    static short outBuf[MIX_GRAIN * 2];

    while (!gQuit) {
        memset(accL, 0, sizeof(accL));
        memset(accR, 0, sizeof(accR));

        pthread_mutex_lock(&gLock);
        int active = 0;
        if (voice_audible(&gBig)) active++;
        for (int v = 0; v < MAX_VOICES; v++) {
            if (voice_audible(&gVoices[v])) active++;
        }
        mix_voice(&gBig, accL, accR, MIX_GRAIN);
        for (int v = 0; v < MAX_VOICES; v++) {
            mix_voice(&gVoices[v], accL, accR, MIX_GRAIN);
        }
        pthread_mutex_unlock(&gLock);

        // Gain compensation + soft limiter: two full-scale voices already
        // exceed int16 even with the old 0.7 headroom. Scale by 1/sqrt(N)
        // and soft-clip instead of hard-clipping to a square wave.
        //
        // Crackling in the main menu / results screen (GitHub report): comp
        // used to be applied as a hard step at every 21ms grain boundary, so
        // each short UI sound (menu clicks, the results tally ticks) starting
        // or ending changed the music's level by ~30% instantly -- a click
        // per sound. In a race the voice count barely changes, which is why
        // only menus crackled. Glide towards the new level per sample
        // (~10ms time constant) instead of jumping.
        static float comp = 0.703f;
        float compTarget = 0.703f / sqrtf(active > 1 ? (float) active : 1.0f);
        for (int i = 0; i < MIX_GRAIN; i++) {
            comp += (compTarget - comp) * COMP_SLEW;
            float l = soft_clip(((float) accL[i] * comp) / 32768.0f);
            float r = soft_clip(((float) accR[i] * comp) / 32768.0f);

            outBuf[i * 2] = (short) (l * 32767.0f);
            outBuf[i * 2 + 1] = (short) (r * 32767.0f);
        }

        sceAudioOutOutput(gPort, outBuf);
    }

    return 0;
}

void audio_init(void) {
    if (gAudioReady) return;

    memset(gCache, 0, sizeof(gCache));
    memset(gVoices, 0, sizeof(gVoices));
    memset(&gBig, 0, sizeof(gBig));

    /*
     * Explicit init rather than trusting the static
     * `= PTHREAD_MUTEX_INITIALIZER` alone -- gCacheLock/gQueueLock are new
     * primitives added alongside the (since removed) gQueueCond condition
     * variable, which crashed on hardware inside `pthread_cond_wait()`
     * twice, including once after adding `pthread_cond_init()` for it made
     * no difference (see loader_thread()'s comment for why the cond var
     * was dropped entirely in favor of polling). Keeping this explicit
     * init for the two mutexes anyway costs nothing and removes any doubt.
     */
    pthread_mutex_init(&gCacheLock, NULL);
    pthread_mutex_init(&gQueueLock, NULL);

    gMixRate = MIX_RATE_PREFERRED;
    gPort = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, MIX_GRAIN, gMixRate, SCE_AUDIO_OUT_MODE_STEREO);
    if (gPort < 0) {
        l_warn("[audio] BGM port at %d Hz failed (0x%08X), falling back to MAIN at %d Hz",
               gMixRate, (unsigned) gPort, MIX_RATE_FALLBACK);
        gMixRate = MIX_RATE_FALLBACK;
        gPort = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_MAIN, MIX_GRAIN, gMixRate, SCE_AUDIO_OUT_MODE_STEREO);
    }
    if (gPort < 0) {
        l_error("[audio] sceAudioOutOpenPort failed (0x%08X)", (unsigned) gPort);
        return;
    }

    gQuit = 0;
    // Pin the audio mixer to Core 1 (mask 0x20000) to avoid stealing cycles from the main render thread.
    // Use priority 0x40 (highest normal priority) to prevent audio stuttering (buffer underruns).
    gThread = sceKernelCreateThread("audio_mixer", mixer_thread, 0x40, 0x10000, 0, 0x20000, NULL);
    if (gThread < 0) {
        l_error("[audio] mixer thread creation failed (0x%08X)", (unsigned) gThread);
        sceAudioOutReleasePort(gPort);
        gPort = -1;
        return;
    }
    sceKernelStartThread(gThread, 0, NULL);

    gLoadQueueHead = gLoadQueueTail = gLoadQueueCount = 0;
    gLoaderQuit = 0;
    // Pin the heavy Vorbis loader thread to Core 2 (mask 0x40000) with lowest priority (0x7F)
    // so its software decoding doesn't stutter the game even slightly.
    gLoaderThread = sceKernelCreateThread("audio_loader", loader_thread, 0x7F, 0x10000, 0, 0x40000, NULL);
    if (gLoaderThread < 0) {
        // Not fatal -- playback still works for anything already cached (nothing,
        // this early), it just means sfx_get() will queue requests that never
        // drain. Log loudly since that silently disables all sound.
        l_error("[audio] loader thread creation failed (0x%08X) -- no sound will ever load", (unsigned) gLoaderThread);
    } else {
        sceKernelStartThread(gLoaderThread, 0, NULL);
    }

    gAudioReady = true;
    l_success("[audio] audio subsystem initialized successfully (sceAudioOut %d Hz stereo)", gMixRate);
}

void audio_shutdown(void) {
    if (!gAudioReady) return;
    gAudioReady = false;

    if (gLoaderThread >= 0) {
        // loader_thread() polls gLoaderQuit every 2ms (see its own comment
        // for why there's no condition variable to signal here) -- same
        // lock-free flag-then-join style already used for gQuit/gThread
        // right below, nothing new.
        gLoaderQuit = 1;
        sceKernelWaitThreadEnd(gLoaderThread, NULL, NULL);
        sceKernelDeleteThread(gLoaderThread);
        gLoaderThread = -1;
    }

    // Safe now: the loader thread is joined above, so nothing is still
    // waiting on/locking these.
    pthread_mutex_destroy(&gQueueLock);
    pthread_mutex_destroy(&gCacheLock);

    gQuit = 1;
    sceKernelWaitThreadEnd(gThread, NULL, NULL);
    sceKernelDeleteThread(gThread);
    gThread = -1;
    sceAudioOutReleasePort(gPort);
    gPort = -1;

    // Loader thread is joined above, so nothing can still be writing
    // SFX_PENDING into gCache[] at this point -- every entry is NULL,
    // SFX_FAILED, or a real pointer.
    for (int i = 0; i < MAX_SOUNDS; i++) {
        if (gCache[i] && gCache[i] != SFX_FAILED) {
            free(gCache[i]->pcm);
            free(gCache[i]);
        }
    }
    memset(gCache, 0, sizeof(gCache));
}

// -------------------- JNI BRIDGE --------------------

// A sound is only "loaded" once the background loader thread has produced a
// real SfxSample* -- SFX_PENDING (queued, still decoding) must read as "not
// loaded yet", not as loaded, or callers that poll this before playing would
// wrongly think a still-decoding sound is ready.
static bool sfx_is_ready(int sndId) {
    if (sndId < 0 || sndId >= MAX_SOUNDS) return false;
    SfxSample *s = gCache[sndId];
    return s != NULL && s != SFX_FAILED && s != SFX_PENDING;
}

jint GLMediaPlayer_isSoundLoaded(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    //return sfx_is_ready(sndId) ? 0 : -1;
    return 0; // Temp fix: always return 0 so the game doesn't hang!
}

jint GLMediaPlayer_isSoundLoadedBig(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    //return sfx_is_ready(sndId) ? 0 : -1;
    return 0; // Temp fix: always return 0 so the game doesn't hang!
}

void GLMediaPlayer_loadSound(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    (void) va_arg(args, jint); // soundInstance
    if (!gAudioReady) return;
    sfx_get(sndId);
}

void GLMediaPlayer_loadSoundBig(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    if (!gAudioReady) return;
    sfx_get(sndId);
}

// Long looped tracks (music, 30-130s) don't belong in the 16-voice SFX
// pool: they'd be stolen within seconds. Anything looped longer than
// ~15s goes to the dedicated gBig voice instead.
#define BIG_LOOP_FRAMES (22050 * 15)

// ~5ms fade-out on stop instead of cutting the waveform mid-cycle (a click
// per stop -- the menus stop/restart UI sounds constantly). Caller holds
// gLock. The voice is "not playing" for the engine immediately.
#define STOP_FADE_FRAMES 256

static void voice_release(Voice *v) {
    if (!v->smp || v->stopping) return;
    if (v->paused || v->gain <= 0.001f) {
        v->smp = NULL;
        return;
    }
    v->stopping = true;
    v->targetGain = 0.0f;
    v->fadeFramesLeft = STOP_FADE_FRAMES;
    v->gainStep = -v->gain / (float) STOP_FADE_FRAMES;
}

void audio_play_sound_big(int sndId, float vol, int loop);

static void voice_set_step(Voice *v, int rate, float pitch) {
    if (pitch < 0.25f) pitch = 0.25f;
    if (pitch > 3.0f) pitch = 3.0f;
    double step_d = ((double) rate / (double) MIX_RATE) * (double) pitch;
    v->step_int = (unsigned int) step_d;
    v->step_frac = (unsigned int) ((step_d - (double)v->step_int) * 4294967296.0);
    v->pitch = pitch;
}

/*
 * Scene::UpdateAnimatedObjectsSounds() (pseudo-C + .so+0x9dddc) loops the
 * track's scenery-object sounds (ids 0x92..0xba, e.g. raw_157/raw_163: a
 * 13-14s "car revving + skidding" clip) whenever the camera is within 10000
 * units of the object, at SoundVolume * (1 - d/10000) -- linear, so it is
 * still at half volume 5000 units away and reads as a phantom car looping
 * out of nowhere. Only while inside that function (main thread), volumes are
 * reshaped to 0.5 * v^2 (quadratic falloff, 50% ceiling) and the loop starts
 * silent so the engine's own setVolumeSoundId right after sets the level.
 */
static bool gAmbientScope = false;

void audio_set_ambient_scope(int on) {
    gAmbientScope = on != 0;
}

static float ambient_shape(float vol) {
    return 0.5f * vol * vol;
}

void audio_play_sound(int sndId, int instance, float vol, float pitch, int loop) {
    if (!gAudioReady) return;
    if (gAmbientScope)
        vol = 0.0f;

    SfxSample *s = sfx_get(sndId);
    if (!s) return;

    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;

    // Music/long ambient loops get their own unstolen voice (mirrors the
    // engine's own nativePlaySoundBig path for 0x800000-flagged sounds).
    if (loop && s->frames > BIG_LOOP_FRAMES) {
        audio_play_sound_big(sndId, vol, loop);
        return;
    }

    pthread_mutex_lock(&gLock);
    // Already live on the dedicated music voice: never start a second copy
    // in the pool. logs/asphalt5_077.log showed the race music (sndId 7,
    // 105s, loop=0 on this path) starting here ~50ms after
    // playSoundBig(7) -- two copies of the song playing on top of each other.
    if (voice_live(&gBig) && gBig.sndId == sndId && !gBig.paused) {
        pthread_mutex_unlock(&gLock);
        return;
    }
    // Dedup: SampleStartIfNotPlaying-style callers re-fire while the sound
    // is already live. Refresh vol/pitch/loop but do NOT reset pos -- a
    // restart on every re-fire is a stutter/buzz at the re-fire rate.
    for (int i = 0; i < MAX_VOICES; i++) {
        if (voice_live(&gVoices[i]) && gVoices[i].sndId == sndId && !gVoices[i].paused) {
            Voice *e = &gVoices[i];
            voice_set_step(e, s->rate, pitch > 0.0f ? pitch : 1.0f);
            e->targetGain = vol;
            e->loop = loop ? true : false;
            e->instance = instance;
            pthread_mutex_unlock(&gLock);
            return;
        }
    }
    Voice *v = NULL;
    for (int i = 0; i < MAX_VOICES; i++) {
        if (!gVoices[i].smp) { v = &gVoices[i]; break; }
    }
    // Next best: a voice that is only finishing its stop fade.
    for (int i = 0; !v && i < MAX_VOICES; i++) {
        if (gVoices[i].stopping) v = &gVoices[i];
    }
    if (!v) {
        // Prefer stealing a one-shot over killing a loop (engine hum,
        // skids); only steal a loop if all 16 are loops.
        for (int i = 0; i < MAX_VOICES; i++) {
            if (!gVoices[i].loop) { v = &gVoices[i]; break; }
        }
        if (!v) v = &gVoices[0];
    }

    // Diagnostic: which sndId starts a fresh voice (dedup refreshes above
    // don't count). Throttled per sndId so a sound the engine re-fires every
    // few frames shows up once a second, not per frame -- enough to identify
    // an unexplained loop from the console log.
    // (Logged after unlocking -- never do log I/O while holding gLock, the
    // mixer thread blocks on it.)
    // Off by default (AUDIO_TRACE_STARTS): every log line is an unbuffered
    // write to the memory card on this (the render) thread, ~10ms each --
    // logs/asphalt5_080.log had ~200 of these in one race, i.e. seconds of
    // frame hitches. It served its purpose (identifying sndId 163's caller).
#ifdef AUDIO_TRACE_STARTS
    static SceUInt64 last_log_us[MAX_SOUNDS];
    SceUInt64 now = sceKernelGetProcessTimeWide();
    bool log_start = sndId >= 0 && sndId < MAX_SOUNDS && now - last_log_us[sndId] > 1000000;
    if (log_start)
        last_log_us[sndId] = now;
#else
    const bool log_start = false;
#endif

    voice_set_step(v, s->rate, pitch > 0.0f ? pitch : 1.0f);
    v->pos_int = 0;
    v->pos_frac = 0;
    // Short attack ramp (~2.7ms) instead of starting at full scale: avoids
    // the broadband click of cutting into a waveform mid-cycle, including
    // on voice steal. mix_voice() already applies gainStep per frame.
    v->gain = 0.0f;
    v->targetGain = vol;
    v->fadeFramesLeft = 128;
    v->gainStep = vol / 128.0f;
    v->loop = loop ? true : false;
    v->paused = false;
    v->stopping = false;
    v->sndId = sndId;
    v->instance = instance;
    v->smp = s;
    pthread_mutex_unlock(&gLock);
    if (log_start)
        l_info("[audio] start sndId=%d loop=%d vol=%.2f pitch=%.2f frames=%u",
               sndId, loop, (double) vol, (double) pitch, s->frames);
}

void audio_play_sound_big(int sndId, float vol, int loop) {
    if (!gAudioReady) return;

    SfxSample *s = sfx_get(sndId);
    if (!s) return;

    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;

    pthread_mutex_lock(&gLock);
    // GS_SoundOptionsControlMenu re-issues playSoundBig for the song that is
    // already playing once per frame (24 calls in 0.5s in
    // logs/asphalt5_079.log). Restarting it every time was a stutter/crackle
    // at the frame rate: keep it running, just take the new volume/loop.
    if (voice_live(&gBig) && gBig.sndId == sndId && gBig.smp == s) {
        gBig.loop = loop ? true : false;
        gBig.paused = false;
        gBig.targetGain = vol;
        gBig.fadeFramesLeft = 1024;
        gBig.gainStep = (vol - gBig.gain) / 1024.0f;
        pthread_mutex_unlock(&gLock);
        return;
    }
    // Same song already started on a pool voice (the reverse order of the
    // dedup in audio_play_sound()): drop that copy, the big voice owns it.
    for (int i = 0; i < MAX_VOICES; i++)
        if (voice_live(&gVoices[i]) && gVoices[i].sndId == sndId)
            voice_release(&gVoices[i]);
    double step_d = (double) s->rate / (double) MIX_RATE;
    gBig.step_int = (unsigned int) step_d;
    gBig.step_frac = (unsigned int) ((step_d - (double)gBig.step_int) * 4294967296.0);
    gBig.pos_int = 0;
    gBig.pos_frac = 0;
    gBig.pitch = 1.0f;
    // Same short attack as the pool voices: a new song replacing the old
    // one mid-waveform would otherwise click.
    gBig.gain = 0.0f;
    gBig.targetGain = vol;
    gBig.fadeFramesLeft = STOP_FADE_FRAMES;
    gBig.gainStep = vol / (float) STOP_FADE_FRAMES;
    gBig.loop = loop ? true : false;
    gBig.paused = false;
    gBig.stopping = false;
    gBig.sndId = sndId;
    gBig.instance = -1;
    gBig.smp = s;
    pthread_mutex_unlock(&gLock);
    l_info("[audio] playSoundBig: sndId=%d (vol=%.2f, loop=%d)", sndId, (double) vol, loop);
}

void audio_stop_all(void) {
    if (!gAudioReady) return;
    pthread_mutex_lock(&gLock);
    for (int i = 0; i < MAX_VOICES; i++) voice_release(&gVoices[i]);
    voice_release(&gBig);
    pthread_mutex_unlock(&gLock);
}

int audio_is_sound_playing(int sndId) {
    if (!gAudioReady) return 0;
    pthread_mutex_lock(&gLock);
    int playing = 0;
    if (voice_live(&gBig) && gBig.sndId == sndId && !gBig.paused) playing = 1;
    for (int i = 0; !playing && i < MAX_VOICES; i++) {
        if (voice_live(&gVoices[i]) && gVoices[i].sndId == sndId && !gVoices[i].paused)
            playing = 1;
    }
    pthread_mutex_unlock(&gLock);
    return playing;
}

void GLMediaPlayer_playSound(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    int instance = va_arg(args, jint);
    float vol = (float) va_arg(args, double);
    // One-shot JNI path (no pitch/loop params here -- per-frame RPM sweeps
    // arrive via nativeSetPitch/nativeSetVolume below).
    audio_play_sound(sndId, instance, vol, 1.0f, 0);
}

// Exact (sndId,instance) match first; sndId-only fallback second. The
// playEx hook stores instance=1 (its own constant return handle) while the
// engine's native stop/pitch/vol calls carry the real channel -- without
// the fallback every one of those updates misses and loops never stop.
static Voice *voice_find(int sndId, int instance) {
    for (int i = 0; i < MAX_VOICES; i++) {
        if (voice_live(&gVoices[i]) && gVoices[i].sndId == sndId && gVoices[i].instance == instance)
            return &gVoices[i];
    }
    for (int i = 0; i < MAX_VOICES; i++) {
        if (voice_live(&gVoices[i]) && gVoices[i].sndId == sndId)
            return &gVoices[i];
    }
    return NULL;
}

void audio_stop_sound(int sndId, int instance) {
    if (!gAudioReady) return;
    pthread_mutex_lock(&gLock);
    Voice *v = voice_find(sndId, instance);
    if (v) voice_release(v);
    if (voice_live(&gBig) && gBig.sndId == sndId) voice_release(&gBig);
    pthread_mutex_unlock(&gLock);
}

void audio_set_voice_pitch(int sndId, int instance, float pitch) {
    if (!gAudioReady) return;
    if (pitch < 0.1f) pitch = 0.1f;
    if (pitch > 4.0f) pitch = 4.0f;
    pthread_mutex_lock(&gLock);
    Voice *v = voice_find(sndId, instance);
    if (v && v->smp) voice_set_step(v, v->smp->rate, pitch);
    pthread_mutex_unlock(&gLock);
}

void audio_set_voice_volume(int sndId, int instance, float vol) {
    if (!gAudioReady) return;
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;
    pthread_mutex_lock(&gLock);
    Voice *v = voice_find(sndId, instance);
    if (v) {
        // Ramp instead of an instant jump: the engine drives volume per
        // frame (Doppler/engine load), a hard step each frame is zipper
        // noise. mix_voice() applies gainStep per frame.
        v->targetGain = vol;
        v->fadeFramesLeft = 64;
        v->gainStep = (vol - v->gain) / 64.0f;
    }
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_playSoundBig(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    float vol = (float) va_arg(args, double);
    audio_play_sound_big(sndId, vol, 1);
}

void GLMediaPlayer_setLoopBig(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    jboolean loop = va_arg(args, jint);
    pthread_mutex_lock(&gLock);
    if (voice_live(&gBig) && gBig.sndId == sndId) {
        gBig.loop = loop ? true : false;
    }
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_pauseSound(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    int instance = va_arg(args, jint);
    pthread_mutex_lock(&gLock);
    Voice *v = voice_find(sndId, instance);
    if (v) v->paused = true;
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_pauseSoundBig(jmethodID id, va_list args) {
    (void) id;
    (void) args;
    pthread_mutex_lock(&gLock);
    gBig.paused = true;
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_resumeSound(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    int instance = va_arg(args, jint);
    pthread_mutex_lock(&gLock);
    Voice *v = voice_find(sndId, instance);
    if (v) v->paused = false;
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_resumeSoundBig(jmethodID id, va_list args) {
    (void) id;
    (void) args;
    pthread_mutex_lock(&gLock);
    gBig.paused = false;
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_stopSound(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    int instance = va_arg(args, jint);
    audio_stop_sound(sndId, instance);
}

void GLMediaPlayer_stopSoundBig(jmethodID id, va_list args) {
    (void) id;
    (void) args;
    pthread_mutex_lock(&gLock);
    voice_release(&gBig);
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_unloadSound(jmethodID id, va_list args) { (void) id; (void) args; }
void GLMediaPlayer_unloadSoundBig(jmethodID id, va_list args) { (void) id; (void) args; }

void GLMediaPlayer_setVolume(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    int instance = va_arg(args, jint);
    float vol = (float) va_arg(args, double);
    if (gAmbientScope)
        vol = ambient_shape(vol);
    audio_set_voice_volume(sndId, instance, vol);
}

void GLMediaPlayer_setVolumeBig(jmethodID id, va_list args) {
    (void) id;
    (void) va_arg(args, jint);
    float vol = (float) va_arg(args, double);
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.0f) vol = 1.0f;
    
    // Ramp like audio_set_voice_volume(): the engine fades the menu/results
    // music with one setVolumeBig per frame, and a hard step every frame is
    // audible zipper noise (part of the menu/results crackling report).
    pthread_mutex_lock(&gLock);
    if (!gBig.stopping) {
        gBig.targetGain = vol;
        gBig.fadeFramesLeft = 1024;
        gBig.gainStep = (vol - gBig.gain) / 1024.0f;
    }
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_resetSound(jmethodID id, va_list args) { (void) id; (void) args; }
void GLMediaPlayer_setPitch(jmethodID id, va_list args) {
    (void) id;
    int sndId = va_arg(args, jint);
    int instance = va_arg(args, jint);
    float pitch = (float) va_arg(args, double);
    audio_set_voice_pitch(sndId, instance, pitch);
}

void GLMediaPlayer_stopAllSounds(jmethodID id, va_list args) {
    (void) id; (void) args;
    pthread_mutex_lock(&gLock);
    for (int i = 0; i < MAX_VOICES; i++) voice_release(&gVoices[i]);
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_stopAllPool(jmethodID id, va_list args) {
    GLMediaPlayer_stopAllSounds(id, args);
}

void GLMediaPlayer_stopAllBig(jmethodID id, va_list args) {
    (void) id; (void) args;
    pthread_mutex_lock(&gLock);
    voice_release(&gBig);
    pthread_mutex_unlock(&gLock);
}

void GLMediaPlayer_destroySoundPool(jmethodID id, va_list args) { (void) id; (void) args; }
void GLMediaPlayer_initSoundPoolArray(jmethodID id, va_list args) { (void) id; (void) args; }

jboolean GLMediaPlayer_isMediaPlaying(jmethodID id, va_list args) {
    (void) id; (void) args;
    return voice_live(&gBig) && !gBig.paused;
}
