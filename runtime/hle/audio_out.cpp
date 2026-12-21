// audio_out.cpp (T23): Tonausgabe über WASAPI (geteilter Modus, ereignisgesteuert, ~10 ms Puffer), waveOut nur als Ersatz.
// Jede Ausgabe des Spiels (sceAudio-Kanäle, Output2, Vaudio) landet als 16-Bit-Stereo in einer eigenen Warteschlange;
// ein eigener Host-Thread mischt alle Warteschlangen und gibt sie mit 44,1 kHz aus (Windows wandelt bei Bedarf in das
// Format des Geräts). Den Takt für das Spiel gibt weiterhin audio_pace() in devices_placeholder.cpp nach der PC-Uhr vor
// (dieselbe Uhr wie VBlanks und Noten). Damit sich zwischen PC-Uhr und Soundkarten-Uhr nichts aufstaut, hält
// level_control() jede Warteschlange klein: geringer Überschuss wird unhörbar abgebaut (1 Sample von 400 auslassen,
// 0,25 %), großer Überschuss (z.B. nach einem Hänger) sofort verworfen.
#include <windows.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <thread>

#include "../src/rt.h"
#include "audio_out.h"

using namespace rt;

namespace {

const int SLOTS = 11;                       // 8 sceAudio-Kanäle, Output2, Vaudio, Reserve
const int RATE = 44100;
const size_t MAX_QUEUE = RATE / 5;          // Notbremse: höchstens 0,2 s je Warteschlange
const size_t TARGET_MIN = RATE * 6 / 1000;  // Ziel: kleinster Füllstand je Halbsekunde ~6 ms (Puffer gegen Aussetzer)
const size_t HARD_EXCESS = RATE * 40 / 1000;// mehr als 40 ms Überschuss: sofort verwerfen
std::mutex g_lock;
std::deque<int16_t> g_q[SLOTS];             // L, R abwechselnd
std::atomic<bool> g_started{false};
std::thread g_thread;
std::atomic<int> g_dev_ms{0};               // Ton im Gerätepuffer (ms), für audio_queued_ms
std::atomic<bool> g_default_changed{false};  // Windows hat das Standard-Wiedergabegerät gewechselt

// Meldet Wechsel des Standardgeräts (z.B. Monitor aus Standby zurück, Headset eingesteckt, Wechsel in Windows)
class DeviceWatch : public IMMNotificationClient {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** p) override {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) { *p = this; return S_OK; }
        *p = nullptr; return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole) g_default_changed = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
} g_watch;

std::atomic<bool> g_frozen{false};
int16_t g_hist[2048 * 2];          // zuletzt ausgegebene Frames (Ringpuffer)
int g_hist_pos = 0, g_loop_pos = 0;
const int LOOP = 1470;             // ~33 ms Schleife beim Einfrieren

struct SlotCtl { size_t min_level = SIZE_MAX; size_t drop = 0; int skip_count = 0; };
SlotCtl g_ctl[SLOTS];
uint64_t g_ctl_frames = 0;

// Alle halbe Sekunde (in Ausgabe-Frames gezählt): je Warteschlange den kleinsten Füllstand ansehen.
void level_control() {
    for (int s = 0; s < SLOTS; s++) {
        SlotCtl& c = g_ctl[s];
        auto& q = g_q[s];
        if (c.min_level != SIZE_MAX && c.min_level > TARGET_MIN) {
            const size_t excess = c.min_level - TARGET_MIN;
            if (excess > HARD_EXCESS) {
                const size_t n = std::min(excess, q.size() / 2);
                q.erase(q.begin(), q.begin() + (ptrdiff_t)(n * 2));
                psp_log(PSP_LOG_DEBUG, "AUDIO", "Slot %d: %zu ms Stau verworfen", s, n * 1000 / RATE);
            } else {
                c.drop = excess;   // sanft abbauen
            }
        } else {
            c.drop = 0;
        }
        c.min_level = SIZE_MAX;
    }
}

