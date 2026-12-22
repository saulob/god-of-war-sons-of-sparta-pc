/* libSceAudioOut on SDL3 audio streams (AAudio on Android). sceAudioOutOutput returns once per
 * buffer period on a steady clock, like PS4 hardware: FMOD's output thread
 * reads 256-frame slots out of its mixer's 512-frame ring, and returning in
 * bursts (whenever the device pulls a quantum) lets it overtake the mixer and
 * play stale halves - a click every 10.7 ms. The lowest SDL queue level of
 * each window is steered to two buffers (silence prefill on underrun, ±3%
 * cadence corrections), which also absorbs device clock drift. Without an audio device (headless runs, SOS_AUDIO=none)
 * ports only follow the clock. */
#define _GNU_SOURCE
#include "audio_frames.h"
#include "runtime.h"
#include "runtime_stream.h"
#include "startup_phase.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#if defined(SOS_AUDIO_AAUDIO)
#include "aaudio_sink.h"
typedef DcpAudioSink AudioStream;
#else
#include <SDL3/SDL.h>
typedef SDL_AudioStream AudioStream;
#endif

#define PORTS 25
#define ERR_NOT_OPENED ((int32_t)0x80260001)
#define ERR_INVALID_PORT ((int32_t)0x80260003)
#define ERR_INVALID_POINTER ((int32_t)0x80260004)
#define ERR_PORT_FULL ((int32_t)0x80260005)
#define ERR_INVALID_SIZE ((int32_t)0x80260006)
#define ERR_INVALID_FORMAT ((int32_t)0x80260007)
#define ERR_INVALID_FREQ ((int32_t)0x80260008)
#define ERR_INVALID_VOLUME ((int32_t)0x80260009)
#define ERR_INVALID_TYPE ((int32_t)0x8026000A)
#define ERR_ALREADY_INIT ((int32_t)0x8026000E)
#define ERR_NOT_INIT ((int32_t)0x8026000F)
#define VOLUME_0DB AUDIO_VOLUME_0DB

typedef struct {
    int used, type, channels, is_float, frames, sample_bytes, std_layout, downmix;
    int32_t volume[8];
    AudioStream *stream;
    uint64_t next_deadline_ns; /* next return of sceAudioOutOutput */
    int64_t adjust_ns; int window_min, window_count; /* queue level control */
    uint64_t last_output_us;
    FILE *dump;                     /* SOS_AUDIO_DUMP: raw converted PCM per port */
    int stats;
    uint64_t stat_start_ns, stat_last_ns, stat_max_gap_ns; /* SOS_AUDIO_STATS */
    unsigned stat_starved, stat_buffers; int stat_min_queued;
} Port;
typedef struct { uint16_t output; uint8_t channel, reserved; int16_t volume; uint16_t reroute; uint64_t flag, reserved64[2]; } PortState;
_Static_assert(sizeof(PortState)==32,"AudioOut port state layout");

static pthread_mutex_t table_lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t port_locks[PORTS];
static int port_locks_ready;
static Port ports[PORTS];
static int sdl_ready=-1;
static size_t buffers_out, ports_opened;

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000000u+(uint64_t)t.tv_nsec; }
static void sleep_until(uint64_t deadline) {
#ifdef _WIN32
    /* winpthreads' clock_nanosleep only takes CLOCK_REALTIME (EINVAL otherwise). */
    for (uint64_t now=now_ns(); now<deadline; now=now_ns()) compat_sleep_ns(deadline-now);
#else
    struct timespec t={(time_t)(deadline/1000000000u),(long)(deadline%1000000000u)};
    while (clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&t,NULL)) {}
#endif
}
static int sdl_audio(void) {
    if (sdl_ready<0) {
        const char *mode=getenv("SOS_AUDIO");
#if defined(SOS_AUDIO_AAUDIO)
        sdl_ready = !mode || strcmp(mode,"none");
        const char *backend = sdl_ready ? "aaudio" : "timer (silent)";
#else
        sdl_ready = (!mode || strcmp(mode,"none")) && SDL_InitSubSystem(SDL_INIT_AUDIO);
        const char *backend = sdl_ready ? SDL_GetCurrentAudioDriver() : "timer (silent)";
#endif
        printf("Runtime: audio backend %s\n", backend);
        sos_startup_milestone("audio backend %s", backend);
        sos_checkpoint("audio backend %s", backend);
    }
    return sdl_ready;
}
/* channels: 1, 2 or 8 (SDL 7.1 order). NULL with the reason in `error`. */
static AudioStream *stream_open(int channels, int is_float, char *error, size_t size) {
#if defined(SOS_AUDIO_AAUDIO)
    return dcp_aaudio_open(channels,is_float,error,size);
#else
    SDL_AudioSpec spec={is_float ? SDL_AUDIO_F32 : SDL_AUDIO_S16, channels, 48000};
    AudioStream *stream=SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&spec,NULL,NULL);
    if (stream) SDL_ResumeAudioStreamDevice(stream);
    else snprintf(error,size,"%s",SDL_GetError());
    return stream;
