// SoundCloud Wii U — native client on top of the Spotify-WiiU shell.
//
// Reuses from spotify-wiiu-main.zip: WUT app lifecycle (main.cpp), SDL2 TV
// window + TTF rendering approach, curl/NSSL network stack, theme layout.
// Replaced: Spotify Connect / SPIRC / dealer / Ogg-Vorbis pipeline with a
// SoundCloud API v2 client (charts + search), an MP3 streaming player
// (minimp3 -> SDL audio queue) and local liked/history persistence on SD.
//
// Config files (SD: /wiiu/apps/soundcloud-wiiu/content/, read-only copies in
// the WUHB content/ for first run):
//   client_id.txt - SoundCloud API client_id
//   proxy.txt     - optional Worker base URL (see proxy/worker.js in the
//                   web client); if set, client_id is managed server-side
//   queries.txt   - search presets, one per line (Y cycles through them)
//   liked.txt / history.txt - maintained by the app itself
#include "client.h"

#include "../../vendor/faad/neaacdec.h"
#define MINIMP3_IMPLEMENTATION
#include "../../vendor/minimp3.h"
#include "../../vendor/cJSON/cJSON.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <SDL2/SDL_system.h>
#include <SDL2/SDL_ttf.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include "../../vendor/stb_image.h"
#include <curl/curl.h>
#include <vpad/input.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <whb/log.h>
#include <whb/proc.h>

// SDL2 Wii U SWKBD setters: present in libSDL2 but not declared in the
// installed headers (no SDL_wiiu.h in portlibs), so declare them here.
extern "C" {
void SDL_WiiUSetSWKBDInitialText(const char *);
void SDL_WiiUSetSWKBDHintText(const char *);
void SDL_WiiUSetSWKBDOKLabel(const char *);
void SDL_WiiUSetSWKBDShowWordSuggestions(SDL_bool);
void SDL_WiiUSetSWKBDHighlightInitialText(SDL_bool);
void SDL_WiiUSetSWKBDLocale(const char *);
int SDL_WiiUSetSWKBDVPAD(const void *); // SDL_bool
}

#include <atomic>
#include <condition_variable>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <sys/stat.h>
#include <queue>
#include <chrono>

namespace SoundCloud {
namespace {

constexpr const char *kApiV2 = "https://api-v2.soundcloud.com";
constexpr size_t kMaxBody = 8 * 1024 * 1024;
constexpr size_t kMaxMp3 = 48 * 1024 * 1024;

struct Track {
    long long id = 0;
    std::string title, artist, artwork, uri, hls_url, prog_url;
    unsigned duration_ms = 0;
    unsigned plays = 0, likes = 0;
};

struct HttpBuf { std::string data; const std::atomic<bool> *abort_flag = nullptr; };
size_t write_cb(char *p, size_t s, size_t n, void *u) {
    auto *b = static_cast<HttpBuf *>(u); size_t len = s * n;
    if (b->data.size() + len > kMaxBody) return 0;
    b->data.append(p, len); return len;
}
struct Mp3Buf { std::vector<uint8_t> data; const std::atomic<bool> *abort_flag = nullptr; };
size_t mp3_write(char *p, size_t s, size_t n, void *u) {
    auto *b = static_cast<Mp3Buf *>(u); size_t len = s * n;
    if (b->data.size() + len > kMaxMp3) return 0;
    b->data.insert(b->data.end(), (uint8_t *)p, (uint8_t *)p + len); return len;
}
int progress_abort(void *u, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto *f = static_cast<const std::atomic<bool> *>(u);
    return (f && f->load()) ? 1 : 0;
}

std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b-1] == ' ' || s[b-1] == '\t' || s[b-1] == '\r' || s[b-1] == '\n')) b--;
    return s.substr(a, b - a);
}
std::string read_file_str(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb"); if (!f) return "";
    std::string out; char buf[4096]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f); return out;
}
std::vector<std::string> read_lines(const std::string &path) {
    std::vector<std::string> out; std::string all = read_file_str(path);
    size_t start = 0;
    while (start <= all.size()) {
        size_t nl = all.find('\n', start);
        std::string line = trim(all.substr(start, nl == std::string::npos ? nl : nl - start));
        if (!line.empty()) out.push_back(line);
        if (nl == std::string::npos) break; start = nl + 1;
    }
    return out;
}
std::string clean_field(std::string s) { // for TSV persistence
    for (auto &c : s) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
}
std::string fmt_dur(unsigned ms) { unsigned s = ms / 1000; char b[24]; snprintf(b, sizeof(b), "%u:%02u", s/60, s%60); return b; }

struct Config {
    std::string client_id, proxy; // proxy: "" or base URL w/o trailing slash
    std::string api_base() const { return proxy.empty() ? kApiV2 : proxy; }
    std::string stream_url(long long id, const std::string &cid) const {
        if (!proxy.empty()) return proxy + "/stream/" + std::to_string(id);
        return std::string(kApiV2) + "/tracks/" + std::to_string(id) + "/stream?client_id=" + cid;
    }
    std::string with_cid(const std::string &path_and_q) const {
        if (!proxy.empty() || client_id.empty()) return path_and_q;
        return path_and_q + (path_and_q.find('?') == std::string::npos ? "?" : "&") + "client_id=" + client_id;
    }
};

bool http_get(const std::string &url, std::string &out, std::string &err,
              const std::atomic<bool> *abort_flag = nullptr, long timeout_s = 25) {
    CURL *c = curl_easy_init(); if (!c) { err = "curl init failed"; return false; }
    HttpBuf body; body.abort_flag = abort_flag;
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "SoundCloud-WiiU/1.0 (WUT)");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeout_s);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
    if (abort_flag) { curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress_abort); curl_easy_setopt(c, CURLOPT_XFERINFODATA, abort_flag); curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L); }
    CURLcode rc = curl_easy_perform(c);
    long status = 0; curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) { err = (abort_flag && abort_flag->load()) ? "cancelled" : ("net" + std::to_string((int)rc) + ":" + curl_easy_strerror(rc)); return false; }
    if (status < 200 || status >= 300) { err = "HTTP " + std::to_string(status) + (status == 401 ? " (bad/expired client_id)" : ""); return false; }
    out = std::move(body.data); return true;
}

// ---------------- cover art (background download, stored on SD) ----------------
struct CoverJob { long long id = 0; std::string url; std::string path; };
static std::mutex cov_mu;
static std::condition_variable cov_cv;
static std::queue<CoverJob> cov_q;
static std::unordered_set<long long> cov_seen;
static bool cov_started = false;
static std::string cover_path_for(const std::string &dir, long long id) { return dir + "/" + std::to_string(id) + ".jpg"; }
static bool cover_file_ok(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb"); if (!f) return false;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fclose(f); return sz > 1024;
}
static void cover_mkdir_for(const std::string &path) {
    // create every ancestor top-down: covers/ fails if content/ is missing,
    // so parents must come first (appdir -> content -> covers).
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        if (path[i] == '/') {
            if (i > 0) { cur = path.substr(0, i); mkdir(cur.c_str(), 0777); }
        }
    }
}
static void cover_worker() {
    std::this_thread::sleep_for(std::chrono::seconds(3)); // let the initial list fetch go first
    while (true) {
        CoverJob j;
        { std::unique_lock<std::mutex> lk(cov_mu); cov_cv.wait(lk, [] { return !cov_q.empty(); }); j = cov_q.front(); cov_q.pop(); }
        if (cover_file_ok(j.path)) continue;
        std::string data, err;
        if (http_get(j.url, data, err, nullptr, 15) && !data.empty()) {
            cover_mkdir_for(j.path);
            std::string tmp = j.path + ".tmp";
            FILE *f = fopen(tmp.c_str(), "wb");
            if (f) {
                fwrite(data.data(), 1, data.size(), f); fclose(f);
                if (rename(tmp.c_str(), j.path.c_str()) == 0) WHBLogPrintf("cover saved id=%lld (%u bytes)", j.id, (unsigned)data.size());
                else { WHBLogPrintf("cover rename fail id=%lld", j.id); remove(tmp.c_str()); }
            } else WHBLogPrintf("cover write fail id=%lld path=%s", j.id, tmp.c_str());
        } else {
            WHBLogPrintf("cover download fail id=%lld url=%s err=%s", j.id, j.url.c_str(), err.c_str());
        }
    }
}
static void queue_cover(const std::string &covers_dir, const Track &t) {
    if (!t.id || t.artwork.empty()) return;
    std::string path = cover_path_for(covers_dir, t.id);
    if (cover_file_ok(path)) return;
    std::lock_guard<std::mutex> lk(cov_mu);
    if (cov_seen.count(t.id)) return;
    cov_seen.insert(t.id);
    cov_q.push(CoverJob{t.id, t.artwork, path});
    if (!cov_started) { cov_started = true; std::thread(cover_worker).detach(); }
    cov_cv.notify_one();
}

Track parse_track(cJSON *it) {
    Track t; if (!it) return t;
    auto *id = cJSON_GetObjectItem(it, "id"); if (cJSON_IsNumber(id)) t.id = (long long)id->valuedouble;
    auto *title = cJSON_GetObjectItem(it, "title"); if (cJSON_IsString(title)) t.title = title->valuestring;
    auto *user = cJSON_GetObjectItem(it, "user");
    auto *uname = user ? cJSON_GetObjectItem(user, "username") : nullptr;
    t.artist = cJSON_IsString(uname) ? uname->valuestring : "Unknown artist";
    auto *dur = cJSON_GetObjectItem(it, "duration"); if (cJSON_IsNumber(dur) && dur->valuedouble > 0) t.duration_ms = (unsigned)dur->valuedouble;
    auto *art = cJSON_GetObjectItem(it, "artwork_url"); if (cJSON_IsString(art) && art->valuestring) t.artwork = art->valuestring;
    auto *uri = cJSON_GetObjectItem(it, "permalink_url"); if (cJSON_IsString(uri)) t.uri = uri->valuestring;
    auto *pc = cJSON_GetObjectItem(it, "playback_count"); if (cJSON_IsNumber(pc)) t.plays = (unsigned)pc->valuedouble;
    auto *lc = cJSON_GetObjectItem(it, "likes_count"); if (cJSON_IsNumber(lc)) t.likes = (unsigned)lc->valuedouble;
    // Modern SoundCloud: media.transcodings carry the playable URLs (HLS/AAC only).
    cJSON *media = cJSON_GetObjectItem(it, "media");
    cJSON *tcs = media ? cJSON_GetObjectItem(media, "transcodings") : nullptr;
    if (cJSON_IsArray(tcs)) {
        for (int i = 0; i < cJSON_GetArraySize(tcs); ++i) {
            cJSON *tc = cJSON_GetArrayItem(tcs, i);
            cJSON *tu = cJSON_GetObjectItem(tc, "url");
            cJSON *fmt = cJSON_GetObjectItem(tc, "format");
            cJSON *proto = fmt ? cJSON_GetObjectItem(fmt, "protocol") : nullptr;
            cJSON *mime = fmt ? cJSON_GetObjectItem(fmt, "mime_type") : nullptr;
            if (!cJSON_IsString(tu) || !tu->valuestring) continue;
            std::string pr = cJSON_IsString(proto) ? proto->valuestring : "";
            std::string mi = cJSON_IsString(mime) ? mime->valuestring : "";
            if (pr == "progressive" && t.prog_url.empty()) t.prog_url = tu->valuestring;
            else if (pr == "hls" && mi.find("mp4") != std::string::npos && t.hls_url.empty()) t.hls_url = tu->valuestring;
        }
    }
    return t;
}

