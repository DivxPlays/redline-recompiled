/* Merge CA2 archive members by comparing each mod with the original archive. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

/* SHA1 implementation (OpenSSL-style API) */
typedef struct {
    uint32_t h[5];
    uint64_t bytes;
    uint8_t block[64];
} SHA1_CTX;

static uint32_t sha1_rol(uint32_t v, int n) { return v << n | v >> (32 - n); }

static void sha1_process_block(SHA1_CTX *s, const uint8_t *p) {
    uint32_t w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = sha1_rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        uint32_t f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
        uint32_t k = i < 20 ? 0x5A827999 : i < 40 ? 0x6ED9EBA1 : i < 60 ? 0x8F1BBCDC : 0xCA62C1D6;
        uint32_t t = sha1_rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = sha1_rol(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void SHA1_Init(SHA1_CTX *s) {
    static const uint32_t h0[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    memcpy(s->h, h0, sizeof h0);
    s->bytes = 0;
}

static void SHA1_Update(SHA1_CTX *s, const uint8_t *p, size_t n) {
    while (n) {
        size_t used = s->bytes & 63, take = 64 - used < n ? 64 - used : n;
        memcpy(s->block + used, p, take);
        s->bytes += take;
        p += take;
        n -= take;
        if (!(s->bytes & 63)) sha1_process_block(s, s->block);
    }
}

static void SHA1_Final(uint8_t out[20], SHA1_CTX *s) {
    uint64_t bits = s->bytes * 8;
    uint8_t pad = 0x80, zero = 0, len[8];
    SHA1_Update(s, &pad, 1);
    while ((s->bytes & 63) != 56) SHA1_Update(s, &zero, 1);
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    SHA1_Update(s, len, 8);
    for (int i = 0; i < 5; i++)
        out[4 * i] = (uint8_t)(s->h[i] >> 24), out[4 * i + 1] = (uint8_t)(s->h[i] >> 16),
        out[4 * i + 2] = (uint8_t)(s->h[i] >> 8), out[4 * i + 3] = (uint8_t)s->h[i];
}

typedef struct {
    uint8_t *data;
    size_t size;
} Bytes;

typedef struct {
    uint32_t hash, offset, stored, size, name_offset, flags;
} Entry;

typedef struct {
    Bytes raw;
    Entry *entries;
    const char **names;
    uint32_t count;
} Archive;

typedef struct {
    const uint8_t *data;
    uint32_t stored, size, hash, flags;
    uint8_t *owned;
} Member;

#define CA2_CHUNK (4u * 1024u * 1024u)
#define CA2_LIMIT (1024u * 1024u * 1024u)
#define TABLE_START 0x12Eu

static uint32_t get32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, sizeof v); }

static int append(Bytes *b, const void *data, size_t n) {
    if (n > CA2_LIMIT || b->size > CA2_LIMIT - n) return 0;
    uint8_t *p = realloc(b->data, b->size + n);
    if (!p && n) return 0;
    b->data = p;
    if (n) memcpy(p + b->size, data, n);
    b->size += n;
    return 1;
}

static int read_bytes(const char *path, Bytes *out) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END)) { fclose(f); return 0; }
    long length = ftell(f);
    if (length <= 0 || (unsigned long)length > CA2_LIMIT || fseek(f, 0, SEEK_SET)) {
        fclose(f); return 0;
    }
    out->data = malloc((size_t)length);
    out->size = (size_t)length;
    int ok = out->data && fread(out->data, 1, out->size, f) == out->size;
    fclose(f);
    return ok;
}

static int decode_ca2(const uint8_t *input, size_t length, Bytes *raw) {
    uint8_t *chunk = malloc(CA2_CHUNK);
    int ok = chunk != NULL;
    size_t pos = 0;
    while (ok && pos < length) {
        z_stream z = {0};
        if (input[pos] != 0x78 || inflateInit(&z) != Z_OK) { ok = 0; break; }
        z.next_in = (Bytef *)(input + pos);
        z.avail_in = (uInt)(length - pos);
        z.next_out = chunk;
        z.avail_out = CA2_CHUNK;
        int ret = inflate(&z, Z_FINISH);
        size_t used = z.total_in, produced = z.total_out;
        inflateEnd(&z);
        if (ret != Z_STREAM_END || !used || !produced || !append(raw, chunk, produced)) {
            ok = 0; break;
        }
        pos += used;
        size_t aligned = (pos + 2047u) & ~(size_t)2047u;
        if (aligned > length) aligned = length;
        while (pos < aligned && input[pos] == 0) pos++;
        if (pos != aligned) { ok = 0; break; }
    }
    free(chunk);
    return ok && raw->size >= TABLE_START + 4 && get32(raw->data) == 0xC0C0AAAAu;
}

