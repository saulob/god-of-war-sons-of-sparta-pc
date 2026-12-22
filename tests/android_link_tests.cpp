// Headless: the Android sides of the symbols libsos_android.so takes from this project, on the desktop host. The AAudio
// sink is a recording fake; argv[1] is an empty scratch directory.
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "android_locale.h"
#include "sos_input_focus.h"
#include "trophies/trophy_sound_android.h"

struct DcpAudioSink {
    int channels = 0, ring_ms = 0;
    std::vector<float> queued;
};

static DcpAudioSink g_sink;
static int g_opened, g_closed, g_flushed, g_playing = 1, g_refuse;

extern "C" {
DcpAudioSink* dcp_aaudio_open_buffered(int channels, int is_float, int ring_ms, char* error, size_t error_size) {
    if (g_refuse || !is_float) {
        std::snprintf(error, error_size, "refused");
        return nullptr;
    }
    ++g_opened;
    g_sink = {channels, ring_ms, {}};
    return &g_sink;
}
void dcp_aaudio_close(DcpAudioSink*) { ++g_closed; }
void dcp_aaudio_flush(DcpAudioSink* sink) {
    ++g_flushed;
    sink->queued.clear();
}
void dcp_aaudio_put(DcpAudioSink* sink, const void* data, size_t bytes) {
    const float* samples = static_cast<const float*>(data);
    sink->queued.insert(sink->queued.end(), samples, samples + bytes / sizeof(float));
}
int dcp_aaudio_playing(DcpAudioSink*) { return g_playing; }
}

static int checks, failures;
#define CHECK(x) \
    do { \
        ++checks; \
        if (!(x)) { \
            ++failures; \
            std::printf("  [fail] line %d: %s\n", __LINE__, #x); \
        } \
    } while (0)

using namespace sos::trophies::notice;

static std::vector<uint8_t> Wav(uint16_t tag, uint16_t channels, uint32_t rate, uint16_t bits,
                                const std::vector<uint8_t>& data) {
    std::vector<uint8_t> file;
    const auto text = [&](const char* id) { file.insert(file.end(), id, id + 4); };
    const auto number = [&](uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) file.push_back(uint8_t(value >> (8 * i)));
    };
    text("RIFF");
    number(uint32_t(36 + data.size()), 4);
    text("WAVE");
    text("fmt ");
    number(16, 4);
    number(tag, 2);
    number(channels, 2);
    number(rate, 4);
    number(rate * channels * bits / 8, 4);
    number(uint32_t(channels * bits / 8), 2);
    number(bits, 2);
    text("data");
    number(uint32_t(data.size()), 4);
    file.insert(file.end(), data.begin(), data.end());
    return file;
}

static void locale_cases() {
    std::string language, country;
    SosSplitLocale("pt-BR", language, country);
    CHECK(language == "pt" && country == "BR");
    SosSplitLocale("en_US", language, country);
    CHECK(language == "en" && country == "US");
    SosSplitLocale("zh-Hant-TW", language, country);
    CHECK(language == "zh" && country == "Hant");
    SosSplitLocale("", language, country);
    CHECK(language.empty() && country.empty());
}

static void focus_cases() {
    std::atomic<uint32_t> state{0};
    SosInputFocus::Set(state, false);
    CHECK(state == 0);
    SosInputFocus::Set(state, true);
    const uint32_t first = state;
    CHECK(first & 1u);
    SosInputFocus::Set(state, true);
    CHECK(state == first);
    SosInputFocus::Set(state, false);
    CHECK(!(state & 1u));
    SosInputFocus::Set(state, true);
    CHECK((state & 1u) && state != first);
}

