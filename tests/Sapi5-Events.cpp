#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <sapi.h>
#include <sapiddk.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <tuple>
#include <vector>

using Microsoft::WRL::ComPtr;

class SkipAudioSite final {
public:
    HRESULT GetEventInterest(ULONGLONG* interest)
    {
        *interest = SPFEI(SPEI_SENTENCE_BOUNDARY) | SPFEI(SPEI_TTS_BOOKMARK);
        return S_OK;
    }

    HRESULT AddEvents(const SPEVENT* events, ULONG count)
    {
        if (count != 1) return E_FAIL;
        if (events->eEventId == SPEI_SENTENCE_BOUNDARY)
            boundaries.emplace_back(events->ullAudioStreamOffset, static_cast<std::size_t>(events->lParam),
                static_cast<std::size_t>(events->wParam));
        if (events->eEventId == SPEI_TTS_BOOKMARK)
            bookmarks.emplace_back(events->wParam, events->ullAudioStreamOffset);
        return S_OK;
    }

    DWORD GetActions() const { return actions; }
    HRESULT GetRate(long* rate) { *rate = 0; return S_OK; }
    HRESULT GetVolume(USHORT* volume) { *volume = 100; return S_OK; }
    HRESULT GetSkipInfo(SPVSKIPTYPE* type, long* number)
    {
        if (actions != SPVES_SKIP) return E_FAIL;
        *type = SPVST_SENTENCE;
        *number = request;
        return S_OK;
    }

    HRESULT CompleteSkip(long skipped)
    {
        if (actions != SPVES_SKIP) return E_FAIL;
        received = skipped;
        actions = SPVES_CONTINUE;
        return S_OK;
    }

    HRESULT Write(const void* data, ULONG count, ULONG* written)
    {
        const auto* samples = static_cast<const std::byte*>(data);
        if (requestAt > audio.size() && requestAt - audio.size() <= count) {
            count = static_cast<ULONG>(requestAt - audio.size());
            audio.insert(audio.end(), samples, samples + count);
            actions = interruptAction;
        } else audio.insert(audio.end(), samples, samples + count);
        *written = count;
        return S_OK;
    }

    unsigned actions = SPVES_CONTINUE;
    unsigned interruptAction = SPVES_SKIP;
    std::size_t requestAt = 0;
    long request = 0;
    long received = LONG_MAX;
    std::vector<std::tuple<ULONGLONG, std::size_t, std::size_t>> boundaries;
    std::vector<std::pair<WPARAM, ULONGLONG>> bookmarks;
    std::vector<std::byte> audio;
};

// The CLR can retain the interface after Speak returns. Keep it alive independently
// of the observations, which the probe reads and releases on the calling thread.
class SkipAudioSiteCom final : public ISpTTSEngineSite {
public:
    explicit SkipAudioSiteCom(SkipAudioSite& target) : target_(&target) {}
    void Detach() { target_ = nullptr; }

    STDMETHODIMP QueryInterface(REFIID id, void** pointer) override
    {
        if (!pointer) return E_POINTER;
        *pointer = nullptr;
        if (id != IID_IUnknown && id != IID_ISpEventSink && id != IID_ISpTTSEngineSite) return E_NOINTERFACE;
        *pointer = static_cast<ISpTTSEngineSite*>(this);
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++references_; }
    STDMETHODIMP_(ULONG) Release() override
    {
        const auto count = --references_;
        if (!count) delete this;
        return count;
    }
    STDMETHODIMP GetEventInterest(ULONGLONG* interest) override
    {
        return target_ ? target_->GetEventInterest(interest) : E_UNEXPECTED;
    }
    STDMETHODIMP AddEvents(const SPEVENT* events, ULONG count) override
    {
        return target_ ? target_->AddEvents(events, count) : E_UNEXPECTED;
    }
    STDMETHODIMP_(DWORD) GetActions() override { return target_ ? target_->GetActions() : SPVES_ABORT; }
    STDMETHODIMP GetRate(long* rate) override { return target_ ? target_->GetRate(rate) : E_UNEXPECTED; }
    STDMETHODIMP GetVolume(USHORT* volume) override { return target_ ? target_->GetVolume(volume) : E_UNEXPECTED; }
    STDMETHODIMP GetSkipInfo(SPVSKIPTYPE* type, long* number) override
    {
        return target_ ? target_->GetSkipInfo(type, number) : E_UNEXPECTED;
    }
    STDMETHODIMP CompleteSkip(long skipped) override
    {
        return target_ ? target_->CompleteSkip(skipped) : E_UNEXPECTED;
    }
    STDMETHODIMP Write(const void* data, ULONG count, ULONG* written) override
    {
        return target_ ? target_->Write(data, count, written) : E_UNEXPECTED;
    }

private:
    std::atomic<ULONG> references_{1};
    SkipAudioSite* target_;
};

