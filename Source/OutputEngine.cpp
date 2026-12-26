#include "OutputEngine.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
    using namespace std::chrono_literals;

    constexpr const char* kClientName = "MuseScore-Audio-Out";

    // A saved name arrives just after the plugin is activated. Waiting this
    // long means the port gets its real name from the start.
    constexpr auto kSettleTime = 500ms;
    constexpr auto kRetryTime = 2s;

    // Played audio is erased this many frames late, so a host thread that is
    // still writing the last block can never leave stale samples behind.
    constexpr uint64_t kFreeLag = 8192;

    constexpr uint64_t kTaps = ResampleKernel::kTaps;
    constexpr uint64_t kHalf = ResampleKernel::kHalf;
    constexpr uint32_t kMaxExtra = 8192;

    // ':' separates client and port in JACK. Truncate on a UTF-8 boundary.
    std::string sanitise(std::string name)
    {
        constexpr size_t maxLen = 64;

        for (auto& c : name)
        {
            if (c == ':' || static_cast<unsigned char>(c) < 0x20)
                c = '-';
        }

        if (name.size() > maxLen)
        {
            size_t len = maxLen;

            while (len > 0
                   && (static_cast<unsigned char>(name[len]) & 0xC0) == 0x80)
                --len;

            name.resize(len);
        }

        return name;
    }

    // Held for a handful of instructions only.
    struct SpinGuard
    {
        explicit SpinGuard(std::atomic_flag& f) : flag(f)
        {
            int spins = 0;

            while (flag.test_and_set(std::memory_order_acquire))
            {
                if (++spins > 100)
                    std::this_thread::yield();
            }
        }

        ~SpinGuard() { flag.clear(std::memory_order_release); }

        std::atomic_flag& flag;
    };
}

// --------------------------------------------------
// Channel
// --------------------------------------------------

OutputEngine::Channel::Channel(OutputEngine& e)
    : engine(e), changed(Clock::now())
{
    for (auto& r : ring)
        r = std::vector<std::atomic<float>>(kCapacity);

    for (auto& s : scratch)
        s.resize(kCapacity);
}

void OutputEngine::Channel::setName(const std::string& name)
{
    {
        std::lock_guard<std::mutex> lock(engine.mutex);
        wantedName = sanitise(name);
        changed = Clock::now();
    }

    engine.wake.notify_one();
}

std::string OutputEngine::Channel::getPortName() const
{
    std::lock_guard<std::mutex> lock(engine.mutex);
    return portName;
}

