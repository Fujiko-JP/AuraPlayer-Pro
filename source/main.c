#include <3ds.h>
#include <citro2d.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <math.h>
#include <malloc.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>

#define DR_MP3_IMPLEMENTATION
#include "dr_mp3.h"

#define DR_WAV_IMPLEMENTATION
#include "dr_wav.h"

#define MAX_TRACKS      256
#define SAMPLES_PER_BUF 4096
#define NUM_BARS        32
#define PORT            8080
#define SOC_ALIGN       0x1000
#define SOC_BUFFERSIZE  0x100000

typedef enum {
    FMT_NONE = 0,
    FMT_MP3,
    FMT_WAV
} AudioFormat;

typedef struct {
    char filename[128];
    char filepath[256];
    AudioFormat format;
} Track;

static Track tracks[MAX_TRACKS];
static int track_count = 0;
static int current_track = 0;
static int scroll_offset = 0;

static bool dsp_ready = false;
static bool is_playing = false;
static bool is_shuffle = false;
static bool is_repeat = true;
static bool wifi_mode = false;
static int theme_idx = 0;

static C2D_Font sys_font = NULL;
static C2D_TextBuf g_dynamicBuf = NULL;

static ndspWaveBuf waveBuf[2];
static s16 *audioBuffer = NULL;

static AudioFormat active_fmt = FMT_NONE;
static drmp3 mp3_dec;
static drwav wav_dec;
static bool dec_opened = false;

static u32 cur_sample_rate = 44100;
static u32 cur_channels = 2;
static u64 total_pcm_frames = 0;
static u64 played_pcm_frames = 0;

static float bar_heights[NUM_BARS] = {0};
static float bar_peaks[NUM_BARS] = {0};

static int server_fd = -1;
static u32 *SOC_buffer = NULL;
static char ip_str[48] = "未接続";
static char wifi_status_msg[64] = "スマホと同じWi-Fiに接続してください";

typedef struct {
    const char *name;
    u32 bg_top;
    u32 bg_bot;
    u32 card;
    u32 card_alt;
    u32 accent;
    u32 accent_dim;
    u32 text_main;
    u32 text_sub;
} Theme;

static Theme themes[4] = {
    {"CYBER CYAN",   0xFF16100A, 0xFF1F160E, 0xFF2B2015, 0xFF382A1C, 0xFFFFE500, 0x55FFE500, 0xFFFFFFFF, 0xFFAAB8C2},
    {"NEON SAKURA",  0xFF1A0D16, 0xFF24121F, 0xFF331A2C, 0xFF422239, 0xFF9E47FF, 0x559E47FF, 0xFFFFFFFF, 0xFFD4B2C8},
    {"EMERALD BASS", 0xFF0C1A13, 0xFF12241B, 0xFF1B3628, 0xFF244735, 0xFF88FF00, 0x5588FF00, 0xFFFFFFFF, 0xFFA8D4BE},
    {"SUNSET GOLD",  0xFF1A110B, 0xFF261910, 0xFF362417, 0xFF47301F, 0xFF0099FF, 0x550099FF, 0xFFFFFFFF, 0xFFD9C2B0}
};

// 安全なテキスト描画（システムフォント使用）
void draw_text(const char *str, float x, float y, float scale, u32 color, bool center, float max_w) {
    if (!g_dynamicBuf || !str) return;
    C2D_TextBufClear(g_dynamicBuf);
    C2D_Text txt;
    if (sys_font) {
        C2D_TextFontParse(&txt, sys_font, g_dynamicBuf, str);
    } else {
        C2D_TextParse(&txt, g_dynamicBuf, str);
    }
    C2D_TextOptimize(&txt);

    float w = 0, h = 0;
    C2D_TextGetDimensions(&txt, scale, scale, &w, &h);
    float final_scale = scale;
    if (max_w > 0 && w > max_w) {
        final_scale = scale * (max_w / w);
        w = max_w;
    }

    float draw_x = x;
    if (center && max_w > 0) {
        draw_x = x + (max_w - w) * 0.5f;
    }
    C2D_DrawText(&txt, C2D_WithColor, draw_x, y, 0.5f, final_scale, final_scale, color);
}