bool checkControlledSkips(ISpObjectToken* token, bool checkParagraphs = false)
{
    ComPtr<ISpTTSEngine> engine;
    if (FAILED(token->CreateInstance(nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&engine)))) return false;
    ComPtr<ISpObjectWithToken> engineToken;
    ComPtr<ISpObjectToken> returnedToken;
    if (FAILED(engine.As(&engineToken)) || FAILED(engineToken->GetObjectToken(&returnedToken)) || !returnedToken)
        return false;
    wchar_t* expectedTokenId = nullptr;
    wchar_t* actualTokenId = nullptr;
    const bool sameTokenId = SUCCEEDED(token->GetId(&expectedTokenId)) &&
        SUCCEEDED(returnedToken->GetId(&actualTokenId)) && expectedTokenId && actualTokenId &&
        _wcsicmp(expectedTokenId, actualTokenId) == 0;
    CoTaskMemFree(expectedTokenId);
    CoTaskMemFree(actualTokenId);
    if (!sameTokenId) {
        std::fputs("SAPI engine returned a different token ID\n", stderr);
        return false;
    }
    returnedToken.Reset();
    engineToken.Reset();
    const std::wstring plain = L"Ala ma kota. Ola ma psa. Mama ma domek.";
    const auto second = plain.find(L"Ola");
    const auto third = plain.find(L"Mama");
    constexpr WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 22050, 44100, 2, 16, 0};
    const auto speak = [&](const std::wstring& text, SkipAudioSite& site, std::size_t split = 0) {
        SPVTEXTFRAG begin{}, body{};
        begin.State.eAction = SPVA_Speak;
        begin.State.LangID = 0x0415;
        begin.State.Volume = 100;
        begin.pTextStart = text.c_str();
        begin.ulTextLen = static_cast<ULONG>(text.size());
        if (split) {
            begin.ulTextLen = static_cast<ULONG>(split);
            body = begin;
            body.pTextStart += split;
            body.ulTextSrcOffset = static_cast<ULONG>(split);
            body.ulTextLen = static_cast<ULONG>(text.size() - split);
            begin.pNext = &body;
        }
        ComPtr<SkipAudioSiteCom> callback;
        callback.Attach(new SkipAudioSiteCom(site));
        const auto result = engine->Speak(SPF_IS_NOT_XML, SPDFID_WaveFormatEx, &format, &begin, callback.Get());
        callback->Detach();
        return SUCCEEDED(result);
    };

    if (checkParagraphs) {
        const std::wstring first = L"Ala ma kota";
        const std::wstring second = L"Ola ma psa";
        SkipAudioSite reference;
        if (!speak(second, reference)) return false;
        for (const std::wstring separator : {L"\u2029", L"\f", L"\r\n  \r\n", L"\r  \r", L"\r\n \r"}) {
            const auto text = first + separator + second;
            SkipAudioSite full, forward;
            forward.requestAt = 8000;
            forward.request = 1;
            if (!speak(text, full) || !speak(text, forward) || full.boundaries.size() != 2 ||
                std::get<1>(full.boundaries[0]) != 0 || std::get<2>(full.boundaries[0]) != first.size() ||
                std::get<1>(full.boundaries[1]) != first.size() + separator.size() ||
                std::get<2>(full.boundaries[1]) != second.size() ||
                forward.received != 1 || forward.audio.size() != forward.requestAt + reference.audio.size() ||
                !std::equal(reference.audio.begin(), reference.audio.end(), forward.audio.begin() + forward.requestAt)) {
                std::fprintf(stderr, "SAPI paragraph starting with U+%04x produced %zu boundaries and %zu skip bytes\n",
                    static_cast<unsigned>(separator.front()), full.boundaries.size(), forward.audio.size());
                return false;
            }
        }
        std::wstring longParagraph;
        for (int repeat = 0; repeat < 69; ++repeat) longParagraph += L"mama ";
        const auto text = longParagraph + L"kotek\r\n \r\n" + second;
        const auto expectedOffset = text.find(second);
        SkipAudioSite longText;
        if (!speak(text, longText) || longText.boundaries.size() != 2 ||
            std::get<1>(longText.boundaries[1]) != expectedOffset) return false;
        SkipAudioSite single;
        if (!speak(first + L"\r\n" + second, single) || single.boundaries.size() != 1) return false;
        std::puts("SAPI kept source offsets and resumed speech at each paragraph boundary");
        return true;
    }
    SkipAudioSite baseline, afterSecond, afterThird;
    if (!speak(plain, baseline) || !speak(plain.substr(second), afterSecond) || !speak(plain.substr(third), afterThird))
        return false;
    for (const auto& test : std::array{
        std::tuple{std::size_t{16384}, 1L, 1L, &afterSecond},
        std::tuple{std::size_t{16384}, 2L, 2L, &afterThird},
        std::tuple{std::size_t{16384}, 0L, 0L, &baseline},
        std::tuple{std::size_t{75000}, -1L, -1L, &baseline},
        std::tuple{std::size_t{75000}, 0L, 0L, &afterSecond},
        std::tuple{std::size_t{75000}, 99L, 2L, static_cast<SkipAudioSite*>(nullptr)},
    }) {
        const auto [position, count, skipped, continuation] = test;
        SkipAudioSite site;
        site.requestAt = position;
        site.request = count;
        if (!speak(plain, site) || site.received != skipped || position > baseline.audio.size()) return false;
        auto expected = std::vector(baseline.audio.begin(), baseline.audio.begin() + position);
        if (continuation) expected.insert(expected.end(), continuation->audio.begin(), continuation->audio.end());
        if (site.audio != expected) {
            std::fprintf(stderr, "Skip %ld at %zu returned %ld and %zu bytes, expected %zu bytes\n",
                count, position, site.received, site.audio.size(), expected.size());
            return false;
        }
    }
    SkipAudioSite fragmented;
    fragmented.requestAt = 8000;
    fragmented.request = 2;
    if (!speak(plain, fragmented, 4) || fragmented.received != 2 ||
        fragmented.audio.size() != 8000 + afterThird.audio.size() ||
        !std::equal(afterThird.audio.begin(), afterThird.audio.end(), fragmented.audio.begin() + 8000)) return false;

    std::printf("SAPI engine skipped forward, backward, to the current start and beyond the stream\n");
    for (const auto& [command, words] : std::array{
        std::pair{L"\\Pit=215\\", L"Ala ma kota."}, std::pair{L"\\Spd=57\\", L"Ala ma kota."},
        std::pair{L"\\Vol=10000\\", L"Ala ma kota."}, std::pair{L"\\Pro=0\\", L"id\u0119 przez k\u0105t."},
        std::pair{L"\\RmW=1\\", L"Ala ma kota."}, std::pair{L"\\RmS=1\\", L"kot ma nos"},
    }) {
        const auto text = std::wstring(command) + words;
        const auto split = std::wcslen(command);
        SkipAudioSite continuous, parts, fresh, reset;
        if (!speak(text, continuous) || !speak(text, parts, split) || !speak(words, fresh) ||
            !speak(std::wstring(command) + L"\\Rst\\" + words, reset, split) ||
            parts.audio != continuous.audio || parts.audio == fresh.audio || reset.audio != fresh.audio ||
            parts.boundaries != continuous.boundaries) {
            std::fprintf(stderr, "SAPI command %ls differs across fragments or after reset: %zu / %zu bytes\n",
                command, continuous.audio.size(), parts.audio.size());
            return false;
        }
    }
    const std::wstring ending = L"Ala ma kota.";
    const std::wstring quiet = L"\\Vol=10000\\" + ending;
    std::wstring longQuiet = L"\\Vol=10000\\";
    for (int repeat = 0; repeat < 330; ++repeat) longQuiet += ending + L" ";
    longQuiet += ending;
    SkipAudioSite quietTail, whole, interrupted, fresh;
    interrupted.interruptAction = SPVES_ABORT;
    interrupted.requestAt = 8000;
    if (!speak(quiet, quietTail) || !speak(longQuiet, whole) || longQuiet.size() <= 4096 ||
        whole.audio.size() <= quietTail.audio.size() ||
        !std::equal(quietTail.audio.rbegin(), quietTail.audio.rend(), whole.audio.rbegin()) ||
        !speak(longQuiet, interrupted) || interrupted.audio.size() != interrupted.requestAt ||
        !speak(ending, fresh) || fresh.audio == quietTail.audio) {
        std::fputs("SAPI lost the volume of a long utterance or kept it after cancellation\n", stderr);
        return false;
    }
    std::printf("SAPI retained six legacy commands across fragments and reset them between requests\n");
    const std::wstring pitch = L"\\Pit=215\\";
    const std::wstring speed = L"\\Spd=57\\";
    const std::wstring volume = L"\\Vol=10000\\";
    const std::wstring pronounce = L"\\Pro=0\\";
    const std::wstring rhythm = L"\\RmW=1\\";
    const std::wstring reset = L"\\Rst\\";
    const std::wstring first = L"Ala ma kota. ";
    const std::wstring middle = L"Ola ma psa. ";
    const std::wstring tail = L"Id\u0119 przez k\u0105t. Mama mija rzek\u0119.";
    const std::wstring letterMode = L"\\RmS=1\\";
    const std::wstring wordMode = L"\\RmS=0\\";
    const auto checkForward = [&](const std::wstring& text, const std::wstring& expectedText, long count,
                                  std::size_t split = 0) {
        SkipAudioSite full, expected, forward;
        forward.requestAt = 8000;
        forward.request = count;
        if (!speak(text, full, split) || !speak(expectedText, expected) || !speak(text, forward, split) ||
            forward.received != count || forward.audio.size() != forward.requestAt + expected.audio.size() ||
            !std::equal(full.audio.begin(), full.audio.begin() + forward.requestAt, forward.audio.begin()) ||
            !std::equal(expected.audio.begin(), expected.audio.end(), forward.audio.begin() + forward.requestAt)) {
            std::fprintf(stderr, "SAPI skip %ld with active commands returned %ld and %zu bytes, expected %zu\n",
                count, forward.received, forward.audio.size(), forward.requestAt + expected.audio.size());
            return false;
        }
        return true;
    };
    const auto controls = pitch + volume + pronounce + rhythm;
    if (!checkForward(controls + first + middle + tail, controls + tail, 2) ||
        !checkForward(pitch + first + speed + volume + pronounce + rhythm + middle + tail,
            speed + volume + pronounce + rhythm + tail, 2, pitch.size() + first.size()) ||
        !checkForward(controls + first + reset + middle + tail, tail, 2) ||
        !checkForward(first + letterMode + L"abc." + wordMode + middle + tail, tail, 2)) return false;
    std::wstring distant = pitch;
    for (int repeat = 0; repeat < 330; ++repeat) distant += first;
    if (!checkForward(distant + tail, pitch + tail, 330)) return false;
    const auto markedText = pitch + first + L"\\Mrk=24\\\\Pau=500\\"
        + middle + L"Mama \\Mrk=25\\ma domek.";
    const auto markedTail = pitch + L"Mama \\Mrk=25\\ma domek.";
    SkipAudioSite marked, markedReference;
    marked.request = 2;
    marked.requestAt = 8000;
    if (!checkForward(markedText, markedTail, 2) ||
        !speak(markedText, marked) || !speak(markedTail, markedReference) ||
        marked.bookmarks.size() != 1 || markedReference.bookmarks.size() != 1 ||
        marked.bookmarks[0].first != 25 || marked.bookmarks[0].second != 8000 + markedReference.bookmarks[0].second) {
        std::fputs("Restoring a sentence replayed a skipped bookmark or lost a destination bookmark\n", stderr);
        return false;
    }

    const auto rewindText = pitch + first + speed + middle + tail;
    SkipAudioSite full, afterMiddle, rewind, restart;
    if (!speak(rewindText, full) || !speak(speed + middle + tail, afterMiddle) || full.boundaries.size() < 3)
        return false;
    rewind.requestAt = restart.requestAt = static_cast<std::size_t>(std::get<0>(full.boundaries[1])) + 8000;
    rewind.request = -1;
    restart.request = 0;
    if (!speak(rewindText, rewind) || !speak(rewindText, restart) ||
        rewind.received != -1 || restart.received != 0 ||
        rewind.audio.size() != rewind.requestAt + full.audio.size() ||
        restart.audio.size() != restart.requestAt + afterMiddle.audio.size() ||
        !std::equal(full.audio.begin(), full.audio.end(), rewind.audio.begin() + rewind.requestAt) ||
        !std::equal(afterMiddle.audio.begin(), afterMiddle.audio.end(), restart.audio.begin() + restart.requestAt)) {
        std::fprintf(stderr,
            "SAPI skip at %zu: rewind %ld %zu/%zu bytes, restart %ld %zu/%zu bytes\n", rewind.requestAt,
            rewind.received, rewind.audio.size(), rewind.requestAt + full.audio.size(),
            restart.received, restart.audio.size(), restart.requestAt + afterMiddle.audio.size());
        return false;
    }
    std::printf("SAPI restored inline voice controls for forward, backward and zero-distance sentence skips\n");
    return true;
}