// n Stereo-Frames mischen (unter g_lock)
void mix(int16_t* out, int frames) {
    if (g_frozen) {   // hängender Ton: immer denselben kurzen Abschnitt
        for (int k = 0; k < frames; k++) {
            const int i = (g_hist_pos - LOOP + g_loop_pos + 2048) % 2048;
            out[k * 2] = g_hist[i * 2];
            out[k * 2 + 1] = g_hist[i * 2 + 1];
            g_loop_pos = (g_loop_pos + 1) % LOOP;
        }
        return;
    }
    for (int k = 0; k < frames; k++) {
        int l = 0, r = 0;
        for (int s = 0; s < SLOTS; s++) {
            auto& q = g_q[s];
            SlotCtl& c = g_ctl[s];
            c.min_level = std::min(c.min_level, q.size() / 2);
            if (q.size() < 2) continue;
            if (c.drop && ++c.skip_count >= 400 && q.size() >= 4) {   // 1 von 400 Frames auslassen (0,25 % schneller)
                c.skip_count = 0;
                c.drop--;
                q.pop_front(); q.pop_front();
            }
            l += q.front(); q.pop_front();
            r += q.front(); q.pop_front();
        }
        out[k * 2] = (int16_t)std::clamp(l, -32768, 32767);
        out[k * 2 + 1] = (int16_t)std::clamp(r, -32768, 32767);
        g_hist[g_hist_pos * 2] = out[k * 2];
        g_hist[g_hist_pos * 2 + 1] = out[k * 2 + 1];
        g_hist_pos = (g_hist_pos + 1) % 2048;
        if (++g_ctl_frames % (RATE / 2) == 0) level_control();
    }
}

// WASAPI, geteilter Modus. false = Gerät nicht nutzbar (dann waveOut).
bool run_wasapi() {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* ac = nullptr;
    IAudioRenderClient* rc = nullptr;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool ok = false;
    auto cleanup = [&] {
        if (ac) ac->Stop();
        if (rc) rc->Release();
        if (ac) ac->Release();
        if (dev) dev->Release();
        if (en) en->Release();
        rc = nullptr; ac = nullptr; dev = nullptr; en = nullptr;
    };
    WAVEFORMATEX fmt = {};
    fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.nSamplesPerSec = RATE; fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4; fmt.nAvgBytesPerSec = RATE * 4;
    UINT32 bufsize = 0;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en)) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac)) &&
        SUCCEEDED(ac->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                 100000 /* 10 ms */, 0, &fmt, nullptr)) &&
        SUCCEEDED(ac->SetEventHandle(ev)) && SUCCEEDED(ac->GetBufferSize(&bufsize)) &&
        SUCCEEDED(ac->GetService(__uuidof(IAudioRenderClient), (void**)&rc)) && SUCCEEDED(ac->Start())) {
        ok = true;
        psp_log(PSP_LOG_INFO, "AUDIO", "WASAPI: Puffer %u Frames (%.1f ms)", bufsize, bufsize * 1000.0 / RATE);
        g_default_changed = false;
    }
    if (!ok) {
        cleanup();
        CloseHandle(ev);
        return false;
    }
    for (;;) {
        WaitForSingleObject(ev, 100);
        if (g_default_changed) { psp_log(PSP_LOG_INFO, "AUDIO", "Standardgerät gewechselt, wechsle mit"); break; }
        UINT32 pad = 0;
        HRESULT hr = ac->GetCurrentPadding(&pad);
        if (FAILED(hr)) break;   // Gerät weg (z.B. Kopfhörer abgezogen): neu öffnen
        g_dev_ms = (int)(pad * 1000 / RATE);
        const UINT32 avail = bufsize - pad;
        if (!avail) continue;
        BYTE* data = nullptr;
        if (FAILED(rc->GetBuffer(avail, &data))) break;
        {
            std::lock_guard<std::mutex> lk(g_lock);
            mix((int16_t*)data, (int)avail);
        }
        if (FAILED(rc->ReleaseBuffer(avail, 0))) break;
    }
    psp_log(PSP_LOG_INFO, "AUDIO", "WASAPI: Gerät neu öffnen (verloren oder gewechselt)");
    cleanup();
    CloseHandle(ev);
    return true;
}

