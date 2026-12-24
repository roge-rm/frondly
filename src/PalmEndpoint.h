#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "sync/Link.h"

class QSerialPort;

// Leaves each NetSync header in the pipe by itself until the port takes it, as Palm Desktop sends it in a USB
// packet of its own.
class UsbPalmStream final : public frondSync::SyncStream {
 public:
    UsbPalmStream(frondSync::SyncStream& stream, const frondSync::SyncPipe& pipe) : stream(stream), pipe(pipe) {}
    long Read(uint8_t* out, size_t max, int timeoutMs) override { return stream.Read(out, max, timeoutMs); }
    bool Write(const uint8_t* data, size_t size) override {
        constexpr size_t header = 6;
        if (size <= header || data[0] != 1) return stream.Write(data, size);  // SLP starts with BE
        if (!stream.Write(data, header)) return false;
        while (!stream.Drained()) {
            if (pipe.Closed()) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return stream.Write(data + header, size - header);
    }
    bool Drained() override { return stream.Drained(); }
    void Flush() override { stream.Flush(); }
    void Abort() override { stream.Abort(); }

 private:
    frondSync::SyncStream& stream;
    const frondSync::SyncPipe& pipe;
};

// Frond's SyncEndpoint, with a serial port that follows the rate the handheld agrees to.
// Everything but the callbacks in rate is for the port's thread, and Stop for any one thread.
class PalmEndpoint {
 public:
    PalmEndpoint() = default;
    ~PalmEndpoint() { Stop(); }
    PalmEndpoint(const PalmEndpoint&) = delete;
    PalmEndpoint& operator=(const PalmEndpoint&) = delete;

    // maxRate is the most the serial port can do.
    void Start(frondSync::Transport value, uint32_t maxRate = frondSync::SerialRate::startRate) {
        using namespace frondSync;
        Stop();
        transport = value;
        pipe = std::make_shared<SyncPipe>();
        end = std::make_unique<SyncPipe::End>(pipe);
        stop = finished = false;
        wanted = 0;
        step = Step::idle;
        rate = {};
        rate.maxRate = maxRate;
        rate.agreed = [this](uint32_t agreed) { return change(agreed); };
        rate.ended = [this] { change(SerialRate::startRate); };
        SyncManager::Get().EndpointOpened(transport);
        thread = std::thread([this] {
            auto& manager = SyncManager::Get();
            try {
                UsbPalmStream usb(*end, *pipe);
                manager.Serve(transport == Transport::usb ? static_cast<SyncStream&>(usb) : *end, transport, stop,
                              transport == Transport::serial ? &rate : nullptr);
            } catch (const std::exception& error) {
                manager.Update([&](SyncStatus& status) {
                    status.state = SyncStatus::State::failed;
                    status.transport = TransportName(transport);
                    status.message = error.what();
                    ++status.syncs;
                });
            }
            finished = true;
        });
    }

    void Stop() {
        if (!pipe) return;
        {
            std::lock_guard lock(mutex);
            stop = true;
        }
        changed.notify_all();
        end->Abort();
        if (thread.joinable()) thread.join();
        frondSync::SyncManager::Get().EndpointClosed(transport);
        end.reset();
        pipe.reset();
    }

    bool Running() const { return bool(pipe); }
    bool Finished() const { return finished; }
    frondSync::SyncPipe* Pipe() const { return pipe.get(); }

    // Changes the port's rate when the engine asks. Call it often, after moving the pipe's data to the port.
    // Defined in SerialPortRate.h.
    void FollowRate(QSerialPort& port);

 private:
    using Clock = std::chrono::steady_clock;
    enum class Step { idle, draining, settling };
    static constexpr std::chrono::milliseconds drainTime{50}, settleTime{50}, drainLimit{1000};

    // On the engine's thread. Waits for FollowRate, or for Stop as the port is gone by then.
    bool change(uint32_t next) {
        std::unique_lock lock(mutex);
        done.reset();
        wanted = next;
        changed.wait(lock, [this] { return done || stop; });
        wanted = 0;
        return done.value_or(false);
    }

    bool sent(QSerialPort& port) const;
    void answer(bool ok) {
        step = Step::idle;
        {
            std::lock_guard lock(mutex);
            done = ok;
            wanted = 0;
        }
        changed.notify_all();
    }

    std::shared_ptr<frondSync::SyncPipe> pipe;
    std::unique_ptr<frondSync::SyncPipe::End> end;
    std::atomic<bool> stop{false}, finished{false};
    std::thread thread;
    frondSync::Transport transport{frondSync::Transport::serial};
    frondSync::SerialRate rate;

    std::mutex mutex;
    std::condition_variable changed;
    uint32_t wanted{0};  // zero when the engine isn't waiting
    std::optional<bool> done;

    Step step{Step::idle};
    Clock::time_point started, since;
};