// charts (home) or search query (search). genre used only for charts.
bool fetch_api_list(const Config &cfg, bool charts, const std::string &genre,
                    const std::string &query, int offset, std::vector<Track> &out, std::string &err) {
    std::string eff_q = charts ? genre : query;
    CURL *probe = curl_easy_init(); if (!probe) { err = "curl init"; return false; }
    char *esc = curl_easy_escape(probe, eff_q.c_str(), (int)eff_q.size()); curl_easy_cleanup(probe);
    // /charts/top now returns 404 on api-v2; trending = search with a genre
    // keyword (empty q returns the newest-first default listing, verified live).
    std::string path = "/search/tracks?q=" + std::string(esc ? esc : "") + "&limit=24&offset=" + std::to_string(offset);
    (void)charts;
    if (esc) curl_free(esc);
    std::string body;
    if (!http_get(cfg.api_base() + cfg.with_cid(path), body, err)) return false;
    cJSON *root = cJSON_Parse(body.c_str()); if (!root) { err = "invalid JSON"; return false; }
    cJSON *coll = cJSON_GetObjectItem(root, "collection");
    if (!cJSON_IsArray(coll)) { cJSON_Delete(root); err = "no collection in API response"; return false; }
    for (int i = 0; i < cJSON_GetArraySize(coll) && out.size() < 24; ++i) {
        cJSON *item = cJSON_GetArrayItem(coll, i);
        cJSON *tr = cJSON_GetObjectItem(item, "track"); // charts wrap tracks
        Track t = parse_track(tr ? tr : item);
        if (t.id && !t.title.empty()) out.push_back(std::move(t));
    }
    cJSON_Delete(root);
    if (out.empty()) { err = "nothing found"; return false; }
    return true;
}

// Resolve playable source URL: progressive MP3 transcoding if present,
// else HLS/AAC transcoding (the only format new tracks have), else via proxy
// /hls/:id, else by fetching the track's media block from api-v2.
std::string append_cid(const Config &cfg, std::string url) {
    if (cfg.proxy.empty() && url.find("api-v2.soundcloud.com") != std::string::npos &&
        url.find("client_id=") == std::string::npos && !cfg.client_id.empty())
        url += (url.find('?') == std::string::npos ? "?" : "&") + ("client_id=" + cfg.client_id);
    return url;
}
bool resolve_stream(const Config &cfg, const Track &t, std::string &url_out, std::string &err,
                    const std::atomic<bool> *abort_flag) {
    if (!t.prog_url.empty()) { url_out = append_cid(cfg, t.prog_url); return true; }
    if (!t.hls_url.empty()) { url_out = append_cid(cfg, t.hls_url); return true; }
    if (!cfg.proxy.empty()) { url_out = cfg.proxy + "/hls/" + std::to_string(t.id); return true; }
    std::string body;
    std::string u = cfg.api_base() + "/tracks/" + std::to_string(t.id) + "?client_id=" + cfg.client_id;
    if (http_get(u, body, err, abort_flag, 20)) {
        cJSON *root = cJSON_Parse(body.c_str());
        if (root) {
            Track full = parse_track(root); cJSON_Delete(root);
            if (!full.prog_url.empty()) { url_out = append_cid(cfg, full.prog_url); return true; }
            if (!full.hls_url.empty()) { url_out = append_cid(cfg, full.hls_url); return true; }
        }
    }
    url_out = cfg.stream_url(t.id, cfg.client_id);
    return true;
}

// ---------------- persistent liked/history (TSV on SD) ----------------
void save_tracks_file(const std::string &path, const std::vector<Track> &v) {
    FILE *f = fopen(path.c_str(), "w"); if (!f) return;
    for (auto &t : v) fprintf(f, "%lld\t%s\t%s\t%u\t%s\t%s\t%s\t%s\n", t.id,
        clean_field(t.title).c_str(), clean_field(t.artist).c_str(), t.duration_ms,
        clean_field(t.artwork).c_str(), clean_field(t.uri).c_str(),
        clean_field(t.hls_url).c_str(), clean_field(t.prog_url).c_str());
    fclose(f);
}
std::vector<Track> load_tracks_file(const std::string &path) {
    std::vector<Track> out;
    for (auto &line : read_lines(path)) {
        std::vector<std::string> f; size_t s = 0;
        while (true) { size_t tab = line.find('\t', s); f.push_back(line.substr(s, tab == std::string::npos ? tab : tab - s)); if (tab == std::string::npos) break; s = tab + 1; }
        if (f.size() < 4) continue;
        Track t; t.id = strtoll(f[0].c_str(), nullptr, 10); t.title = f[1]; t.artist = f[2];
        t.duration_ms = (unsigned)strtoul(f[3].c_str(), nullptr, 10);
        if (f.size() > 4) t.artwork = f[4]; if (f.size() > 5) t.uri = f[5];
        if (f.size() > 6) t.hls_url = f[6]; if (f.size() > 7) t.prog_url = f[7];
        if (!t.id) continue;
        bool dup = false; for (auto &x : out) if (x.id == t.id) { dup = true; break; }
        if (!dup) out.push_back(std::move(t));
    }
    return out;
}

// ---------------- MP3 streaming player (minimp3 -> SDL_QueueAudio) ----------------
// True streaming: a curl producer thread feeds a fixed 4 MiB ring buffer,
// the decoder thread starts playing after ~64 KiB buffered. Memory use is
// bounded (ring + one frame copy + PCM frame) regardless of track length —
// the whole MP3 is never downloaded into RAM.
class Player {
public:
    Player() = default; ~Player() { stop_all(); }
    void play_list(const Config &cfg, std::vector<Track> q, int idx) {
        stop_all();
        { std::lock_guard<std::mutex> lk(mu_); queue_ = std::move(q); index_ = idx; }
        start_current(cfg);
    }
    void stop_all() {
        stop_flag_.store(true);
        ring_cv_.notify_all();
        if (dec_th_.joinable()) dec_th_.join();
        std::lock_guard<std::mutex> lk(mu_);
        if (dev_) { SDL_PauseAudioDevice(dev_, 0); SDL_CloseAudioDevice(dev_); dev_ = 0; }
        finished_.store(true);
    }
    void toggle_pause() {
        if (!current_valid()) return;
        bool p = !paused_.load(); paused_.store(p);
        std::lock_guard<std::mutex> lk(mu_);
        if (dev_) SDL_PauseAudioDevice(dev_, p ? 1 : 0);
    }
    bool paused() const { return paused_.load(); }
    bool playing() const { return current_valid() && !finished_.load(); }
    bool ended() const { return current_valid() && finished_.load() && queued_samples() < 4096; }
    void set_volume(float g) { gain_.store(std::max(0.0f, std::min(1.5f, g))); }
    // Audio routing: SDL's Wii U driver mixes every voice to BOTH the TV and
    // the GamePad (DRC). AXSetDeviceVolume lets us mute either device output:
    // 0 = Both, 1 = TV only, 2 = GamePad only. Must be re-applied after every
    // SDL_OpenAudioDevice (the driver AXQuit()s on close, resetting volumes).
    enum AudioMode { AUDIO_BOTH = 0, AUDIO_TV = 1, AUDIO_DRC = 2 };
    int audio_mode() const { return audio_mode_.load(); }
    const char *audio_mode_name() const {
        switch (audio_mode_.load()) { case AUDIO_TV: return "TV"; case AUDIO_DRC: return "GamePad"; default: return "TV+GamePad"; }
    }
    void set_audio_mode(int m) { audio_mode_.store(m < 0 || m > 2 ? AUDIO_BOTH : m); apply_audio_routing(false); }
    void apply_audio_routing(bool log) {
        if (!AXIsInit()) return; // SDL driver inits AX on device open; we re-apply then
        int m = audio_mode_.load();
        uint16_t tv  = (m == AUDIO_DRC) ? 0 : 0x8000; // ufixed 1.15: 0x8000 == 1.0
        uint16_t drc = (m == AUDIO_TV)  ? 0 : 0x8000;
        AXResult r1 = AXSetDeviceVolume(AX_DEVICE_TYPE_TV, 0, tv);
        AXResult r2 = AXSetDeviceVolume(AX_DEVICE_TYPE_DRC, 0, drc);
        AXSetDeviceVolume(AX_DEVICE_TYPE_DRC, 1, drc);
        if (log) WHBLogPrintf("audio routing: mode=%s tvVol=%u drcVol=%u rc=%d/%d", audio_mode_name(), tv, drc, (int)r1, (int)r2);
    }
    float volume() const { return gain_.load(); }
    void next_manual() { advance(true); }
    void prev_manual() {
        std::lock_guard<std::mutex> lk(mu_);
        if (queue_.empty()) return;
        index_ = (index_ - 1 + (int)queue_.size()) % (int)queue_.size();
    }
    void restart_current(const Config &cfg) { start_current(cfg); }
    bool current_valid() const { std::lock_guard<std::mutex> lk(mu_); return index_ >= 0 && index_ < (int)queue_.size(); }
    Track current() { std::lock_guard<std::mutex> lk(mu_); return (index_ >= 0 && index_ < (int)queue_.size()) ? queue_[index_] : Track{}; }
    int index() { std::lock_guard<std::mutex> lk(mu_); return index_; }
    int position_ms() const {
        int f = freq_.load(); if (f <= 0) return 0;
        int pos = decoded_samples_.load() - queued_samples();
        if (pos < 0) pos = 0;
        return (int)((long long)pos * 1000 / f);
    }
    int queued_samples() const {
        std::lock_guard<std::mutex> lk(mu_);
        if (!dev_ || channels_.load() <= 0) return 0;
        return (int)(SDL_GetQueuedAudioSize(dev_) / (2u * (unsigned)channels_.load()));
    }
    bool shuffle() const { return shuffle_.load(); }
    bool repeat() const { return repeat_.load(); }
    void toggle_shuffle() { shuffle_.store(!shuffle_.load()); }
    void toggle_repeat() { repeat_.store(!repeat_.load()); }
    void seek_by_ms(int delta_ms) {
        int target = position_ms() + delta_ms;
        if (target < 0) target = 0;
        seek_target_samples_.store((int)((double)target * freq_.load() / 1000.0));
        if (target < position_ms()) seek_restart_.store(true); // backward: caller restarts stream
        else { // forward: flush queued audio so the new position is heard at once, not after the old tail
            std::lock_guard<std::mutex> lk(mu_);
            if (dev_) SDL_ClearQueuedAudio(dev_);
        }
    }
    void take_seek_restart(const Config &cfg) {
        if (seek_restart_.exchange(false)) start_current(cfg);
    }
    std::string status() const { std::lock_guard<std::mutex> lk(mu_); return status_; }
    bool last_failed() const { return last_failed_.load(); }

private:
    static constexpr size_t RING_SIZE = 4u * 1024 * 1024;
    static constexpr size_t START_BUFFER = 64u * 1024;