void OutputEngine::Channel::requestPorts(double sampleRate)
{
    // Known before the first block, so the beginning is not missed.
    engine.wantedHostRate.store(sampleRate, std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(engine.mutex);

    if (!portsWanted)
    {
        portsWanted = true;
        changed = Clock::now();
    }
}

void OutputEngine::Channel::write(const float* left, const float* right,
                                  uint32_t frames, double sampleRate,
                                  int64_t position, bool playing,
                                  float gainFrom, float gainTo)
{
    uint64_t start = 0;

    if (frames == 0
        || !engine.beginPass(lastPass, frames, sampleRate, position, playing,
                             start))
        return;

    const float* input[2] = { left, right };
    const float step = (gainTo - gainFrom) / static_cast<float>(frames);

    for (size_t side = 0; side < 2; ++side)
    {
        auto* out = ring[side].data();

        for (uint32_t i = 0; i < frames; ++i)
        {
            const float gain = gainFrom + step * static_cast<float>(i);
            out[(start + i) & kMask].store(input[side][i] * gain,
                                           std::memory_order_relaxed);
        }
    }

    std::atomic_thread_fence(std::memory_order_release);
}

// --------------------------------------------------
// Passes (host audio threads)
// --------------------------------------------------

// MuseScore does not tell effects that it is exporting to a file; blocks
// just arrive much faster than real time. Recognise that and stay silent.
bool OutputEngine::detectFlood(uint32_t frames, double sampleRate,
                               Clock::time_point now)
{
    const double elapsed =
        std::chrono::duration<double>(now - pass.time).count();

    floodLevel = std::max(0.0, floodLevel - elapsed * sampleRate * 1.25);
    floodLevel = std::min(floodLevel + frames, sampleRate);

    if (floodLevel > sampleRate * 0.4)
        flooding = true;
    else if (floodLevel < sampleRate * 0.1)
        flooding = false;

    return flooding;
}

bool OutputEngine::beginPass(uint64_t& lastPass, uint32_t frames,
                             double sampleRate, int64_t position,
                             bool playing, uint64_t& start)
{
    const auto now = Clock::now();

    SpinGuard guard(passLock);

    const double age =
        std::chrono::duration<double>(now - pass.time).count();

    // While playing, every pass has a new position. When stopped it stays
    // the same; then a pass is new once this instance has already been in
    // the current one.
    const bool join =
        pass.id != 0
        && lastPass != pass.id
        && pass.frames == frames
        && pass.position == position
        && age < std::max(0.002, frames / sampleRate);

    if (!join)
    {
        const bool continues =
            pass.id != 0 && age < 0.15 && playing && pass.playing
            && std::llabs(position - (pass.position + pass.frames)) <= 4;

        const bool flood = detectFlood(frames, sampleRate, now);

        pass.id += 1;
        pass.playingBefore = pass.playing;
        pass.frames = frames;
        pass.position = position;
        pass.playing = false;
        pass.time = now;
        pass.valid = false;

        wantedHostRate.store(sampleRate, std::memory_order_relaxed);

        const auto* k = kernel.load(std::memory_order_acquire);
        const uint64_t at = head.load(std::memory_order_relaxed);

        // The reader ran out in the middle of the music (not at a stop):
        // use a larger buffer from now on.
        if (ranDry.exchange(false, std::memory_order_acq_rel) && continues)
        {
            dropouts.fetch_add(1, std::memory_order_relaxed);
            extraFrames.store(
                std::min(kMaxExtra,
                         extraFrames.load(std::memory_order_relaxed)
                             + std::max(256u, frames / 2)),
                std::memory_order_relaxed);
        }

        if (flood)
        {
            resetRequest.store(true, std::memory_order_release);
        }
        else if (running.load(std::memory_order_acquire)
                 && k != nullptr && k->hostRate == sampleRate)
        {
            const uint64_t used =
                at + frames - tail.load(std::memory_order_acquire);

            if (used <= kCapacity)
            {
                const bool fresh = age > 0.15
                    && !streaming.load(std::memory_order_relaxed);
                const uint32_t hint =
                    blockHint.load(std::memory_order_relaxed);

                blockHint.store(fresh ? frames : std::max(hint, frames),
                                std::memory_order_relaxed);

                pass.start = at;
                pass.valid = true;
                head.store(at + frames, std::memory_order_release);
            }
            else
            {
                // JACK is not reading (suspended). Start over when it does.
                resetRequest.store(true, std::memory_order_release);
            }
        }
    }

    if (playing && !pass.playing)
    {
        // Playback starts: drop what is left of the previous sound, so the
        // delay is the same after every start.
        if (!pass.playingBefore && pass.valid)
        {
            blockHint.store(frames, std::memory_order_relaxed);
            restartAt.store(pass.start, std::memory_order_release);
        }

        pass.playing = true;
    }

    lastPass = pass.id;
    start = pass.start;

    return pass.valid;
}

// --------------------------------------------------
// JACK thread
// --------------------------------------------------

int OutputEngine::processCallback(jack_nframes_t frames, void* self)
{
    static_cast<OutputEngine*>(self)->process(frames);
    return 0;
}

void OutputEngine::shutdownCallback(void* self)
{
    // The server went away. The worker cleans up and reconnects.
    static_cast<OutputEngine*>(self)->running.store(
        false, std::memory_order_release);
}

void OutputEngine::process(uint32_t frames)
{
    callbackSeq.fetch_add(1);

    const uint32_t rendered = render(frames);

    for (auto& slot : slots)
    {
        Channel* c = slot.load();

        if (c == nullptr)
            continue;

        for (size_t side = 0; side < 2; ++side)
        {
            jack_port_t* port = c->ports[side].load();

            if (port == nullptr)
                continue;

            auto* out = static_cast<float*>(api.port_get_buffer(port, frames));

            if (out == nullptr)
                continue;

            std::copy_n(c->scratch[side].data(), rendered, out);
            std::fill(out + rendered, out + frames, 0.0f);
        }
    }

    callbackSeq.fetch_add(1);
}

// Produces output for every channel at the start of its scratch buffer.
// Returns the number of frames that are valid; the rest is silence.
uint32_t OutputEngine::render(uint32_t frames)
{
    const auto* k = kernel.load(std::memory_order_acquire);

    if (k == nullptr)
        return 0;

    if (k != activeKernel)
    {
        activeKernel = k;
        stopStream(head.load(std::memory_order_acquire));
    }

    if (resetRequest.exchange(false, std::memory_order_acq_rel))
        stopStream(head.load(std::memory_order_acquire));

    const uint64_t restart = restartAt.exchange(0, std::memory_order_acq_rel);

    if (restart > readPos)
        stopStream(restart);

    const uint64_t available = head.load(std::memory_order_acquire);
    std::atomic_thread_fence(std::memory_order_acquire);

    // Enough for one block from MuseScore to arrive late by a few
    // milliseconds while JACK takes one period out.
    const uint64_t hint = blockHint.load(std::memory_order_relaxed);
    const uint64_t target =
        hint
        + extraFrames.load(std::memory_order_relaxed)
        + static_cast<uint64_t>(std::ceil(frames * k->ratio))
        + static_cast<uint64_t>(k->hostRate * 0.006)
        + (k->unity() ? 0 : kHalf);

    uint64_t fill = available - readPos;

    if (!streaming.load(std::memory_order_relaxed))
    {
        if (fill == 0)
        {
            waited = 0;
            return 0;
        }

        // A sound shorter than the buffer still has to come out.
        if (fill < target && waited < 2 * target)
        {
            waited += static_cast<uint32_t>(frames * k->ratio);
            return 0;
        }

        waited = 0;
        fillSum = 0.0;
        fillFrames = 0;
        fillReference = -1.0;
        settled = false;
        streaming.store(true, std::memory_order_relaxed);
    }
    else if (fill > target + 4 * hint)
    {
        // JACK was stalled: do not keep the extra delay.
        readPos = available - target;
        fill = target;
        fillReference = -1.0;
    }

    uint32_t count = 0;

    if (k->unity() && trim == 0.0 && readFrac == 0.0)
    {
        // Same rate, no drift: exact copy.
        count = static_cast<uint32_t>(std::min<uint64_t>(frames, fill));

        for (auto& slot : slots)
        {
            Channel* c = slot.load();

            if (c == nullptr)
                continue;

            for (size_t side = 0; side < 2; ++side)
            {
                const auto* in = c->ring[side].data();
                float* out = c->scratch[side].data();

                for (uint32_t i = 0; i < count; ++i)
                    out[i] = in[(readPos + i) & kMask].load(
                        std::memory_order_relaxed);
            }
        }

        readPos += count;
    }
    else
    {
        const double step = k->ratio * (1.0 + trim);
        const double usable = static_cast<double>(fill)
                              - static_cast<double>(kHalf) - readFrac;

        if (usable > 0.0)
            count = static_cast<uint32_t>(
                std::min<double>(frames, std::ceil(usable / step)));

        const uint64_t first = readPos - (kHalf - 1);
        const uint64_t span = count == 0 ? 0 : kTaps
            + static_cast<uint64_t>(readFrac + (count - 1) * step);

        // Input goes behind the output area, so one buffer does for both.
        const size_t inputAt = frames;

        for (auto& slot : slots)
        {
            Channel* c = slot.load();

            if (c == nullptr)
                continue;

            for (size_t side = 0; side < 2; ++side)
            {
                const auto* in = c->ring[side].data();
                float* linear = c->scratch[side].data() + inputAt;

                for (uint64_t i = 0; i < span; ++i)
                    linear[i] = in[(first + i) & kMask].load(
                        std::memory_order_relaxed);
            }
        }

        float taps[kTaps];

        for (uint32_t i = 0; i < count; ++i)
        {
            const double at = readFrac + i * step;
            const auto whole = static_cast<uint64_t>(at);

            k->coefficients(at - static_cast<double>(whole), taps);

            for (auto& slot : slots)
            {
                Channel* c = slot.load(std::memory_order_relaxed);

                if (c == nullptr)
                    continue;

                for (size_t side = 0; side < 2; ++side)
                {
                    const float* in =
                        c->scratch[side].data() + inputAt + whole;
                    float lanes[8] = {};

                    for (uint64_t t = 0; t < kTaps; t += 8)
                        for (uint64_t l = 0; l < 8; ++l)
                            lanes[l] += taps[t + l] * in[t + l];

                    c->scratch[side][i] =
                        ((lanes[0] + lanes[4]) + (lanes[1] + lanes[5]))
                        + ((lanes[2] + lanes[6]) + (lanes[3] + lanes[7]));
                }
            }
        }

        const double moved = readFrac + count * step;
        const auto whole = static_cast<uint64_t>(moved);
        readPos += whole;
        readFrac = moved - static_cast<double>(whole);
    }

    if (count < frames)
    {
        ranDry.store(true, std::memory_order_release);
        stopStream(available);
    }
    else
    {
        updateDrift(available - readPos, frames, *k);
        freeUpTo(readPos - kFreeLag);
    }

    return count;
}

void OutputEngine::stopStream(uint64_t position)
{
    readPos = position;
    readFrac = 0.0;
    trim = 0.0;
    waited = 0;
    streaming.store(false, std::memory_order_relaxed);
    freeUpTo(position - kFreeLag);
}

// Erase what has been played, so a track that skips a pass (muted, silent)
// leaves silence there and not something old.
void OutputEngine::freeUpTo(uint64_t position)
{
    const uint64_t from = tail.load(std::memory_order_relaxed);

    if (position <= from)
        return;

    const uint64_t count = std::min<uint64_t>(position - from, kCapacity);

    for (auto& slot : slots)
    {
        Channel* c = slot.load();

        if (c == nullptr)
            continue;

        for (auto& r : c->ring)
            for (uint64_t i = 0; i < count; ++i)
                r[(position - count + i) & kMask].store(
                    0.0f, std::memory_order_relaxed);
    }

    tail.store(position, std::memory_order_release);
}

// MuseScore may play through another sound card than JACK. Their clocks then
// differ slightly and the buffer slowly fills or empties. Compare the average
// fill per second with that at the start; correct by at most 0.1 % (under
// 2 cents), and only when it has really moved.
void OutputEngine::updateDrift(uint64_t fill, uint32_t frames,
                               const ResampleKernel& k)
{
    fillSum += static_cast<double>(fill) * frames;
    fillFrames += frames;

    if (static_cast<double>(fillFrames) < k.jackRate)
        return;

    const double average = fillSum / static_cast<double>(fillFrames);
    fillSum = 0.0;
    fillFrames = 0;

    latencyFrames.store(static_cast<uint32_t>(average),
                        std::memory_order_relaxed);

    if (!settled)
    {
        settled = true;
        return;
    }

    if (fillReference < 0.0)
    {
        fillReference = average;
        return;
    }

    const double error = average - fillReference;
    const double limit = k.hostRate * 0.002;

    if (std::abs(error) > (trim != 0.0 ? limit / 4.0 : limit))
    {
        trim = std::max(-0.001, std::min(0.001, error / (k.hostRate * 8.0)));
    }
    else if (trim != 0.0)
    {
        trim = 0.0;

        if (k.unity())
        {
            readPos += readFrac >= 0.5 ? 1 : 0;
            readFrac = 0.0;
        }
    }
}

// --------------------------------------------------
// Lifetime
// --------------------------------------------------

OutputEngine::OutputEngine()
{
    // Leaves room for reading and erasing behind the first sample.
    head.store(2 * kFreeLag);
    worker = std::thread([this] { runWorker(); });
}

OutputEngine::~OutputEngine()
{
    {
        std::lock_guard<std::mutex> lock(mutex);
        stopping = true;
    }

    wake.notify_one();
    worker.join();
    closeClient();
}

std::shared_ptr<OutputEngine::Channel> OutputEngine::createChannel()
{
    static std::mutex sharedMutex;
    static std::weak_ptr<OutputEngine> shared;

    std::shared_ptr<OutputEngine> engine;

    {
        std::lock_guard<std::mutex> lock(sharedMutex);
        engine = shared.lock();

        if (!engine)
        {
            engine.reset(new OutputEngine());
            shared = engine;
        }
    }

    auto* channel = new Channel(*engine);

    {
        std::lock_guard<std::mutex> lock(engine->mutex);
        engine->channels.push_back(channel);

        for (auto& slot : engine->slots)
        {
            if (slot.load() == nullptr)
            {
                slot.store(channel);
                break;
            }
        }
    }

    // The handle keeps the engine alive.
    return std::shared_ptr<Channel>(channel, [engine](Channel* c)
    {
        engine->removeChannel(c);
        delete c;
    });
}

// Wait for a callback that may still use a channel or port that was just
// taken away. Later callbacks cannot see it any more.
void OutputEngine::waitForCallback() const
{
    const uint32_t seq = callbackSeq.load();

    if (client == nullptr || (seq & 1u) == 0)
        return;

    for (int i = 0; i < 10000 && callbackSeq.load() == seq
                    && running.load(); ++i)
        std::this_thread::sleep_for(100us);
}

void OutputEngine::removeChannel(Channel* c)
{
    std::lock_guard<std::mutex> lock(mutex);

    for (auto& slot : slots)
    {
        if (slot.load() == c)
            slot.store(nullptr);
    }

    waitForCallback();

    for (auto& port : c->ports)
    {
        jack_port_t* p = port.exchange(nullptr);

        if (p != nullptr && client != nullptr)
            api.port_unregister(client, p);
    }

    channels.erase(std::remove(channels.begin(), channels.end(), c),
                   channels.end());
}

// --------------------------------------------------
// Worker thread
// --------------------------------------------------

void OutputEngine::runWorker()
{
    std::unique_lock<std::mutex> lock(mutex);

    while (!stopping)
    {
        service();
        wake.wait_for(lock, 100ms);
    }
}

void OutputEngine::service()
{
    if (client != nullptr && !running.load(std::memory_order_acquire))
        closeClient();

    const auto now = Clock::now();

    const bool wanted = std::any_of(
        channels.begin(), channels.end(), [now](const Channel* c)
        { return c->portsWanted && now - c->changed >= kSettleTime; });

    if (client == nullptr)
    {
        if (!wanted || now - lastAttempt < kRetryTime)
            return;

        lastAttempt = now;

        if (!openClient())
            return;
    }

    updateKernel();

    for (auto* c : channels)
    {
        if (c->portsWanted && now - c->changed >= kSettleTime)
            updatePorts(*c);
    }
}

bool OutputEngine::openClient()
{
    // Reuse the library that worked last time, otherwise take the first one
    // that can reach a running server.
    if (api.library != nullptr && openWithLoadedApi())
        return true;

    api.forget();

    for (const auto& path : JackApi::candidates())
    {
        if (api.load(path.c_str()) && openWithLoadedApi())
            return true;
    }

    api.forget();
    return false;
}

bool OutputEngine::openWithLoadedApi()
{
    jack_status_t status{};

    client = api.client_open(kClientName, JackNoStartServer, &status);

    if (client == nullptr)
        return false;

    const char* assigned = api.get_client_name(client);
    clientName = assigned != nullptr ? assigned : kClientName;
    jackRate = static_cast<double>(api.get_sample_rate(client));

    api.on_shutdown(client, shutdownCallback, this);
    running.store(true, std::memory_order_release);

    if (api.set_process_callback(client, processCallback, this) != 0
        || api.activate(client) != 0)
    {
        closeClient();
        return false;
    }

    return true;
}

void OutputEngine::closeClient()
{
    running.store(false, std::memory_order_release);

    if (client != nullptr)
    {
        // Waits for a running callback; after this nothing uses the ports.
        api.deactivate(client);
        api.client_close(client);
        client = nullptr;
    }

    for (auto* c : channels)
    {
        for (auto& port : c->ports)
            port.store(nullptr);

        c->portName.clear();
    }

    clientName.clear();

    // Makes the next callback start from a clean state.
    activeKernel = nullptr;
    streaming.store(false);

    if ((callbackSeq.load() & 1u) != 0)
        callbackSeq.fetch_add(1);
}

void OutputEngine::updateKernel()
{
    const double jackNow = static_cast<double>(api.get_sample_rate(client));

    if (jackNow > 0.0)
        jackRate = jackNow;

    const double host = wantedHostRate.load(std::memory_order_relaxed);
    const auto* current = kernel.load(std::memory_order_relaxed);

    if (host <= 0.0 || jackRate <= 0.0
        || (current != nullptr && current->hostRate == host
            && current->jackRate == jackRate))
        return;

    // Never freed while running: the JACK thread may still hold the old one.
    // There are only as many as there are combinations of sample rates.
    for (const auto& k : kernels)
    {
        if (k->hostRate == host && k->jackRate == jackRate)
        {
            kernel.store(k.get(), std::memory_order_release);
            return;
        }
    }

    kernels.push_back(std::make_unique<ResampleKernel>(host, jackRate));
    kernel.store(kernels.back().get(), std::memory_order_release);
}

std::string OutputEngine::uniqueName(const Channel& c) const
{
    const auto taken = [&](const std::string& name)
    {
        return std::any_of(channels.begin(), channels.end(),
            [&](const Channel* other)
            { return other != &c && other->portName == name; });
    };

    if (c.wantedName.empty())
    {
        // Keep an automatic name once given.
        if (c.portName.rfind("Channel ", 0) == 0)
            return c.portName;

        for (int i = 1;; ++i)
        {
            const std::string name = "Channel " + std::to_string(i);

            if (!taken(name))
                return name;
        }
    }

    std::string name = c.wantedName;

    for (int i = 2; taken(name); ++i)
        name = c.wantedName + " (" + std::to_string(i) + ")";

    return name;
}

void OutputEngine::updatePorts(Channel& c)
{
    static const char* const suffix[2] = { "_L", "_R" };

    const std::string name = uniqueName(c);
    const bool registered = c.ports[0].load() != nullptr
                            && c.ports[1].load() != nullptr;

    if (registered && name == c.portName)
        return;

    // jack_port_rename() would do on JACK2, but PipeWire keeps showing the
    // old name to every patchbay. So make new ports and move the
    // connections over.
    std::array<jack_port_t*, 2> fresh{};

    for (size_t side = 0; side < 2; ++side)
    {
        const std::string full = name + suffix[side];

        fresh[side] = api.port_register(
            client, full.c_str(), JACK_DEFAULT_AUDIO_TYPE,
            JackPortIsOutput, 0);
    }

    if (fresh[0] == nullptr || fresh[1] == nullptr)
    {
        // Tried again on the next round.
        for (auto* port : fresh)
        {
            if (port != nullptr)
                api.port_unregister(client, port);
        }

        return;
    }

    for (size_t side = 0; side < 2; ++side)
    {
        jack_port_t* old = c.ports[side].exchange(fresh[side]);

        if (old == nullptr)
            continue;

        std::vector<std::string> targets;

        if (const char** list = api.port_get_connections(old))
        {
            for (size_t i = 0; list[i] != nullptr; ++i)
                targets.emplace_back(list[i]);

            api.free(list);
        }

        waitForCallback();
        api.port_unregister(client, old);

        for (const auto& target : targets)
            api.connect(client, api.port_name(fresh[side]), target.c_str());
    }

    c.portName = name;
}

OutputEngine::Status OutputEngine::getStatus() const
{
    std::lock_guard<std::mutex> lock(mutex);

    Status s;
    s.connected = client != nullptr && running.load();
    s.clientName = clientName;
    s.hostRate = wantedHostRate.load();
    s.jackRate = s.connected ? jackRate : 0.0;
    s.dropouts = dropouts.load();

    if (s.hostRate > 0.0)
        s.latencyMs = 1000.0 * latencyFrames.load() / s.hostRate;

    return s;
}
