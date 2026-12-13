// SPDX-License-Identifier: GPL-3.0-or-later
// Host Unit + Sanitizer Tests for M14 Extended M3U Playlists, FAT32 Persistence & Sequencer

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fat32.h"
#include "playlist.h"

#define TEST_PART_LBA   2048u
#define TEST_TOT_SECS   67584u
#define TEST_DISK_SECS  (TEST_PART_LBA + TEST_TOT_SECS)
#define TEST_FAT_SECS   520u
#define TEST_RSVD_SECS  32u

typedef struct {
    uint8_t *img;
    uint32_t total_secs;
} ram_disk_t;

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)(v >> 24);
}

static int ram_read(void *ctx, uint32_t lba, uint32_t count, void *buf)
{
    ram_disk_t *d = (ram_disk_t *)ctx;
    if (!d || lba + count > d->total_secs) return -1;
    memcpy(buf, d->img + (size_t)lba * 512u, (size_t)count * 512u);
    return 0;
}

static int ram_write(void *ctx, uint32_t lba, uint32_t count, const void *buf)
{
    ram_disk_t *d = (ram_disk_t *)ctx;
    if (!d || lba + count > d->total_secs) return -1;
    memcpy(d->img + (size_t)lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static void format_fat32_ram(ram_disk_t *d)
{
    memset(d->img, 0, (size_t)d->total_secs * 512u);
    uint8_t *mbr = d->img;
    uint8_t *pe  = mbr + 446u;
    pe[4] = 0x0Cu;
    wr32(pe + 8u, TEST_PART_LBA);
    wr32(pe + 12u, TEST_TOT_SECS);
    mbr[510] = 0x55u;
    mbr[511] = 0xAAu;

    uint8_t *vbr = d->img + (size_t)TEST_PART_LBA * 512u;
    vbr[0] = 0xEBu; vbr[1] = 0x58u; vbr[2] = 0x90u;
    memcpy(vbr + 3, "PANOTUNE", 8);
    wr16(vbr + 11, 512u);
    vbr[13] = 1u;
    wr16(vbr + 14, TEST_RSVD_SECS);
    vbr[16] = 2u;
    vbr[21] = 0xF8u;
    wr32(vbr + 32, TEST_TOT_SECS);
    wr32(vbr + 36, TEST_FAT_SECS);
    wr32(vbr + 44, 2u);
    wr16(vbr + 48, 1u);
    wr16(vbr + 50, 6u);
    vbr[66] = 0x29u;
    memcpy(vbr + 82, "FAT32   ", 8);
    vbr[510] = 0x55u; vbr[511] = 0xAAu;

    for (uint32_t f = 0; f < 2u; f++) {
        uint8_t *fat = d->img + (size_t)(TEST_PART_LBA + TEST_RSVD_SECS + f * TEST_FAT_SECS) * 512u;
        wr32(fat + 0u, 0x0FFFFFF8u);
        wr32(fat + 4u, 0x0FFFFFFFu);
        wr32(fat + 8u, 0x0FFFFFFFu);
    }
}

typedef struct {
    char plays[16][PLAYLIST_URI_MAX];
    int  is_http[16];
    int  count;
    int  stopped;
    int  icecast_loaded;
    const char *fail_uri;
} mock_player_t;

static int mock_play_local(const char *path, const char *title, void *user)
{
    (void)title;
    mock_player_t *mp = (mock_player_t *)user;
    if (mp->fail_uri && strcmp(path, mp->fail_uri) == 0)
        return -2;
    assert(mp->count < 16);
    snprintf(mp->plays[mp->count], sizeof(mp->plays[mp->count]), "%s", path);
    mp->is_http[mp->count] = 0;
    mp->count++;
    return 0;
}

static int mock_play_http(const char *url, const char *title, void *user)
{
    (void)title;
    mock_player_t *mp = (mock_player_t *)user;
    if (!mp->icecast_loaded)
        return -10;
    assert(mp->count < 16);
    snprintf(mp->plays[mp->count], sizeof(mp->plays[mp->count]), "%s", url);
    mp->is_http[mp->count] = 1;
    mp->count++;
    return 0;
}

static void mock_stop(void *user)
{
    mock_player_t *mp = (mock_player_t *)user;
    mp->stopped++;
}

int main(void)
{
    /* 1. Filename sanitization & path construction */
    char cname[PLAYLIST_NAME_MAX];
    char cpath[96];
    assert(pl_sanitize_name("  Favorites.M3U ", cname, sizeof(cname)) == 0);
    assert(strcmp(cname, "Favorites") == 0);
    assert(pl_sanitize_name("Chill Vibes.m3u8", cname, sizeof(cname)) == 0);
    assert(strcmp(cname, "Chill Vibes") == 0);
    assert(pl_build_path("Evening Mix", cpath, sizeof(cpath)) == 0);
    assert(strcmp(cpath, "/playlists/Evening Mix.m3u") == 0);

    assert(pl_sanitize_name("", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name(".", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name("..", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name("../bad", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name("a/b", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name("a\\b", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name(".hidden", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name("bad:name", cname, sizeof(cname)) != 0);
    assert(pl_sanitize_name(".m3u", cname, sizeof(cname)) != 0);

    /* 2. URI validation & traversal defense */
    assert(pl_is_valid_uri("/media/Track 01.flac") == 1);
    assert(pl_is_valid_uri("/music/sub/song.mp3") == 1);
    assert(pl_is_valid_uri("http://radio.example.com:8000/stream") == 1);
    assert(pl_is_valid_uri("relative/file.wav") == 0);
    assert(pl_is_valid_uri("/../etc/passwd") == 0);
    assert(pl_is_valid_uri("/media/../secret.wav") == 0);
    assert(pl_is_valid_uri("/media/..") == 0);
    assert(pl_is_valid_uri("/media\\bad.wav") == 0);
    assert(pl_is_valid_uri("file:///media/a.wav") == 0);
    assert(pl_is_valid_uri("javascript:alert(1)") == 0);
    assert(pl_is_valid_uri("http://bad url/x") == 0);

    /* 3. Extended M3U parser + serializer round-trip (BOM, CRLF, missing EOF newline, invalid skips) */
    static const uint8_t m3u_sample[] =
        "\xEF\xBB\xBF#EXTM3U\r\n"
        "# Comment line ignored\r\n"
        "#EXTINF:215,First Track\r\n"
        "/media/first.flac\r\n"
        "\r\n"
        "../evil.mp3\r\n"
        "#EXTINF:-1,Stream Radio\n"
        "http://stream.example.org:8000/live\n"
        "/media/no_extinf.wav";
    static pl_doc_t doc;
    memset(&doc, 0, sizeof(doc));
    assert(pl_parse_m3u(m3u_sample, (uint32_t)(sizeof(m3u_sample) - 1u), &doc) == 0);
    assert(doc.count == 3u);
    assert(strcmp(doc.entries[0].title, "First Track") == 0);
    assert(strcmp(doc.entries[0].uri, "/media/first.flac") == 0);
    assert(strcmp(doc.entries[1].title, "Stream Radio") == 0);
    assert(strcmp(doc.entries[1].uri, "http://stream.example.org:8000/live") == 0);
    assert(strcmp(doc.entries[2].title, "") == 0);
    assert(strcmp(doc.entries[2].uri, "/media/no_extinf.wav") == 0);

    static uint8_t io_buf[PLAYLIST_IO_BUF_SIZE];
    int slen = pl_serialize_m3u(&doc, io_buf, sizeof(io_buf));
    assert(slen > 0);
    static pl_doc_t doc2;
    memset(&doc2, 0, sizeof(doc2));
    assert(pl_parse_m3u(io_buf, (uint32_t)slen, &doc2) == 0);
    assert(doc2.count == 3u);
    for (uint32_t i = 0u; i < 3u; i++) {
        assert(strcmp(doc.entries[i].title, doc2.entries[i].title) == 0);
        assert(strcmp(doc.entries[i].uri, doc2.entries[i].uri) == 0);
    }

    /* 4. JSON entries parser (object items + string items + append + invalid filter) */
    const char *jb =
        "{\"name\":\"Mix\",\"mode\":\"append\",\"entries\":["
        "{\"title\":\"Quoted \\\"Title\\\"\",\"uri\":\"/media/a.wav\"},"
        "\"/media/b.mp3\","
        "{\"uri\":\"/../bad.wav\",\"title\":\"Nope\"},"
        "{\"uri\":\"http://ice.local:8000/radio\",\"title\":\"Radio\"}"
        "]}";
    memset(&doc, 0, sizeof(doc));
    int added = pl_parse_json_entries(jb, &doc, 0);
    assert(added == 3);
    assert(doc.count == 3u);
    assert(strcmp(doc.entries[0].title, "Quoted \"Title\"") == 0);
    assert(strcmp(doc.entries[0].uri, "/media/a.wav") == 0);
    assert(strcmp(doc.entries[1].uri, "/media/b.mp3") == 0);
    assert(strcmp(doc.entries[2].uri, "http://ice.local:8000/radio") == 0);

    /* 5. FAT32 RAM disk persistence (auto-mkdir /playlists, save, list sort, load, rename, delete) */
    ram_disk_t disk;
    disk.total_secs = TEST_DISK_SECS;
    disk.img = (uint8_t *)calloc(TEST_DISK_SECS, 512u);
    assert(disk.img != NULL);
    format_fat32_ram(&disk);

    fat32_fs_t fs;
    assert(fat32_mount(&fs, ram_read, &disk) == 0);
    fat32_set_write_fn(&fs, ram_write);
    vfs_fs_t vfs;
    vfs_init(&vfs, &fs);

    pl_list_item_t list_items[PLAYLIST_MAX_LIST];
    assert(pl_list(&vfs, list_items, PLAYLIST_MAX_LIST) == 0u);

    assert(pl_save(&vfs, "Zebra", &doc, io_buf, sizeof(io_buf)) == 0);
    assert(pl_save(&vfs, "alpha", &doc2, io_buf, sizeof(io_buf)) == 0);

    uint32_t lcnt = pl_list(&vfs, list_items, PLAYLIST_MAX_LIST);
    assert(lcnt == 2u);
    assert(strcmp(list_items[0].name, "alpha") == 0);
    assert(strcmp(list_items[1].name, "Zebra") == 0);

    assert(pl_rename(&vfs, "Zebra", "Morning Mix") == 0);
    lcnt = pl_list(&vfs, list_items, PLAYLIST_MAX_LIST);
    assert(lcnt == 2u);
    assert(strcmp(list_items[0].name, "alpha") == 0);
    assert(strcmp(list_items[1].name, "Morning Mix") == 0);

    static pl_doc_t loaded;
    assert(pl_load(&vfs, "Morning Mix", &loaded, io_buf, sizeof(io_buf)) == 0);
    assert(loaded.count == 3u);
    assert(strcmp(loaded.entries[0].uri, "/media/a.wav") == 0);
    assert(strcmp(loaded.entries[2].uri, "http://ice.local:8000/radio") == 0);

    /* 6. Sequencer tests: sequential EOS, Repeat Off, Repeat All, Repeat One, Prev, Shuffle, Skip, Icecast error */
    static pl_mgr_t mgr;
    mock_player_t mp;
    memset(&mp, 0, sizeof(mp));
    mp.icecast_loaded = 1;

    pl_mgr_init(&mgr, &vfs, io_buf, sizeof(io_buf));
    mgr.play_local_fn = mock_play_local;
    mgr.play_http_fn  = mock_play_http;
    mgr.stop_fn       = mock_stop;
    mgr.user          = &mp;

    /* Create pure local 3-track playlist */
    memset(&doc, 0, sizeof(doc));
    doc.count = 3u;
    strcpy(doc.entries[0].uri, "/media/t1.wav"); strcpy(doc.entries[0].title, "T1");
    strcpy(doc.entries[1].uri, "/media/t2.wav"); strcpy(doc.entries[1].title, "T2");
    strcpy(doc.entries[2].uri, "/media/t3.wav"); strcpy(doc.entries[2].title, "T3");
    assert(pl_save(&vfs, "SeqTest", &doc, io_buf, sizeof(io_buf)) == 0);

    /* Repeat Off sequential EOS */
    pl_set_repeat(&mgr, PL_REPEAT_OFF);
    pl_set_shuffle(&mgr, 0, 1u);
    assert(pl_start(&mgr, "SeqTest", 0u, 1u) == 0);
    assert(mgr.active == 1 && mgr.cur_entry == 0u && mgr.awaiting_eos == 1);
    assert(pl_on_track_eos(&mgr) == 0);
    assert(mgr.active == 1 && mgr.cur_entry == 1u);
    assert(pl_on_track_eos(&mgr) == 0);
    assert(mgr.active == 1 && mgr.cur_entry == 2u);
    assert(pl_on_track_eos(&mgr) == 0);
    assert(mgr.active == 0);
    assert(mp.count == 3 && mp.stopped == 1);
    assert(strcmp(mp.plays[0], "/media/t1.wav") == 0);
    assert(strcmp(mp.plays[1], "/media/t2.wav") == 0);
    assert(strcmp(mp.plays[2], "/media/t3.wav") == 0);

    /* Repeat One: EOS replays same track, manual Next advances! */
    memset(&mp, 0, sizeof(mp));
    pl_set_repeat(&mgr, PL_REPEAT_ONE);
    assert(pl_start(&mgr, "SeqTest", 1u, 1u) == 0);
    assert(mgr.cur_entry == 1u);
    assert(pl_on_track_eos(&mgr) == 0);
    assert(mgr.cur_entry == 1u);
    assert(pl_next(&mgr, 0) == 0);
    assert(mgr.cur_entry == 2u);
    assert(pl_prev(&mgr) == 0);
    assert(mgr.cur_entry == 1u);
    assert(mp.count == 4);

    /* Repeat All wrap forward and backward */
    pl_set_repeat(&mgr, PL_REPEAT_ALL);
    assert(pl_start(&mgr, "SeqTest", 2u, 1u) == 0);
    assert(pl_on_track_eos(&mgr) == 0);
    assert(mgr.active == 1 && mgr.cur_entry == 0u);
    assert(pl_prev(&mgr) == 0);
    assert(mgr.active == 1 && mgr.cur_entry == 2u);

    /* Shuffle visits all 3 distinct tracks in cycle without duplicates */
    pl_set_repeat(&mgr, PL_REPEAT_OFF);
    pl_set_shuffle(&mgr, 1, 0x1234567u);
    assert(pl_start(&mgr, "SeqTest", 0u, 0x1234567u) == 0);
    int seen[3] = {0, 0, 0};
    seen[mgr.cur_entry]++;
    assert(pl_on_track_eos(&mgr) == 0 && mgr.active == 1);
    seen[mgr.cur_entry]++;
    assert(pl_on_track_eos(&mgr) == 0 && mgr.active == 1);
    seen[mgr.cur_entry]++;
    assert(seen[0] == 1 && seen[1] == 1 && seen[2] == 1);
    assert(pl_on_track_eos(&mgr) == 0 && mgr.active == 0);

    /* Mixed playlist + missing track auto-skip + icecast unloaded handling */
    pl_set_shuffle(&mgr, 0, 1u);
    mp.fail_uri = "/media/a.wav";
    mp.icecast_loaded = 1;
    assert(pl_start(&mgr, "Morning Mix", 0u, 1u) == 0);
    assert(mgr.cur_entry == 1u); /* skipped /media/a.wav to /media/b.mp3 */
    assert(mgr.awaiting_eos == 1);
    assert(pl_on_track_eos(&mgr) == 0);
    assert(mgr.cur_entry == 2u);
    assert(mgr.awaiting_eos == 0); /* http:// entry delegates to icecast and does not poll local EOS */

    /* If only HTTP entry left and icecast is unloaded -> clean error without crash */
    memset(&doc, 0, sizeof(doc));
    doc.count = 1u;
    strcpy(doc.entries[0].uri, "http://ice.local:8000/radio");
    assert(pl_save(&vfs, "HttpOnly", &doc, io_buf, sizeof(io_buf)) == 0);
    mp.icecast_loaded = 0;
    assert(pl_start(&mgr, "HttpOnly", 0u, 1u) == -10);
    assert(mgr.active == 0);
    assert(strcmp(mgr.last_error, "icecast_not_loaded") == 0);

    /* Delete cleanup */
    assert(pl_delete(&vfs, "alpha") == 0);
    assert(pl_delete(&vfs, "Morning Mix") == 0);
    assert(pl_delete(&vfs, "SeqTest") == 0);
    assert(pl_delete(&vfs, "HttpOnly") == 0);
    assert(pl_list(&vfs, list_items, PLAYLIST_MAX_LIST) == 0u);

    free(disk.img);
    printf("PASS test_m14_unit: Extended M3U, FAT32 /playlists, JSON entries, repeat/shuffle sequencer verified!\n");
    return 0;
}