// 角丸風パネル描画ヘルパー
void draw_panel(float x, float y, float w, float h, u32 fill, u32 border) {
    C2D_DrawRectSolid(x, y, 0.1f, w, h, fill);
    if (border != 0) {
        C2D_DrawRectSolid(x, y, 0.15f, w, 1.5f, border);
        C2D_DrawRectSolid(x, y + h - 1.5f, 0.15f, w, 1.5f, border);
        C2D_DrawRectSolid(x, y, 0.15f, 1.5f, h, border);
        C2D_DrawRectSolid(x + w - 1.5f, y, 0.15f, 1.5f, h, border);
    }
}

// デコーダ終了処理
void close_decoder() {
    if (dsp_ready) {
        ndspChnWaveBufClear(0);
    }
    if (dec_opened) {
        if (active_fmt == FMT_MP3) drmp3_uninit(&mp3_dec);
        else if (active_fmt == FMT_WAV) drwav_uninit(&wav_dec);
        dec_opened = false;
    }
    active_fmt = FMT_NONE;
    is_playing = false;
}

// SDカード内 /music/ スキャン
void scan_music_folder() {
    track_count = 0;
    mkdir("sdmc:/music", 0777);
    DIR *dir = opendir("sdmc:/music");
    if (!dir) return;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && track_count < MAX_TRACKS) {
        if (ent->d_name[0] == '.') continue;
        char *ext = strrchr(ent->d_name, '.');
        if (!ext) continue;

        AudioFormat fmt = FMT_NONE;
        if (strcasecmp(ext, ".mp3") == 0) fmt = FMT_MP3;
        else if (strcasecmp(ext, ".wav") == 0) fmt = FMT_WAV;

        if (fmt != FMT_NONE) {
            strncpy(tracks[track_count].filename, ent->d_name, 127);
            tracks[track_count].filename[127] = '\0';
            snprintf(tracks[track_count].filepath, sizeof(tracks[track_count].filepath), "sdmc:/music/%s", ent->d_name);
            tracks[track_count].format = fmt;
            track_count++;
        }
    }
    closedir(dir);
    if (current_track >= track_count) current_track = 0;
    if (scroll_offset > current_track) scroll_offset = current_track;
}

// トラック再生開始
void play_track(int idx) {
    if (!dsp_ready || track_count == 0) return;
    if (idx < 0) idx = track_count - 1;
    if (idx >= track_count) idx = 0;
    current_track = idx;

    if (current_track < scroll_offset) scroll_offset = current_track;
    if (current_track >= scroll_offset + 4) scroll_offset = current_track - 3;

    close_decoder();

    Track *tr = &tracks[current_track];
    if (tr->format == FMT_MP3) {
        if (!drmp3_init_file(&mp3_dec, tr->filepath, NULL)) return;
        cur_sample_rate = mp3_dec.sampleRate;
        cur_channels = mp3_dec.channels > 2 ? 2 : mp3_dec.channels;
        total_pcm_frames = drmp3_get_pcm_frame_count(&mp3_dec);
        active_fmt = FMT_MP3;
        dec_opened = true;
    } else if (tr->format == FMT_WAV) {
        if (!drwav_init_file(&wav_dec, tr->filepath, NULL)) return;
        cur_sample_rate = wav_dec.sampleRate;
        cur_channels = wav_dec.channels > 2 ? 2 : wav_dec.channels;
        total_pcm_frames = wav_dec.totalPCMFrameCount;
        active_fmt = FMT_WAV;
        dec_opened = true;
    }

    if (!dec_opened) return;
    played_pcm_frames = 0;

    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetRate(0, (float)cur_sample_rate);
    ndspChnSetFormat(0, cur_channels == 1 ? NDSP_FORMAT_MONO_PCM16 : NDSP_FORMAT_STEREO_PCM16);

    float mix[12] = {1.0f, 1.0f, 0};
    ndspChnSetMix(0, mix);

    memset(waveBuf, 0, sizeof(waveBuf));
    waveBuf[0].data_vaddr = &audioBuffer[0];
    waveBuf[1].data_vaddr = &audioBuffer[SAMPLES_PER_BUF * 2];

    is_playing = true;
}