static int read_ca2(const char *path, Bytes *raw) {
    Bytes file = {0};
    int ok = read_bytes(path, &file) && decode_ca2(file.data, file.size, raw);
    free(file.data);
    return ok;
}

/* Expand a BKG1 delta. Older mods store uncompressed chunks, while newer
 * ones store zlib streams. Verify either representation against the index. */
static int read_delta_ca2(const char *base_path, const char *manifest_path, Bytes *raw) {
    Bytes file = {0}, manifest = {0};
    uint8_t *scratch = NULL;
    size_t *slots = NULL;
    int ok = 0, last_patched = 0;
    if (!read_bytes(base_path, &file) || !read_bytes(manifest_path, &manifest) ||
        manifest.size < 12 || memcmp(manifest.data, "BKG1", 4) ||
        !decode_ca2(file.data, file.size, raw)) goto done;
    uint32_t count = get32(manifest.data + 4), last = get32(manifest.data + 8);
    if (!count || count > 4096 || !last || last > CA2_CHUNK ||
        manifest.size != 12 + (size_t)count * 28) goto done;
    slots = malloc(4096 * sizeof *slots);
    scratch = malloc(CA2_CHUNK);
    if (!slots || !scratch) goto done;
    size_t pos = 0, nslots = 0;
    while (pos < file.size) {
        if (nslots == 4096) goto done;
        z_stream z = {0};
        if (inflateInit(&z) != Z_OK) goto done;
        z.next_in = file.data + pos; z.avail_in = (uInt)(file.size - pos);
        z.next_out = scratch; z.avail_out = CA2_CHUNK;
        int ret = inflate(&z, Z_FINISH);
        size_t used = z.total_in;
        inflateEnd(&z);
        if (ret != Z_STREAM_END || !used) goto done;
        slots[nslots++] = pos;
        pos = (pos + used + 2047u) & ~(size_t)2047u;
        if (pos > file.size) pos = file.size;
    }
    if (!nslots || raw->size <= (nslots - 1) * CA2_CHUNK) goto done;
    size_t old_size = raw->size, new_size = (nslots - 1) * CA2_CHUNK + last;
    if (new_size > CA2_LIMIT) goto done;
    uint8_t *resized = realloc(raw->data, new_size);
    if (!resized) goto done;
    raw->data = resized;
    raw->size = new_size;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *entry = manifest.data + 12 + (size_t)i * 28;
        uint32_t off = get32(entry), clen = get32(entry + 4);
        size_t slot = 0;
        while (slot < nslots && slots[slot] != off) slot++;
        if (slot == nslots || !clen || clen > CA2_CHUNK + 65536u) goto done;
        if (slot == nslots - 1) last_patched = 1;
        size_t expected = slot == nslots - 1 ? last : CA2_CHUNK;
        char sidecar[MAX_PATH];
        int plen = (int)strlen(manifest_path);
        if (plen < 4 || _stricmp(manifest_path + plen - 4, ".bkg") ||
            snprintf(sidecar, sizeof sidecar, "%.*s.%04u", plen - 4, manifest_path, (unsigned)slot) >= MAX_PATH)
            goto done;
        Bytes chunk = {0};
        if (!read_bytes(sidecar, &chunk) || chunk.size != clen) { free(chunk.data); goto done; }
        const uint8_t *decoded = chunk.data;
        if (chunk.size != expected) {
            uLongf ulen = CA2_CHUNK;
            if (uncompress(scratch, &ulen, chunk.data, clen) != Z_OK || ulen != expected) {
                free(chunk.data); goto done;
            }
            decoded = scratch;
        }
        uint8_t hash[20];
        SHA1_CTX ctx;
        SHA1_Init(&ctx); SHA1_Update(&ctx, decoded, expected); SHA1_Final(hash, &ctx);
        if (memcmp(hash, entry + 8, 20)) { free(chunk.data); goto done; }
        memcpy(raw->data + slot * CA2_CHUNK, decoded, expected);
        free(chunk.data);
    }
    ok = old_size == new_size || last_patched;
done:
    free(file.data); free(manifest.data); free(scratch); free(slots);
    return ok;
}