bool checkOutputFormat(ISpVoice* voice, DWORD sampleRate, WORD bits, WORD channels)
{
    const WORD align = static_cast<WORD>(channels * bits / 8);
    const WAVEFORMATEX target{WAVE_FORMAT_PCM, channels, sampleRate, sampleRate * align, align, bits, 0};
    ComPtr<ISpStream> stream;
    ComPtr<IStream> memory;
    HRESULT hr = CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&stream));
    if (SUCCEEDED(hr)) hr = CreateStreamOnHGlobal(nullptr, TRUE, &memory);
    if (SUCCEEDED(hr)) hr = stream->SetBaseStream(memory.Get(), SPDFID_WaveFormatEx, &target);
    if (SUCCEEDED(hr)) hr = voice->SetOutput(stream.Get(), FALSE);
    if (SUCCEEDED(hr)) hr = voice->SetInterest(SPFEI(SPEI_END_INPUT_STREAM), SPFEI(SPEI_END_INPUT_STREAM));
    if (SUCCEEDED(hr)) hr = voice->Speak(L"Ala ma kota.", SPF_IS_NOT_XML, nullptr);
    if (FAILED(hr)) {
        std::fprintf(stderr, "Could not capture SAPI output %lu/%u/%u: 0x%08lx\n", sampleRate, bits, channels, hr);
        return false;
    }
    STATSTG stat{};
    if (FAILED(memory->Stat(&stat, STATFLAG_NONAME))) return false;
    const auto frames = stat.cbSize.QuadPart / align;
    if (stat.cbSize.QuadPart % align != 0 || frames < sampleRate * 95 / 100 || frames > sampleRate * 115 / 100) {
        std::fprintf(stderr, "Incorrect converted SAPI output length: %lu/%u/%u has %llu frames\n",
            sampleRate, bits, channels, frames);
        return false;
    }
    std::vector<std::byte> pcm(static_cast<std::size_t>(stat.cbSize.QuadPart));
    ULONG read = 0;
    if (FAILED(memory->Seek({}, STREAM_SEEK_SET, nullptr)) ||
        FAILED(memory->Read(pcm.data(), static_cast<ULONG>(pcm.size()), &read)) || read != pcm.size()) return false;
    bool signal = false;
    for (std::size_t offset = 0; offset + align <= pcm.size(); offset += align) {
        const auto start = pcm.begin() + offset;
        const auto monoBytes = bits / 8;
        if (channels == 2 && !std::equal(start, start + monoBytes, start + monoBytes)) return false;
        if (bits == 8 ? *start != std::byte{128} : (*start != std::byte{0} || start[1] != std::byte{0}))
            signal = true;
    }
    if (signal) std::printf("SAPI output converted to %lu Hz, %u bit, %u channel(s): %llu frames\n",
        sampleRate, bits, channels, frames);
    return signal;
}