#endif
}
static void stream_close(AudioStream *stream) {
#if defined(SOS_AUDIO_AAUDIO)
    dcp_aaudio_close(stream);
#else
    SDL_DestroyAudioStream(stream);
#endif
}
static int stream_queued(AudioStream *stream) {
#if defined(SOS_AUDIO_AAUDIO)
    return (int)dcp_aaudio_queued(stream);
#else
    return SDL_GetAudioStreamQueued(stream);
#endif
}
static void stream_put(AudioStream *stream, const void *data, int bytes) {
#if defined(SOS_AUDIO_AAUDIO)
    dcp_aaudio_put(stream,data,(size_t)bytes);
#else
    SDL_PutAudioStreamData(stream,data,bytes);
#endif
}
/* The AAudio sink plays mono or stereo; SDL converts 7.1 itself unless the device is stereo. */
static int device_is_stereo(void) {
#if defined(SOS_AUDIO_AAUDIO)
    return 1;
#else
    SDL_AudioSpec device; int device_frames;
    return SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,&device,&device_frames) && device.channels==2;
#endif
}
static int port_range(int type, int *first, int *last) {
    switch (type) {
    case 0: *first=0; *last=7; return 1;      /* main */
    case 1: *first=8; *last=8; return 1;      /* bgm */
    case 2: *first=9; *last=12; return 1;     /* voice */
    case 3: *first=13; *last=16; return 1;    /* personal */
    case 4: *first=17; *last=20; return 1;    /* pad speaker */
    case 126: *first=21; *last=22; return 1;  /* audio3d */
    case 127: *first=23; *last=24; return 1;  /* aux */
    default: return 0;
    }
}
/* The stream hears what the game sends to its main and music ports, after their volume, as stereo s16. */
static void tap_stereo(const unsigned char *buf, size_t frames, int channels, int is_float, int16_t *out) {
    if (!is_float && channels==2) { memcpy(out,buf,frames*4); return; }
    const float k=0.70710678f;
    for (size_t f=0;f<frames;++f) {
        float s[8]={0};
        for (int c=0;c<channels && c<8;++c) {
            if (is_float) memcpy(&s[c],buf+(f*(size_t)channels+(size_t)c)*4,4);
            else { int16_t v; memcpy(&v,buf+(f*(size_t)channels+(size_t)c)*2,2); s[c]=(float)v/32768.0f; }
        }
        float l=s[0], r=channels==1 ? s[0] : s[1];
        if (channels>=8) { l=s[0]+k*(s[2]+s[4]+s[6]); r=s[1]+k*(s[2]+s[5]+s[7]); }
        l=l<-1.0f ? -1.0f : l>1.0f ? 1.0f : l; r=r<-1.0f ? -1.0f : r>1.0f ? 1.0f : r;
        out[f*2]=(int16_t)(l*32767.0f); out[f*2+1]=(int16_t)(r*32767.0f);
    }
}
static pthread_mutex_t viewer_lock=PTHREAD_MUTEX_INITIALIZER;
static AudioStream *viewer_stream;
static volatile int viewer_muted;
void runtime_audio_viewer_open(void) {
    pthread_mutex_lock(&viewer_lock);
    viewer_muted=1;
    if (!viewer_stream && sdl_audio()) {
        char error[256]="";
        viewer_stream=stream_open(2,0,error,sizeof(error));
        if (!viewer_stream) fprintf(stderr,"Runtime: viewer audio stream failed (%s)\n",error);
    }
    pthread_mutex_unlock(&viewer_lock);
}
void runtime_audio_viewer_close(void) {
    pthread_mutex_lock(&viewer_lock);
    if (viewer_stream) stream_close(viewer_stream);
    viewer_stream=NULL;
    viewer_muted=0;
    pthread_mutex_unlock(&viewer_lock);
}
/* A chunk is dropped rather than queued when the device already holds 150 ms: the stream never falls behind. */
void runtime_audio_viewer_put(const int16_t *stereo, uint32_t frames) {
    pthread_mutex_lock(&viewer_lock);
    if (viewer_stream && stereo && frames && stream_queued(viewer_stream)<48000/1000*150*4) {
        stream_put(viewer_stream,stereo,(int)(frames*4));
    }
    pthread_mutex_unlock(&viewer_lock);
}
static int initialized;
static Port *port_of_checked(int32_t handle, int32_t *error, int check_type) {
    int id=handle & 0xff;
    if (!initialized) { *error=ERR_NOT_INIT; return NULL; }
    if ((handle & 0x3f000000)!=0x20000000 || id>=PORTS) { *error=ERR_INVALID_PORT; return NULL; }
    if (check_type) {
        int type=(handle>>16) & 0xff;
        if (!(type<=4 || type==14 || type==126 || type==127)) { *error=ERR_INVALID_TYPE; return NULL; }
    }
    if (!ports[id].used) { *error=ERR_NOT_OPENED; return NULL; }
    return &ports[id];
}
static Port *port_of(int32_t handle, int32_t *error) { return port_of_checked(handle,error,0); }