// シーク操作（0.0〜1.0）
void seek_track(float ratio) {
    if (!dec_opened || total_pcm_frames == 0) return;
    if (ratio < 0.0f) ratio = 0.0f;
    if (ratio > 0.99f) ratio = 0.99f;

    u64 target_frame = (u64)(total_pcm_frames * ratio);
    bool ok = false;
    if (active_fmt == FMT_MP3) ok = drmp3_seek_to_pcm_frame(&mp3_dec, target_frame);
    else if (active_fmt == FMT_WAV) ok = drwav_seek_to_pcm_frame(&wav_dec, target_frame);

    if (ok) {
        played_pcm_frames = target_frame;
        ndspChnWaveBufClear(0);
        memset(waveBuf, 0, sizeof(waveBuf));
        waveBuf[0].data_vaddr = &audioBuffer[0];
        waveBuf[1].data_vaddr = &audioBuffer[SAMPLES_PER_BUF * 2];
    }
}

// オーディオデコード＆DSP送信
void update_audio() {
    if (!dsp_ready || !is_playing || !dec_opened) return;

    for (int i = 0; i < 2; i++) {
        if (waveBuf[i].status == NDSP_WBUF_DONE || waveBuf[i].status == NDSP_WBUF_FREE) {
            s16 *dst = (s16*)waveBuf[i].data_vaddr;
            u64 frames_read = 0;

            if (active_fmt == FMT_MP3) {
                frames_read = drmp3_read_pcm_frames_s16(&mp3_dec, SAMPLES_PER_BUF, dst);
            } else if (active_fmt == FMT_WAV) {
                frames_read = drwav_read_pcm_frames_s16(&wav_dec, SAMPLES_PER_BUF, dst);
            }

            if (frames_read == 0) {
                if (is_shuffle && track_count > 1) {
                    play_track(rand() % track_count);
                } else if (is_repeat) {
                    play_track(current_track + 1);
                } else {
                    is_playing = false;
                }
                return;
            }

            played_pcm_frames += frames_read;
            waveBuf[i].nsamples = (u32)frames_read;
            size_t byte_len = frames_read * cur_channels * sizeof(s16);
            DSP_FlushDataCache(dst, byte_len);
            ndspChnWaveBufAdd(0, &waveBuf[i]);

            // リアルタイムスペクトラム解析
            int total_samples = (int)(frames_read * cur_channels);
            int step = total_samples / NUM_BARS;
            if (step < 1) step = 1;
            for (int b = 0; b < NUM_BARS; b++) {
                float sum = 0.0f;
                int count = 0;
                for (int s = 0; s < step && (b * step + s) < total_samples; s += 2) {
                    float v = fabsf((float)dst[b * step + s]) / 32768.0f;
                    sum += v;
                    count++;
                }
                float avg = (count > 0) ? (sum / count) : 0.0f;
                float val = powf(avg * 2.2f, 0.72f) * 86.0f;
                if (val > 86.0f) val = 86.0f;
                if (val > bar_heights[b]) bar_heights[b] = val;
                if (val > bar_peaks[b]) bar_peaks[b] = val;
            }
        }
    }
}

// Wi-Fi転送用Web画面
const char *WIFI_HTML =
"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
"<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>AuraPlayer Wi-Fi Drop</title>"
"<style>body{font-family:-apple-system,sans-serif;background:#0b0f17;color:#fff;text-align:center;padding:24px;}"
".box{background:#151c28;padding:24px;border-radius:18px;max-width:420px;margin:auto;border:1px solid #263247;box-shadow:0 10px 30px rgba(0,0,0,0.5);}"
"h2{color:#00e5ff;margin-top:0;}p{color:#94a3b8;font-size:14px;}"
"input[type=file]{width:100%;padding:14px;margin:14px 0;background:#0b0f17;border:1px dashed #00e5ff;border-radius:12px;color:#fff;box-sizing:border-box;}"
"button{width:100%;padding:15px;border-radius:12px;border:none;background:linear-gradient(90deg,#00e5ff,#00b8d4);color:#000;font-size:16px;font-weight:bold;cursor:pointer;}"
"</style></head><body><div class='box'>"
"<h2>AuraPlayer Wi-Fi Drop</h2>"
"<p>スマホのMP3 / WAVファイルを3DSの /music/ へ直接転送します</p>"
"<form method='POST' action='/upload' enctype='multipart/form-data'>"
"<input type='file' name='file' accept='.mp3,.wav,audio/*' required>"
"<button type='submit'>3DSへ送信する</button>"
"</form></div></body></html>";

