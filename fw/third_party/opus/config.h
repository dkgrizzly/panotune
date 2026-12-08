/* Minimal bare-metal fixed-point libopus 1.4 configuration for PanoTune opus.pmod */
#ifndef PANOTUNE_OPUS_CONFIG_H
#define PANOTUNE_OPUS_CONFIG_H

#define OPUS_BUILD                  1
#define FIXED_POINT                 1
#define DISABLE_FLOAT_API           1
#define NONTHREADSAFE_PSEUDOSTACK   1
#define CUSTOM_SUPPORT              1
#define PACKAGE_VERSION             "1.4"

#define HAVE_STDINT_H               1
#define HAVE_LRINT                  1
#define HAVE_LRINTF                 1
#define OPUS_HAVE_RTCD              0
#define OPUS_FAST_INT64             1
#define OPUS_DECODE_ONLY            1
#define USE_SMALL_DIV_TABLE         1
#define OPUS_STEREO_HALF_RATE       1
#define GLOBAL_STACK_SIZE           65536

/* Silence assertions/alloc failures with clean error returns in embedded firmware */
#ifdef OVERRIDE_OPUS_ALLOC
#endif

#endif /* PANOTUNE_OPUS_CONFIG_H */
