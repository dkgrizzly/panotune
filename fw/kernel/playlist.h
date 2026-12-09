// SPDX-License-Identifier: GPL-3.0-or-later
// PanoTune Persistent Extended M3U Playlist Storage & Sequencer Engine

#ifndef PLAYLIST_H
#define PLAYLIST_H

#include <stdint.h>
#include "fat32.h"

#define PLAYLIST_DIR         "/playlists"
#define PLAYLIST_MAX_ENTRIES 64u
#define PLAYLIST_MAX_LIST    32u
#define PLAYLIST_NAME_MAX    48u
#define PLAYLIST_TITLE_MAX   64u
#define PLAYLIST_URI_MAX     192u
#define PLAYLIST_IO_BUF_SIZE 20480u

typedef enum {
    PL_REPEAT_OFF = 0,
    PL_REPEAT_ALL = 1,
    PL_REPEAT_ONE = 2
} pl_repeat_t;

typedef struct {
    char title[PLAYLIST_TITLE_MAX];
    char uri[PLAYLIST_URI_MAX];
} pl_entry_t;

typedef struct {
    char       name[PLAYLIST_NAME_MAX];
    uint32_t   count;
    pl_entry_t entries[PLAYLIST_MAX_ENTRIES];
} pl_doc_t;

typedef struct {
    char     name[PLAYLIST_NAME_MAX];
    uint32_t size;
} pl_list_item_t;

typedef struct {
    fat32_fs_t *fs;
    uint8_t    *io_buf;
    uint32_t    io_cap;
    int       (*play_local_fn)(const char *path, const char *title, void *user);
    int       (*play_http_fn)(const char *url, const char *title, void *user);
    void      (*stop_fn)(void *user);
    void       *user;

    int         active;
    int         awaiting_eos;
    uint32_t    cur_pos;
    uint32_t    cur_entry;
    pl_repeat_t repeat;
    int         shuffle;
    uint32_t    rng_state;
    uint8_t     order[PLAYLIST_MAX_ENTRIES];
    pl_doc_t    doc;
    char        last_error[64];
} pl_mgr_t;

int         pl_sanitize_name(const char *raw, char *out, uint32_t cap);
int         pl_build_path(const char *name, char *out, uint32_t cap);
int         pl_is_valid_uri(const char *uri);

int         pl_parse_m3u(const uint8_t *data, uint32_t len, pl_doc_t *doc);
int         pl_serialize_m3u(const pl_doc_t *doc, uint8_t *out, uint32_t cap);
int         pl_parse_json_entries(const char *json, pl_doc_t *doc, int append_mode);

uint32_t    pl_list(fat32_fs_t *fs, pl_list_item_t *items, uint32_t max_items);
int         pl_load(fat32_fs_t *fs, const char *name, pl_doc_t *doc, uint8_t *io_buf, uint32_t io_cap);
int         pl_save(fat32_fs_t *fs, const char *name, const pl_doc_t *doc, uint8_t *io_buf, uint32_t io_cap);
int         pl_delete(fat32_fs_t *fs, const char *name);
int         pl_rename(fat32_fs_t *fs, const char *old_name, const char *new_name);

void        pl_mgr_init(pl_mgr_t *mgr, fat32_fs_t *fs, uint8_t *io_buf, uint32_t io_cap);
void        pl_deactivate(pl_mgr_t *mgr);
void        pl_set_repeat(pl_mgr_t *mgr, pl_repeat_t rep);
const char *pl_repeat_name(pl_repeat_t rep);
int         pl_parse_repeat(const char *s, pl_repeat_t *out);
void        pl_set_shuffle(pl_mgr_t *mgr, int shuffle, uint32_t seed);

int         pl_start(pl_mgr_t *mgr, const char *name, uint32_t start_index, uint32_t seed);
int         pl_next(pl_mgr_t *mgr, int from_eos);
int         pl_prev(pl_mgr_t *mgr);
int         pl_on_track_eos(pl_mgr_t *mgr);

#endif
