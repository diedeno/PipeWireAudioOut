#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "JackApi.h"
#include "Resampler.h"

// One JACK client shared by all plugin instances in the process, with a
// stereo pair of output ports per instance.
//
// Why shared: MuseScore renders in bursts, on its own threads, ahead of its
// sound card. Each instance buffering on its own would start at a slightly
// different moment, and the tracks would no longer line up. Here all
// instances write to one common timeline and one JACK callback reads the
// same position for all of them, so tracks stay sample-aligned.
//
// Timeline: MuseScore renders "passes": every track, then the aux channels,
// then the master, all with the same block size and playback position. The
// first instance that sees a new pass reserves its place on the timeline
// (beginPass); the others join it.
//
// Threads:
//  * host audio threads: beginPass(), Channel::write(). No JACK calls.
//  * JACK thread: process(), including all transport calls while playing.
//  * worker thread: everything else that touches the JACK API.
class OutputEngine
{
public:
    static constexpr uint32_t kCapacity = 1u << 16;
    static constexpr uint32_t kMask = kCapacity - 1;

    struct Status
    {
        bool connected = false;
        std::string clientName;
        double hostRate = 0.0;
        double jackRate = 0.0;
        double latencyMs = 0.0;
        uint32_t dropouts = 0;
    };

    class Channel
    {
    public:
        explicit Channel(OutputEngine& e);

        // Host audio thread. Copies the block to the timeline; gain moves
        // from gainFrom to gainTo over the block.
        void write(const float* left, const float* right, uint32_t frames,
                   double sampleRate, int64_t position, bool playing,
                   float gainFrom, float gainTo);

        // Any non-realtime thread.
        void setName(const std::string& name);   // empty = automatic
        std::string getPortName() const;         // empty = no ports yet
        void requestPorts(double sampleRate);

        // JACK transport follows MuseScore while one channel in the process
        // has this switched on. Claiming fails while another one holds it.
        bool claimTransport();
        void releaseTransport();
        bool controlsTransport() const;
        std::string transportController() const; // its port name, or empty

    private:
        friend class OutputEngine;

        OutputEngine& engine;
        uint64_t lastPass = 0;                   // audio thread only

        std::array<std::vector<std::atomic<float>>, 2> ring;
        std::array<std::vector<float>, 2> scratch;   // JACK thread only
        std::array<std::atomic<jack_port_t*>, 2> ports{};

        // Guarded by engine.mutex.
        std::string wantedName;
        std::string portName;
        bool portsWanted = false;
        std::chrono::steady_clock::time_point changed;
    };

    // Returns a channel of the shared engine, starting it if needed. The
    // ports disappear when the handle is destroyed; the engine stops with
    // the last one.
    static std::shared_ptr<Channel> createChannel();

    ~OutputEngine();

    Status getStatus() const;
    static Status status(const Channel& c) { return c.engine.getStatus(); }

private:
    using Clock = std::chrono::steady_clock;

    static constexpr size_t kMaxChannels = 512;

    struct Pass
    {
        uint64_t id = 0;
        uint64_t start = 0;
        uint32_t frames = 0;
        int64_t position = 0;
        bool playing = false;        // any instance in this pass
        bool playingBefore = false;  // any instance in the pass before
        bool jumped = false;         // position is not where it should be
        bool valid = false;
        Clock::time_point time;
    };

    // What the JACK transport has to do once the audio at `frame` on the
    // timeline is played. `position` is the score position there, in frames.
    struct TransportEvent
    {
        enum Type { start, stop, jump, cue } type = start;
        uint64_t frame = 0;
        int64_t position = 0;
    };

    OutputEngine();

    // ---- host audio threads ----
    bool beginPass(uint64_t& lastPass, uint32_t frames, double sampleRate,
                   int64_t position, bool playing, uint64_t& start);
    bool detectFlood(uint32_t frames, double sampleRate, Clock::time_point now);

    std::atomic_flag passLock = ATOMIC_FLAG_INIT;
    Pass pass;                       // guarded by passLock
    void pushEvent(TransportEvent::Type type, uint64_t frame, int64_t position);
    int64_t lastCue = -1;            // guarded by passLock
    double floodLevel = 0.0;         // guarded by passLock
    bool flooding = false;           // guarded by passLock

    // ---- shared between audio and JACK threads ----
    std::atomic<uint64_t> head{0};        // end of the last pass
    std::atomic<uint64_t> tail{0};        // everything before this is free
    std::atomic<uint64_t> restartAt{0};   // playback started here (0 = none)
    std::atomic<uint32_t> blockHint{1024};
    std::atomic<uint32_t> extraFrames{0}; // grows after real dropouts
    std::atomic<bool> resetRequest{false};
    std::atomic<bool> streaming{false};
    std::atomic<bool> ranDry{false};
    std::atomic<bool> running{false};
    std::atomic<double> wantedHostRate{0.0};
    std::atomic<const ResampleKernel*> kernel{nullptr};
    std::atomic<uint32_t> dropouts{0};
    std::atomic<uint32_t> latencyFrames{0};

    std::atomic<const Channel*> transportOwner{nullptr};
    static constexpr uint32_t kEvents = 64;
    std::array<TransportEvent, kEvents> events{};
    std::atomic<uint32_t> eventHead{0};
    std::atomic<uint32_t> eventTail{0};

    std::array<std::atomic<Channel*>, kMaxChannels> slots{};
    std::atomic<uint32_t> callbackSeq{0};    // odd while in process()

    // ---- JACK thread ----
    static int processCallback(jack_nframes_t frames, void* self);
    static void shutdownCallback(void* self);
    void process(uint32_t frames);
    uint32_t render(uint32_t frames);
    void stopStream(uint64_t position);
    void freeUpTo(uint64_t position);
    void updateDrift(uint64_t fill, uint32_t frames, const ResampleKernel& k);

    void handleEvents(const ResampleKernel& k);
    void followSwitch(uint32_t frames, const ResampleKernel& k);
    bool holdForTransport(uint32_t frames, uint64_t fill,
                          const ResampleKernel& k);
    void locate(double scoreFrame, const ResampleKernel& k);

    const ResampleKernel* activeKernel = nullptr;
    uint64_t readPos = 0;
    double readFrac = 0.0;
    double trim = 0.0;
    uint32_t waited = 0;
    uint64_t heldFill = 0;           // extra buffer from waiting for the DAW
    bool transportWasOn = false;
    std::atomic<bool> transportRolling{false};   // started by us
    bool startPending = false;       // stream not begun, transport comes first
    bool holding = false;            // start requested, waiting for it
    jack_nframes_t holdFrame = 0;
    uint32_t holdWaited = 0;
    uint32_t dryFrames = 0;
    bool scorePlaying = false;
    uint64_t anchorFrame = 0;        // timeline frame ...
    int64_t anchorPosition = 0;      // ... and its position in the score
    double fillSum = 0.0;
    uint64_t fillFrames = 0;
    double fillReference = -1.0;
    bool settled = false;

    // ---- worker thread, under mutex ----
    void runWorker();
    void service();
    bool openClient();
    bool openWithLoadedApi();
    void closeClient();
    void updateKernel();
    void updatePorts(Channel& c);
    std::string uniqueName(const Channel& c) const;
    void waitForCallback() const;
    void removeChannel(Channel* c);

    mutable std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    JackApi api;
    jack_client_t* client = nullptr;
    std::string clientName;
    double jackRate = 0.0;
    Clock::time_point lastAttempt{};
    std::vector<Channel*> channels;
    std::vector<std::unique_ptr<ResampleKernel>> kernels;
    std::thread worker;
};