    void advance(bool manual) {
        std::lock_guard<std::mutex> lk(mu_);
        if (queue_.empty()) return;
        if (repeat_.load() && !manual) return; // caller restarts same index
        if (shuffle_.load()) index_ = rand() % (int)queue_.size();
        else index_ = (index_ + 1) % (int)queue_.size();
    }
    void set_status(const std::string &s) { std::lock_guard<std::mutex> lk(mu_); status_ = s; }

    void start_current(const Config &cfg) {
        stop_flag_.store(true); ring_cv_.notify_all();
        if (dec_th_.joinable()) dec_th_.join();
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (dev_) { SDL_PauseAudioDevice(dev_, 0); SDL_CloseAudioDevice(dev_); dev_ = 0; }
        }
        Track t = current(); if (!t.id) return;
        { // reset ring buffer (fixed allocation, reused between tracks)
            std::lock_guard<std::mutex> lk(ring_mu_);
            if (ring_.size() != RING_SIZE) ring_.assign(RING_SIZE, 0);
            r_head_ = r_tail_ = 0; r_avail_ = 0; dl_eof_ = false; asc_.clear(); asc_ready_ = false;
            diag_reset();
        }
        stop_flag_.store(false); finished_.store(false); paused_.store(false);
        decoded_samples_.store(0); freq_.store(0); channels_.store(0); last_failed_.store(false);
        downloaded_.store(0);
        int skip = seek_target_samples_.exchange(0);
        set_status("Resolving stream…");
        dec_th_ = std::thread([this, cfg, t, skip]() { decode_thread(cfg, t, skip); });
    }

    // ---- ring buffer (producer = curl thread, consumer = decoder thread) ----
    bool ring_push(const uint8_t *data, size_t len) {
        std::unique_lock<std::mutex> lk(ring_mu_);
        size_t done = 0;
        while (done < len) {
            if (stop_flag_.load()) return false;
            if (r_avail_ == RING_SIZE) { ring_cv_.wait(lk); continue; }
            size_t contig = std::min(RING_SIZE - r_tail_, std::min(len - done, RING_SIZE - r_avail_));
            memcpy(&ring_[r_tail_], data + done, contig);
            r_tail_ = (r_tail_ + contig) % RING_SIZE;
            r_avail_ += contig; done += contig;
            ring_cv_.notify_all();
        }
        return true;
    }
    // Copy up to `want` bytes into tmp without consuming. Returns 0 on EOF+empty/stop.
    size_t ring_peek(std::vector<uint8_t> &tmp, size_t want) {
        std::unique_lock<std::mutex> lk(ring_mu_);
        ring_cv_.wait(lk, [&]() { return r_avail_ > 0 || dl_eof_ || stop_flag_.load(); });
        if (r_avail_ == 0) return 0;
        size_t n = std::min(want, r_avail_);
        if (tmp.size() < n) tmp.resize(n);
        size_t first = std::min(n, RING_SIZE - r_head_);
        memcpy(tmp.data(), &ring_[r_head_], first);
        if (n > first) memcpy(tmp.data() + first, &ring_[0], n - first);
        return n;
    }
    void ring_consume(size_t n) {
        { std::lock_guard<std::mutex> lk(ring_mu_);
          r_head_ = (r_head_ + n) % RING_SIZE; r_avail_ -= n; }
        ring_cv_.notify_all();
    }
    size_t ring_available() { std::lock_guard<std::mutex> lk(ring_mu_); return r_avail_; }
    void ring_wait_start_buffer() {
        std::unique_lock<std::mutex> lk(ring_mu_);
        ring_cv_.wait(lk, [&]() { return r_avail_ >= START_BUFFER || dl_eof_ || stop_flag_.load(); });
    }
    static size_t curl_write_stream(char *p, size_t s, size_t n, void *u) {
        auto *pl = static_cast<Player *>(u);
        size_t len = s * n;
        pl->downloaded_.fetch_add((int)len);
        return pl->ring_push((const uint8_t *)p, len) ? len : 0;
    }
    void producer_thread(const std::string &url) {
        CURL *c = curl_easy_init();
        long status = 0;
        if (c) {
            curl_easy_setopt(c, CURLOPT_URL, url.c_str());
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, &Player::curl_write_stream);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, this);
            curl_easy_setopt(c, CURLOPT_USERAGENT, "SoundCloud-WiiU/1.0 (WUT)");
            curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
            curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 12L);
            curl_easy_setopt(c, CURLOPT_TIMEOUT, 0L); // streaming: no total timeout
            curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1024L); curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, 20L); // abort stalled stream
            curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
            curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progress_abort);
            curl_easy_setopt(c, CURLOPT_XFERINFODATA, &stop_flag_);
            curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
            curl_easy_perform(c);
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
            curl_easy_cleanup(c);
        }
        http_status_.store((int)status);
        { std::lock_guard<std::mutex> lk(ring_mu_); dl_eof_ = true; }
        ring_cv_.notify_all();
    }

    // ---- HLS (fMP4 + AAC) support: SoundCloud retired progressive MP3 ----
    // Producer: entry URL -> JSON {url: playlist} -> init.mp4 (AudioSpecificConfig)
    //           -> segments dataNNN.m4s, demuxed into raw AAC frames framed by
    //           a 4-byte LE length prefix in the same bounded ring buffer.
    // Decoder: FAAD2 turns frames into PCM for SDL_QueueAudio.
    struct AscInfo { std::vector<uint8_t> asc; int samplerate = 44100; int channels = 2; };

    static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
    static uint16_t be16(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
    // Find a box by fourcc in [begin,end). Returns payload offset via off/size.
    static bool find_box(const uint8_t *d, size_t begin, size_t end, const char *type4, size_t &off, size_t &size) {
        size_t p = begin;
        while (p + 8 <= end) {
            uint32_t sz = be32(d + p);
            uint64_t hdr = 8;
            if (sz == 1) { if (p + 16 > end) break; sz = (uint32_t)(((uint64_t)be32(d+p+8) << 32) | be32(d+p+12)); hdr = 16; }
            else if (sz == 0) sz = (uint32_t)(end - p);
            if (sz < hdr || p + sz > end + 8) break;
            if (memcmp(d + p + 4, type4, 4) == 0) { off = p + (size_t)hdr; size = sz - (size_t)hdr; return true; }
            p += sz;
        }
        return false;
    }
    static bool extract_asc(const std::string &init, AscInfo &info) {
        const uint8_t *d = (const uint8_t *)init.data(); size_t n = init.size();
        size_t moov_o, moov_s, trak_o, trak_s, mdia_o, mdia_s, minf_o, minf_s, stbl_o, stbl_s, stsd_o, stsd_s;
        if (!find_box(d, 0, n, "moov", moov_o, moov_s)) return false;
        if (!find_box(d, moov_o, moov_o + moov_s, "trak", trak_o, trak_s)) return false;
        if (!find_box(d, trak_o, trak_o + trak_s, "mdia", mdia_o, mdia_s)) return false;
        if (!find_box(d, mdia_o, mdia_o + mdia_s, "minf", minf_o, minf_s)) return false;
        if (!find_box(d, minf_o, minf_o + minf_s, "stbl", stbl_o, stbl_s)) return false;
        if (!find_box(d, stbl_o, stbl_o + stbl_s, "stsd", stsd_o, stsd_s)) return false;
        if (stsd_s < 16) return false;
        size_t mp4a_o, mp4a_s;
        if (!find_box(d, stsd_o + 8, stsd_o + stsd_s, "mp4a", mp4a_o, mp4a_s)) return false;
        if (mp4a_s > 24) {
            info.channels = be16(d + mp4a_o + 16);
            uint32_t sr = be32(d + mp4a_o + 24); if (sr) info.samplerate = (int)(sr >> 16);
        }
        if (info.channels <= 0 || info.channels > 2) info.channels = 2;
        // Fallback AudioSpecificConfig for AAC LC built from samplerate/channels.
        // SoundCloud always transcodes to AAC LC, so this is reliable if the
        // esds descriptor layout ever differs.
        auto fallback_asc = [&]() {
            static const int rates[] = {96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
            int idx = 4;
            for (int i = 0; i < (int)(sizeof(rates)/sizeof(rates[0])); ++i) if (rates[i] == info.samplerate) { idx = i; break; }
            info.asc = {(uint8_t)((2 << 3) | (idx >> 1)), (uint8_t)(((idx & 1) << 7) | (info.channels << 3))};
            return true;
        };
        size_t esds_o, esds_s;
        if (!find_box(d, mp4a_o + 28, mp4a_o + mp4a_s, "esds", esds_o, esds_s)) return fallback_asc();
        auto read_len = [&](size_t &pp, size_t limit) -> int {
            int len = 0, bytes = 0;
            while (pp < limit && bytes < 4) { uint8_t b = d[pp++]; bytes++; len = (len << 7) | (b & 0x7f); if (!(b & 0x80)) break; }
            return len;
        };
        size_t pp = esds_o + 4, lim = esds_o + esds_s;
        // ES_Descriptor (tag 0x03): ES_ID(2) + flags(1) [+ optional fields], then DecoderConfigDescriptor (0x04).
        if (pp >= lim || d[pp++] != 0x03) return fallback_asc();
        read_len(pp, lim);
        if (pp + 3 > lim) return fallback_asc();
        pp += 2; uint8_t esflags = d[pp++];
        if (esflags & 0x80) { if (pp + 2 > lim) return fallback_asc(); pp += 2; }              // streamDependenceFlag
        if (esflags & 0x40) { if (pp >= lim) return fallback_asc(); int ul = d[pp++]; if (pp + (size_t)ul > lim) return fallback_asc(); pp += (size_t)ul; } // URL flag
        if (esflags & 0x20) { if (pp + 2 > lim) return fallback_asc(); pp += 2; }              // OCRstreamFlag
        if (pp >= lim || d[pp++] != 0x04) return fallback_asc();
        int l4 = read_len(pp, lim); size_t dlim = std::min(lim, pp + (size_t)l4);
        pp += 13; // decoderConfig: objectType, streamType, bufferSizeDB(3), maxBitrate(4), avgBitrate(4)
        if (pp >= dlim || d[pp++] != 0x05) return fallback_asc();
        int l5 = read_len(pp, lim);
        if (l5 <= 0 || pp + (size_t)l5 > lim) return fallback_asc();
        info.asc.assign(d + pp, d + pp + l5);
        return !info.asc.empty() ? true : fallback_asc();
    }
    // Sample sizes + mdat payload offset for one media segment.
    static bool segment_samples(const std::string &seg, std::vector<uint32_t> &sizes, size_t &data_off) {
        const uint8_t *d = (const uint8_t *)seg.data(); size_t n = seg.size(), off, sz;
        size_t moof_o, moof_s, traf_o, traf_s;
        if (!find_box(d, 0, n, "moof", moof_o, moof_s)) return false;
        size_t moof_start = moof_o - 8;
        if (!find_box(d, moof_o, moof_o + moof_s, "traf", traf_o, traf_s)) return false;
        uint32_t default_size = 0;
        size_t tfhd_o, tfhd_s;
        if (find_box(d, traf_o, traf_o + traf_s, "tfhd", tfhd_o, tfhd_s) && tfhd_s >= 8) {
            uint32_t flags = be32(d + tfhd_o) & 0xffffff;
            size_t p = tfhd_o + 8; // version/flags + track_id
            if (flags & 0x000001) p += 8;
            if (flags & 0x000002) p += 4;
            if (flags & 0x000008) p += 4;
            if (flags & 0x000010) { if (p + 4 <= tfhd_o + tfhd_s) default_size = be32(d + p); p += 4; }
        }
        size_t trun_o, trun_s;
        if (!find_box(d, traf_o, traf_o + traf_s, "trun", trun_o, trun_s) || trun_s < 12) return false;
        uint32_t flags = be32(d + trun_o) & 0xffffff;
        uint32_t count = be32(d + trun_o + 4);
        size_t p = trun_o + 8;
        int32_t data_offset = 0;
        if (flags & 0x000001) { data_offset = (int32_t)be32(d + p); p += 4; }
        if (flags & 0x000004) p += 4;
        sizes.clear();
        for (uint32_t i = 0; i < count; ++i) {
            if (flags & 0x000100) p += 4;                 // duration
            uint32_t ssz = default_size;
            if (flags & 0x000200) { ssz = be32(d + p); p += 4; } // size
            if (flags & 0x000400) p += 4;                 // flags
            if (flags & 0x000800) p += 4;                 // cto
            sizes.push_back(ssz);
        }
        size_t mdat_o, mdat_s;
        if (!find_box(d, 0, n, "mdat", mdat_o, mdat_s)) return false;
        data_off = data_offset != 0 ? (size_t)((long long)moof_start + data_offset) : mdat_o;
        return data_off < n && !sizes.empty();
    }
    bool ring_read_exact(uint8_t *dst, size_t want) {
        size_t got = 0;
        std::vector<uint8_t> tmp;
        while (got < want) {
            size_t chunk = ring_peek(tmp, want - got);
            if (chunk == 0) return false;
            memcpy(dst + got, tmp.data(), chunk);
            ring_consume(chunk); got += chunk;
        }
        return true;
    }
    bool http_get_bin(const std::string &url, std::string &out, int cap_mb) {
        std::string err;
        // http_get caps body at kMaxBody (8 MiB) — segments are ~200 KiB.
        // One retry: Wii U TLS/DNS occasionally drops the first connection.
        (void)cap_mb;
        if (http_get(url, out, err, &stop_flag_, 30)) return true;
        std::string first = err;
        if (!stop_flag_.load()) {
            SDL_Delay(300);
            if (http_get(url, out, err, &stop_flag_, 30)) return true;
        }
        bin_err_ = first + " | retry: " + err;
        WHBLogPrintf("HLS http fail (%.80s...): %s", url.c_str(), bin_err_.c_str());
        return false;
    }
    void hls_producer(const std::string &entry_url, int skip_samples) {
        auto finish = [&]() { { std::lock_guard<std::mutex> lk(ring_mu_); dl_eof_ = true; } ring_cv_.notify_all(); };
        std::string playlist;
        {
            std::string body;
            WHBLogPrintf("HLS entry fetch: %.110s", entry_url.c_str());
            if (!http_get_bin(entry_url, body, 8)) { bin_err_ = "entry: " + bin_err_; finish(); return; }
            if (body.compare(0, 7, "#EXTM3U") == 0) playlist = body;
            else {
                cJSON *root = cJSON_Parse(body.c_str());
                cJSON *u = root ? cJSON_GetObjectItem(root, "url") : nullptr;
                if (cJSON_IsString(u) && u->valuestring) playlist = u->valuestring;
                if (root) cJSON_Delete(root);
                if (playlist.empty()) { finish(); return; }
                std::string pl;
                if (!http_get_bin(playlist, pl, 8)) { bin_err_ = "playlist: " + bin_err_; finish(); return; }
                playlist = pl;
            }
        }
        std::string init_url; std::vector<std::string> segs; std::vector<double> seg_durs;
        {
            size_t start = 0; double pending_dur = 0;
            while (start <= playlist.size()) {
                size_t nl = playlist.find('\n', start);
                std::string line = trim(playlist.substr(start, nl == std::string::npos ? nl : nl - start));
                if (line.rfind("#EXT-X-MAP:", 0) == 0) {
                    size_t a = line.find('"'), b = line.rfind('"');
                    if (a != std::string::npos && b > a) init_url = line.substr(a + 1, b - a - 1);
                } else if (line.rfind("#EXTINF:", 0) == 0) {
                    pending_dur = atof(line.c_str() + 8);
                } else if (!line.empty() && line[0] != '#') { segs.push_back(line); seg_durs.push_back(pending_dur); pending_dur = 0; }
                if (nl == std::string::npos) break; start = nl + 1;
            }
        }
        // Backward seek / restart at offset: skip downloading segments before the target.
        double seek_start_sec = 0;
        if (skip_samples > 0 && seg_durs.size() == segs.size() && !segs.empty()) {
            double target_sec = skip_samples / 44100.0;
            double acc = 0; size_t idx = 0;
            while (idx < segs.size() && acc + seg_durs[idx] < target_sec) { acc += seg_durs[idx]; idx++; }
            if (idx > 0) {
                seek_start_sec = acc;
                hls_start_offset_.store((int)(acc * 44100.0)); // refined with the real sample rate after init below
                segs.erase(segs.begin(), segs.begin() + idx);
                seg_durs.erase(seg_durs.begin(), seg_durs.begin() + idx);
                WHBLogPrintf("HLS seek: start at segment %zu (%.1fs of %.1fs target)", idx, acc, target_sec);
            }
        }
        if (segs.empty()) { bin_err_ = "playlist has no segments"; WHBLogPrintf("HLS: %s (playlist %zu bytes)", bin_err_.c_str(), playlist.size()); finish(); return; }
        WHBLogPrintf("HLS playlist ok: %zu segments, init=%s", segs.size(), init_url.empty() ? "none" : "yes");
        if (!init_url.empty() && !stop_flag_.load()) {
            std::string init;
            if (http_get_bin(init_url, init, 8)) {
                init_http_ok_ = true;
                AscInfo info;
                WHBLogPrintf("HLS init.mp4 ok: %zu bytes, extract_asc=%d", init.size(), extract_asc(init, info) ? 1 : 0);
                if (extract_asc(init, info)) { asc_ok_ = true;
                    std::lock_guard<std::mutex> lk(ring_mu_);
                    if (seek_start_sec > 0) hls_start_offset_.store((int)(seek_start_sec * info.samplerate));
                    asc_ = std::move(info.asc); asc_sr_ = info.samplerate; asc_ch_ = info.channels; asc_ready_ = true;
                }
            }
            ring_cv_.notify_all();
        }
        set_status("Streaming HLS…");
        for (auto &surl : segs) {
            if (stop_flag_.load()) break;
            std::string seg;
            if (!http_get_bin(surl, seg, 8)) { seg_fail_++; continue; }
            std::vector<uint32_t> sizes; size_t data_off = 0;
            if (!segment_samples(seg, sizes, data_off)) { seg_parse_fail_++; if (seg_parse_fail_ <= 2) WHBLogPrintf("HLS segment parse fail: %zu bytes", seg.size()); continue; }
            seg_ok_++;
            size_t pos = data_off;
            for (uint32_t ssz : sizes) {
                if (stop_flag_.load() || ssz == 0 || pos + ssz > seg.size()) break;
                uint8_t hdr[4] = {(uint8_t)(ssz & 0xff), (uint8_t)((ssz >> 8) & 0xff),
                                  (uint8_t)((ssz >> 16) & 0xff), (uint8_t)((ssz >> 24) & 0xff)};
                if (!ring_push(hdr, 4)) break;
                std::vector<uint8_t> frame((const uint8_t *)seg.data() + pos,
                                           (const uint8_t *)seg.data() + pos + ssz);
                if (!ring_push(frame.data(), frame.size())) break;
                pos += ssz;
            }
        }
        finish();
    }
    void hls_decode_thread(Track t, int skip_samples, const std::string &entry_url) {
        (void)t;
        std::thread prod([this, entry_url, skip_samples]() { hls_producer(entry_url, skip_samples); });
        { std::unique_lock<std::mutex> lk(ring_mu_);
          ring_cv_.wait(lk, [&]() { return asc_ready_ || dl_eof_ || stop_flag_.load(); }); }
        bool failed = true;
        if (!stop_flag_.load() && asc_ready_) {
            NeAACDecHandle dec = NeAACDecOpen();
            if (dec) {
                std::vector<uint8_t> asc; int asr = 44100, ach = 2;
                { std::lock_guard<std::mutex> lk(ring_mu_); asc = asc_; asr = asc_sr_; ach = asc_ch_; }
                unsigned long sr_ul = (unsigned long)asr; unsigned char ch_uc = (unsigned char)ach;
                char rc = NeAACDecInit2(dec, asc.data(), (unsigned long)asc.size(), &sr_ul, &ch_uc);
                WHBLogPrintf("FAAD init: asc=%zuB sr=%d ch=%d -> rc=%d sr=%lu ch=%u", asc.size(), asr, ach, (int)rc, sr_ul, (unsigned)ch_uc);
                if (rc >= 0) {
                    set_status("Playing (streaming)");
                    int decoded = hls_start_offset_.load(); decoded_samples_.store(decoded); bool dev_open = false;
                    std::vector<uint8_t> frame;
                    while (!stop_flag_.load()) {
                        if (seek_restart_.load()) break;
                        uint8_t hdr[4];
                        if (!ring_read_exact(hdr, 4)) break;
                        uint32_t flen = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) | ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
                        if (flen == 0 || flen > 64 * 1024) break;
                        frame.resize(flen);
                        if (!ring_read_exact(frame.data(), flen)) break;
                        NeAACDecFrameInfo fi{}; static int16_t pcm_out[8192]; // single decoder thread only
                        void *out = pcm_out;
                        out = NeAACDecDecode2(dec, &fi, frame.data(), (unsigned long)frame.size(), &out, sizeof(pcm_out));
                        frames_total_++;
                        if (!out || fi.error || fi.samples == 0 || fi.channels == 0) {
                            if (faad_first_err_.load() < 0) faad_first_err_.store(fi.error);
                            if (frames_total_ <= 3) { const char *em = fi.error ? NeAACDecGetErrorMessage(fi.error) : "-"; WHBLogPrintf("FAAD frame %d: err=%d (%s) samples=%lu ch=%d consumed=%lu len=%u", frames_total_.load(), (int)fi.error, em ? em : "?", fi.samples, (int)fi.channels, fi.bytesconsumed, (unsigned)frame.size()); }
                            continue;
                        }
                        frames_ok_++;
                        if (frames_ok_ == 1) WHBLogPrintf("FAAD first ok frame: samples=%lu ch=%d sr=%lu", fi.samples, (int)fi.channels, fi.samplerate);
                        int total = (int)fi.samples, ch = fi.channels, per_ch = total / ch;
                        if (!dev_open) {
                            SDL_AudioSpec want{}; want.freq = (int)fi.samplerate; want.format = AUDIO_S16SYS;
                            want.channels = (uint8_t)ch; want.samples = 1024; want.callback = nullptr;
                            SDL_AudioSpec got{};
                            SDL_AudioDeviceID d = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
                            if (!d) { WHBLogPrintf("SDL_OpenAudioDevice failed: %s", SDL_GetError()); set_status(std::string("Audio device: ") + SDL_GetError()); break; }
                            WHBLogPrintf("SDL audio opened: want %dHz ch%d fmt%x -> got %dHz ch%d fmt%x samples=%d", want.freq, (int)want.channels, want.format, got.freq, (int)got.channels, got.format, got.samples);
                            dev_opened_ = true;
                            apply_audio_routing(true);
                            { std::lock_guard<std::mutex> lk(mu_); dev_ = d; }
                            freq_.store(got.freq); channels_.store(got.channels);
                            SDL_PauseAudioDevice(d, paused_.load() ? 1 : 0);
                            dev_open = true;
                        }
                        failed = false;
                        int skip_to = std::max(skip_samples, seek_target_samples_.load());
                        if (decoded < skip_to) { decoded += per_ch; decoded_samples_.store(decoded); continue; }
                        float g = gain_.load(); int16_t *pcm16 = (int16_t *)out;
                        if (g != 1.0f) { // in-place on our own pcm_out buffer: no allocation
                            for (int i = 0; i < total; ++i) { float v = pcm16[i] * g; if (v > 32767) v = 32767; if (v < -32768) v = -32768; pcm16[i] = (int16_t)v; }
                        }
                        { std::lock_guard<std::mutex> lk(mu_); if (dev_) { int qr = SDL_QueueAudio(dev_, pcm16, (Uint32)(total * sizeof(int16_t))); if (qr == 0) queued_bytes_ += total * 2; else if (frames_ok_.load() < 3) WHBLogPrintf("SDL_QueueAudio rc=%d err=%s", qr, SDL_GetError()); } }
                        decoded += per_ch; decoded_samples_.store(decoded);
                        while (!stop_flag_.load() && !paused_.load()) {
                            Uint32 q; { std::lock_guard<std::mutex> lk(mu_); q = dev_ ? SDL_GetQueuedAudioSize(dev_) : 0; }
                            if (q < 64u * 1024u) break;
                            SDL_Delay(5);
                        }
                    }
                } else set_status("AAC decoder init failed");
                NeAACDecClose(dec);
            }
        }
        bool user_stop = stop_flag_.load();
        last_failed_.store(failed);
        stop_flag_.store(true); ring_cv_.notify_all();
        if (prod.joinable()) prod.join();
        WHBLogPrintf("HLS done: asc_ready=%d init_http=%d seg ok=%d fail=%d parsefail=%d frames ok=%d/%d faad_first_err=%d queued=%dB dev=%d bin_err=%s",
            asc_ready_ ? 1 : 0, init_http_ok_ ? 1 : 0, seg_ok_.load(), seg_fail_.load(), seg_parse_fail_.load(),
            frames_ok_.load(), frames_total_.load(), faad_first_err_.load(), queued_bytes_.load(), dev_opened_ ? 1 : 0, bin_err_.c_str());
        if (failed && !user_stop) {
            char buf[256];
            snprintf(buf, sizeof(buf), "No audio: asc=%d init=%d seg=%d/%d+%d faad=%d/%d err%d q%d %s",
                asc_ready_ ? 1 : 0, init_http_ok_ ? 1 : 0, seg_ok_.load(), seg_fail_.load(), seg_parse_fail_.load(),
                frames_ok_.load(), frames_total_.load(), faad_first_err_.load(), queued_bytes_.load(),
                bin_err_.empty() ? "" : bin_err_.c_str());
            set_status(buf);
        }
        finished_.store(true);
    }

    void decode_thread(const Config &cfg, Track t, int skip_samples) {
        std::string url, err;
        if (!resolve_stream(cfg, t, url, err, &stop_flag_) || url.empty()) {
            set_status("Stream resolve failed: " + err); last_failed_.store(true); finished_.store(true); return;
        }
        if (url.find("/stream/hls") != std::string::npos || url.find("/hls/") != std::string::npos) {
            hls_decode_thread(t, skip_samples, url); return;
        }
        if (url.find(".m3u8") != std::string::npos) {
            set_status("This track is HLS-only (no MP3 stream) — pick another track");
            finished_.store(true); return;
        }
        std::thread prod([this, url]() { producer_thread(url); });
        set_status("Buffering…");
        ring_wait_start_buffer();
        if (stop_flag_.load()) { prod.join(); return; }
        { // HLS playlist slipped through as a "stream"? detect and bail out.
            std::vector<uint8_t> head;
            size_t hn = ring_peek(head, 7);
            if (hn >= 7 && memcmp(head.data(), "#EXTM3U", 7) == 0) {
                set_status("HLS-only stream — pick another track");
                stop_flag_.store(true); ring_cv_.notify_all(); prod.join(); finished_.store(true); return;
            }
        }
        set_status("Playing (streaming)");
        mp3dec_t dec; mp3dec_init(&dec);
        std::vector<uint8_t> tmp; tmp.reserve(64 * 1024);
        std::vector<mp3d_sample_t> pcm(MINIMP3_MAX_SAMPLES_PER_FRAME * 2);
        bool dev_open = false; int decoded = 0; bool played_any = false;
        while (!stop_flag_.load()) {
            if (seek_restart_.load()) break;
            // Keep the temp copy small and bounded: one peek at a time.
            size_t avail = ring_available();
            if (avail == 0) {
                std::vector<uint8_t> peek; // blocks until data/EOF/stop
                if (ring_peek(peek, 4096) == 0) break;
                continue;
            }
            size_t n = ring_peek(tmp, std::min<size_t>(avail, 64 * 1024));
            if (n == 0) break;
            mp3dec_frame_info_t info{};
            int samples = mp3dec_decode_frame(&dec, tmp.data(), (int)n, pcm.data(), &info);
            int consumed = info.frame_offset + (samples > 0 ? info.frame_bytes : 0);
            if (consumed <= 0) consumed = 1;
            if (consumed > (int)n) consumed = (int)n;
            ring_consume((size_t)consumed);
            if (samples <= 0) continue;
            int ch = info.channels > 0 ? info.channels : 2;
            if (!dev_open) {
                SDL_AudioSpec want{}; want.freq = info.hz > 0 ? info.hz : 44100; want.format = AUDIO_S16SYS;
                want.channels = (uint8_t)ch; want.samples = 1024; want.callback = nullptr;
                SDL_AudioSpec got{};
                SDL_AudioDeviceID d = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
                if (!d) { set_status(std::string("Audio device: ") + SDL_GetError()); break; }
                apply_audio_routing(true);
                { std::lock_guard<std::mutex> lk(mu_); dev_ = d; }
                freq_.store(got.freq); channels_.store(got.channels);
                SDL_PauseAudioDevice(d, paused_.load() ? 1 : 0);
                dev_open = true;
            }
            played_any = true;
            int skip_to = std::max(skip_samples, seek_target_samples_.load());
            if (decoded < skip_to) { decoded += samples; decoded_samples_.store(decoded); continue; }
            float g = gain_.load();
            if (g != 1.0f) for (int i = 0; i < samples * ch; ++i) { float v = pcm[i] * g; if (v > 32767) v = 32767; if (v < -32768) v = -32768; pcm[i] = (mp3d_sample_t)v; }
            { std::lock_guard<std::mutex> lk(mu_); if (dev_) SDL_QueueAudio(dev_, pcm.data(), (Uint32)(samples * ch * sizeof(mp3d_sample_t))); }
            decoded += samples; decoded_samples_.store(decoded);
            while (!stop_flag_.load() && !paused_.load()) { // throttle to <=64 KiB queued (low output latency)
                Uint32 q; { std::lock_guard<std::mutex> lk(mu_); q = dev_ ? SDL_GetQueuedAudioSize(dev_) : 0; }
                if (q < 64u * 1024u) break;
                SDL_Delay(5);
            }
        }
        last_failed_.store(!played_any && !stop_flag_.load());
        if (!played_any && !stop_flag_.load()) {
            long hs = http_status_.load();
            set_status(hs == 401 ? "Stream rejected (401): set client_id/proxy"
                                 : "No audio decoded (HTTP " + std::to_string(hs) + ")");
        } else if (!stop_flag_.load()) {
            set_status("Finished");
        }
        stop_flag_.store(true); ring_cv_.notify_all(); // wake producer if blocked on full ring
        if (prod.joinable()) prod.join();
        finished_.store(true);
    }

    mutable std::mutex mu_;
    std::vector<Track> queue_;
    int index_ = -1;
    std::string status_;
    SDL_AudioDeviceID dev_ = 0;
    std::thread dec_th_;
    // ring buffer state
    std::mutex ring_mu_; std::condition_variable ring_cv_;
    std::vector<uint8_t> ring_; size_t r_head_ = 0, r_tail_ = 0, r_avail_ = 0; bool dl_eof_ = false;
    std::atomic<bool> stop_flag_{false}, paused_{false}, finished_{true}, shuffle_{false}, repeat_{false}, seek_restart_{false};
    std::atomic<int> decoded_samples_{0}, seek_target_samples_{0}, freq_{0}, channels_{0}, downloaded_{0}, http_status_{0};
    std::atomic<bool> last_failed_{false};
    std::vector<uint8_t> asc_; int asc_sr_ = 44100, asc_ch_ = 2; bool asc_ready_ = false; // guarded by ring_mu_
    // HLS diagnostics (written by producer/decoder threads, read after join)
    std::string bin_err_;            // last http_get_bin error, includes stage prefix
    std::atomic<int> seg_ok_{0}, seg_fail_{0}, seg_parse_fail_{0};
    std::atomic<int> frames_total_{0}, frames_ok_{0}, queued_bytes_{0};
    std::atomic<int> faad_first_err_{-1};
    std::atomic<int> hls_start_offset_{0}; // absolute sample offset of the first downloaded segment (backward seek)
    bool init_http_ok_ = false, asc_ok_ = false, dev_opened_ = false;
    void diag_reset() { bin_err_.clear(); // called from start_current with ring_mu_ held seg_ok_=0; seg_fail_=0; seg_parse_fail_=0;
        frames_total_=0; frames_ok_=0; queued_bytes_=0; faad_first_err_=-1; hls_start_offset_=0; init_http_ok_=false; asc_ok_=false; dev_opened_=false; }
    std::atomic<float> gain_{0.8f};
    std::atomic<int> audio_mode_{AUDIO_BOTH};
};