bool checkVoiceSkip(ISpVoice* voice)
{
    const std::wstring prefix = L"Ala ma kota. Ola ma psa. Mama ma domek. ";
    std::wstring text = prefix;
    for (int index = 0; index < 8; ++index) text += L"Ola ma nowego kota. ";
    if (FAILED(voice->SetOutput(nullptr, FALSE)) || FAILED(voice->SetVolume(0)) ||
        FAILED(voice->SetInterest(SPFEI(SPEI_SENTENCE_BOUNDARY), SPFEI(SPEI_SENTENCE_BOUNDARY))) ||
        FAILED(voice->Speak(text.c_str(), SPF_IS_NOT_XML | SPF_ASYNC, nullptr))) return false;

    SPEVENT event{};
    ULONG fetched = 0;
    const auto deadline = GetTickCount64() + 2500;
    bool started = false;
    while (!started && GetTickCount64() < deadline) {
        while (voice->GetEvents(1, &event, &fetched) == S_OK && fetched == 1) {
            if (event.eEventId == SPEI_SENTENCE_BOUNDARY && event.lParam == 0) started = true;
        }
        if (!started) Sleep(10);
    }
    if (!started) return false;
    ULONG skipped = 0;
    const auto hr = voice->Skip(L"SENTENCE", 2, &skipped);
    std::vector<std::size_t> offsets;
    const auto afterSkip = GetTickCount64() + 4500;
    while (GetTickCount64() < afterSkip && offsets.size() < 3) {
        while (voice->GetEvents(1, &event, &fetched) == S_OK && fetched == 1) {
            if (event.eEventId == SPEI_SENTENCE_BOUNDARY)
                offsets.push_back(static_cast<std::size_t>(event.lParam));
        }
        if (offsets.size() < 3) Sleep(15);
    }
    voice->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
    if (voice->WaitUntilDone(1500) != S_OK) return false;
    if (FAILED(hr) || skipped != 2 || offsets.empty() ||
        std::ranges::find(offsets, prefix.find(L"Mama")) == offsets.end() ||
        std::ranges::find(offsets, prefix.find(L"Ola")) != offsets.end()) {
        std::fprintf(stderr, "SpVoice Skip returned 0x%08lx (%lu) and sentence offsets:", hr, skipped);
        for (auto offset : offsets) std::fprintf(stderr, " %zu", offset);
        std::fputc('\n', stderr);
        return false;
    }
    std::printf("SpVoice Skip advanced two sentences during playback\n");
    return true;
}