static void free_archive(Archive *a) {
    free(a->raw.data);
    free(a->entries);
    free(a->names);
    memset(a, 0, sizeof *a);
}

static int load_archive(const char *path, Archive *a, const char *base_path) {
    size_t len_path = strlen(path);
    int delta = len_path >= 4 && !_stricmp(path + len_path - 4, ".bkg");
    if (!(delta ? read_delta_ca2(base_path, path, &a->raw) : read_ca2(path, &a->raw))) return 0;
    const uint8_t *p = a->raw.data;
    size_t len = a->raw.size;
    a->count = get32(p + 8);
    if (!a->count || a->count > (len - TABLE_START - 4) / sizeof(Entry)) return 0;
    size_t names_at = TABLE_START + (size_t)a->count * sizeof(Entry) + 4;
    if (names_at > len) return 0;
    a->entries = malloc((size_t)a->count * sizeof(Entry));
    a->names = calloc(a->count, sizeof *a->names);
    if (!a->entries || !a->names) return 0;
    memcpy(a->entries, p + TABLE_START, (size_t)a->count * sizeof(Entry));
    for (uint32_t i = 0; i < a->count; i++) {
        Entry e = a->entries[i];
        if (e.offset > len || e.stored > len - e.offset || e.size > CA2_LIMIT ||
            e.name_offset >= len - names_at) return 0;
        const char *name = (const char *)(p + names_at + e.name_offset);
        if (!memchr(name, 0, len - names_at - e.name_offset) || !*name) return 0;
        a->names[i] = name;
    }
    return 1;
}

/* Compare decoded member contents so recompression alone is not treated as an edit. */
static uint8_t *decode_member(const uint8_t *data, uint32_t stored, uint32_t size) {
    if (size > CA2_LIMIT) return NULL;
    uint8_t *out = malloc(size ? size : 1);
    if (!out) return NULL;
    if (stored == size) memcpy(out, data, size);
    else if (stored < size) {
        uLongf n = size;
        if (uncompress(out, &n, data, stored) != Z_OK || n != size) { free(out); return NULL; }
    } else { free(out); return NULL; }
    return out;
}

static int same_member(const Archive *base, Entry a, const Archive *mod, Entry b, int *valid) {
    *valid = 1;
    if (a.size != b.size) return 0;
    const uint8_t *pa = base->raw.data + a.offset, *pb = mod->raw.data + b.offset;
    if (a.stored == b.stored && !memcmp(pa, pb, a.stored)) return 1;
    uint8_t *da = decode_member(pa, a.stored, a.size);
    uint8_t *db = decode_member(pb, b.stored, b.size);
    if (!da || !db) *valid = 0;
    int equal = da && db && !memcmp(da, db, a.size);
    free(da);
    free(db);
    return equal;
}

static int entry_order(const void *a, const void *b) {
    const Entry *x = *(const Entry *const *)a, *y = *(const Entry *const *)b;
    return x->offset < y->offset ? -1 : x->offset > y->offset ? 1 : 0;
}

static int write_ca2(const char *path, const uint8_t *raw, size_t size) {
    char tmp[MAX_PATH], index[MAX_PATH], index_tmp[MAX_PATH];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= MAX_PATH ||
        snprintf(index, sizeof index, "%s.bkg", path) >= MAX_PATH ||
        snprintf(index_tmp, sizeof index_tmp, "%s.tmp", index) >= MAX_PATH) return 0;
    FILE *out = fopen(tmp, "wb"), *bkg = fopen(index_tmp, "wb");
    if (!out || !bkg) {
        if (out) fclose(out);
        if (bkg) fclose(bkg);
        DeleteFileA(tmp); DeleteFileA(index_tmp);
        return 0;
    }
    uint32_t count = (uint32_t)((size + CA2_CHUNK - 1) / CA2_CHUNK);
    uint32_t last = (uint32_t)(size - (size_t)(count - 1) * CA2_CHUNK);
    int ok = count && fwrite("BKG1", 1, 4, bkg) == 4 &&
             fwrite(&count, 4, 1, bkg) == 1 && fwrite(&last, 4, 1, bkg) == 1;
    uLong bound = compressBound(CA2_CHUNK);
    uint8_t *compressed = malloc(bound);
    if (!compressed) ok = 0;
    uint32_t offset = 0;
    static const uint8_t zeros[2048] = {0};
    for (uint32_t i = 0; ok && i < count; i++) {
        size_t start = (size_t)i * CA2_CHUNK;
        uint32_t len = (uint32_t)(size - start > CA2_CHUNK ? CA2_CHUNK : size - start);
        uLong n = bound;
        if (compress2(compressed, &n, raw + start, len, 9) != Z_OK) { ok = 0; break; }
        uint32_t clen = (uint32_t)n, pad = (-clen) & 2047u;
        uint8_t hash[20];
        SHA1_CTX ctx;
        SHA1_Init(&ctx); SHA1_Update(&ctx, raw + start, len); SHA1_Final(hash, &ctx);
        ok = fwrite(compressed, 1, clen, out) == clen &&
             fwrite(zeros, 1, pad, out) == pad &&
             fwrite(&offset, 4, 1, bkg) == 1 && fwrite(&clen, 4, 1, bkg) == 1 &&
             fwrite(hash, 1, 20, bkg) == 20;
        offset += clen + pad;
    }
    free(compressed);
    if (fclose(out)) ok = 0;
    if (fclose(bkg)) ok = 0;
    if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) &&
                 MoveFileExA(index_tmp, index, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    DeleteFileA(tmp);
    DeleteFileA(index_tmp);
    return ok;
}