// ---------------- text rendering helpers (cached textures) ----------------
// Re-rasterizing every string every frame (surface + texture upload per call)
// is by far the biggest CPU cost on Wii U, so rendered text is cached by
// (font, color, string) and simply blitted with RenderCopy afterwards.
struct TextTex { SDL_Texture *tx = nullptr; int w = 0, h = 0; };
static std::unordered_map<std::string, TextTex> g_text_cache;
static void clear_text_cache() {
    for (auto &kv : g_text_cache) if (kv.second.tx) SDL_DestroyTexture(kv.second.tx);
    g_text_cache.clear();
}
static const TextTex *get_text_tex(SDL_Renderer *r, TTF_Font *f, const std::string &s, SDL_Color col) {
    if (!f || s.empty()) return nullptr;
    std::string key;
    key.reserve(s.size() + 24);
    key.append((const char *)&f, sizeof(f));
    key.push_back((char)col.r); key.push_back((char)col.g); key.push_back((char)col.b); key.push_back((char)col.a);
    key += s;
    auto it = g_text_cache.find(key);
    if (it != g_text_cache.end()) return &it->second;
    if (g_text_cache.size() >= 800) clear_text_cache(); // bound memory; rare in practice
    SDL_Surface *sf = TTF_RenderUTF8_Blended(f, s.c_str(), col); if (!sf) return nullptr;
    SDL_Texture *tx = SDL_CreateTextureFromSurface(r, sf);
    TextTex tt{tx, sf->w, sf->h};
    SDL_FreeSurface(sf);
    if (!tx) return nullptr;
    auto res = g_text_cache.emplace(std::move(key), tt);
    return &res.first->second;
}
void draw_text(SDL_Renderer *r, TTF_Font *f, const std::string &s, int x, int y, SDL_Color col) {
    const TextTex *tt = get_text_tex(r, f, s, col); if (!tt) return;
    SDL_Rect d{x, y, tt->w, tt->h}; SDL_RenderCopy(r, tt->tx, nullptr, &d);
}
void draw_text_centered(SDL_Renderer *r, TTF_Font *f, const std::string &s, int cx, int cy, int cw, int chh, SDL_Color col) {
    const TextTex *tt = get_text_tex(r, f, s, col); if (!tt) return;
    SDL_Rect d{cx + (cw - tt->w) / 2, cy + (chh - tt->h) / 2, tt->w, tt->h}; SDL_RenderCopy(r, tt->tx, nullptr, &d);
}
// ---------------- cover textures (from SD files, lazy + throttled) ----------------
static std::unordered_map<long long, SDL_Texture*> g_cover_cache;
static std::unordered_map<long long, Uint32> g_cover_checked;
static void clear_cover_cache() {
    for (auto &kv : g_cover_cache) if (kv.second) SDL_DestroyTexture(kv.second);
    g_cover_cache.clear(); g_cover_checked.clear();
}
static SDL_Texture *get_cover_tex(SDL_Renderer *r, const std::string &covers_dir, const Track &t) {
    if (!t.id) return nullptr;
    auto it = g_cover_cache.find(t.id);
    if (it != g_cover_cache.end() && it->second) return it->second;
    Uint32 now = SDL_GetTicks();
    auto cit = g_cover_checked.find(t.id);
    if (cit != g_cover_checked.end() && now - cit->second < 2000) return nullptr;
    g_cover_checked[t.id] = now;
    std::string path = cover_path_for(covers_dir, t.id);
    if (!cover_file_ok(path)) { g_cover_cache[t.id] = nullptr; return nullptr; }
    if (g_cover_cache.size() >= 150) clear_cover_cache();
    int w = 0, h = 0, n = 0;
    unsigned char *px = stbi_load(path.c_str(), &w, &h, &n, 4);
    if (!px || w <= 0 || h <= 0) { WHBLogPrintf("cover decode fail id=%lld path=%s reason=%s", t.id, path.c_str(), stbi_failure_reason() ? stbi_failure_reason() : "?"); if (px) stbi_image_free(px); g_cover_cache[t.id] = nullptr; return nullptr; }
    SDL_Texture *tx = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (tx) SDL_UpdateTexture(tx, nullptr, px, w * 4);
    stbi_image_free(px);
    g_cover_cache[t.id] = tx;
    return tx;
}
static void draw_cover(SDL_Renderer *r, const std::string &covers_dir, const Track &t, int x, int y, int sz) {
    SDL_SetRenderDrawColor(r, 32, 32, 36, 255); SDL_Rect ph{x, y, sz, sz}; SDL_RenderFillRect(r, &ph);
    SDL_Texture *tx = get_cover_tex(r, covers_dir, t);
    if (tx) { SDL_Rect d{x, y, sz, sz}; SDL_RenderCopy(r, tx, nullptr, &d); }
}