const char *WIFI_DONE =
"HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
"<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
"<body style='font-family:sans-serif;background:#0b0f17;color:#00e5ff;text-align:center;padding:40px;'>"
"<h2>転送完了！</h2><p style='color:#fff;'>3DSのプレイリストに追加されました。</p>"
"<a href='/' style='display:inline-block;margin-top:16px;padding:12px 24px;background:#00e5ff;color:#000;border-radius:10px;text-decoration:none;font-weight:bold;'>続けて曲を送る</a>"
"</body></html>";

char* memmem_custom(char* haystack, size_t hlen, const char* needle, size_t nlen) {
    if (nlen == 0 || hlen < nlen) return NULL;
    for (size_t i = 0; i <= hlen - nlen; i++) {
        if (memcmp(haystack + i, needle, nlen) == 0) return haystack + i;
    }
    return NULL;
}

void toggle_wifi_server() {
    if (!wifi_mode) {
        SOC_buffer = (u32*)memalign(SOC_ALIGN, SOC_BUFFERSIZE);
        if (SOC_buffer && R_SUCCEEDED(socInit(SOC_buffer, SOC_BUFFERSIZE))) {
            server_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
            struct sockaddr_in addr = {0};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(PORT);
            addr.sin_addr.s_addr = gethostid();
            bind(server_fd, (struct sockaddr*)&addr, sizeof(addr));
            listen(server_fd, 4);
            fcntl(server_fd, F_SETFL, fcntl(server_fd, F_GETFL, 0) | O_NONBLOCK);
            snprintf(ip_str, sizeof(ip_str), "http://%s:%d", inet_ntoa(addr.sin_addr), PORT);
            snprintf(wifi_status_msg, sizeof(wifi_status_msg), "待機中: スマホのブラウザで上記URLを開いてください");
            wifi_mode = true;
        } else {
            if (SOC_buffer) { free(SOC_buffer); SOC_buffer = NULL; }
            snprintf(wifi_status_msg, sizeof(wifi_status_msg), "Wi-Fi初期化失敗: 本体の無線スイッチを確認");
        }
    } else {
        if (server_fd >= 0) { close(server_fd); server_fd = -1; }
        socExit();
        if (SOC_buffer) { free(SOC_buffer); SOC_buffer = NULL; }
        wifi_mode = false;
        scan_music_folder();
    }
}