/* Convert a single delta to a complete archive for the game. */
int materialize_ca2(const char *base_path, const char *manifest, const char *output) {
    Bytes raw = {0};
    int ok = read_delta_ca2(base_path, manifest, &raw) && write_ca2(output, raw.data, raw.size);
    free(raw.data);
    return ok;
}

/* Mods must have the same member names and order as the original archive.
 * Each mod is compared to the original. Later mods win for the same member. */
int merge_ca2(const char *base_path, const char **mod_paths, int nmods, const char *output) {
    Archive base = {0}, mod = {0};
    Member *members = NULL;
    Entry **order = NULL;
    Bytes result = {0};
    int ok = 0;
    if (!load_archive(base_path, &base, base_path)) goto done;
    members = calloc(base.count, sizeof *members);
    order = malloc((size_t)base.count * sizeof *order);
    if (!members || !order) goto done;
    for (uint32_t i = 0; i < base.count; i++) {
        Entry e = base.entries[i];
        members[i] = (Member){base.raw.data + e.offset, e.stored, e.size, e.hash, e.flags, NULL};
        order[i] = &base.entries[i];
    }
    for (int m = 0; m < nmods; m++) {
        if (!load_archive(mod_paths[m], &mod, base_path) || mod.count != base.count) goto done;
        for (uint32_t i = 0; i < base.count; i++) {
            if (_stricmp(base.names[i], mod.names[i])) goto done;
            Entry a = base.entries[i], b = mod.entries[i];
            int valid;
            if (same_member(&base, a, &mod, b, &valid)) continue;
            if (!valid) goto done;
            uint8_t *decoded = decode_member(mod.raw.data + b.offset, b.stored, b.size);
            if (!decoded) goto done;
            free(decoded);
            uint8_t *copy = malloc(b.stored ? b.stored : 1);
            if (!copy) goto done;
            memcpy(copy, mod.raw.data + b.offset, b.stored);
            free(members[i].owned);
            members[i] = (Member){copy, b.stored, b.size, b.hash, b.flags, copy};
        }
        free_archive(&mod);
    }
    qsort(order, base.count, sizeof *order, entry_order);
    size_t first = order[0]->offset;
    size_t table_end = TABLE_START + (size_t)base.count * sizeof(Entry);
    if (first < table_end || first < 24 || !append(&result, base.raw.data, first)) goto done;
    uint64_t total_size = first;
    for (uint32_t j = 0; j < base.count; j++) {
        uint32_t i = (uint32_t)(order[j] - base.entries);
        Entry e = base.entries[i];
        Member *m = &members[i];
        e.offset = (uint32_t)result.size;
        e.stored = m->stored; e.size = m->size; e.hash = m->hash; e.flags = m->flags;
        memcpy(result.data + TABLE_START + (size_t)i * sizeof e, &e, sizeof e);
        if (!append(&result, m->data, m->stored)) goto done;
        total_size += m->size;
    }
    if (total_size > UINT32_MAX) goto done;
    put32(result.data + 16, (uint32_t)result.size);
    put32(result.data + 20, (uint32_t)total_size);
    ok = write_ca2(output, result.data, result.size);
done:
    if (members) for (uint32_t i = 0; i < base.count; i++) free(members[i].owned);
    free(members); free(order); free(result.data);
    free_archive(&mod); free_archive(&base);
    return ok;
}
