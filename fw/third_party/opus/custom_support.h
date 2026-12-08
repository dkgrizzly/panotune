/* Bare-metal allocator & scratchpad overrides for libopus 1.4 in PanoTune opus.pmod */
#ifndef PANOTUNE_OPUS_CUSTOM_SUPPORT_H
#define PANOTUNE_OPUS_CUSTOM_SUPPORT_H

#include <stddef.h>

void *opus_pmod_alloc(size_t size);
void *opus_pmod_alloc_scratch(size_t size);
void  opus_pmod_free(void *ptr);

#define OVERRIDE_OPUS_ALLOC         1
#define OVERRIDE_OPUS_ALLOC_SCRATCH 1
#define OVERRIDE_OPUS_FREE          1

#define opus_alloc(sz)         opus_pmod_alloc(sz)
#define opus_alloc_scratch(sz) opus_pmod_alloc_scratch(sz)
#define opus_free(p)           opus_pmod_free(p)

#endif /* PANOTUNE_OPUS_CUSTOM_SUPPORT_H */