bool checkPhonemes(ISpVoice* voice, const std::wstring& text, DWORD flags, long rate, const std::wstring& expected,
    const std::vector<ULONGLONG>& expectedAudio = {}, bool requireCompound = false)
{
    constexpr auto interests = SPFEI(SPEI_PHONEME) | SPFEI(SPEI_SENTENCE_BOUNDARY) | SPFEI(SPEI_WORD_BOUNDARY);
    constexpr WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 22050, 44100, 2, 16, 0};
    ComPtr<ISpStream> stream;
    ComPtr<IStream> memory;
    if (FAILED(CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&stream))) ||
        FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memory)) ||
        FAILED(stream->SetBaseStream(memory.Get(), SPDFID_WaveFormatEx, &format)) ||
        FAILED(voice->SetOutput(stream.Get(), FALSE)) || FAILED(voice->SetInterest(interests, interests)) ||
        FAILED(voice->SetRate(rate)) || FAILED(voice->Speak(text.c_str(), flags | SPF_ASYNC, nullptr)) ||
        voice->WaitUntilDone(10000) != S_OK) return false;
    std::wstring phones;
    std::vector<ULONGLONG> offsets;
    std::vector<WORD> durations;
    ULONGLONG previousOffset = 0;
    SPEVENT event{};
    ULONG fetched = 0;
    WORD next = 0;
    bool stressed = false;
    bool compound = false;
    while (voice->GetEvents(1, &event, &fetched) == S_OK && fetched == 1) {
        if (event.ullAudioStreamOffset < previousOffset) return false;
        previousOffset = event.ullAudioStreamOffset;
        if (event.eEventId != SPEI_PHONEME) continue;
        const auto phone = LOWORD(event.lParam);
        const auto duration = HIWORD(event.wParam);
        if (phone == 0 || (next && next != 4 && next != phone)) {
            std::fprintf(stderr, "Invalid phoneme chain: expected %04x, got %04x\n", next, phone);
            return false;
        }
        stressed |= (HIWORD(event.lParam) & SPVFEATURE_STRESSED) != 0;
        compound |= phone == 0x361 && duration == 0;
        next = LOWORD(event.wParam);
        phones.push_back(static_cast<wchar_t>(phone));
        offsets.push_back(event.ullAudioStreamOffset);
        durations.push_back(duration);
    }
    if (phones != expected || (requireCompound && !compound)) {
        std::fprintf(stderr, "Phoneme sequence or compound timing differs:");
        for (auto phone : phones) std::fprintf(stderr, " %04x", static_cast<unsigned>(phone));
        std::fputc('\n', stderr);
        return false;
    }
    if (!expectedAudio.empty()) {
        if (offsets.empty()) return false;
        const auto base = offsets.front();
        for (auto& offset : offsets) offset -= base;
        const auto speed = std::pow(2.0, rate / 7.6);
        bool matches = offsets.size() == expectedAudio.size();
        for (std::size_t index = 0; matches && index < offsets.size(); ++index) {
            const auto scaled = static_cast<ULONGLONG>(std::llround(expectedAudio[index] / 2.0 / speed)) * 2;
            matches = offsets[index] == scaled;
            if (index + 1 < offsets.size()) {
                const auto milliseconds = std::llround((offsets[index + 1] - offsets[index]) * 1000.0 / 44100);
                matches = matches && durations[index] == milliseconds;
            }
        }
        if (!matches || !stressed) {
            std::fprintf(stderr, "Unexpected phoneme positions or stress:");
            for (auto offset : offsets) std::fprintf(stderr, " %llu", offset);
            std::fputc('\n', stderr);
            return false;
        }
    }
    std::printf("SAPI reported %zu phoneme elements at rate %ld\n", phones.size(), rate);
    return SUCCEEDED(voice->SetRate(0));
}