static ABI int32_t audio_init(void) {
    pthread_mutex_lock(&table_lock);
    int32_t r=initialized ? ERR_ALREADY_INIT : 0;
    initialized=1;
    pthread_mutex_unlock(&table_lock);
    return r;
}
static ABI int32_t audio_open(int32_t user, int32_t type, int32_t index, uint32_t length, uint32_t freq, uint32_t param) {
    (void)user; (void)index;
    if (!initialized) return ERR_NOT_INIT;
    if (!length || length>2048 || (length & 0xff)) return ERR_INVALID_SIZE;
    if (type!=3 && (param & 0x20000)) return ERR_INVALID_FORMAT;
    if (type!=0 && (param & 0x70000000)) return ERR_INVALID_FORMAT;
    int first, last;
    if (!port_range(type,&first,&last)) return ERR_INVALID_TYPE;
    if (freq!=48000) return ERR_INVALID_FREQ;
    uint32_t format=param & 0xff;
    if (format>7 || ((param>>16) & 0xf)>2) return ERR_INVALID_FORMAT;
    static const int channels[8]={1,2,8,1,2,8,8,8};
    pthread_mutex_lock(&table_lock);
    if (!port_locks_ready) {
        for (int i=0;i<PORTS;++i) pthread_mutex_init(&port_locks[i],NULL);
        port_locks_ready=1;
    }
    int id=-1;
    for (int i=first;i<=last;++i) if (!ports[i].used) { id=i; break; }
    if (id<0) { pthread_mutex_unlock(&table_lock); return ERR_PORT_FULL; }
    pthread_mutex_lock(&port_locks[id]);
    Port *p=&ports[id];
    memset(p,0,sizeof(*p));
    p->used=1; p->type=type; p->channels=channels[format]; p->is_float=format>=3 && format!=6;
    p->sample_bytes=p->is_float ? 4 : 2; p->frames=(int)length; p->std_layout=format>=6;
    for (int c=0;c<8;++c) p->volume[c]=VOLUME_0DB;
    if (sdl_audio()) {
        char error[256]="";
        p->downmix=p->channels==8 && device_is_stereo();
        p->stream=stream_open(p->downmix ? 2 : p->channels,p->is_float,error,sizeof(error));
        if (!p->stream) fprintf(stderr,"Runtime: audio stream failed (%s); port %d uses the timer sink\n",error,id);
    }
    p->stats=getenv("SOS_AUDIO_STATS")!=NULL;
    const char *dump=getenv("SOS_AUDIO_DUMP");
    if (dump) {
        char path[4096];
        snprintf(path,sizeof(path),"%s.port%d.%dch.%s",dump,id,p->downmix ? 2 : p->channels,p->is_float ? "f32" : "s16");
        p->dump=fopen(path,"wb");
    }
    ++ports_opened;
    pthread_mutex_unlock(&port_locks[id]);
    pthread_mutex_unlock(&table_lock);
    printf("Runtime: audio port %d opened (type %d, %d ch, %s, %u frames%s)\n",id,type,p->channels,p->is_float ? "float" : "s16",length,
           p->downmix ? ", downmixed to stereo" : "");
    return (type<<16) | id | 0x20000000;
}
static ABI int32_t audio_close(int32_t handle) {
    pthread_mutex_lock(&table_lock);
    int32_t error=0;
    Port *p=port_of_checked(handle,&error,1);
    if (p) {
        int id=(int)(p-ports);
        pthread_mutex_lock(&port_locks[id]);
        if (p->stream) stream_close(p->stream);
        if (p->dump) fclose(p->dump);
        p->dump=NULL;
        p->stream=NULL; p->used=0;
        pthread_mutex_unlock(&port_locks[id]);
    }
    pthread_mutex_unlock(&table_lock);
    return p ? 0 : error;
}
/* `pace`: wait for this port's next period. sceAudioOutOutputs waits once for all its ports. */
static int32_t output_port(int32_t handle, const void *data, int pace) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of_checked(handle,&error,1);
    int id=p ? (int)(p-ports) : -1;
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    pthread_mutex_lock(&port_locks[id]);
    if (!p->used) { pthread_mutex_unlock(&port_locks[id]); return ERR_NOT_OPENED; }
    size_t samples=(size_t)p->frames*(size_t)p->channels, bytes=samples*(size_t)p->sample_bytes;
    uint64_t period=(uint64_t)p->frames*1000000000u/48000u;
    if (data) {
        unsigned char converted[2048*8*4];
        audio_convert_frames(data,converted,(size_t)p->frames,p->channels,p->is_float,p->std_layout,p->volume);
        if (p->downmix) bytes=audio_downmix_stereo(converted,(size_t)p->frames,p->is_float);
        if (p->dump) fwrite(converted,1,bytes,p->dump);
        if ((p->type==0 || p->type==1) && runtime_stream_audio_wanted()) {
            int16_t stereo[2048*2];
            tap_stereo(converted,(size_t)p->frames,p->downmix ? 2 : p->channels,p->is_float,stereo);
            runtime_stream_audio(p->type==1,stereo,(uint32_t)p->frames);
        }
        if (p->stats) {
            uint64_t now=now_ns();
            if (!p->stat_start_ns) { p->stat_start_ns=now; p->stat_min_queued=1<<30; }
            else if (now-p->stat_last_ns>p->stat_max_gap_ns) p->stat_max_gap_ns=now-p->stat_last_ns;
            p->stat_last_ns=now; ++p->stat_buffers;
            if (p->stream) {
                int queued=stream_queued(p->stream);
                if (queued<p->stat_min_queued) p->stat_min_queued=queued;
                if (queued==0) ++p->stat_starved;
            }
            if (now-p->stat_start_ns>=5000000000u) {
                printf("Audio stats port %d: %u buffers/5s (expected %u), max gap %.2f ms, min queued %d bytes, starved %u\n",
                       (int)(p-ports),p->stat_buffers,(unsigned)(5u*48000u/(unsigned)p->frames),p->stat_max_gap_ns/1e6,
                       p->stat_min_queued,p->stat_starved);
                p->stat_start_ns=now; p->stat_max_gap_ns=0; p->stat_starved=0; p->stat_buffers=0; p->stat_min_queued=1<<30;
            }
        }
        if (pace) {
            uint64_t now=now_ns();
            if (!p->next_deadline_ns || now>p->next_deadline_ns+8*period) p->next_deadline_ns=now; /* start or stall: restart cadence */
            else sleep_until(p->next_deadline_ns);
            p->next_deadline_ns+=period;
        }
        if (p->stream && !viewer_muted) {
            /* The device drains the queue in quanta (21 ms on PipeWire), so the level
               is a sawtooth: its minimum over ~32 buffers is what gets controlled. */
            int low=2*(int)bytes, queued=stream_queued(p->stream);
            if (queued<(int)bytes) {
                static const unsigned char silence[2048*8*4];
                stream_put(p->stream,silence,low-queued<(int)bytes ? low-queued : (int)bytes);
                queued=low;
            }
            if (!p->window_count || queued<p->window_min) p->window_min=queued;
            if (++p->window_count==32) {
                p->adjust_ns=p->window_min>low+2*(int)bytes ? (int64_t)(period/32) : p->window_min<low ? -(int64_t)(period/32) : 0;
                p->window_count=0;
            }
            p->next_deadline_ns+=(uint64_t)p->adjust_ns;
            stream_put(p->stream,converted,(int)bytes);
        }
        ++buffers_out;
    }
    p->last_output_us=now_ns()/1000;
    pthread_mutex_unlock(&port_locks[id]);
    return data ? (int32_t)samples : 0;
}
static ABI int32_t audio_output(int32_t handle, const void *data) { return output_port(handle,data,1); }
typedef struct { int32_t handle; const void *data; } OutputParam;
static ABI int32_t audio_outputs(const OutputParam *params, uint32_t count) {
    if (!params) return ERR_INVALID_POINTER;
    if (!count || count>PORTS) return ERR_PORT_FULL;
    int32_t result=0;
    {
        int32_t error=0; uint32_t frames=0;
        pthread_mutex_lock(&table_lock);
        for (uint32_t i=0;i<count && !error;++i) {
            Port *p=port_of_checked(params[i].handle,&error,1);
            if (!p) break;
            for (uint32_t j=0;j<i;++j) if (params[j].handle==params[i].handle) error=ERR_INVALID_PORT;
            if (!error && i && (uint32_t)p->frames!=frames) error=ERR_INVALID_SIZE;
            frames=(uint32_t)p->frames;
        }
        pthread_mutex_unlock(&table_lock);
        if (error) return error;
    }
    /* One period per call for all ports (FMOD feeds main and BGM together): pacing every
       port would halve the rate and starve both. */
    for (uint32_t i=0;i<count;++i) { int32_t r=output_port(params[i].handle,params[i].data,i==0); if (r<0) return r; }
    pthread_mutex_lock(&table_lock);
    { int32_t error=0; Port *p=port_of(params[0].handle,&error); result=p ? p->frames : 0; }
    pthread_mutex_unlock(&table_lock);
    return result;
}
/* No pad speaker output is produced, so its mix level has nothing to change. */
static ABI int32_t audio_mix_level_pad_speaker(int32_t handle, int32_t level) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,&error);
    pthread_mutex_unlock(&table_lock);
    if (!initialized) return ERR_NOT_INIT;
    if (error==ERR_INVALID_PORT) return error;
    if (((handle>>16) & 0xff)!=4) return ERR_INVALID_TYPE;
    if (level>VOLUME_0DB) return (int32_t)0x80260014;
    return p ? 0 : error;
}
static ABI int32_t audio_volume(int32_t handle, int32_t flags, const int32_t *volume) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of_checked(handle,&error,1);
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    if (!volume) return ERR_INVALID_POINTER;
    const int id=(int)(p-ports);
    pthread_mutex_lock(&port_locks[id]);
    if (!p->used) { pthread_mutex_unlock(&port_locks[id]); return ERR_NOT_OPENED; }
    for (int c=0;c<8;++c) if (flags & (1<<c)) {
        if (volume[c]<0 || volume[c]>VOLUME_0DB) { pthread_mutex_unlock(&port_locks[id]); return ERR_INVALID_VOLUME; }
        p->volume[c]=volume[c];
    }
    pthread_mutex_unlock(&port_locks[id]);
    return 0;
}
static ABI int32_t audio_state(int32_t handle, PortState *state) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,&error);
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    if (!state) return ERR_INVALID_POINTER;
    memset(state,0,sizeof(*state));
    state->volume=-1;
    switch (p->type) {
    case 2: case 3: state->output=0x40; state->channel=1; break;          /* headphone */
    case 4: state->output=0x04; state->channel=1; state->volume=127; break; /* pad speaker */
    case 127: state->output=0x80; state->channel=0; break;                /* aux */
    default: state->output=0x01; state->channel=(uint8_t)(p->channels>2 ? 2 : p->channels); break;
    }
    return 0;
}
static ABI int32_t audio_last_time(int32_t handle, uint64_t *time) {
    int32_t error=0;
    pthread_mutex_lock(&table_lock);
    Port *p=port_of(handle,&error);
    pthread_mutex_unlock(&table_lock);
    if (!p) return error;
    if (!time) return ERR_INVALID_POINTER;
    *time=p->last_output_us; return 0;
}

int32_t runtime_audio_out_init(void) { return audio_init(); }
int32_t runtime_audio_out_open(int32_t type, uint32_t frames, uint32_t param) { return audio_open(255,type,0,frames,48000,param); }
int32_t runtime_audio_out_output(int32_t handle, const void *data) { return audio_output(handle,data); }
int32_t runtime_audio_out_close(int32_t handle) { return audio_close(handle); }

static const RuntimeExport exports[]={
    {"sceAudioOutInit",audio_init}, {"sceAudioOutOpen",audio_open}, {"sceAudioOutClose",audio_close},
    {"sceAudioOutOutput",audio_output}, {"sceAudioOutOutputs",audio_outputs},
    {"sceAudioOutSetVolume",audio_volume}, {"sceAudioOutGetPortState",audio_state},
    {"sceAudioOutSetMixLevelPadSpk",audio_mix_level_pad_speaker},
    {"sceAudioOutGetLastOutputTime",audio_last_time},
};
uintptr_t runtime_audio_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
void runtime_audio_report(void) { printf("Runtime: audio ports opened=%zu, buffers output=%zu\n",ports_opened,buffers_out); }