void poll_wifi_server() {
    if (!wifi_mode || server_fd < 0) return;
    struct sockaddr_in caddr;
    socklen_t clen = sizeof(caddr);
    int cfd = accept(server_fd, (struct sockaddr*)&caddr, &clen);
    if (cfd < 0) return;

    char *buf = (char*)malloc(16384);
    if (!buf) { close(cfd); return; }

    int r = recv(cfd, buf, 16383, 0);
    if (r > 0) {
        buf[r] = '\0';
        if (strncmp(buf, "GET ", 4) == 0) {
            send(cfd, WIFI_HTML, strlen(WIFI_HTML), 0);
        } else if (strncmp(buf, "POST /upload", 12) == 0) {
            char filename[128] = "uploaded_track.mp3";
            char *fn = strstr(buf, "filename=\"");
            if (fn) {
                fn += 10;
                char *fe = strchr(fn, '"');
                if (fe && (fe - fn) < 120) {
                    strncpy(filename, fn, fe - fn);
                    filename[fe - fn] = '\0';
                }
            }
            char boundary[128] = {0};
            char *bp = strstr(buf, "boundary=");
            if (bp) {
                bp += 9;
                char *be = strstr(bp, "\r\n");
                if (be && (be - bp) < 120) {
                    strcpy(boundary, "\r\n--");
                    strncat(boundary, bp, be - bp);
                }
            }
            char path[256];
            snprintf(path, sizeof(path), "sdmc:/music/%s", filename);
            FILE *fp = fopen(path, "wb");
            if (fp) {
                char *bs = memmem_custom(buf, r, "filename=\"", 10);
                if (bs) bs = memmem_custom(bs, r - (bs - buf), "\r\n\r\n", 4);
                if (bs) {
                    bs += 4;
                    size_t ilen = r - (bs - buf);
                    char *eb = memmem_custom(bs, ilen, boundary, strlen(boundary));
                    if (eb) {
                        fwrite(bs, 1, eb - bs, fp);
                    } else {
                        fwrite(bs, 1, ilen, fp);
                        while ((r = recv(cfd, buf, 16384, 0)) > 0) {
                            eb = memmem_custom(buf, r, boundary, strlen(boundary));
                            if (eb) {
                                fwrite(buf, 1, eb - buf, fp);
                                break;
                            }
                            fwrite(buf, 1, r, fp);
                        }
                    }
                }
                fclose(fp);
                snprintf(wifi_status_msg, sizeof(wifi_status_msg), "受信完了: %s", filename);
            }
            send(cfd, WIFI_DONE, strlen(WIFI_DONE), 0);
            scan_music_folder();
        }
    }
    free(buf);
    close(cfd);
}

// 起動スプラッシュロゴ画面（60フレーム演出）
void show_splash_screen(C3D_RenderTarget *top, C3D_RenderTarget *bot) {
    for (int f = 0; f < 65 && aptMainLoop(); f++) {
        hidScanInput();
        if (hidKeysDown()) break; // ボタン押下でスキップ可能

        float alpha_f = (f < 25) ? (f / 25.0f) : 1.0f;
        u8 alpha = (u8)(alpha_f * 255.0f);
        u32 accent = (alpha << 24) | 0x00FFE500;
        u32 white  = (alpha << 24) | 0x00FFFFFF;

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TargetClear(top, 0xFF120C07);
        C2D_SceneBegin(top);

        // 中央ロゴ演出
        draw_panel(70, 68, 260, 104, 0xFF21170E, accent);
        draw_text("AURA PLAYER", 0, 86, 0.85f, accent, true, 400);
        draw_text("HIGH-RES AUDIO & WI-FI DROP", 0, 126, 0.44f, white, true, 400);

        C2D_TargetClear(bot, 0xFF120C07);
        C2D_SceneBegin(bot);
        draw_text("Loading Audio Engine...", 0, 110, 0.48f, white, true, 320);

        C3D_FrameEnd(0);
    }
}