int wmain(int argc, wchar_t** argv)
{
    if ((argc != 2 && argc != 3) || FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)))
        return 2;
    int result = [&]() {
        ComPtr<ISpVoice> voice;
        ComPtr<ISpObjectToken> token;
        HRESULT hr = CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&voice));
        if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_SpObjectToken, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&token));
        if (SUCCEEDED(hr)) hr = token->SetId(nullptr, argv[1], FALSE);
        constexpr auto interests = SPFEI(SPEI_TTS_BOOKMARK) | SPFEI(SPEI_END_INPUT_STREAM);
        if (SUCCEEDED(hr)) hr = voice->SetOutput(nullptr, FALSE);
        if (SUCCEEDED(hr)) hr = voice->SetVoice(token.Get());
        if (SUCCEEDED(hr)) hr = voice->SetNotifyWin32Event();
        if (argc == 3 && std::wcscmp(argv[2], L"output-formats") == 0) {
            if (FAILED(hr)) return 1;
            const auto passed = checkOutputFormat(voice.Get(), 8000, 8, 1) &&
                checkOutputFormat(voice.Get(), 11025, 16, 1) && checkOutputFormat(voice.Get(), 44100, 16, 2) &&
                checkOutputFormat(voice.Get(), 48000, 16, 2);
            return passed ? 0 : 1;
        }
        if (SUCCEEDED(hr)) hr = voice->SetInterest(interests, interests);
        if (SUCCEEDED(hr)) hr = voice->Speak(
            L"Dzien dobry.<bookmark mark=\"42\"/> Ala \\mrk=43\\ ma kota.", SPF_IS_XML | SPF_ASYNC, nullptr);
        if (SUCCEEDED(hr)) hr = voice->WaitUntilDone(8000);
        if (hr != S_OK) {
            std::fprintf(stderr, "SAPI speech failed: 0x%08lx\n", hr);
            return 1;
        }
        bool bookmarkSeen = false;
        ULONGLONG bookmarkOffset = 0;
        ULONGLONG legacyBookmarkOffset = 0;
        bool endSeen = false;
        SPEVENT event{};
        ULONG fetched = 0;
        while (voice->GetEvents(1, &event, &fetched) == S_OK && fetched == 1) {
            std::printf("SAPI event %u at %llu\n", event.eEventId, event.ullAudioStreamOffset);
            if (event.eEventId == SPEI_TTS_BOOKMARK && event.wParam == 42) {
                bookmarkOffset = event.ullAudioStreamOffset;
                bookmarkSeen = bookmarkOffset > 0;
            }
            if (event.eEventId == SPEI_TTS_BOOKMARK && event.wParam == 43)
                legacyBookmarkOffset = event.ullAudioStreamOffset;
            if (event.eEventId == SPEI_END_INPUT_STREAM) endSeen = true;
            if (event.elParamType == SPET_LPARAM_IS_STRING)
                CoTaskMemFree(reinterpret_cast<void*>(event.lParam));
        }
        if (!bookmarkSeen || !endSeen || legacyBookmarkOffset - bookmarkOffset != 13864) {
            std::fprintf(stderr, "Unexpected events: bookmark=%llu, historical bookmark=%llu, end=%d\n",
                bookmarkOffset, legacyBookmarkOffset, endSeen);
            return 1;
        }
        if (argc == 3 && std::wcscmp(argv[2], L"linked-audio") == 0) {
            hr = voice->Speak(L"\\Mrk=50\\\\Wav=\"mono-22050.wav\"\\\\Mrk=51\\", SPF_IS_NOT_XML | SPF_ASYNC, nullptr);
            if (FAILED(hr) || voice->WaitUntilDone(8000) != S_OK) return 1;
            std::vector<ULONGLONG> offsets;
            while (voice->GetEvents(1, &event, &fetched) == S_OK && fetched == 1) {
                if (event.eEventId == SPEI_TTS_BOOKMARK && event.wParam == 50 + offsets.size())
                    offsets.push_back(event.ullAudioStreamOffset);
                if (event.elParamType == SPET_LPARAM_IS_STRING)
                    CoTaskMemFree(reinterpret_cast<void*>(event.lParam));
            }
            if (offsets.size() != 2 || offsets[1] - offsets[0] != 4410) {
                std::fprintf(stderr, "The linked recording's two bookmarks did not enclose 2205 samples\n");
                return 1;
            }
            std::printf("Linked WAV bookmarks enclose 2205 samples\n");
            return 0;
        }
        if (argc == 3 && std::wcscmp(argv[2], L"paragraph-skip") == 0)
            return checkControlledSkips(token.Get(), true) ? 0 : 1;
        const bool dialogueBoundaries = argc == 3 && std::wcscmp(argv[2], L"dialogue-boundaries") == 0;
        const bool separatorParagraphPause = argc == 3 && std::wcscmp(argv[2], L"separator-paragraph-pause") == 0;
        const bool separatorBoundaries = separatorParagraphPause ||
            (argc == 3 && std::wcscmp(argv[2], L"separator-boundaries") == 0);
        if (argc == 3 && !dialogueBoundaries && !separatorBoundaries)
            return std::wcscmp(argv[2], L"live-skip") == 0 && checkVoiceSkip(voice.Get()) ? 0 : 1;
        if (!dialogueBoundaries && !separatorBoundaries && !checkControlledSkips(token.Get())) {
            std::fprintf(stderr, "Controlled SAPI skip test failed\n");
            return 1;
        }

        const auto checkBoundaries = [&](const std::wstring& text, DWORD flags, const std::vector<std::wstring>& expected,
                                         const std::vector<ULONGLONG>& expectedAudio = {},
                                         SPEVENTENUM eventKind = SPEI_WORD_BOUNDARY, WPARAM expectedBookmark = 0,
                                         std::vector<std::byte>* pcm = nullptr) {
            const auto interests = SPFEI(eventKind) | (expectedBookmark ? SPFEI(SPEI_TTS_BOOKMARK) : 0);
            ComPtr<ISpStream> stream;
            ComPtr<IStream> memory;
            constexpr WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 22050, 44100, 2, 16, 0};
            if (FAILED(CoCreateInstance(CLSID_SpStream, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&stream))) ||
                FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memory)) ||
                FAILED(stream->SetBaseStream(memory.Get(), SPDFID_WaveFormatEx, &format)) ||
                FAILED(voice->SetOutput(stream.Get(), FALSE)) || FAILED(voice->SetInterest(interests, interests)) ||
                FAILED(voice->Speak(text.c_str(), flags | SPF_ASYNC, nullptr)) || voice->WaitUntilDone(10000) != S_OK) {
                std::fprintf(stderr, "Could not capture SAPI boundary event %u\n", static_cast<unsigned>(eventKind));
                return false;
            }
            std::vector<std::wstring> found;
            std::vector<ULONGLONG> audioPositions;
            ULONGLONG bookmarkOffset = 0;
            ULONGLONG previousOffset = 0;
            while (voice->GetEvents(1, &event, &fetched) == S_OK && fetched == 1) {
                if (event.eEventId == SPEI_TTS_BOOKMARK && event.wParam == expectedBookmark)
                    bookmarkOffset = event.ullAudioStreamOffset;
                if (event.eEventId != eventKind) continue;
                const auto start = static_cast<std::size_t>(event.lParam);
                const auto length = static_cast<std::size_t>(event.wParam);
                if (start >= text.size() || length == 0 || length > text.size() - start ||
                    event.ullAudioStreamOffset < previousOffset) {
                    std::fprintf(stderr, "Invalid event %u offset=%zu length=%zu audio=%llu\n",
                        event.eEventId, start, length, event.ullAudioStreamOffset);
                    return false;
                }
                found.emplace_back(text.substr(start, length));
                previousOffset = event.ullAudioStreamOffset;
                audioPositions.push_back(previousOffset);
            }
            if (!expectedAudio.empty()) {
                if (audioPositions.empty()) return false;
                const auto base = audioPositions.front();
                for (auto& position : audioPositions) position -= base;
                if (audioPositions != expectedAudio) {
                    std::fprintf(stderr, "Event %u timing differs from reference:\n", static_cast<unsigned>(eventKind));
                    for (auto position : audioPositions) std::fprintf(stderr, "%llu ", position);
                    std::fputc('\n', stderr);
                    return false;
                }
            }
            if (found != expected) {
                std::fprintf(stderr, "Unexpected event %u text, count %zu (expected %zu)\n",
                    static_cast<unsigned>(eventKind), found.size(), expected.size());
                for (const auto& word : found) std::fprintf(stderr, "[%.24ls, %zu] ", word.c_str(), word.size());
                std::fputc('\n', stderr);
                return false;
            }
            if (expectedBookmark && (audioPositions.size() != 8 || bookmarkOffset <= audioPositions[3] ||
                bookmarkOffset > audioPositions[4])) {
                std::fprintf(stderr, "The bookmark did not fall between the two dialogue phrases\n");
                return false;
            }
            if (pcm) {
                STATSTG stat{};
                ULONG read = 0;
                if (FAILED(memory->Stat(&stat, STATFLAG_NONAME)) || stat.cbSize.QuadPart > ULONG_MAX)
                    return false;
                pcm->resize(static_cast<std::size_t>(stat.cbSize.QuadPart));
                if (FAILED(memory->Seek({}, STREAM_SEEK_SET, nullptr)) ||
                    FAILED(memory->Read(pcm->data(), static_cast<ULONG>(pcm->size()), &read)) || read != pcm->size())
                    return false;
            }
            std::printf("SAPI reported %zu source %s positions\n", found.size(),
                eventKind == SPEI_SENTENCE_BOUNDARY ? "sentence" : "word");
            return true;
        };
        if (separatorBoundaries) {
            struct Case {
                const char* name;
                const wchar_t* before;
                const wchar_t* inside;
                const wchar_t* after;
                std::vector<std::wstring> words;
                const wchar_t* plain = nullptr;
            };
            const auto cases = std::array{
                Case{"period-before", L"Ala.", L" ", L"Ola.", {L"Ala", L"Ola"}},
                Case{"period-inside", L"Ala", L".", L" Ola.", {L"Ala", L"Ola"}},
                Case{"period-at-end", L"Ala", L".", L"", {L"Ala"}},
                Case{"tab", L"Ala.", L"\t", L"Ola.", {L"Ala", L"Ola"}},
                Case{"tab-with-word", L"Ala.", L"\tOla.", L"", {L"Ala", L"Ola"}},
                Case{"tab-before-cut", L"Ala.\t", L"Ola.", L"", {L"Ala", L"Ola"}},
                // SpVoice discards whitespace-only text nodes before invoking the engine.
                Case{"tab-between-words", L"Ala", L"\t", L"Ola.", {L"Ala", L"Ola"}, L"Ala Ola."},
                Case{"tab-in-text", L"Ala", L"\tOla czeka.", L"", {L"Ala", L"Ola", L"czeka"},
                    L"Ala Ola czeka."},
                Case{"line", L"Ala.", L"\r\n", L"Ola.", {L"Ala", L"Ola"}},
                Case{"paragraph", L"Ala.", L"\r\n\r\n", L"Ola.", {L"Ala", L"Ola"}},
                Case{"paragraph-before-cut", L"Ala.\r\n\r\n", L"Ola.", L"", {L"Ala", L"Ola"}},
                Case{"paragraph-in-text", L"Ala.", L"\u2029Ola.", L"", {L"Ala", L"Ola"}},
                Case{"paragraph-sign", L"Ala.", L"\u2029", L"Ola.", {L"Ala", L"Ola"}},
                Case{"hard-space", L"Ala.", L"\u00a0", L"W szkole.", {L"Ala", L"W", L"szkole"}},
                Case{"question", L"Ala?", L"\t", L"Ola.", {L"Ala", L"Ola"}, L"Ala? Ola."},
                Case{"exclamation", L"Ala!", L"\t", L"Ola.", {L"Ala", L"Ola"}, L"Ala! Ola."},
                Case{"question-tab-before-cut", L"Ala?\t", L"Ola.", L"", {L"Ala", L"Ola"}},
                Case{"exclamation-tab-before-cut", L"Ala!\t", L"Ola.", L"", {L"Ala", L"Ola"}},
                Case{"word-space", L"Ala", L" ma", L" kota.", {L"Ala", L"ma", L"kota"}},
            };
            bool passed = true;
            for (const auto& test : cases) {
                if (separatorParagraphPause && std::strncmp(test.name, "paragraph-", 10) != 0) continue;
                const auto plain = test.plain ? test.plain : std::wstring(test.before) + test.inside + test.after;
                const auto xml = std::wstring(test.before) + L"<pitch middle=\"0\">" + test.inside + L"</pitch>" + test.after;
                std::vector<std::byte> reference, fragmented;
                const auto whole = checkBoundaries(plain, SPF_IS_NOT_XML, test.words, {}, SPEI_WORD_BOUNDARY, 0, &reference);
                const auto split = checkBoundaries(xml, SPF_IS_XML, test.words, {}, SPEI_WORD_BOUNDARY, 0, &fragmented);
                const bool equal = whole && split && reference == fragmented &&
                    (!separatorParagraphPause || reference.size() == 37124);
                std::printf("SAPI %s: %s (%zu / %zu PCM bytes)\n", test.name, equal ? "match" : "difference",
                    reference.size(), fragmented.size());
                passed &= equal;
            }
            return passed ? 0 : 1;
        }
        if (dialogueBoundaries) {
            const std::vector<std::wstring> words{L"Wszyscy", L"czekali", L"Ola", L"czeka", L"czy", L"to", L"nasza", L"mama"};
            const std::wstring plain = L"Wszyscy czekali\r\n\u2014 Ola czeka \u2014 czy to nasza mama?";
            const std::wstring xml = L"Wszyscy czekali\r\n<rate absspeed=\"5\">\u2014 Ola czeka "
                L"<bookmark mark=\"81\"/>\u2014 czy to nasza mama?</rate>";
            return checkBoundaries(plain, SPF_IS_NOT_XML, words) &&
                checkBoundaries(xml, SPF_IS_XML, words, {}, SPEI_WORD_BOUNDARY, 81) ? 0 : 1;
        }
        if (!checkBoundaries(L"Ala ma kota. Ola ma psa.", SPF_IS_NOT_XML, {L"Ala", L"ma", L"kota", L"Ola", L"ma", L"psa"},
                {0, 13864, 25864, 67432, 81280, 93280}) ||
            !checkBoundaries(L"Ala 2026 \U0001F642 <rate absspeed=\"-2\">\u0142adna</rate> mama.", SPF_IS_XML,
                {L"Ala", L"2026", L"\u0142adna", L"mama"}) ||
            !checkBoundaries(L"Ala &amp; Ola ma kota.", SPF_IS_XML, {L"Ala", L"Ola", L"ma", L"kota"}) ||
            !checkBoundaries(L"Ala?test@example.pl. https://example.pl/a) Kot.", SPF_IS_NOT_XML,
                {L"Ala", L"test@example.pl", L"https://example.pl/a)", L"Kot"}) ||
            !checkBoundaries(L"Ulica S\u0301w. Jana 5. i mis\u0301.", SPF_IS_NOT_XML,
                {L"Ulica", L"S\u0301w", L"Jana", L"5", L"i", L"mis\u0301"}) ||
            !checkBoundaries(L"25. Ola ma psa.", SPF_IS_NOT_XML, {L"25", L"Ola", L"ma", L"psa"}) ||
            !checkBoundaries(L"5\u00bd. Ala ma \u2154.", SPF_IS_NOT_XML, {L"5\u00bd", L"Ala", L"ma", L"\u2154"}))
            return 1;

        // The native queue can defer the preceding word until the count is
        // known. Check original UTF-16 offsets on both sides of the cut.
        const std::wstring run(9000, L'u');
        const std::wstring prefix = L"\U0001F642 z\u0301aba ";
        if (!checkBoundaries(prefix + run + L" Ola.", SPF_IS_NOT_XML, {L"z\u0301aba", run, L"Ola"}))
            return 1;
        const auto splitRun = run.substr(0, 4200) + L"<pitch middle=\"0\">" + run.substr(4200) + L"</pitch>";
        if (!checkBoundaries(L"Ala " + splitRun + L" Ola.", SPF_IS_XML,
                {L"Ala", run.substr(0, 4200), run.substr(4200), L"Ola"}))
            return 1;

        std::wstring longTextWithWords;
        std::vector<std::wstring> manyWords;
        for (int index = 0; index < 31; ++index) {
            longTextWithWords += L"mama mama mama ";
            manyWords.insert(manyWords.end(), 3, L"mama");
        }
        longTextWithWords += L"kot";
        manyWords.emplace_back(L"kot");
        if (!checkBoundaries(longTextWithWords, SPF_IS_NOT_XML, manyWords)) return 1;

        std::wstring layoutBoundary;
        std::vector<std::wstring> layoutWords;
        for (int index = 0; index < 68; ++index) {
            layoutBoundary += L"mama ";
            layoutWords.emplace_back(L"mama");
        }
        layoutBoundary += L"abc Ola\r\n\tananas 17 Oct 2026 https://example.pl/a) Kot.";
        layoutWords.insert(layoutWords.end(), {L"abc", L"Ola", L"ananas", L"17 Oct 2026", L"https://example.pl/a)", L"Kot"});
        if (!checkBoundaries(layoutBoundary, SPF_IS_NOT_XML, layoutWords)) return 1;

        std::wstring dateAcrossBuffer;
        std::vector<std::wstring> dateWords;
        for (int index = 0; index < 69; ++index) {
            dateAcrossBuffer += L"mama ";
            dateWords.emplace_back(L"mama");
        }
        dateAcrossBuffer += L"17 Oct 2026 koniec.";
        dateWords.insert(dateWords.end(), {L"17 Oct 2026", L"koniec"});
        if (!checkBoundaries(dateAcrossBuffer, SPF_IS_NOT_XML, dateWords)) return 1;

        auto fractionAcrossBuffer = dateAcrossBuffer.substr(0, 345) + L"1234 \u00bd koniec.";
        auto fractionWords = dateWords;
        fractionWords[fractionWords.size() - 2] = L"1234 \u00bd";
        if (!checkBoundaries(fractionAcrossBuffer, SPF_IS_NOT_XML, fractionWords)) return 1;

        std::wstring repeatedPair;
        for (int index = 0; index < 2500; ++index) repeatedPair += L"iy";
        const auto repeatedSentence = repeatedPair + L" i dalej.";
        if (!checkBoundaries(repeatedSentence, SPF_IS_NOT_XML, {repeatedPair, L"i", L"dalej"})) return 1;
        const auto taggedRepetition = L"Ala ma \\Vol=10000\\" + repeatedPair + L"\\Rst\\ i dalej.";
        if (!checkBoundaries(taggedRepetition, SPF_IS_NOT_XML, {L"Ala", L"ma", repeatedPair, L"i", L"dalej"})) return 1;

        const auto checkSentences = [&](const std::wstring& text, DWORD flags, const std::vector<std::wstring>& expected,
                                        const std::vector<ULONGLONG>& expectedAudio = {}) {
            return checkBoundaries(text, flags, expected, expectedAudio, SPEI_SENTENCE_BOUNDARY);
        };
        const std::wstring mixed = L"Ala \U0001F642 &amp; <bookmark mark=\"81\"/><rate absspeed=\"-2\">ma</rate> kota.";
        if (!checkSentences(L"Ala ma kota. Ola ma psa.", SPF_IS_NOT_XML,
                {L"Ala ma kota.", L"Ola ma psa."}, {0, 67432}) ||
            !checkSentences(L"25. Ola ma psa.", SPF_IS_NOT_XML, {L"25.", L"Ola ma psa."}, {0, 65086}) ||
            !checkSentences(L"Ala ma np. 12,34. Ola ma psa!", SPF_IS_NOT_XML,
                {L"Ala ma np. 12,34.", L"Ola ma psa!"}) ||
            !checkSentences(L"Ala ma kota?! Ola ma psa...", SPF_IS_NOT_XML,
                {L"Ala ma kota?!", L"Ola ma psa..."}) ||
            !checkSentences(mixed + L" Ola ma psa", SPF_IS_XML, {mixed, L"Ola ma psa"}) ||
            !checkSentences(longTextWithWords + L". Ola.", SPF_IS_NOT_XML, {longTextWithWords + L".", L"Ola."}) ||
            !checkSentences(repeatedSentence + L" Ola.", SPF_IS_NOT_XML, {repeatedSentence, L"Ola."}) ||
            !checkSentences(L"Ala ma kota\r\n\r\nOla ma psa", SPF_IS_NOT_XML,
                {L"Ala ma kota", L"Ola ma psa"}) ||
            !checkSentences(L"Ala ma mis\u0301\r\n\r\nOla ma psa", SPF_IS_NOT_XML,
                {L"Ala ma mis\u0301", L"Ola ma psa"})) return 1;
        if (!checkPhonemes(voice.Get(), L"Ala ma kota. Ola ma psa.", SPF_IS_NOT_XML, 0,
                L"alamak\u0254ta\x04\u0254lamapsa",
                {0, 4092, 8968, 13864, 18516, 25864, 30716, 35620, 40488, 45384, 67432, 71508,
                    76384, 81280, 85932, 93280, 98132, 102984}) ||
            !checkPhonemes(voice.Get(), L"Ala ma kota", SPF_IS_NOT_XML, 5, L"alamak\u0254ta",
                {0, 4092, 8968, 13864, 18516, 25864, 30716, 35620, 40488}) ||
            !checkPhonemes(voice.Get(), L"\\Alf=(cz-en-dzi-ll)\\", SPF_IS_NOT_XML, 0,
                L"t\u0361\u0282e\u0303d\u0361\u0291w", {}, true) ||
            FAILED(voice->SetOutput(nullptr, FALSE))) return 1;

        wchar_t longText[10001];
        for (size_t i = 0; i < _countof(longText) - 1; ++i) longText[i] = L"slowo "[i % 6];
        longText[_countof(longText) - 1] = 0;
        hr = voice->Speak(longText, SPF_ASYNC, nullptr);
        if (FAILED(hr)) return 1;
        Sleep(100);
        const auto started = GetTickCount64();
        hr = voice->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
        if (FAILED(hr) || voice->WaitUntilDone(1500) != S_OK) return 1;
        std::printf("SAPI cancellation: %llu ms\n", GetTickCount64() - started);
        return 0;
    }();
    CoUninitialize();
    return result;
}