std::string clip(std::string s, size_t n) { if (s.size() > n && n > 3) s = s.substr(0, n - 3) + "..."; return s; }

} // namespace

int run_client(const char *sd_root) {
    std::string appdir = std::string(sd_root ? sd_root : "/vol/external01") + "/wiiu/apps/soundcloud-wiiu";
    std::string content_sd = appdir + "/content";
    auto pick = [&](const char *name) -> std::string { // SD copy wins over bundled
        std::string sd = content_sd + "/" + name; FILE *f = fopen(sd.c_str(), "rb");
        if (f) { fclose(f); return sd; }
        return std::string("/vol/content/") + name;
    };
    Config cfg;
    cfg.client_id = trim(read_file_str(pick("client_id.txt")));
    { std::string p = trim(read_file_str(pick("proxy.txt"))); while (!p.empty() && p.back() == '/') p.pop_back(); cfg.proxy = p; }
    std::vector<std::string> queries = read_lines(pick("queries.txt"));
    if (queries.empty()) queries = read_lines(pick("search.txt"));
    if (queries.empty()) queries = {"lofi", "Daft Punk", "electronic"};

    std::string covers_dir = content_sd + "/covers";
    mkdir(appdir.c_str(), 0777);
    mkdir(content_sd.c_str(), 0777);
    mkdir(covers_dir.c_str(), 0777);
    std::vector<Track> liked = load_tracks_file(content_sd + "/liked.txt");
    std::vector<Track> history = load_tracks_file(content_sd + "/history.txt");
    for (auto &t : liked) queue_cover(covers_dir, t);
    for (auto &t : history) queue_cover(covers_dir, t);
    auto save_liked = [&]() { save_tracks_file(content_sd + "/liked.txt", liked); };
    auto save_history = [&]() { if (history.size() > 60) history.resize(60); save_tracks_file(content_sd + "/history.txt", history); };
    auto push_history = [&](const Track &t) {
        history.erase(std::remove_if(history.begin(), history.end(), [&](const Track &x){ return x.id == t.id; }), history.end());
        history.insert(history.begin(), t); save_history(); queue_cover(covers_dir, t);
    };
    auto toggle_like = [&](const Track &t) -> bool {
        auto it = std::remove_if(liked.begin(), liked.end(), [&](const Track &x){ return x.id == t.id; });
        bool was = it != liked.end(); liked.erase(it, liked.end());
        if (!was) { liked.insert(liked.begin(), t); queue_cover(covers_dir, t); }
        save_liked(); return !was;
    };
    auto is_liked = [&](long long id) { for (auto &t : liked) if (t.id == id) return true; return false; };

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_AUDIO) < 0) { WHBLogPrintf("SDL_Init: %s", SDL_GetError()); return -1; }
    if (TTF_Init() < 0) { SDL_Quit(); return -1; }
    SDL_Window *win = SDL_CreateWindow("SoundU", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720, SDL_WINDOW_SHOWN);
    SDL_Renderer *ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : nullptr;
    if (win && !ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    std::string font_path = pick("font.ttf");
    TTF_Font *f_title = TTF_OpenFont(font_path.c_str(), 42);
    TTF_Font *f_big = TTF_OpenFont(font_path.c_str(), 26);
    TTF_Font *f_norm = TTF_OpenFont(font_path.c_str(), 22);
    TTF_Font *f_small = TTF_OpenFont(font_path.c_str(), 18);
    if (!win || !ren || !f_title || !f_norm) { WHBLogPrintf("SDL/font setup failed"); SDL_Quit(); return -1; }

    // Tabs: 0=Home(charts) 1=Search 2=Liked 3=History
    enum Tab { TAB_HOME, TAB_SEARCH, TAB_LIKED, TAB_HISTORY };
    Tab tab = TAB_HOME;
    const char *genres[] = {"", "electronic", "hip-hop", "rock", "ambient"};
    const char *genre_names[] = {"All", "Electronic", "Hip-Hop", "Rock", "Ambient"};
    int genre_idx = 0, query_idx = 0;
    // Own on-screen keyboard (Wii U SWKBD is not available to WUT homebrew).
    bool kb_open = false, kb_ru = false;
    bool kb_sys = false, kb_sys_seen = false; // system SWKBD active / was seen shown
    Uint32 kb_open_ticks = 0; bool kb_feed_logged = false; Uint32 kb_hidden_ticks = 0;
    std::string kb_text, custom_query;
    int kb_row = 0, kb_col = 0;
    auto open_keyboard = [&]() {
        kb_text = custom_query.empty() ? queries[query_idx] : custom_query;
        SDL_WiiUSetSWKBDInitialText(kb_text.c_str());
        SDL_WiiUSetSWKBDHintText("Search SoundCloud");
        SDL_WiiUSetSWKBDOKLabel("OK");
        SDL_WiiUSetSWKBDShowWordSuggestions(SDL_FALSE);
        SDL_WiiUSetSWKBDHighlightInitialText(SDL_TRUE);
        SDL_WiiUSetSWKBDLocale(kb_ru ? "ru_RU" : nullptr); // nullptr = system language/region
        SDL_StartTextInput();
        // NOTE: SDL_IsTextInputShown() right after StartTextInput is NOT
        // reliable - the SWKBD only becomes Visible on the next Calc()
        // (inside SDL_PumpEvents), so checking/stopping here would kill the
        // system keyboard while it still appears on the GamePad. Assume it
        // will show; the loop falls back to the own overlay keyboard only
        // if it never appears within ~3s.
        kb_sys = true; kb_sys_seen = false; kb_feed_logged = false; kb_hidden_ticks = 0;
        kb_open_ticks = SDL_GetTicks();
        kb_open = true; kb_row = 0; kb_col = 0;
        WHBLogPrintf("keyboard open: requested system SWKBD");
    };
    auto kb_split = [](const std::string &row) {
        std::vector<std::string> cells; size_t i = 0;
        while (i < row.size()) { size_t n = 1; unsigned char c = (unsigned char)row[i];
            if ((c & 0xe0) == 0xc0) n = 2; else if ((c & 0xf0) == 0xe0) n = 3; else if ((c & 0xf8) == 0xf0) n = 4;
            cells.push_back(row.substr(i, n)); i += n; }
        return cells;
    };
    auto kb_rows = [&]() {
        std::vector<std::vector<std::string>> rows;
        const char *en[] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm"};
        const char *ru[] = {"1234567890", "йцукенгшщз", "фывапролджэ", "ячсмитьбю"};
        for (auto *r : (kb_ru ? ru : en)) rows.push_back(kb_split(r));
        rows.push_back({"SPACE", "DEL", "CLR", kb_ru ? "EN" : "RU", "OK", "CANCEL"});
        return rows;
    };

    std::vector<Track> list;
    bool list_has_more = false; // last page was full (24) -> a "Load more" row is offered
    std::string err_status;
    bool fetch_ok = false;
    std::atomic<bool> loading{false};
    bool was_loading = false;
    std::thread fetch_th;
    auto start_fetch = [&](bool charts, bool append = false) {
        if (fetch_th.joinable()) fetch_th.join();
        loading.store(true);
        Config c = cfg; std::string g = genres[genre_idx]; std::string q = custom_query.empty() ? queries[query_idx] : custom_query;
        int off = append ? (int)list.size() : 0;
        fetch_th = std::thread([&, c, charts, g, q, append, off]() {
            std::vector<Track> out; std::string err;
            bool ok = fetch_api_list(c, charts, g, q, off, out, err);
            size_t page = out.size();
            // Single fetch at a time: this thread is the only writer while
            // loading==true; the UI thread reads only after it clears.
            if (append) {
                if (ok) { // failure keeps the existing list and the Load-more row (retryable)
                    for (auto &t : out) {
                        bool dup = false; for (auto &x : list) if (x.id == t.id) { dup = true; break; }
                        if (!dup) list.push_back(std::move(t));
                    }
                    list_has_more = page >= 24;
                }
            } else {
                list = out;
                list_has_more = ok && page >= 24;
            }
            err_status = ok ? "OK" : err; fetch_ok = ok; loading.store(false);
        });
    };
    start_fetch(true);

    Player player;
    { int m = atoi(trim(read_file_str(content_sd + "/audio_mode.txt")).c_str()); player.set_audio_mode(m); }
    auto save_audio_mode = [&]() {
        FILE *f = fopen((content_sd + "/audio_mode.txt").c_str(), "w");
        if (f) { fprintf(f, "%d\n", player.audio_mode()); fclose(f); }
    };
    int selected = 0, scroll = 0;
    bool running = true;
    VPADStatus pad{}; VPADReadError pad_err{};
    long long last_track_id = -1;

    auto show_load_more = [&]() -> bool {
        return (tab == TAB_HOME || tab == TAB_SEARCH) && list_has_more && !list.empty();
    };
    auto current_list = [&]() -> const std::vector<Track> & {
        if (tab == TAB_LIKED) return liked;
        if (tab == TAB_HISTORY) return history;
        return list;
    };

    while (running && WHBProcIsRunning()) {
        Uint32 frame_start = SDL_GetTicks();
        VPADRead(VPAD_CHAN_0, &pad, 1, &pad_err);
        bool kb_vpad_visible = false; // SDL_WiiUSetSWKBDVPAD returns true only while the SWKBD is actually visible
        if (kb_open && kb_sys && pad_err == VPAD_READ_SUCCESS) {
            // SWKBD gets no input unless we hand it the VPAD state every
            // frame (SDL docs: required when app calls VPADRead itself).
            VPADTouchData cal{}; VPADGetTPCalibratedPoint(VPAD_CHAN_0, &cal, &pad.tpNormal); pad.tpNormal = cal;
            int consumed = SDL_WiiUSetSWKBDVPAD(&pad);
            kb_vpad_visible = consumed != 0;
            if (consumed && !kb_feed_logged) { kb_feed_logged = true; WHBLogPrintf("SWKBD receiving VPAD input"); }
        }
        SDL_Event ev; while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            if (ev.type == SDL_SYSWMEVENT && ev.syswm.msg && ev.syswm.msg->subsystem == SDL_SYSWM_WIIU &&
                ev.syswm.msg->msg.wiiu.event == 3 /* SDL_WIIU_SYSWM_SWKBD_CANCEL_EVENT (enum guarded by __WIIU__, not defined in this build) */ && kb_open && kb_sys) {
                kb_open = false; kb_sys = false; kb_sys_seen = false; kb_hidden_ticks = 0;
                SDL_StopTextInput();
                WHBLogPrintf("SWKBD cancel event");
            }
            if (ev.type == SDL_TEXTINPUT && kb_open && kb_sys) {
                kb_text = ev.text.text ? ev.text.text : "";
                custom_query = kb_text; kb_open = false; kb_sys = false; kb_sys_seen = false;
                SDL_StopTextInput();
                tab = TAB_SEARCH; selected = 0; start_fetch(false);
                WHBLogPrintf("SWKBD ok: \"%s\"", custom_query.c_str());
            }
        }
        if (kb_open && kb_sys) {
            // Debounced disappearance check only as a safety net: state can
            // flicker while the keyboard animates in/out, so a single
            // "not shown" frame must never close an open keyboard.
            if (kb_vpad_visible || SDL_IsTextInputShown()) {
                // Visible per the VPAD feed (authoritative) or per SDL.
                // Only the VPAD signal counts as "seen" for the watchdog below.
                if (kb_vpad_visible && !kb_sys_seen) { kb_sys_seen = true; WHBLogPrintf("SWKBD visible"); }
                if (kb_vpad_visible) kb_hidden_ticks = 0;
                else if (kb_sys_seen) {
                    // Was visible via VPAD feed, now the feed says it is not:
                    // the keyboard UI is gone (closed/cancelled by user).
                    if (!kb_hidden_ticks) kb_hidden_ticks = SDL_GetTicks();
                    else if (SDL_GetTicks() - kb_hidden_ticks > 800) {
                        kb_open = false; kb_sys = false; kb_sys_seen = false; kb_hidden_ticks = 0;
                        SDL_StopTextInput();
                        WHBLogPrintf("SWKBD closed (vpad feed gone >0.8s)");
                    }
                }
            } else if (kb_sys_seen) {
                if (!kb_hidden_ticks) kb_hidden_ticks = SDL_GetTicks();
                else if (SDL_GetTicks() - kb_hidden_ticks > 800) { // gone for a bit -> cancelled
                    kb_open = false; kb_sys = false; kb_sys_seen = false; kb_hidden_ticks = 0;
                    SDL_StopTextInput();
                    WHBLogPrintf("SWKBD closed (gone >0.8s, no cancel event)");
                }
            } else if (!kb_feed_logged && SDL_GetTicks() - kb_open_ticks > 5000) {
                // Never became visible and never accepted input -> own overlay.
                // (If input was accepted at least once, trust the system kb.)
                kb_sys = false;
                SDL_StopTextInput();
                WHBLogPrintf("SWKBD did not appear, falling back to own keyboard");
            }
        }
        if (pad_err == VPAD_READ_SUCCESS && kb_open && !kb_sys) {
            auto rows = kb_rows(); int nrows = (int)rows.size();
            if (kb_row >= nrows) kb_row = nrows - 1;
            if (kb_col >= (int)rows[kb_row].size()) kb_col = (int)rows[kb_row].size() - 1;
            if (pad.trigger & VPAD_BUTTON_B) kb_open = false;
            if (pad.trigger & VPAD_BUTTON_DOWN) { kb_row = std::min(kb_row + 1, nrows - 1); kb_col = std::min(kb_col, (int)rows[kb_row].size() - 1); }
            if (pad.trigger & VPAD_BUTTON_UP) { kb_row = std::max(kb_row - 1, 0); kb_col = std::min(kb_col, (int)rows[kb_row].size() - 1); }
            if (pad.trigger & VPAD_BUTTON_RIGHT) kb_col = std::min(kb_col + 1, (int)rows[kb_row].size() - 1);
            if (pad.trigger & VPAD_BUTTON_LEFT) kb_col = std::max(kb_col - 1, 0);
            if (pad.trigger & VPAD_BUTTON_A) {
                std::string cell = rows[kb_row][kb_col];
                if (kb_row == nrows - 1) {
                    if (cell == "SPACE") kb_text += " ";
                    else if (cell == "DEL") { while (!kb_text.empty() && ((unsigned char)kb_text.back() & 0xc0) == 0x80) kb_text.pop_back(); if (!kb_text.empty()) kb_text.pop_back(); }
                    else if (cell == "CLR") kb_text.clear();
                    else if (cell == "RU" || cell == "EN") { kb_ru = !kb_ru; kb_col = 0; }
                    else if (cell == "OK") { custom_query = kb_text; kb_open = false; tab = TAB_SEARCH; selected = 0; start_fetch(false); }
                    else if (cell == "CANCEL") kb_open = false;
                } else if (kb_text.size() < 48) kb_text += cell;
            }
            if (pad.trigger & VPAD_BUTTON_X) kb_open = false;
        } else if (pad_err == VPAD_READ_SUCCESS && !kb_open) {
            auto cur = current_list();
            if (pad.trigger & VPAD_BUTTON_B) running = false;
            if (pad.trigger & VPAD_BUTTON_DOWN) { int mx = cur.empty() ? 0 : (show_load_more() ? (int)cur.size() : (int)cur.size() - 1); selected = std::min(selected + 1, mx); }
            if (pad.trigger & VPAD_BUTTON_UP) selected = std::max(selected - 1, 0);
            if (pad.trigger & VPAD_BUTTON_L) { tab = tab == TAB_HOME ? TAB_HISTORY : (Tab)((int)tab - 1); selected = 0; scroll = 0; if (tab == TAB_HOME || tab == TAB_SEARCH) start_fetch(tab == TAB_HOME); }
            if (pad.trigger & VPAD_BUTTON_R) { tab = tab == TAB_HISTORY ? TAB_HOME : (Tab)((int)tab + 1); selected = 0; scroll = 0; if (tab == TAB_HOME || tab == TAB_SEARCH) start_fetch(tab == TAB_HOME); }
            if (pad.trigger & VPAD_BUTTON_Y) {
                if (tab == TAB_HOME) { genre_idx = (genre_idx + 1) % 5; start_fetch(true); }
                else if (tab == TAB_SEARCH) { open_keyboard(); }
                else if (!cur.empty() && selected < (int)cur.size()) toggle_like(cur[selected]);
                selected = 0;
            }
            if (pad.trigger & VPAD_BUTTON_X) {
                if (player.current_valid()) player.toggle_pause();
                else player.toggle_shuffle();
            }
            if ((pad.trigger & VPAD_BUTTON_A) && show_load_more() && selected == (int)cur.size() && !loading.load()) {
                start_fetch(tab == TAB_HOME, true); // append next page, keep selection/list
            } else if ((pad.trigger & VPAD_BUTTON_A) && !cur.empty() && selected < (int)cur.size()) {
                Track t = cur[selected];
                if (player.current().id == t.id && player.playing()) player.toggle_pause();
                else { player.play_list(cfg, cur, selected); push_history(t); }
            }
            if (pad.trigger & VPAD_BUTTON_ZR) { player.next_manual(); player.restart_current(cfg); auto ct = player.current(); if (ct.id) push_history(ct); }
            if (pad.trigger & VPAD_BUTTON_ZL) { if (player.position_ms() > 3000) player.seek_by_ms(-999999); else { player.prev_manual(); player.restart_current(cfg); auto ct = player.current(); if (ct.id) push_history(ct); } }
            if (pad.trigger & VPAD_BUTTON_RIGHT) player.seek_by_ms(+10000);
            if (pad.trigger & VPAD_BUTTON_LEFT) player.seek_by_ms(-10000);
            if (pad.trigger & VPAD_BUTTON_PLUS) player.set_volume(player.volume() + 0.1f);
            if (pad.trigger & VPAD_BUTTON_MINUS) player.set_volume(std::max(0.0f, player.volume() - 0.1f));
            if (pad.trigger & VPAD_BUTTON_STICK_L) {
                player.set_audio_mode((player.audio_mode() + 1) % 3);
                save_audio_mode();
                WHBLogPrintf("audio mode -> %s", player.audio_mode_name());
            }
            if (pad.trigger & VPAD_BUTTON_STICK_R) {
                if (tab == TAB_SEARCH) { open_keyboard(); }
                else player.toggle_repeat();
            }
        }

        // player housekeeping
        Track now = player.current();
        if (now.id && now.id != last_track_id) { last_track_id = now.id; push_history(now); }
        if (player.ended() && player.current_valid() && !player.last_failed()) {
            if (player.repeat()) { player.restart_current(cfg); }
            else { player.next_manual(); player.restart_current(cfg); auto ct = player.current(); if (ct.id) push_history(ct); }
        }
        player.take_seek_restart(cfg);
        if (!loading && fetch_th.joinable()) fetch_th.join();
        if (was_loading && !loading.load()) {
            for (auto &t : list) queue_cover(covers_dir, t); // seen-set dedups already-queued/applied ones
        }
        was_loading = loading.load();

        // ---------- render ----------
        SDL_SetRenderDrawColor(ren, 17, 17, 18, 255); SDL_RenderClear(ren);
        SDL_SetRenderDrawColor(ren, 255, 85, 0, 255);
        SDL_Rect accent{0, 0, 1280, 8}; SDL_RenderFillRect(ren, &accent);
        draw_text(ren, f_title, "SoundU", 48, 26, {255,255,255,255});
        draw_text(ren, f_small, cfg.proxy.empty() ? (cfg.client_id.empty() ? "Wii U  ·  no client_id (set content/client_id.txt)" : "Wii U  ·  API v2") : "Wii U  ·  proxy", 48, 78, {255,140,75,255});
        const char *tab_names[] = {"Home", "Search", "Liked", "History"};
        for (int i = 0; i < 4; ++i) {
            SDL_Color col = (i == (int)tab) ? SDL_Color{255,255,255,255} : SDL_Color{150,150,155,255};
            draw_text(ren, f_big, tab_names[i], 580 + i * 170, 36, col);
            if (i == (int)tab) { SDL_SetRenderDrawColor(ren, 255, 85, 0, 255); SDL_Rect u{580 + i*170, 74, 120, 4}; SDL_RenderFillRect(ren, &u); }
        }

        std::string sub;
        if (tab == TAB_HOME) sub = std::string("Charts · ") + genre_names[genre_idx] + "   (Y: next genre)";
        else if (tab == TAB_SEARCH) sub = "Search: \"" + (custom_query.empty() ? queries[query_idx] : custom_query) + "\"   (Y / R-stick: keyboard)";
        else if (tab == TAB_LIKED) sub = "Liked   (Y on a track: unlike)";
        else sub = "History   (Y on a track: like/unlike)";
        draw_text(ren, f_norm, sub, 48, 108, {200,200,205,255});
        std::string st = loading ? "Loading…" : (fetch_ok ? (cfg.client_id.empty() && cfg.proxy.empty() ? "No client_id configured" : "Ready") : err_status);
        if (!player.status().empty() && player.current_valid()) st = player.status();
        draw_text(ren, f_small, st, 48, 140, loading ? SDL_Color{255,190,90,255} : SDL_Color{150,220,160,255});

        Track np = player.current();
        long long now_playing_id = np.id;
        auto cur = current_list();
        bool load_row = show_load_more(); // virtual last row: "＋ Load more"
        int total_rows = (int)cur.size() + (load_row ? 1 : 0);
        if (selected >= total_rows) selected = std::max(0, total_rows - 1);
        const int row_h = 34, top_y = 182, visible = 12;
        if (selected < scroll) scroll = selected;
        if (selected >= scroll + visible) scroll = selected - visible + 1;
        for (int vi = 0; vi < visible && scroll + vi < total_rows; ++vi) {
            int i = scroll + vi; int y = top_y + vi * row_h;
            if (load_row && i == (int)cur.size()) { // Load-more row
                bool is_sel = i == selected;
                if (is_sel) { SDL_SetRenderDrawColor(ren, 62, 36, 24, 255); SDL_Rect hi{40, y - 4, 1200, row_h}; SDL_RenderFillRect(ren, &hi); }
                draw_text(ren, f_norm, loading.load() ? "+ Loading more…" : "+ Load more (A)", 86, y, {255,140,75,255});
                continue;
            }
            const Track &t = cur[i];
            bool is_sel = i == selected, is_now = now_playing_id == t.id && t.id != 0;
            if (is_sel) { SDL_SetRenderDrawColor(ren, 62, 36, 24, 255); SDL_Rect hi{40, y - 4, 1200, row_h}; SDL_RenderFillRect(ren, &hi); }
            std::string num = std::to_string(i + 1) + ".";
            draw_cover(ren, covers_dir, t, 46, y - 3, 30);
            draw_text(ren, f_norm, num, 86, y, {255,140,75,255});
            draw_text(ren, f_norm, clip((is_now ? "♪ " : "") + t.title, 48), 140, y, {245,245,245,255});
            draw_text(ren, f_small, clip(t.artist, 34), 760, y + 3, {175,175,175,255});
            draw_text(ren, f_small, fmt_dur(t.duration_ms), 1090, y + 3, {255,140,75,255});
            draw_text(ren, f_small, is_liked(t.id) ? "♥" : "", 1175, y + 3, {255,85,0,255});
        }
        if (cur.empty() && !loading) draw_text(ren, f_norm, tab == TAB_LIKED ? "No liked tracks yet — press Y on a track to like it." : tab == TAB_HISTORY ? "No history yet — play a track and it appears here." : "No results. Check client_id.txt / network (see README).", 48, top_y + 10, {170,170,175,255});

        // now-playing bar (player menu)
        SDL_SetRenderDrawColor(ren, 10, 10, 11, 255); SDL_Rect bar{0, 604, 1280, 116}; SDL_RenderFillRect(ren, &bar);
        SDL_SetRenderDrawColor(ren, 255, 85, 0, 255); SDL_Rect bline{0, 604, 1280, 3}; SDL_RenderFillRect(ren, &bline);
        SDL_SetRenderDrawColor(ren, 255, 85, 0, 255); SDL_Rect cbox{20, 616, 92, 92}; SDL_RenderDrawRect(ren, &cbox);
        if (np.id) {
            draw_cover(ren, covers_dir, np, 24, 620, 84);
            draw_text(ren, f_big, clip(np.title, 52), 132, 618, {255,255,255,255});
            draw_text(ren, f_norm, clip(np.artist, 42), 132, 648, {190,190,195,255});
            int pos = player.position_ms(), dur = np.duration_ms ? (int)np.duration_ms : pos;
            std::string flags = std::string(player.paused() ? "❚❚ paused" : (player.playing() ? "▶ playing" : "… buffering")) +
                (player.shuffle() ? "  ⇄ shuffle" : "") + (player.repeat() ? "  ↻ repeat" : "") +
                (is_liked(np.id) ? "  ♥ liked" : "") +
                "  vol " + std::to_string((int)(player.volume() * 100)) + "%  out: " + player.audio_mode_name();
            draw_text(ren, f_small, flags, 132, 678, {255,140,75,255});
            draw_text(ren, f_small, fmt_dur(pos) + " / " + fmt_dur(dur), 1050, 622, {200,200,205,255});
            const int px = 132, pw = 880, py = 700;
            SDL_SetRenderDrawColor(ren, 60, 60, 64, 255); SDL_Rect bg{px, py, pw, 8}; SDL_RenderFillRect(ren, &bg);
            if (dur > 0) {
                int fillw = (int)(pw * (double)pos / (double)dur);
                SDL_SetRenderDrawColor(ren, 255, 85, 0, 255); SDL_Rect fg{px, py, fillw, 8}; SDL_RenderFillRect(ren, &fg);
                SDL_Rect knob{px + fillw - 5, py - 3, 10, 14}; SDL_RenderFillRect(ren, &knob);
            }
        } else {
            SDL_SetRenderDrawColor(ren, 32, 32, 36, 255); SDL_Rect ph{24, 620, 84, 84}; SDL_RenderFillRect(ren, &ph);
            draw_text(ren, f_norm, "Nothing playing — choose a track and press A", 132, 648, {170,170,175,255});
        }
        draw_text(ren, f_small, "↑↓ select  A play/pause  X pause/shuffle  Y genre/keyboard/like  L/R tabs  ←→ seek10s  ZL/ZR prev/next  +/− vol  R-stick repeat  L-stick audio out  B exit", 48, 588, {140,140,145,255});
        if (kb_open && !kb_sys) {
            SDL_SetRenderDrawColor(ren, 12, 12, 14, 255); SDL_Rect ov{90, 120, 1100, 470}; SDL_RenderFillRect(ren, &ov);
            SDL_SetRenderDrawColor(ren, 255, 85, 0, 255); SDL_Rect oline{90, 120, 1100, 4}; SDL_RenderFillRect(ren, &oline);
            draw_text(ren, f_big, "Search SoundCloud", 130, 145, {255,255,255,255});
            SDL_SetRenderDrawColor(ren, 30, 30, 33, 255); SDL_Rect field{130, 195, 1020, 44}; SDL_RenderFillRect(ren, &field);
            draw_text(ren, f_norm, clip(kb_text + "_", 40), 145, 205, {255,255,255,255});
            auto rows = kb_rows();
            for (int r = 0; r < (int)rows.size(); ++r) {
                int cols = (int)rows[r].size();
                int x0 = r == (int)rows.size() - 1 ? 130 : 130 + (10 - cols) * 51;
                int cw = r == (int)rows.size() - 1 ? 165 : 92;
                for (int c = 0; c < cols; ++c) {
                    int cx = x0 + c * (cw + 10), cy = 260 + r * 58;
                    bool sel = (r == kb_row && c == kb_col);
                    SDL_SetRenderDrawColor(ren, sel ? 255 : 45, sel ? 85 : 45, sel ? 0 : 50, 255);
                    SDL_Rect cell{cx, cy, cw, 48}; SDL_RenderFillRect(ren, &cell);
draw_text_centered(ren, f_norm, rows[r][c], cx, cy, cw, 48, {245,245,245,255});
                }
            }
            draw_text(ren, f_small, "D-Pad: move   A: type/OK   B/X: cancel", 130, 555, {170,170,175,255});
        }
        SDL_RenderPresent(ren);
        // Pace to ~60 Hz by elapsed time (VSYNC + a fixed Delay(16) on top
        // would double-pace and add input latency).
        Uint32 elapsed = SDL_GetTicks() - frame_start;
        if (elapsed < 16) SDL_Delay(16 - elapsed);
    }

    player.stop_all();
    if (fetch_th.joinable()) fetch_th.join();
    clear_cover_cache();
    clear_text_cache();
    TTF_CloseFont(f_small); TTF_CloseFont(f_norm); TTF_CloseFont(f_big); TTF_CloseFont(f_title);
    SDL_DestroyRenderer(ren); SDL_DestroyWindow(win);
    TTF_Quit(); SDL_Quit();
    return 0;
}

} // namespace SoundCloud