int main(int argc, char **argv) {
    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();

    C3D_RenderTarget *top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_RenderTarget *bot = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);

    // システムフォント安全ロード（日本語・記号対応）
    sys_font = C2D_FontLoadSystem(CFG_REGION_JPN);
    g_dynamicBuf = C2D_TextBufNew(4096);

    // 起動ロゴ表示
    show_splash_screen(top, bot);

    // DSP初期化チェック
    if (R_SUCCEEDED(ndspInit())) {
        dsp_ready = true;
        audioBuffer = (s16*)linearAlloc(SAMPLES_PER_BUF * 2 * sizeof(s16) * 2);
    }

    scan_music_folder();
    if (dsp_ready && track_count > 0) {
        play_track(0);
    }

    while (aptMainLoop()) {
        hidScanInput();
        u32 kDown = hidKeysDown();
        touchPosition touch;
        hidTouchRead(&touch);

        if (kDown & KEY_START) break;

        // 物理ボタン操作
        if (kDown & KEY_A) {
            if (dsp_ready && track_count > 0) {
                if (!dec_opened) play_track(current_track);
                else {
                    is_playing = !is_playing;
                    ndspChnSetPaused(0, !is_playing);
                }
            }
        }
        if (kDown & KEY_RIGHT) play_track(current_track + 1);
        if (kDown & KEY_LEFT)  play_track(current_track - 1);
        if (kDown & KEY_DOWN && current_track < track_count - 1) {
            current_track++;
            if (current_track >= scroll_offset + 4) scroll_offset = current_track - 3;
        }
        if (kDown & KEY_UP && current_track > 0) {
            current_track--;
            if (current_track < scroll_offset) scroll_offset = current_track;
        }
        if (kDown & KEY_R) theme_idx = (theme_idx + 1) % 4;
        if (kDown & KEY_L) is_shuffle = !is_shuffle;
        if (kDown & KEY_Y) is_repeat = !is_repeat;
        if (kDown & KEY_X) toggle_wifi_server();

        // 下画面タッチパネル操作
        if (kDown & KEY_TOUCH) {
            // 1. トップバー右側のボタン（WIFI / REFRESH）
            if (touch.py >= 4 && touch.py <= 30) {
                if (touch.px >= 185 && touch.px <= 255) toggle_wifi_server();
                else if (touch.px >= 260 && touch.px <= 314) scan_music_folder();
            }
            // 2. プレイリスト行タッチ（Y: 36〜148、各行28px × 4行）
            else if (touch.py >= 36 && touch.py <= 148 && touch.px >= 8 && touch.px <= 282) {
                int row = (touch.py - 36) / 28;
                int target = scroll_offset + row;
                if (target < track_count) {
                    play_track(target);
                }
            }
            // 3. 右側スクロールボタン（▲ / ▼）
            else if (touch.px >= 286 && touch.px <= 314) {
                if (touch.py >= 36 && touch.py <= 90 && scroll_offset > 0) {
                    scroll_offset--;
                } else if (touch.py >= 94 && touch.py <= 148 && scroll_offset + 4 < track_count) {
                    scroll_offset++;
                }
            }
            // 4. 下画面シークバータッチ（Y: 154〜176、X: 12〜308）
            else if (touch.py >= 154 && touch.py <= 176 && touch.px >= 12 && touch.px <= 308) {
                float ratio = (float)(touch.px - 12) / 296.0f;
                seek_track(ratio);
            }
            // 5. 下部メインコントロールボタン（Y: 182〜232）
            else if (touch.py >= 182 && touch.py <= 232) {
                if (touch.px >= 8 && touch.px < 68) {
                    play_track(current_track - 1);
                } else if (touch.px >= 72 && touch.px < 148) {
                    if (dsp_ready && track_count > 0) {
                        if (!dec_opened) play_track(current_track);
                        else {
                            is_playing = !is_playing;
                            ndspChnSetPaused(0, !is_playing);
                        }
                    }
                } else if (touch.px >= 152 && touch.px < 212) {
                    play_track(current_track + 1);
                } else if (touch.px >= 216 && touch.px < 264) {
                    is_shuffle = !is_shuffle;
                } else if (touch.px >= 268 && touch.px <= 312) {
                    theme_idx = (theme_idx + 1) % 4;
                }
            }
        }

        update_audio();
        poll_wifi_server();

        Theme th = themes[theme_idx];

        // ==========================================
        // 上画面描画（400x240）：ビジュアライザー＆曲詳細
        // ==========================================
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TargetClear(top, th.bg_top);
        C2D_SceneBegin(top);

        // ヘッダーバー
        draw_panel(0, 0, 400, 26, th.card, 0);
        draw_text("AURA PLAYER PRO", 12, 5, 0.50f, th.accent, false, 180);

        char header_right[64];
        snprintf(header_right, sizeof(header_right), "%s  |  %s",
                 is_shuffle ? "SHUFFLE" : (is_repeat ? "REPEAT" : "ORDER"),
                 th.name);
        draw_text(header_right, 200, 6, 0.42f, th.text_sub, false, 190);

        // メインスペクトラムアナライザー枠
        draw_panel(12, 34, 376, 106, th.card, th.accent_dim);

        // 背景グリッド線（デザイン装飾）
        for (int g = 1; g <= 3; g++) {
            float gy = 34.0f + g * 26.5f;
            C2D_DrawRectSolid(14, gy, 0.12f, 372, 1.0f, 0x18FFFFFF);
        }

        // 32バンドスペクトラムバー＋ピークホールド描画
        float bar_area_w = 352.0f;
        float bar_step = bar_area_w / NUM_BARS;
        for (int b = 0; b < NUM_BARS; b++) {
            float h = bar_heights[b];
            if (h < 3.0f) h = 3.0f;
            float bx = 24.0f + b * bar_step;
            float by = 134.0f - h;

            C2D_DrawRectSolid(bx, by, 0.2f, bar_step - 3.0f, h, th.accent);
            // ピークキャップ
            float py = 134.0f - bar_peaks[b] - 3.0f;
            if (py < 38.0f) py = 38.0f;
            C2D_DrawRectSolid(bx, py, 0.25f, bar_step - 3.0f, 2.0f, 0xFFFFFFFF);

            bar_heights[b] *= 0.85f;
            bar_peaks[b] *= 0.94f;
        }

        // 下段インフォメーションカード
        draw_panel(12, 146, 376, 86, th.card_alt, 0);

        if (!dsp_ready) {
            draw_text("エラー: DSPファームウェア未検出", 0, 160, 0.54f, 0xFF4444FF, true, 400);
            draw_text("Luma3DSのRosalinaメニューで「Dump DSP firmware」を実行してください", 18, 188, 0.40f, th.text_main, false, 364);
        } else if (wifi_mode) {
            draw_text("WI-FI DROP SERVER ACTIVE", 0, 152, 0.46f, th.accent, true, 400);
            draw_text(ip_str, 0, 172, 0.68f, 0xFFFFFFFF, true, 400);
            draw_text(wifi_status_msg, 18, 202, 0.42f, th.text_sub, true, 364);
        } else if (track_count > 0) {
            Track *cur = &tracks[current_track];
            draw_text(cur->filename, 22, 153, 0.56f, th.text_main, true, 356);

            // 時間・フォーマット表示
            u32 cur_sec = (cur_sample_rate > 0) ? (u32)(played_pcm_frames / cur_sample_rate) : 0;
            u32 tot_sec = (cur_sample_rate > 0) ? (u32)(total_pcm_frames / cur_sample_rate) : 0;
            char meta[96];
            snprintf(meta, sizeof(meta), "[%s %luHz]   %02lu:%02lu / %02lu:%02lu   (Track %d/%d)",
                     cur->format == FMT_MP3 ? "MP3" : "WAV",
                     cur_sample_rate,
                     cur_sec / 60, cur_sec % 60,
                     tot_sec / 60, tot_sec % 60,
                     current_track + 1, track_count);
            draw_text(meta, 22, 180, 0.42f, th.accent, true, 356);

            // 上画面プログレスバー
            C2D_DrawRectSolid(24, 208, 0.2f, 352, 8, 0x33FFFFFF);
            if (total_pcm_frames > 0) {
                float ratio = (float)played_pcm_frames / (float)total_pcm_frames;
                if (ratio > 1.0f) ratio = 1.0f;
                C2D_DrawRectSolid(24, 208, 0.25f, 352.0f * ratio, 8, th.accent);
            }
        } else {
            draw_text("SDカードの /music/ に音楽ファイルがありません", 0, 160, 0.52f, th.text_main, true, 400);
            draw_text("下画面右上の [WIFI] をタップしてスマホからMP3/WAVを送れます", 18, 188, 0.42f, th.accent, true, 364);
        }

        // ==========================================
        // 下画面描画（320x240）：タッチプレイリスト＆操作パネル
        // ==========================================
        C2D_TargetClear(bot, th.bg_bot);
        C2D_SceneBegin(bot);

        // 上部ツールバー
        draw_panel(0, 0, 320, 32, th.card, 0);
        char list_title[48];
        snprintf(list_title, sizeof(list_title), "PLAYLIST (%d)", track_count);
        draw_text(list_title, 10, 8, 0.46f, th.text_main, false, 160);

        // WIFIボタン & 更新ボタン（タッチ対応）
        draw_panel(185, 4, 70, 24, wifi_mode ? th.accent : th.card_alt, th.accent);
        draw_text(wifi_mode ? "WIFI ON" : "WIFI", 185, 8, 0.42f, wifi_mode ? 0xFF000000 : th.accent, true, 70);

        draw_panel(260, 4, 54, 24, th.card_alt, th.text_sub);
        draw_text("SCAN", 260, 8, 0.42f, th.text_main, true, 54);

        // プレイリスト一覧（4行 × 高さ28px）
        for (int row = 0; row < 4; row++) {
            int idx = scroll_offset + row;
            float ry = 36.0f + row * 28.0f;
            if (idx < track_count) {
                bool sel = (idx == current_track);
                draw_panel(8, ry, 274, 25, sel ? th.accent_dim : th.card, sel ? th.accent : 0);
                if (sel) {
                    C2D_DrawRectSolid(8, ry, 0.25f, 4, 25, th.accent);
                }
                char row_txt[96];
                snprintf(row_txt, sizeof(row_txt), "%02d. %s", idx + 1, tracks[idx].filename);
                draw_text(row_txt, 18, ry + 5, 0.44f, sel ? 0xFFFFFFFF : th.text_sub, false, 256);
            } else {
                draw_panel(8, ry, 274, 25, 0x18FFFFFF, 0);
            }
        }

        // 右側スクロールボタン（▲ / ▼）
        draw_panel(286, 36, 28, 54, th.card_alt, th.accent_dim);
        draw_text("▲", 286, 54, 0.50f, th.text_main, true, 28);

        draw_panel(286, 94, 28, 54, th.card_alt, th.accent_dim);
        draw_text("▼", 286, 112, 0.50f, th.text_main, true, 28);

        // タッチシークバーエリア（Y: 154〜176）
        draw_panel(8, 154, 304, 22, th.card, 0);
        C2D_DrawRectSolid(14, 162, 0.2f, 292, 6, 0x33FFFFFF);
        if (total_pcm_frames > 0) {
            float ratio = (float)played_pcm_frames / (float)total_pcm_frames;
            if (ratio > 1.0f) ratio = 1.0f;
            float fill_w = 292.0f * ratio;
            C2D_DrawRectSolid(14, 162, 0.25f, fill_w, 6, th.accent);
            // つまみ（ノブ）
            C2D_DrawRectSolid(14 + fill_w - 4, 158, 0.3f, 8, 14, 0xFFFFFFFF);
        }

        // 下部タッチコントロールボタン（5ボタン配置）
        // [PREV] [PLAY/PAUSE] [NEXT] [SHUF] [THEME]
        draw_panel(8, 182, 60, 50, th.card_alt, th.accent_dim);
        draw_text("|<<", 8, 198, 0.52f, th.text_main, true, 60);

        draw_panel(72, 182, 76, 50, th.accent, 0);
        draw_text(is_playing ? "PAUSE" : "PLAY", 72, 198, 0.54f, 0xFF000000, true, 76);

        draw_panel(152, 182, 60, 50, th.card_alt, th.accent_dim);
        draw_text(">>|", 152, 198, 0.52f, th.text_main, true, 60);

        draw_panel(216, 182, 48, 50, is_shuffle ? th.accent_dim : th.card, is_shuffle ? th.accent : 0);
        draw_text("SHUF", 216, 199, 0.42f, is_shuffle ? th.accent : th.text_sub, true, 48);

        draw_panel(268, 182, 44, 50, th.card, th.accent_dim);
        draw_text("CLR", 268, 199, 0.42f, th.accent, true, 44);

        C3D_FrameEnd(0);
    }

    close_decoder();
    if (wifi_mode) toggle_wifi_server();
    if (audioBuffer) linearFree(audioBuffer);
    if (dsp_ready) ndspExit();
    if (g_dynamicBuf) C2D_TextBufDelete(g_dynamicBuf);
    if (sys_font) C2D_FontFree(sys_font);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