// WASAPI exklusiv: kleinste Periode des Geräts, andere Programme sind stumm. false = geht nicht (dann geteilt).
bool run_exclusive() {
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* ac = nullptr;
    IAudioRenderClient* rc = nullptr;
    WAVEFORMATEX fmt = {};
    fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.nSamplesPerSec = RATE; fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4; fmt.nAvgBytesPerSec = RATE * 4;
    REFERENCE_TIME def = 0, per = 0;
    UINT32 bufsize = 0;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    bool ok = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&en)) &&
              SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
              SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac)) &&
              ac->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &fmt, nullptr) == S_OK && SUCCEEDED(ac->GetDevicePeriod(&def, &per));
    if (ok) {
        HRESULT hr = ac->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, per, per, &fmt, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED && SUCCEEDED(ac->GetBufferSize(&bufsize))) {   // Periode auf Blockgröße runden
            per = (REFERENCE_TIME)(10000000.0 * bufsize / RATE + 0.5);
            ac->Release();
            ac = nullptr;
            hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&ac);
            if (SUCCEEDED(hr)) hr = ac->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, per, per, &fmt, nullptr);
        }
        ok = SUCCEEDED(hr) && SUCCEEDED(ac->SetEventHandle(ev)) && SUCCEEDED(ac->GetBufferSize(&bufsize)) &&
             SUCCEEDED(ac->GetService(__uuidof(IAudioRenderClient), (void**)&rc));
    }
    if (ok) {   // ersten Block vorlegen, dann starten
        BYTE* data = nullptr;
        ok = SUCCEEDED(rc->GetBuffer(bufsize, &data));
        if (ok) { memset(data, 0, bufsize * 4); rc->ReleaseBuffer(bufsize, 0); }
        ok = ok && SUCCEEDED(ac->Start());
    }
    if (ok) {
        psp_log(PSP_LOG_INFO, "AUDIO", "WASAPI exklusiv: Puffer %u Frames (%.1f ms)", bufsize, bufsize * 1000.0 / RATE);
        g_default_changed = false;
        g_dev_ms = (int)(bufsize * 1000 / RATE);
        for (;;) {
            if (WaitForSingleObject(ev, 200) != WAIT_OBJECT_0 || g_default_changed) break;
            BYTE* data = nullptr;
            if (FAILED(rc->GetBuffer(bufsize, &data))) break;
            {
                std::lock_guard<std::mutex> lk(g_lock);
                mix((int16_t*)data, (int)bufsize);
            }
            if (FAILED(rc->ReleaseBuffer(bufsize, 0))) break;
        }
        psp_log(PSP_LOG_INFO, "AUDIO", "WASAPI exklusiv: Gerät neu öffnen");
    } else psp_log(PSP_LOG_WARN, "AUDIO", "WASAPI exklusiv nicht möglich, nehme geteilten Modus");
    if (ac) ac->Stop();
    if (rc) rc->Release();
    if (ac) ac->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    CloseHandle(ev);
    return ok;
}