static void wav_cases() {
    Sound out;
    CHECK(DecodeWav(Wav(1, 1, 48000, 16, {0x00, 0x40, 0x00, 0xC0}), out) && out.channels == 1 &&
          out.samples == std::vector<float>({0.5f, -0.5f}));
    CHECK(DecodeWav(Wav(1, 1, 24000, 16, {0x00, 0x40, 0x00, 0x00}), out) &&
          out.samples == std::vector<float>({0.5f, 0.25f, 0.0f, 0.0f}));
    CHECK(DecodeWav(Wav(1, 1, 48000, 8, {192, 64}), out) && out.samples == std::vector<float>({0.5f, -0.5f}));
    CHECK(DecodeWav(Wav(1, 1, 48000, 24, {0x00, 0x00, 0xC0}), out) && out.samples == std::vector<float>({-0.5f}));
    CHECK(DecodeWav(Wav(3, 3, 48000, 32, {0, 0, 0x80, 0x3E, 0, 0, 0x80, 0xBE, 0, 0, 0x80, 0x3F}), out) &&
          out.channels == 2 && out.samples == std::vector<float>({0.25f, -0.25f}));
    CHECK(!DecodeWav(Wav(2, 1, 48000, 16, {0, 0}), out));
    CHECK(!DecodeWav(Wav(1, 1, 0, 16, {0, 0}), out));
    CHECK(!DecodeWav(Wav(1, 1, 48000, 16, {}), out));
    CHECK(!DecodeWav(Wav(1, 1, 1000, 8, std::vector<uint8_t>(10001, 128)), out));
    CHECK(!DecodeWav({'R', 'I', 'F', 'F'}, out));
    std::vector<uint8_t> cut = Wav(1, 1, 48000, 16, {0x00, 0x40, 0x00, 0x40});
    cut.resize(cut.size() - 2);
    CHECK(DecodeWav(cut, out) && out.samples == std::vector<float>({0.5f}));
}

// SOS_AUDIO=none silences headless runs; the chime must follow it like the game's AudioOut.
static void SetAudioMode(const char* mode) {
#ifdef _WIN32
    _putenv_s("SOS_AUDIO", mode ? mode : "");
#else
    if (mode) setenv("SOS_AUDIO", mode, 1);
    else unsetenv("SOS_AUDIO");
#endif
}

static void player_cases(const std::filesystem::path& scratch) {
    const std::vector<float> chime = SynthesizeChime(kChimeRate);
    {
        SoundPlayer player(false);
        CHECK(!player.Play(0.0f) && g_opened == 0);
        CHECK(player.Play(0.5f) && g_opened == 1 && g_sink.channels == 1);
        CHECK(g_sink.queued.size() == chime.size() && std::fabs(g_sink.queued[100] - chime[100] * 0.5f) < 1e-6f);
        CHECK(size_t(g_sink.ring_ms) * kChimeRate / 1000 >= chime.size());
        CHECK(player.Play(1.0f) && g_opened == 1 && g_flushed == 2 && g_sink.queued.size() == chime.size());
        g_playing = 0;
        CHECK(!player.Play(1.0f));
        g_playing = 1;
    }
    CHECK(g_closed == 1);
    const std::filesystem::path file = scratch / "trophy_sound.wav";
    {
        const std::vector<uint8_t> wav = Wav(1, 2, 48000, 16, {0x00, 0x40, 0x00, 0xC0});
        std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(wav.data()), std::streamsize(wav.size()));
        SoundPlayer player(true);
        player.SetCustomFile(file.string());
        CHECK(player.Play(1.0f) && g_sink.channels == 2 && g_sink.queued == std::vector<float>({0.5f, -0.5f}));
    }
    {
        std::ofstream(file, std::ios::binary) << "not a wav";
        SoundPlayer player(true);
        player.SetCustomFile(file.string());
        CHECK(player.Play(1.0f) && g_sink.channels == 1 && g_sink.queued.size() == chime.size());
    }
    std::filesystem::remove(file);
    {
        SetAudioMode("none");
        const int opened = g_opened;
        SoundPlayer silent(true);
        CHECK(!silent.Play(1.0f) && g_opened == opened);
        SetAudioMode(nullptr);
        CHECK(silent.Play(1.0f) && g_opened == opened + 1);
    }
    g_refuse = 1;
    SoundPlayer refused(true);
    CHECK(!refused.Play(1.0f));
    g_refuse = 0;
    CHECK(!refused.Play(1.0f));
    refused.Close();
    CHECK(refused.Play(1.0f) && g_sink.queued.size() == chime.size());
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    locale_cases();
    focus_cases();
    wav_cases();
    player_cases(argv[1]);
    std::printf("%s android link pieces: %d checks, %d failures\n", failures ? "FAIL" : "  [ok]  ", checks, failures);
    return failures ? 1 : 0;
}
