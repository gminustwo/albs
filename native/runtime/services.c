/* IPC services. Each handler reads the command buffer (header = id<<16 | normal<<6 | translate) and writes the
 * reply in place. Commands without an implementation are logged once and answered with success and no outputs,
 * so boot can progress and the log shows what to implement next. */
#include <pthread.h>
#include "kernel.h"
#include "input.h"
#include "state.h"
#include "albw/albw.h"
#include "dump.h"
#include "runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HDR(id, normal, translate) (((uint32_t)(id) << 16) | ((normal) << 6) | (translate))

static void unhandled(const char *svc, uint32_t *cmd) {
    static uint32_t seen[256][2]; static int nseen;
    for (int i = 0; i < nseen; i++) if (seen[i][0] == cmd[0] && seen[i][1] == (uint32_t)(uintptr_t)svc) goto reply;
    if (nseen < 256) { seen[nseen][0] = cmd[0]; seen[nseen][1] = (uint32_t)(uintptr_t)svc; nseen++; }
    fprintf(stderr, "svc: unhandled %s command %08x (replying success)\n", svc, cmd[0]);
reply:
    cmd[0] = HDR(cmd[0] >> 16, 1, 0); cmd[1] = RES_OK;
}

/* ---- srv: ---- */
static void srv_handle(KThread *t, uint32_t *cmd, KObject *s) {
    (void)t; (void)s;
    switch (cmd[0]) {
    case 0x00010002: cmd[0] = HDR(1, 1, 0); cmd[1] = RES_OK; return;                 /* RegisterClient */
    case 0x00020000: { KObject *o = k_alloc(KO_SEMAPHORE); o->max = 0x7fffffff;        /* EnableNotification */
        cmd[0] = HDR(2, 1, 2); cmd[1] = RES_OK; cmd[2] = 0x20; cmd[3] = k_new_handle(o); return; }
    case 0x00050100: {                                                                  /* GetServiceHandle */
        char name[9] = {0}; memcpy(name, &cmd[1], 8); uint32_t len = cmd[3]; if (len < 9) name[len] = 0;
        uint32_t h = k_session_for(name);
        k_trace("srv:GetServiceHandle(\"%s\") -> %x", name, h);
        if (!h) fprintf(stderr, "svc: srv:GetServiceHandle(\"%s\"): no such service\n", name);
        cmd[0] = HDR(5, 1, 2); cmd[1] = h ? RES_OK : 0xD8E06406u; cmd[2] = 0; cmd[3] = h; return;
    }
    case 0x000B0000: cmd[0] = HDR(0xB, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return;    /* ReceiveNotification */
    default: unhandled("srv:", cmd);
    }
}

static void generic_handle(KThread *t, uint32_t *cmd, KObject *s) { (void)t; unhandled(s->svc->name, cmd); }

/* ---- APT:U (applet manager). The app is started by the HOME Menu, which sends it a Wakeup parameter. ---- */
static struct {
    uint32_t lock, notif_event, param_event;
    int param_pending;           /* a parameter is waiting to be received */
    uint32_t param_cmd;          /* 1 = Wakeup, 0xA = WakeupByExit (a library applet closed) */
    uint32_t param_sender;       /* the app id it comes from (0: the system) */
    uint32_t param_size;         /* its data (param_data) */
    uint32_t param_handle;       /* a handle it carries (an applet's shared memory), 0 for none */
    uint8_t param_data[0x400];   /* (the software keyboard's answer: its whole config, 0x400 bytes) */
} apt;
static pthread_mutex_t apt_param_lock = PTHREAD_MUTEX_INITIALIZER;   /* the parameter, as the main thread posts the
                                                                       software keyboard's answer (apt_swkbd_finish) */

/* ---- library applets the game starts (APT StartLibraryApplet), answered at once as Azahar's built-in ones do ---- */
/* The Mii Selector (app id 0x402): Super Mario 3D Land asks for the player's Mii once its first file is made (for
   StreetPass). The answer is the standard Mii Azahar's built-in selector gives, named "Player": MiiSelectorReturn, 0x84
   bytes (return code, guest Mii selected, guest index: big-endian; the Mii data, 0x5C bytes, its padding and a CRC-16
   (CCITT, big-endian) of both; the guest Mii's name). */
static uint32_t mii_selector_result(uint8_t *out) {
    memset(out, 0, 0x84);
    uint8_t *m = out + 0x0C;   /* the Mii data */
    static const uint8_t head[0x1A] = {
        0x03, 0x00, 0x10, 0x30,                            /* version, options, position, console */
        0xD2, 0x85, 0xB6, 0xB3, 0x00, 0xC8, 0x85, 0x0A,    /* system id */
        0x98, 0x39, 0x1E, 0xE4,                            /* Mii id */
        0x40, 0xF4, 0x07, 0xB7, 0x37, 0x10,                /* MAC */
        0x00, 0x00,                                        /* padding */
        0xA6, 0x00 };                                      /* details (sex, birthday, color, favorite) */
    memcpy(m, head, sizeof head);
    static const char name[] = "Player", author[] = "aLinkBetweenScreens";
    for (int i = 0; name[i]; i++) m[0x1A + 2 * i] = (uint8_t)name[i];   /* UTF-16 */
    static const uint8_t look[0x1A] = {
        0x40, 0x40, 0x00, 0x00, 0x21, 0x01,                /* height, width, face, face details, hair, hair details */
        0x02, 0x68, 0x44, 0x18, 0x26, 0x34, 0x46, 0x14,    /* eyes, eyebrows */
        0x81, 0x12, 0x17, 0x68, 0x0D, 0x00, 0x00, 0x29,    /* nose, mouth, mustache, beard */
        0x00, 0x52, 0x48, 0x50 };                          /* glasses, mole */
    memcpy(m + 0x2E, look, sizeof look);
    for (int i = 0; author[i]; i++) m[0x48 + 2 * i] = (uint8_t)author[i];
    uint16_t crc = 0;   /* CRC-16/XMODEM over the Mii data and its padding */
    for (int i = 0; i < 0x5E; i++) {
        crc ^= (uint16_t)(m[i] << 8);
        for (int b = 0; b < 8; b++) crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    out[0x0C + 0x5E] = (uint8_t)(crc >> 8); out[0x0C + 0x5F] = (uint8_t)crc;
    out[0x0B] = 0xFF; out[0x0A] = 0xFF; out[0x09] = 0xFF; out[0x08] = 0xFF;   /* no guest Mii: index -1 */
    return 0x84;
}

/* The software keyboard (app id 0x401): A Link Between Worlds' Rename on a new file. Its config (SoftwareKeyboardConfig,
   0x400 bytes, as Azahar names its fields) comes in StartLibraryApplet's buffer with a block of the game's memory for the
   text (its handle). The name box over the game (albw/overlay_host.cpp, the overlay's name prompt) takes the name; then,
   as Azahar's built-in keyboard does, the text goes into that block from its start (UTF-16, closed by a 0), and the
   config comes back as the applet's WakeupByExit parameter with the text's place and length and the button pressed
   (the right one, OK, or the left, Cancel: by the number of buttons the game asked for). Until then the game waits for
   the parameter, as it waits for the real keyboard. */
static struct { int active; uint32_t mem, mem_size; uint8_t config[0x400]; } swkbd;
static uint16_t le16_at(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32_at(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void put32_at(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void swkbd_start(uint32_t buf, uint32_t size, uint32_t handle) {
    extern void albw_name_prompt_start(const char *initial, int max_length);
    memset(&swkbd, 0, sizeof swkbd);
    if (size > sizeof swkbd.config) size = sizeof swkbd.config;
    if (buf && size) memcpy(swkbd.config, g_mem + buf, size);
    KObject *m = handle ? k_obj(handle) : NULL;
    if (m && m->type == KO_SHMEM) { swkbd.mem = m->addr; swkbd.mem_size = m->size; }
    int max = le16_at(swkbd.config + 0x20);
    if (max <= 0 || max > 63) max = 10;
    char initial[64] = "";   /* the name the game offers (its initial text, ASCII as far as it goes) */
    const uint32_t at = le32_at(swkbd.config + 0x120);
    if (swkbd.mem && at != 0xFFFFFFFFu && at + 2 <= swkbd.mem_size) {
        int n = 0;
        for (uint32_t o = at; o + 2 <= swkbd.mem_size && n < max && n < 63; o += 2) {
            const uint16_t ch = le16_at(g_mem + swkbd.mem + o);
            if (!ch) break;
            initial[n++] = ch < 0x80 ? (char)ch : '?';
        }
        initial[n] = 0;
    }
    swkbd.active = 1;
    fprintf(stderr, "apt: the software keyboard (up to %d letters, \"%s\" offered, its text block %08x, %u bytes): the name box\n",
            max, initial, swkbd.mem, swkbd.mem_size);
    albw_name_prompt_start(initial, max);
}
void apt_swkbd_finish(const char *utf8, int ok);
void apt_swkbd_finish(const char *utf8, int ok) {
    if (!swkbd.active) return;
    swkbd.active = 0;
    uint16_t text[64]; int n = 0;
    for (const unsigned char *p = (const unsigned char *)utf8; *p && n < 63; ) {   /* UTF-8 -> UTF-16 (the BMP) */
        uint32_t c = *p++;
        if (c >= 0xC0 && c < 0xE0 && (*p & 0xC0) == 0x80) c = (c & 0x1F) << 6 | (*p++ & 0x3F);
        else if (c >= 0xE0 && c < 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) { c = (c & 0x0F) << 12 | (p[0] & 0x3Fu) << 6 | (p[1] & 0x3Fu); p += 2; }
        else if (c >= 0x80) { c = '?'; while ((*p & 0xC0) == 0x80) p++; }
        text[n++] = (uint16_t)c;
    }
    const int max = le16_at(swkbd.config + 0x20) > 0 ? le16_at(swkbd.config + 0x20) : 10;
    if (n > max) n = max;
    if (swkbd.mem && (uint32_t)(n + 1) * 2 <= swkbd.mem_size) {
        for (int i = 0; i < n; i++) { g_mem[swkbd.mem + 2 * i] = (uint8_t)text[i]; g_mem[swkbd.mem + 2 * i + 1] = (uint8_t)(text[i] >> 8); }
        g_mem[swkbd.mem + 2 * n] = g_mem[swkbd.mem + 2 * n + 1] = 0;
        rt_mem_written(swkbd.mem, swkbd.mem + (uint32_t)(n + 1) * 2);
    }
    const uint32_t buttons = le32_at(swkbd.config + 0x04);   /* the buttons less one: 0, 1 or 2 */
    const uint32_t code = ok ? (buttons == 0 ? 0u : buttons == 1 ? 2u : 5u) : (buttons == 1 ? 1u : buttons == 2 ? 3u : 0u);
    put32_at(swkbd.config + 0x138, code);     /* return code */
    put32_at(swkbd.config + 0x144, 0);        /* the text's offset in the block */
    swkbd.config[0x148] = (uint8_t)n; swkbd.config[0x149] = 0;   /* its length */
    pthread_mutex_lock(&apt_param_lock);
    memcpy(apt.param_data, swkbd.config, sizeof swkbd.config);
    apt.param_sender = 0x401; apt.param_cmd = 0xA; apt.param_size = sizeof swkbd.config; apt.param_handle = 0; apt.param_pending = 1;
    pthread_mutex_unlock(&apt_param_lock);
    KObject *e = k_obj(apt.param_event);
    if (e) k_signal(e);
    fprintf(stderr, "apt: the software keyboard closed: %s, %d letters\n", ok ? "OK" : "Cancel", ok ? n : 0);
}

/* the applet's answer once it "closes": a WakeupByExit parameter from it with its data, the parameter event signaled */
static void library_applet_start(uint32_t appid, uint32_t buf, uint32_t size, uint32_t handle) {
    uint32_t size_back = 0;
    if (appid == 0x401) { swkbd_start(buf, size, handle); return; }   /* (answered once the name box closes) */
    if (appid == 0x402) size_back = mii_selector_result(apt.param_data);
    else fprintf(stderr, "apt: library applet %#x is not available: it closes at once with no data\n", appid);
    pthread_mutex_lock(&apt_param_lock);
    apt.param_sender = appid; apt.param_cmd = 0xA; apt.param_size = size_back; apt.param_pending = 1; apt.param_handle = 0;
    pthread_mutex_unlock(&apt_param_lock);
    KObject *e = k_obj(apt.param_event);
    if (e) k_signal(e);
    fprintf(stderr, "apt: library applet %#x started and closed (%u bytes back)\n", appid, size_back);
}

static void apt_handle(KThread *t, uint32_t *cmd, KObject *s) {
    (void)t; (void)s;
    uint32_t id = cmd[0] >> 16;
    {   /* PWR_APT_TRACE=1: each command and its first words */
        static int tr = -1; if (tr < 0) tr = getenv("PWR_APT_TRACE") != NULL;
        if (tr) fprintf(stderr, "apt: [k%d] %08x %08x %08x %08x %08x\n", t ? t->index : -1, cmd[0], cmd[1], cmd[2], cmd[3], cmd[4]);
    }
    switch (id) {
    case 0x01:   /* GetLockHandle(attr) -> attr, state, lock mutex */
        if (!apt.lock) { KObject *m = k_alloc(KO_MUTEX); apt.lock = k_new_handle(m); }
        cmd[0] = HDR(1, 3, 2); cmd[1] = RES_OK; cmd[2] = 0 /* attr */; cmd[3] = 0 /* state */; cmd[4] = 0x04000000; cmd[5] = apt.lock; return;
    case 0x02: { /* Initialize(appid, attr) -> notification event, parameter event */
        KObject *n = k_alloc(KO_EVENT), *p = k_alloc(KO_EVENT);
        apt.notif_event = k_new_handle(n); apt.param_event = k_new_handle(p);
        /* the HOME Menu immediately hands the application its Wakeup parameter: only the parameter event fires;
           the notification event stays clear until there is a notification (InquireNotification has none) */
        apt.param_pending = 1; apt.param_cmd = 1;
        p->signaled = 1;
        cmd[0] = HDR(2, 1, 3); cmd[1] = RES_OK; cmd[2] = 0x04000000; cmd[3] = apt.notif_event; cmd[4] = apt.param_event; return;
    }
    case 0x03: cmd[0] = HDR(3, 1, 0); cmd[1] = RES_OK; return;                       /* Enable */
    case 0x0B: cmd[0] = HDR(0xB, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return;          /* InquireNotification: none */
    case 0x0D: case 0x0E: {  /* ReceiveParameter / GlanceParameter(appid, buffer size) */
        pthread_mutex_lock(&apt_param_lock);
        const int pending = apt.param_pending;
        uint32_t c_ = pending ? apt.param_cmd : 0, want = cmd[2], n = pending ? apt.param_size : 0;
        if (n > want) n = want;
        /* the data into the receive buffer the caller gave (its static buffer 0: TLS +0x180 descriptor, +0x184 address) */
        const uint32_t to = t ? rd32(t->cpu.tls + 0x184) : 0, room = t ? rd32(t->cpu.tls + 0x180) >> 14 : 0;
        if (n > room) n = room;
        if (n && to) memcpy(g_mem + to, apt.param_data, n);
        const uint32_t sender = pending ? apt.param_sender : 0, handle = pending ? apt.param_handle : 0;
        if (id == 0x0D) { apt.param_pending = 0; apt.param_size = 0; apt.param_sender = 0; apt.param_handle = 0; }
        pthread_mutex_unlock(&apt_param_lock);
        cmd[0] = HDR(id, 4, 4); cmd[1] = RES_OK;
        cmd[2] = sender;     /* sender app id */
        cmd[3] = c_;         /* signal type: 1 = Wakeup, 0xA = WakeupByExit */
        cmd[4] = n;          /* parameter size */
        cmd[5] = 0x10; cmd[6] = handle;   /* handle descriptor + handle (0: none) */
        cmd[7] = n << 14 | 2; cmd[8] = to;   /* static buffer descriptor */
        return;
    }
    case 0x06: {   /* GetAppletInfo(app id) -> title id, media type, registered, loaded, attributes: the library applets are
                      there (library_applet_start answers for them) */
        const uint32_t a = cmd[1];
        const int lib = a >= 0x401 && a <= 0x409;
        cmd[0] = HDR(6, 7, 0); cmd[1] = RES_OK;
        cmd[2] = lib ? 0x00008000u | (a & 0xff) << 8 : 0; cmd[3] = lib ? 0x00040030u : 0;   /* (a system applet's title id) */
        cmd[4] = 0; cmd[5] = lib; cmd[6] = lib; cmd[7] = 0;
        return;
    }
    case 0x0C: {   /* SendParameter(source, destination, signal, size, handle, buffer): a Request to a library applet (its
                      capture buffer's size, before StartLibraryApplet) is answered with a Response holding a block of shared
                      memory that size, as Azahar's built-in applets answer */
        const uint32_t dst = cmd[2], signal = cmd[3], size = cmd[4], buf = cmd[8];
        cmd[0] = HDR(0xC, 1, 0); cmd[1] = RES_OK;
        if (dst >= 0x401 && dst <= 0x409 && signal == 2) {
            static uint32_t mem_handle; const uint32_t base = 0x1B400000u;
            uint32_t want = size >= 4 && buf ? rd32(buf) : 0x8000u;
            if (want > 0x200000u) want = 0x200000u;
            if (!mem_handle) {
                rt_mem_commit(base, 0x200000u);
                KObject *m = k_alloc(KO_SHMEM); m->addr = base; m->size = (want + 0xfffu) & ~0xfffu; mem_handle = k_new_handle(m);
            }
            apt.param_sender = dst; apt.param_cmd = 3; apt.param_size = 0; apt.param_pending = 1; apt.param_handle = mem_handle;
            KObject *e = k_obj(apt.param_event);
            if (e) k_signal(e);
        } else fprintf(stderr, "apt: SendParameter to %#x signal %u (%u bytes) not answered\n", dst, signal, size);
        return;
    }
    case 0x09: {   /* IsRegistered(app id): the application, and the library applets (once preloaded, at once here) */
        const uint32_t a = cmd[1];
        cmd[0] = HDR(9, 2, 0); cmd[1] = RES_OK; cmd[2] = a == 0x300 || (a >= 0x401 && a <= 0x409);
        return;
    }
    case 0x16: cmd[0] = HDR(0x16, 1, 0); cmd[1] = RES_OK; return;                     /* PrepareToStartLibraryApplet */
    case 0x18: cmd[0] = HDR(0x18, 1, 0); cmd[1] = RES_OK; return;                     /* PreloadLibraryApplet */
    case 0x1E: {   /* StartLibraryApplet(app id, buffer size, 0, handle, (size << 14) | 2, buffer) */
        const uint32_t a = cmd[1], size = cmd[2], handle = cmd[4], buf = cmd[6];
        cmd[0] = HDR(0x1E, 1, 0); cmd[1] = RES_OK;
        library_applet_start(a, buf, size, handle);
        return;
    }
    case 0x43: cmd[0] = HDR(0x43, 1, 0); cmd[1] = RES_OK; return;                     /* NotifyToWait */
    case 0x4B: cmd[0] = HDR(0x4B, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return;         /* AppletUtility */
    case 0x3E: cmd[0] = HDR(0x3E, 1, 0); cmd[1] = RES_OK; return;                     /* ReplySleepQuery */
    case 0x3F: cmd[0] = HDR(0x3F, 1, 0); cmd[1] = RES_OK; return;                     /* ReplySleepNotificationComplete */
    default: unhandled("APT:U", cmd);
    }
}

/* ---- cfg:u: system configuration blocks ---- */
/* the console's country (cfg's codes): the USA for the North American game (as the emulator-based 1.x left it, its
   European languages included), Japan for the Japanese one, and for the European one the language's own */
static int country(void) {
    if (g_release == ALBW_JAPAN) return 1;
    if (g_release != ALBW_EUROPE) return 49;
    switch (albw_settings_language()) {
    case 2: return 77;    /* French: France */
    case 3: return 78;    /* German: Germany */
    case 4: return 83;    /* Italian: Italy */
    case 5: return 105;   /* Spanish: Spain */
    case 8: return 94;    /* Dutch: the Netherlands */
    default: return 110;  /* English: the United Kingdom */
    }
}
static void cfg_block(uint32_t id, uint8_t *out, uint32_t size) {
    memset(out, 0, size);
    switch (id) {
    case 0x00050005: {   /* stereo camera settings (8 floats); defaults as documented by Citra */
        static const float st[8] = { 62.0f, 289.0f, 76.80000305f, 46.08000183f, 10.0f, 5.0f, 55.58000183f, 21.56999969f };
        memcpy(out, st, size < sizeof st ? size : sizeof st); return;
    }
    case 0x000A0002: out[0] = (uint8_t)albw_settings_language(); return;   /* language: the launcher's (English by default) */
    case 0x000B0000: if (size >= 4) { out[2] = 0; out[3] = (uint8_t)country(); } return;   /* country, no province */
    case 0x000A0000: { const char *n = "PWR"; for (int i = 0; n[i] && 2u * (uint32_t)i + 1 < size; i++) out[2 * i] = (uint8_t)n[i]; return; }   /* username (UTF-16) */
    case 0x000A0001: if (size >= 2) { out[0] = 1; out[1] = 1; } return;   /* birthday: month, day */
    case 0x00070001: out[0] = 1; return;                               /* sound output: stereo */
    case 0x000F0004: out[0] = 0; return;                               /* model: original 3DS */
    case 0x00130000: return;                                           /* (zeros) */
    default: {
        static uint32_t seen[64]; static int n;
        for (int i = 0; i < n; i++) if (seen[i] == id) return;
        if (n < 64) seen[n++] = id;
        fprintf(stderr, "svc: cfg block %08x (size %u) not known, returning zeros\n", id, size);
    }
    }
}

static void cfg_handle(KThread *t, uint32_t *cmd, KObject *s) {
    (void)t; (void)s;
    uint32_t id = cmd[0] >> 16;
    switch (id) {
    case 0x01: { uint32_t size = cmd[1], blk = cmd[2], ptr = cmd[4];          /* GetConfigInfoBlk2(size, block, buffer) */
        cfg_block(blk, g_mem + ptr, size);
        k_trace("cfg: GetConfigInfoBlk2 %08x size %u", blk, size);
        cmd[0] = HDR(1, 1, 2); cmd[1] = RES_OK; cmd[2] = (size << 4) | 0xC; cmd[3] = ptr; return; }
    /* the region: the game's own; for the North American game Europe with German, Italian and Dutch, the languages it
       shows only there (albw_settings_region) */
    case 0x02: cmd[0] = HDR(2, 2, 0); cmd[1] = RES_OK; cmd[2] = (uint32_t)albw_settings_region(); return;   /* SecureInfoGetRegion */
    case 0x03: cmd[0] = HDR(3, 3, 0); cmd[1] = RES_OK; cmd[2] = 0x12345678; cmd[3] = 0x9abcdef0 & 0xffff; return;   /* GenHashConsoleUnique */
    case 0x04: cmd[0] = HDR(4, 2, 0); cmd[1] = RES_OK; cmd[2] = albw_settings_region() == 1; return;   /* GetRegionCanadaUSA */
    case 0x05: cmd[0] = HDR(5, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return;   /* GetSystemModel: CTR */
    case 0x06: cmd[0] = HDR(6, 2, 0); cmd[1] = RES_OK; cmd[2] = 1; return;   /* GetModelNintendo2DS: 1 = not a 2DS */
    default: unhandled("cfg:u", cmd);
    }
}

/* ---- err:f: the game reports a fatal error; print it so the run log explains the failure ---- */
static void errf_handle(KThread *t, uint32_t *cmd, KObject *s) {
    (void)t; (void)s;
    fprintf(stderr, "kernel: err:f fatal error report:");
    for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", cmd[i]);
    fprintf(stderr, "\n");
    cmd[0] = HDR(cmd[0] >> 16, 1, 0); cmd[1] = RES_OK;
}

void fs_user_handle(KThread *t, uint32_t *cmd, KObject *s);
void gsp_handle(KThread *t, uint32_t *cmd, KObject *s);
void dsp_handle(KThread *t, uint32_t *cmd, KObject *s);

/* ---- hid:USER: shared memory with pad/touch/accelerometer rings (filled by input.c) + 5 events ---- */
static uint32_t hid_handles[6];   /* shared memory, PAD0, PAD1, accelerometer, gyroscope, debug pad */
static void hid_handle(KThread *t, uint32_t *cmd, KObject *s) {
    (void)t; (void)s;
    uint32_t *handles = hid_handles;
    uint32_t id = cmd[0] >> 16;
    if (id == 0x0A) {   /* GetIPCHandles -> shared memory, PAD0, PAD1, accelerometer, gyroscope, debug pad events */
        if (!handles[0]) {
            KObject *m = k_alloc(KO_SHMEM); m->size = 0x2B0; handles[0] = k_new_handle(m);
            for (int i = 1; i < 6; i++) { KObject *e = k_alloc(KO_EVENT); e->reset_type = 0; handles[i] = k_new_handle(e); }
            input_bind(m, k_obj(handles[1]));
        }
        cmd[0] = HDR(0xA, 1, 7); cmd[1] = RES_OK; cmd[2] = 0x14000000;
        for (int i = 0; i < 6; i++) cmd[3 + i] = handles[i];
        return;
    }
    /* EnableAccelerometer/DisableAccelerometer/EnableGyroscopeLow/... */
    if (id >= 0x11 && id <= 0x16) { cmd[0] = HDR(id, 1, 0); cmd[1] = RES_OK; return; }
    unhandled("hid:USER", cmd);
}

/* replies with an event handle (made once per command id and service) */
static void event_reply(uint32_t *cmd, uint32_t *cache) {
    if (!*cache) { KObject *e = k_alloc(KO_EVENT); *cache = k_new_handle(e); }
    cmd[0] = HDR(cmd[0] >> 16, 1, 2); cmd[1] = RES_OK; cmd[2] = 0; cmd[3] = *cache;
}

/* ---- ir:USER: the Circle Pad Pro, which is never connected ---- */
static uint32_t ir_ev[3], nfc_ev[2];
static void ir_handle(KThread *t, uint32_t *cmd, KObject *s) {
    (void)t; (void)s;
    uint32_t *ev = ir_ev;
    uint32_t id = cmd[0] >> 16;
    switch (id) {
    case 0x0A: case 0x0B: case 0x0C: event_reply(cmd, &ev[id - 0x0A]); return;   /* Get{Receive,Send,ConnectionStatus}Event */
    default: unhandled("ir:USER", cmd);
    }
}

/* ---- nfc:u: amiibo; no tag is ever in range ---- */
static void nfc_handle(KThread *t, uint32_t *cmd, KObject *s) {
    (void)t; (void)s;
    uint32_t *ev = nfc_ev;
    uint32_t id = cmd[0] >> 16;
    switch (id) {
    case 0x0B: case 0x0C: event_reply(cmd, &ev[id - 0x0B]); return;   /* GetTagInRangeEvent / GetTagOutOfRangeEvent */
    case 0x0D: cmd[0] = HDR(0xD, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return;   /* GetTagState: not initialized */
    case 0x0F: cmd[0] = HDR(0xF, 2, 0); cmd[1] = RES_OK; cmd[2] = 0; return;   /* CommunicationGetStatus */
    default: unhandled("nfc:u", cmd);
    }
}

void soc_handle(KThread *t, uint32_t *cmd, KObject *s);   /* soc.c: sockets (a Randovania seed's game connection) */
void soc_state_loaded(void);

static const Service services[] = {
    { "srv:", srv_handle },
    { "fs:USER", fs_user_handle },
    { "APT:U", apt_handle },
    { "APT:A", apt_handle },
    { "APT:S", apt_handle },
    { "err:f", errf_handle },
    { "gsp::Gpu", gsp_handle },
    { "gsp::Lcd", generic_handle },
    { "dsp::DSP", dsp_handle },
    { "hid:USER", hid_handle },
    { "hid:SPVR", hid_handle },
    { "cfg:u", cfg_handle },
    { "cfg:s", cfg_handle },
    { "cfg:i", cfg_handle },
    { "ndm:u", generic_handle },
    { "ir:USER", ir_handle },
    { "nfc:u", nfc_handle },
    { "ptm:u", generic_handle },
    { "ac:u", generic_handle },
    { "frd:u", generic_handle },
    { "cecd:u", generic_handle },
    { "boss:U", generic_handle },
    { "soc:U", soc_handle },
    /* the rest of Super Mario 3D Land's ExHeader service list: answered with success and no outputs (generic_handle)
       until the game needs more of one (it asks srv: for each at the start, and a missing one ends in svcBreak) */
    { "cam:u", generic_handle },
    { "dlp:FKCL", generic_handle },
    { "dlp:SRVR", generic_handle },
    { "http:C", generic_handle },
    { "ldr:ro", generic_handle },
    { "mic:u", generic_handle },
    { "news:u", generic_handle },
    { "nwm::UDS", generic_handle },
    { "ssl:C", generic_handle },
    { "y2r:u", generic_handle },
    { "pxi:dev", generic_handle },
    { "$hioFIO", generic_handle },
    { "$hostio0", generic_handle },
    { "$hostio1", generic_handle },
};

const Service *svc_find(const char *name) {
    for (size_t i = 0; i < sizeof services / sizeof *services; i++)
        if (!strcmp(services[i].name, name)) return &services[i];
    return NULL;
}

/* ---- save states: the services' handles (numbers: the handle table is saved as it is) ---- */
void services_state_save(SBuf *b) {
    SB(b, apt); sb_put(b, hid_handles, sizeof hid_handles); sb_put(b, ir_ev, sizeof ir_ev); sb_put(b, nfc_ev, sizeof nfc_ev);
}
void services_state_load(SRd *r) {
    SR(r, apt); sr_get(r, hid_handles, sizeof hid_handles); sr_get(r, ir_ev, sizeof ir_ev); sr_get(r, nfc_ev, sizeof nfc_ev);
    if (hid_handles[0]) input_bind(k_obj(hid_handles[0]), k_obj(hid_handles[1]));   /* input.c writes the pads there */
    soc_state_loaded();
}