// Ersatz, falls WASAPI nicht geht: waveOut mit kleinen Blöcken
void run_waveout() {
    const int FRAMES = 512, BUFS = 4;
    HWAVEOUT dev = nullptr;
    WAVEFORMATEX fmt = {};
    fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.nSamplesPerSec = RATE; fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4; fmt.nAvgBytesPerSec = RATE * 4;
    if (waveOutOpen(&dev, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        psp_log(PSP_LOG_WARN, "AUDIO", "waveOutOpen fehlgeschlagen, kein Ton");
        return;
    }
    psp_log(PSP_LOG_INFO, "AUDIO", "waveOut (Ersatz): %d x %d Frames", BUFS, FRAMES);
    static int16_t data[BUFS][FRAMES * 2];
    WAVEHDR hdr[BUFS] = {};
    for (int i = 0; i < BUFS; i++) {
        hdr[i].lpData = (LPSTR)data[i];
        hdr[i].dwBufferLength = sizeof data[i];
        waveOutPrepareHeader(dev, &hdr[i], sizeof hdr[i]);
        hdr[i].dwFlags |= WHDR_DONE;
    }
    g_dev_ms = BUFS * FRAMES * 1000 / RATE;
    for (;;) {
        for (int i = 0; i < BUFS; i++) {
            if (!(hdr[i].dwFlags & WHDR_DONE)) continue;
            {
                std::lock_guard<std::mutex> lk(g_lock);
                mix(data[i], FRAMES);
            }
            hdr[i].dwFlags &= ~WHDR_DONE;
            waveOutWrite(dev, &hdr[i], sizeof hdr[i]);
        }
        Sleep(2);
    }
}

void player() {
    rt::name_thread(L"Ton");
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    IMMDeviceEnumerator* watch_en = nullptr;   // bleibt für die ganze Laufzeit: meldet Wechsel des Standardgeräts
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&watch_en)))
        watch_en->RegisterEndpointNotificationCallback(&g_watch);
    bool excl = g_opt.audio_exclusive;
    while (excl) {
        if (!run_exclusive()) excl = false;
        else Sleep(500);
    }
    int fails = 0;
    while (fails < 3) {
        if (run_wasapi()) { fails = 0; Sleep(500); continue; }   // lief und hat das Gerät verloren: neu versuchen
        fails++;
        Sleep(200);
    }
    psp_log(PSP_LOG_WARN, "AUDIO", "WASAPI nicht verfügbar");
    run_waveout();
}

} // namespace

void audio_freeze() { g_frozen = true; }

int audio_queued_ms() {
    std::lock_guard<std::mutex> lk(g_lock);
    size_t m = 0;
    for (auto& q : g_q) m = std::max(m, q.size() / 2);
    return (int)(m * 1000 / RATE) + g_dev_ms;
}

void audio_submit(int slot, const uint8_t* mem, uint32_t buf, uint32_t samples, bool mono, int vol_l, int vol_r) {
    if (slot < 0 || slot >= SLOTS || !samples || !buf) return;
    if (!mem_valid(buf, samples * (mono ? 2 : 4))) return;
    const int16_t* p = (const int16_t*)(mem + buf);
    {   // Statistik alle 10 s: wie viel und wie laut (zum Prüfen ohne Lautsprecher)
        static uint64_t next = 10000000, count = 0;
        static int peak = 0;
        count += samples;
        for (uint32_t i = 0; i < samples * (mono ? 1 : 2); i++) peak = std::max(peak, std::abs((int)p[i]));
        if (next > time_us() + 20000000) next = time_us();   // Zeit sprang zurück
        if (time_us() >= next) {
            psp_log(PSP_LOG_INFO, "AUDIO", "Slot %d: %llu Samples in 10 s (Soll 441000), Spitze %d, Tonpuffer %d ms", slot,
                    (unsigned long long)count, peak, audio_queued_ms());
            next = time_us() + 10000000;
            count = 0;
            peak = 0;
        }
    }
    if (g_opt.input_log) {
        int pk = 0;
        for (uint32_t i = 0; i < samples * (mono ? 1 : 2); i++) pk = std::max(pk, std::abs((int)p[i]));
        rt::input_log_sound(slot, pk);
    }
    if (g_opt.mute) return;
    if (!g_started.exchange(true)) { g_thread = std::thread(player); g_thread.detach(); }
    std::lock_guard<std::mutex> lk(g_lock);
    auto& q = g_q[slot];
    for (uint32_t i = 0; i < samples; i++) {
        const int l = mono ? p[i] : p[i * 2], r = mono ? p[i] : p[i * 2 + 1];
        q.push_back((int16_t)(l * vol_l / 0x8000));
        q.push_back((int16_t)(r * vol_r / 0x8000));
    }
    if (q.size() > MAX_QUEUE * 2) q.erase(q.begin(), q.begin() + (ptrdiff_t)(q.size() - MAX_QUEUE * 2));
}
