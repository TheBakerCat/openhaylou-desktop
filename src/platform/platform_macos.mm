/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#if defined(__APPLE__)

#include "platform/platform_bridge.hpp"
#include "phon/device_registry.hpp"

#import <CoreAudio/CoreAudio.h>
#import <CoreBluetooth/CoreBluetooth.h>
#import <Foundation/Foundation.h>
#import <IOBluetooth/IOBluetooth.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

namespace openhaylou::desktop::platform::detail {

// Pure C++ shared channel state (never holds Objective-C pointers; safe across all threads).
struct RfcommSharedState {
    std::mutex mutex;
    std::condition_variable cv;
    std::deque<uint8_t> rx_queue;
    BluetoothRFCOMMMTU mtu = 128;

    bool open_done = false;
    bool open_ok = false;
    bool closed = false;
    bool abandoned = false;

    bool write_done = false;
    IOReturn write_status = kIOReturnSuccess;
    std::shared_ptr<std::vector<uint8_t>> active_write_buf;

    // Invoked exclusively on the main dispatch queue to erase the channel slot
    std::function<void()> on_runloop_cleanup;
};

struct SdpSharedState {
    std::mutex mutex;
    std::condition_variable cv;
    std::array<uint8_t, 16> uuid_bytes{};
    bool has_uuid_128 = false;
    uint16_t short_uuid = 0;
    BluetoothRFCOMMChannelID resolved_channel = 0;
    bool done = false;
};

} // namespace openhaylou::desktop::platform::detail

@interface OpenHaylouMacRfcommDelegate : NSObject <IOBluetoothRFCOMMChannelDelegate> {
@private
    std::shared_ptr<openhaylou::desktop::platform::detail::RfcommSharedState> state_;
}
- (instancetype)initWithState:(std::shared_ptr<openhaylou::desktop::platform::detail::RfcommSharedState>)state;
@end

@implementation OpenHaylouMacRfcommDelegate

- (instancetype)initWithState:(std::shared_ptr<openhaylou::desktop::platform::detail::RfcommSharedState>)state {
    self = [super init];
    if (self) {
        state_ = std::move(state);
    }
    return self;
}

- (void)rfcommChannelOpenComplete:(IOBluetoothRFCOMMChannel*)rfcommChannel
                           status:(IOReturn)error {
    // IOBluetoothRFCOMMChannel holds an unretained delegate pointer; pin `self` strongly for method scope.
    OpenHaylouMacRfcommDelegate* __strong keep_self = self;
    (void)keep_self;
    auto state = state_;
    if (!state) {
        return;
    }

    bool should_cleanup = false;
    std::function<void()> cleanup_cb;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (state->abandoned || state->closed || error != kIOReturnSuccess || rfcommChannel == nil) {
            state->open_ok = false;
            state->closed = true;
            should_cleanup = true;
            cleanup_cb = state->on_runloop_cleanup;
            state->on_runloop_cleanup = nullptr;
        } else {
            state->mtu = std::max<BluetoothRFCOMMMTU>(128, [rfcommChannel getMTU]);
            state->open_ok = true;
        }
        state->open_done = true;
    }
    state->cv.notify_all();

    if (should_cleanup) {
        if (rfcommChannel) {
            [rfcommChannel setDelegate:nil];
            [rfcommChannel closeChannel];
        }
        if (cleanup_cb) {
            cleanup_cb();
        }
    }
}

- (void)rfcommChannelData:(IOBluetoothRFCOMMChannel*)rfcommChannel
                     data:(void*)dataPointer
                   length:(size_t)dataLength {
    (void)rfcommChannel;
    OpenHaylouMacRfcommDelegate* __strong keep_self = self;
    (void)keep_self;
    auto state = state_;
    if (!state || !dataPointer || dataLength == 0) {
        return;
    }
    const auto* bytes = static_cast<const uint8_t*>(dataPointer);
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (!state->closed) {
            state->rx_queue.insert(state->rx_queue.end(), bytes, bytes + dataLength);
        }
    }
    state->cv.notify_all();
}

- (void)rfcommChannelClosed:(IOBluetoothRFCOMMChannel*)rfcommChannel {
    (void)rfcommChannel;
    OpenHaylouMacRfcommDelegate* __strong keep_self = self;
    (void)keep_self;
    auto state = state_;
    if (!state) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->closed = true;
        state->write_done = true;
        state->write_status = kIOReturnNotOpen;
        state->active_write_buf.reset();
        if (!state->open_done) {
            state->open_ok = false;
            state->open_done = true;
        }
    }
    state->cv.notify_all();
}

- (void)rfcommChannelWriteComplete:(IOBluetoothRFCOMMChannel*)rfcommChannel
                            refcon:(void*)refcon
                            status:(IOReturn)error {
    (void)rfcommChannel;
    (void)refcon;
    OpenHaylouMacRfcommDelegate* __strong keep_self = self;
    (void)keep_self;
    auto state = state_;
    if (!state) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->write_status = error;
        state->write_done = true;
        state->active_write_buf.reset();
    }
    state->cv.notify_all();
}

- (void)rfcommChannelWriteComplete:(IOBluetoothRFCOMMChannel*)rfcommChannel
                            refcon:(void*)refcon
                            status:(IOReturn)error
                      bytesWritten:(size_t)length {
    (void)length;
    [self rfcommChannelWriteComplete:rfcommChannel refcon:refcon status:error];
}

@end

namespace openhaylou::desktop::platform::detail {

inline BluetoothRFCOMMChannelID resolve_rfcomm_channel_from_sdp_records(
    IOBluetoothDevice* device,
    uint16_t short_uuid,
    bool has_uuid_128,
    const std::array<uint8_t, 16>& uuid_bytes) {
    if (!device) {
        return 0;
    }

    IOBluetoothSDPUUID* uuid16 = (short_uuid != 0) ? [IOBluetoothSDPUUID uuid16:short_uuid] : nil;
    IOBluetoothSDPUUID* uuid128 =
        has_uuid_128 ? [IOBluetoothSDPUUID uuidWithBytes:uuid_bytes.data() length:16] : nil;

    auto extract_ch = [](IOBluetoothSDPServiceRecord* rec) -> BluetoothRFCOMMChannelID {
        if (!rec) {
            return 0;
        }
        BluetoothRFCOMMChannelID ch = 0;
        if ([rec getRFCOMMChannelID:&ch] == kIOReturnSuccess && ch != 0) {
            return ch;
        }
        return 0;
    };

    if (uuid16) {
        if (BluetoothRFCOMMChannelID ch = extract_ch([device getServiceRecordForUUID:uuid16])) {
            return ch;
        }
    }
    if (uuid128) {
        if (BluetoothRFCOMMChannelID ch = extract_ch([device getServiceRecordForUUID:uuid128])) {
            return ch;
        }
    }

    // Fallback: inspect all SDP attributes across `device.services` via `matchesUUID16:` / `hasServiceFromArray:`
    NSArray* services = [device services];
    if (services) {
        NSMutableArray* check_arr = [NSMutableArray array];
        if (uuid16) {
            [check_arr addObject:uuid16];
        }
        if (uuid128) {
            [check_arr addObject:uuid128];
        }
        for (id item in services) {
            if (![item isKindOfClass:[IOBluetoothSDPServiceRecord class]]) {
                continue;
            }
            IOBluetoothSDPServiceRecord* rec = static_cast<IOBluetoothSDPServiceRecord*>(item);
            const bool matched =
                (short_uuid != 0 && [rec matchesUUID16:short_uuid]) ||
                ([check_arr count] > 0 && [rec hasServiceFromArray:check_arr]);
            if (matched) {
                if (BluetoothRFCOMMChannelID ch = extract_ch(rec)) {
                    return ch;
                }
            }
        }
    }
    return 0;
}

} // namespace openhaylou::desktop::platform::detail

@interface OpenHaylouMacSdpTarget : NSObject <IOBluetoothDeviceAsyncCallbacks> {
@private
    std::shared_ptr<openhaylou::desktop::platform::detail::SdpSharedState> state_;
    NSMutableSet* __weak owner_set_;
}
- (instancetype)initWithState:(std::shared_ptr<openhaylou::desktop::platform::detail::SdpSharedState>)state
                     ownerSet:(NSMutableSet*)ownerSet;
@end

@implementation OpenHaylouMacSdpTarget

- (instancetype)initWithState:(std::shared_ptr<openhaylou::desktop::platform::detail::SdpSharedState>)state
                     ownerSet:(NSMutableSet*)ownerSet {
    self = [super init];
    if (self) {
        state_ = std::move(state);
        owner_set_ = ownerSet;
    }
    return self;
}

- (void)remoteNameRequestComplete:(IOBluetoothDevice*)device status:(IOReturn)status {
    (void)device;
    (void)status;
}

- (void)connectionComplete:(IOBluetoothDevice*)device status:(IOReturn)status {
    (void)device;
    (void)status;
}

- (void)sdpQueryComplete:(IOBluetoothDevice*)device status:(IOReturn)status {
    OpenHaylouMacSdpTarget* __strong keep_self = self;
    (void)keep_self;
    auto state = state_;
    if (state) {
        BluetoothRFCOMMChannelID found_ch = 0;
        if (status == kIOReturnSuccess && device != nil) {
            found_ch = openhaylou::desktop::platform::detail::resolve_rfcomm_channel_from_sdp_records(
                device, state->short_uuid, state->has_uuid_128, state->uuid_bytes);
        }
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->resolved_channel = found_ch;
            state->done = true;
        }
        state->cv.notify_all();
    }
    NSMutableSet* strong_set = owner_set_;
    if (strong_set) {
        [strong_set removeObject:self];
    }
}

@end

namespace openhaylou::desktop::platform {

namespace {

bool parse_uuid_bytes_128(std::string_view uuid_str, std::array<uint8_t, 16>& out_bytes) {
    std::string hex;
    hex.reserve(32);
    for (char c : uuid_str) {
        if (c == '-') {
            continue;
        }
        if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
        hex.push_back(c);
    }
    if (hex.size() != 32) {
        return false;
    }
    for (size_t i = 0; i < 16; ++i) {
        unsigned int byte_val = 0;
        if (std::sscanf(hex.substr(i * 2, 2).c_str(), "%02x", &byte_val) != 1) {
            return false;
        }
        out_bytes[i] = static_cast<uint8_t>(byte_val);
    }
    return true;
}


// Exclusively mutated and destroyed on the main dispatch queue.
// Zero Objective-C IOBluetooth objects ever escape the main queue context.
struct RunLoopObjcRegistry : std::enable_shared_from_this<RunLoopObjcRegistry> {
    struct ChannelSlot {
        IOBluetoothRFCOMMChannel* channel = nil;
        OpenHaylouMacRfcommDelegate* delegate = nil;
    };
    std::unordered_map<uint64_t, ChannelSlot> channels;
    NSMutableSet* sdp_targets = [[NSMutableSet alloc] init];

    void close_and_remove_channel(uint64_t handle_id) {
        auto it = channels.find(handle_id);
        if (it == channels.end()) {
            return;
        }
        IOBluetoothRFCOMMChannel* ch = it->second.channel;
        OpenHaylouMacRfcommDelegate* del = it->second.delegate;
        it->second.channel = nil;
        it->second.delegate = nil;
        channels.erase(it);

        if (ch) {
            [ch setDelegate:nil];
            [ch closeChannel];
        }
        (void)del;
    }

    void close_all() {
        for (auto& [id_key, slot] : channels) {
            (void)id_key;
            if (slot.channel) {
                [slot.channel setDelegate:nil];
                [slot.channel closeChannel];
                slot.channel = nil;
            }
            slot.delegate = nil;
        }
        channels.clear();
        if (sdp_targets) {
            [sdp_targets removeAllObjects];
            sdp_targets = nil;
        }
    }
};

// IOBluetooth dispatcher using the main dispatch queue.
// CRITICAL DESIGN: macOS IOBluetooth delivers `rfcommChannelOpenComplete:`,
// `sdpQueryComplete:`, and other XPC/Mach callbacks on `dispatch_get_main_queue()` /
// `CFRunLoopGetMain()`, NOT on a private background thread's CFRunLoop. All IOBluetooth
// async operations (openRFCOMMChannelAsync, performSDPQuery, writeAsync) must therefore
// be initiated from the main queue so their delegate callbacks fire reliably.
// SDL3 on macOS pumps the Cocoa NSRunLoop which inherently services dispatch_get_main_queue().
//
// CRITICAL INVARIANTS:
// 1. NEVER captures caller stack memory (`[&]`) across `dispatch_async`. All shared task boxes
//    are heap-allocated via `std::shared_ptr` so a timed-out caller returning early cannot cause UAR/UAF.
// 2. NEVER executes blocking `openRFCOMMChannelSync:` or `writeSync:` on the main queue, and NEVER
//    uses `dispatch_sync(dispatch_get_main_queue(), ...)` from worker teardown (preventing main-join deadlocks).
class MacBluetoothRunLoopWorker {
public:
    MacBluetoothRunLoopWorker() = default;

    ~MacBluetoothRunLoopWorker() {
        stop();
    }

    MacBluetoothRunLoopWorker(const MacBluetoothRunLoopWorker&) = delete;
    MacBluetoothRunLoopWorker& operator=(const MacBluetoothRunLoopWorker&) = delete;

    void ensure_started() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (started_) {
            return;
        }
        stop_requested_.store(false, std::memory_order_release);
        registry_ = std::make_shared<RunLoopObjcRegistry>();
        started_ = true;
    }

    void stop() {
        std::shared_ptr<RunLoopObjcRegistry> reg_to_cleanup;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!started_) {
                return;
            }
            stop_requested_.store(true, std::memory_order_release);
            reg_to_cleanup = std::move(registry_);
            started_ = false;
        }
        if (reg_to_cleanup) {
            if ([NSThread isMainThread]) {
                @autoreleasepool {
                    reg_to_cleanup->close_all();
                }
            } else {
                // Async cleanup owns `reg_to_cleanup` by value — never deadlocks if main thread is joining us.
                dispatch_async(dispatch_get_main_queue(), ^{
                    @autoreleasepool {
                        reg_to_cleanup->close_all();
                    }
                });
            }
        }
    }

    // Posts a heap-owned closure onto the main dispatch queue. Never blocks; returns false if stopped.
    bool post(std::function<void(RunLoopObjcRegistry&)> fn) {
        ensure_started();
        std::lock_guard<std::mutex> lock(mutex_);
        if (!started_ || stop_requested_.load(std::memory_order_acquire) || !registry_) {
            return false;
        }
        auto reg = registry_;
        auto heap_fn = std::make_shared<std::function<void(RunLoopObjcRegistry&)>>(std::move(fn));
        dispatch_async(dispatch_get_main_queue(), ^{
            @autoreleasepool {
                (*heap_fn)(*reg);
            }
        });
        return true;
    }

    // Executes a value-returning heap closure on the main dispatch queue with a caller-side timeout.
    // Even if `timeout_ms` expires and the caller returns early, `SharedBox` and `fn_holder` remain
    // valid on the heap until the main queue block finishes — zero stack references exist.
    template <typename T>
    bool run_value_with_timeout(
        std::function<T(RunLoopObjcRegistry&)> work_fn,
        uint32_t timeout_ms,
        T& out_value) {
        struct SharedBox {
            std::mutex m;
            std::condition_variable cv;
            bool completed = false;
            bool timed_out = false;
            std::optional<T> value;
        };
        auto box = std::make_shared<SharedBox>();
        auto fn_holder = std::make_shared<std::function<T(RunLoopObjcRegistry&)>>(std::move(work_fn));

        const bool posted = post([box, fn_holder](RunLoopObjcRegistry& reg) {
            T produced = (*fn_holder)(reg);
            {
                std::lock_guard<std::mutex> lk(box->m);
                if (!box->timed_out) {
                    box->value = std::move(produced);
                }
                box->completed = true;
            }
            box->cv.notify_all();
        });
        if (!posted) {
            return false;
        }

        std::unique_lock<std::mutex> lk(box->m);
        const bool finished = box->cv.wait_for(
            lk,
            std::chrono::milliseconds(timeout_ms),
            [&box] { return box->completed; });
        if (!finished || !box->value.has_value()) {
            box->timed_out = true;
            return false;
        }
        out_value = std::move(*box->value);
        return true;
    }

    uint64_t next_handle_id() {
        return next_id_.fetch_add(1, std::memory_order_relaxed);
    }

private:
    std::mutex mutex_;
    bool started_ = false;
    std::atomic<bool> stop_requested_{false};
    std::shared_ptr<RunLoopObjcRegistry> registry_;
    std::atomic<uint64_t> next_id_{1};
};

class MacRfcommStream final : public IRfcommStream {
public:
    MacRfcommStream(
        uint64_t handle_id,
        std::shared_ptr<detail::RfcommSharedState> state,
        std::shared_ptr<MacBluetoothRunLoopWorker> rl_worker)
        : handle_id_(handle_id),
          state_(std::move(state)),
          rl_worker_(std::move(rl_worker)) {}

    ~MacRfcommStream() override {
        close();
    }

    bool is_open() const override {
        if (!state_) {
            return false;
        }
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->open_ok && !state_->closed;
    }

    ptrdiff_t write(const uint8_t* data, size_t len) override {
        if (!data || !state_ || !rl_worker_) {
            return -1;
        }
        if (len == 0) {
            return 0;
        }

        BluetoothRFCOMMMTU mtu = 128;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->open_ok || state_->closed) {
                return -1;
            }
            mtu = std::max<BluetoothRFCOMMMTU>(128, state_->mtu);
        }

        auto payload = std::make_shared<std::vector<uint8_t>>(data, data + len);
        const uint64_t hid = handle_id_;
        auto shared = state_;
        size_t sent = 0;

        while (sent < payload->size()) {
            const UInt16 chunk = static_cast<UInt16>(std::min<size_t>(payload->size() - sent, mtu));
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                if (shared->closed) {
                    return sent > 0 ? static_cast<ptrdiff_t>(sent) : -1;
                }
                shared->write_done = false;
                shared->write_status = kIOReturnError;
                shared->active_write_buf = payload;
            }

            const size_t chunk_offset = sent;
            const bool posted = rl_worker_->post(
                [hid, shared, payload, chunk_offset, chunk](RunLoopObjcRegistry& reg) {
                    auto it = reg.channels.find(hid);
                    if (it == reg.channels.end() || !it->second.channel || ![it->second.channel isOpen]) {
                        {
                            std::lock_guard<std::mutex> lk(shared->mutex);
                            shared->closed = true;
                            shared->write_status = kIOReturnNotOpen;
                            shared->write_done = true;
                            shared->active_write_buf.reset();
                        }
                        shared->cv.notify_all();
                        return;
                    }
                    const IOReturn kr = [it->second.channel writeAsync:payload->data() + chunk_offset
                                                                length:chunk
                                                                refcon:nullptr];
                    if (kr != kIOReturnSuccess) {
                        {
                            std::lock_guard<std::mutex> lk(shared->mutex);
                            shared->write_status = kr;
                            shared->write_done = true;
                            shared->active_write_buf.reset();
                        }
                        shared->cv.notify_all();
                    }
                });

            if (!posted) {
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->active_write_buf.reset();
                return sent > 0 ? static_cast<ptrdiff_t>(sent) : -1;
            }

            std::unique_lock<std::mutex> lock(shared->mutex);
            const bool completed = shared->cv.wait_for(
                lock,
                std::chrono::milliseconds(3000),
                [&shared] { return shared->write_done || shared->closed; });
            if (!completed || shared->closed || shared->write_status != kIOReturnSuccess) {
                return sent > 0 ? static_cast<ptrdiff_t>(sent) : -1;
            }
            sent += chunk;
        }
        return static_cast<ptrdiff_t>(sent);
    }

    ptrdiff_t read(uint8_t* buffer, size_t max_len, uint32_t timeout_ms) override {
        if (!state_ || !buffer || max_len == 0) {
            return -1;
        }
        std::unique_lock<std::mutex> lock(state_->mutex);
        if (state_->rx_queue.empty() && !state_->closed && timeout_ms > 0) {
            auto shared = state_;
            state_->cv.wait_for(
                lock,
                std::chrono::milliseconds(timeout_ms),
                [&shared] { return !shared->rx_queue.empty() || shared->closed; });
        }
        if (state_->rx_queue.empty()) {
            return state_->closed ? -1 : 0;
        }
        const size_t n = std::min(max_len, state_->rx_queue.size());
        for (size_t i = 0; i < n; ++i) {
            buffer[i] = state_->rx_queue.front();
            state_->rx_queue.pop_front();
        }
        return static_cast<ptrdiff_t>(n);
    }

    void close() override {
        const uint64_t hid = handle_id_.exchange(0, std::memory_order_acq_rel);
        if (state_) {
            {
                std::lock_guard<std::mutex> lock(state_->mutex);
                state_->closed = true;
                state_->abandoned = true;
                state_->on_runloop_cleanup = nullptr;
            }
            state_->cv.notify_all();
        }
        if (hid != 0 && rl_worker_) {
            // Unconditionally schedule `[ch setDelegate:nil]; [ch closeChannel];` on the RunLoop thread
            // so `OpenHaylouMacRfcommDelegate` is NEVER freed before `setDelegate:nil` completes.
            rl_worker_->post([hid](RunLoopObjcRegistry& reg) {
                reg.close_and_remove_channel(hid);
            });
        }
    }

private:
    std::atomic<uint64_t> handle_id_{0};
    std::shared_ptr<detail::RfcommSharedState> state_;
    std::shared_ptr<MacBluetoothRunLoopWorker> rl_worker_;
};

} // namespace
} // namespace openhaylou::desktop::platform

namespace openhaylou::desktop::platform::detail {

inline std::string ble_runtime_token_for_uuid(NSUUID* uuid) {
    if (!uuid) {
        return "mac_ble_0";
    }
    const char* utf8 = [[uuid UUIDString] UTF8String];
    uint64_t hash = 14695981039346656037ULL;
    if (utf8) {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8); *p; ++p) {
            hash ^= *p;
            hash *= 1099511628211ULL;
        }
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "mac_ble_%016llx", static_cast<unsigned long long>(hash));
    return std::string(buf);
}

struct MacBleGattConnection {
    std::mutex mutex;
    std::condition_variable cv;
    bool connected = false;
    bool ready = false;
    bool closed = false;
    bool write_pending = false;
    bool write_ok = false;
    uint32_t timed_out_cmd_writes = 0;
    bool read_pending = false;
    std::vector<uint8_t> read_bytes;
    size_t max_write_no_rsp = 180;
    int notify_pending = 0;
    std::string error_msg;

    std::function<void(const uint8_t*, size_t)> on_notification;
    std::function<void()> on_closed;

    dispatch_queue_t queue = nullptr;
    __strong CBCentralManager* central = nil;
    __strong CBPeripheral* peripheral = nil;
    __strong CBCharacteristic* cmd_char = nil;
    __strong CBCharacteristic* telem_char = nil;
    __strong CBCharacteristic* ota_char = nil;
};

struct MacBleCentralState {
    std::mutex mutex;
    bool adapter_state_initialized = false;
    bool powered_on = false;
    bool scan_requested = false;
    std::unordered_map<std::string, PairedBtDevice> discovered_phon;
    std::function<void(std::vector<PairedBtDevice>)> on_devices_updated;
    std::function<void(bool)> on_adapter_state_changed;
    std::weak_ptr<MacBleGattConnection> active_conn;
};

} // namespace openhaylou::desktop::platform::detail

@interface OpenHaylouMacBleCentral : NSObject <CBCentralManagerDelegate, CBPeripheralDelegate>
- (instancetype)initWithState:(std::shared_ptr<openhaylou::desktop::platform::detail::MacBleCentralState>)state
                        queue:(dispatch_queue_t)queue;
- (CBCentralManager*)centralManager;
- (void)startScan;
- (void)stopScan;
- (CBPeripheral*)peripheralForToken:(const std::string&)token;
- (void)refreshConnectedPhon;
- (std::shared_ptr<openhaylou::desktop::platform::detail::MacBleGattConnection>)activeConnectionForPeripheral:(CBPeripheral*)peripheral;
@end

@implementation OpenHaylouMacBleCentral {
    std::weak_ptr<openhaylou::desktop::platform::detail::MacBleCentralState> _state;
    dispatch_queue_t _queue;
    CBCentralManager* _central;
    NSMutableDictionary<NSString*, CBPeripheral*>* _peripherals;
    CBUUID* _svcUuid;
    CBUUID* _cmdUuid;
    CBUUID* _telemUuid;
    CBUUID* _otaUuid;
}

- (instancetype)initWithState:(std::shared_ptr<openhaylou::desktop::platform::detail::MacBleCentralState>)state
                        queue:(dispatch_queue_t)queue {
    self = [super init];
    if (self) {
        _state = state;
        _queue = queue;
        _peripherals = [NSMutableDictionary dictionary];
        _svcUuid = [CBUUID UUIDWithString:[NSString stringWithUTF8String:std::string(phon::kPhonServiceUuid).c_str()]];
        _cmdUuid = [CBUUID UUIDWithString:[NSString stringWithUTF8String:std::string(phon::kPhonCommandUuid).c_str()]];
        _telemUuid = [CBUUID UUIDWithString:[NSString stringWithUTF8String:std::string(phon::kPhonTelemetryUuid).c_str()]];
        _otaUuid = [CBUUID UUIDWithString:[NSString stringWithUTF8String:std::string(phon::kPhonOtaUuid).c_str()]];
        _central = [[CBCentralManager alloc] initWithDelegate:self queue:_queue];
    }
    return self;
}

- (CBCentralManager*)centralManager {
    return _central;
}

- (CBPeripheral*)peripheralForToken:(const std::string&)token {
    NSString* key = [NSString stringWithUTF8String:token.c_str()];
    return key ? _peripherals[key] : nil;
}

- (void)recordPhonPeripheral:(CBPeripheral*)peripheral
                        beacon:(const phon::PhonBeaconInfo&)beacon
                     localName:(NSString*)localName
                          rssi:(int)rssi
                   isConnected:(bool)isConnected {
    auto state = _state.lock();
    if (!state || !peripheral) {
        return;
    }
    const std::string token = openhaylou::desktop::platform::detail::ble_runtime_token_for_uuid(peripheral.identifier);
    NSString* key = [NSString stringWithUTF8String:token.c_str()];
    if (key) {
        _peripherals[key] = peripheral;
    }

    const bool has_local_name = (localName && [localName UTF8String] && localName.length > 0);
    const std::string fallback_name =
        (beacon.has_manufacturer_beacon && beacon.matched_model == phon::ModelId::S40)
            ? "Phon-S40"
            : "Phon Device";
    const std::string rawName = has_local_name ? [localName UTF8String] : fallback_name;
    openhaylou::desktop::platform::PairedBtDevice dev;
    dev.device_token = token;
    dev.display_name = openhaylou::desktop::platform::sanitize_device_label(rawName, fallback_name);
    dev.redacted_address = std::string(phon::kRedactedMacPlaceholder);
    dev.is_connected = isConnected;
    dev.is_haylou_candidate = true;
    dev.rssi_dbm = (rssi == 127) ? 0 : rssi;
    dev.firmware_flavor = phon::FirmwareFlavor::Phon;
    dev.phon_beacon = beacon;
    {
        std::string lower_name = dev.display_name;
        std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (beacon.has_manufacturer_beacon) {
            if (beacon.model_id == 0u && lower_name.find("s35") == std::string::npos) {
                dev.model_hint = phon::ModelId::Unknown;
            } else {
                dev.model_hint = static_cast<phon::ModelId>(beacon.model_id);
            }
        } else {
            dev.model_hint = (lower_name.find("s40") != std::string::npos)
                ? phon::ModelId::S40
                : phon::ModelId::Unknown;
        }
    }

    std::function<void(std::vector<openhaylou::desktop::platform::PairedBtDevice>)> cb;
    std::vector<openhaylou::desktop::platform::PairedBtDevice> list;
    {
        std::lock_guard<std::mutex> lk(state->mutex);
        auto it = state->discovered_phon.find(token);
        bool changed = (it == state->discovered_phon.end()) ||
                       (it->second.display_name != dev.display_name) ||
                       (it->second.is_connected != dev.is_connected) ||
                       (!it->second.phon_beacon.has_value()) ||
                       (it->second.phon_beacon->beacon_flags != beacon.beacon_flags);
        state->discovered_phon[token] = dev;
        if (changed && state->on_devices_updated) {
            cb = state->on_devices_updated;
            list.reserve(state->discovered_phon.size());
            for (const auto& kv : state->discovered_phon) {
                list.push_back(kv.second);
            }
        }
    }
    if (cb) {
        cb(std::move(list));
    }
}

- (void)refreshConnectedPhon {
    if (_central.state != CBManagerStatePoweredOn) {
        return;
    }
    NSArray<CBPeripheral*>* connected = [_central retrieveConnectedPeripheralsWithServices:@[_svcUuid]];
    for (CBPeripheral* p in connected) {
        NSString* pname = (p.name && p.name.length > 0) ? p.name : nil;
        const char* nameUtf8 = pname ? [pname UTF8String] : "";
        auto beacon = phon::parse_phon_advertisement({}, true, nameUtf8);
        if (beacon.ok()) {
            [self recordPhonPeripheral:p beacon:*beacon.value localName:pname rssi:0 isConnected:true];
        }
    }
}

- (void)startScan {
    auto state = _state.lock();
    if (state) {
        std::lock_guard<std::mutex> lk(state->mutex);
        state->scan_requested = true;
    }
    if (_central.state == CBManagerStatePoweredOn) {
        [self refreshConnectedPhon];
        [_central scanForPeripheralsWithServices:nil
                                         options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @YES}];
    }
}

- (void)stopScan {
    auto state = _state.lock();
    if (state) {
        std::lock_guard<std::mutex> lk(state->mutex);
        state->scan_requested = false;
    }
    if (_central.state == CBManagerStatePoweredOn) {
        [_central stopScan];
    }
}

- (void)centralManagerDidUpdateState:(CBCentralManager*)central {
    auto state = _state.lock();
    if (!state) {
        return;
    }
    if (central.state == CBManagerStateUnknown) {
        return;
    }
    const bool poweredOn = (central.state == CBManagerStatePoweredOn);
    bool wantScan = false;
    bool reportState = false;
    bool hadDiscovered = false;
    std::shared_ptr<openhaylou::desktop::platform::detail::MacBleGattConnection> activeConn;
    std::function<void(bool)> adapterCb;
    std::function<void(std::vector<openhaylou::desktop::platform::PairedBtDevice>)> devicesCb;
    {
        std::lock_guard<std::mutex> lk(state->mutex);
        const bool changed = !state->adapter_state_initialized || (state->powered_on != poweredOn);
        state->adapter_state_initialized = true;
        state->powered_on = poweredOn;
        wantScan = state->scan_requested;
        if (!poweredOn) {
            activeConn = state->active_conn.lock();
            state->active_conn.reset();
            hadDiscovered = !state->discovered_phon.empty();
            state->discovered_phon.clear();
            if (hadDiscovered) {
                devicesCb = state->on_devices_updated;
            }
        }
        if (changed && state->on_adapter_state_changed) {
            adapterCb = state->on_adapter_state_changed;
            reportState = true;
        }
    }
    if (!poweredOn) {
        [_peripherals removeAllObjects];
        if (activeConn) {
            std::function<void()> closedCb;
            {
                std::lock_guard<std::mutex> clk(activeConn->mutex);
                if (!activeConn->closed) {
                    activeConn->closed = true;
                    activeConn->connected = false;
                    activeConn->ready = false;
                    activeConn->write_pending = false;
                    activeConn->timed_out_cmd_writes = 0;
                    activeConn->read_pending = false;
                    if (activeConn->error_msg.empty()) {
                        activeConn->error_msg = "Bluetooth is turned off";
                    }
                    closedCb = std::move(activeConn->on_closed);
                    activeConn->on_notification = nullptr;
                }
            }
            activeConn->cv.notify_all();
            if (closedCb) {
                closedCb();
            }
        }
        if (devicesCb) {
            devicesCb({});
        }
    } else if (wantScan) {
        [self refreshConnectedPhon];
        [central scanForPeripheralsWithServices:nil
                                        options:@{CBCentralManagerScanOptionAllowDuplicatesKey: @YES}];
    }
    if (reportState && adapterCb) {
        adapterCb(poweredOn);
    }
}

- (void)centralManager:(CBCentralManager*)central
 didDiscoverPeripheral:(CBPeripheral*)peripheral
     advertisementData:(NSDictionary<NSString*, id>*)advertisementData
                  RSSI:(NSNumber*)RSSI {
    (void)central;
    NSData* mfgData = advertisementData[CBAdvertisementDataManufacturerDataKey];
    std::vector<uint8_t> mfgPayload0x464F;
    if ([mfgData isKindOfClass:[NSData class]] && mfgData.length >= 2) {
        const auto* bytes = static_cast<const uint8_t*>(mfgData.bytes);
        const uint16_t companyId = static_cast<uint16_t>(bytes[0]) | (static_cast<uint16_t>(bytes[1]) << 8);
        if (companyId == phon::kPhonBleManufacturerId) {
            mfgPayload0x464F.assign(bytes + 2, bytes + mfgData.length);
        }
    }

    bool hasPhonUuid = false;
    NSArray<CBUUID*>* svcUuids = advertisementData[CBAdvertisementDataServiceUUIDsKey];
    if ([svcUuids isKindOfClass:[NSArray class]]) {
        for (CBUUID* u in svcUuids) {
            if ([u isEqual:_svcUuid]) {
                hasPhonUuid = true;
                break;
            }
        }
    }

    if (mfgPayload0x464F.empty() && !hasPhonUuid) {
        return;
    }

    NSString* localName = advertisementData[CBAdvertisementDataLocalNameKey];
    if (![localName isKindOfClass:[NSString class]] || localName.length == 0) {
        localName = peripheral.name;
    }
    const char* nameUtf8 = (localName && [localName UTF8String]) ? [localName UTF8String] : "";
    auto parsed = phon::parse_phon_advertisement(mfgPayload0x464F, hasPhonUuid, nameUtf8);
    if (!parsed.ok()) {
        return;
    }

    [self recordPhonPeripheral:peripheral
                          beacon:*parsed.value
                       localName:localName
                            rssi:[RSSI intValue]
                     isConnected:(peripheral.state == CBPeripheralStateConnected)];
}

- (std::shared_ptr<openhaylou::desktop::platform::detail::MacBleGattConnection>)activeConnectionForPeripheral:(CBPeripheral*)peripheral {
    auto state = _state.lock();
    if (!state) {
        return nullptr;
    }
    std::lock_guard<std::mutex> lk(state->mutex);
    auto conn = state->active_conn.lock();
    if (conn && conn->peripheral == peripheral) {
        return conn;
    }
    return nullptr;
}

- (void)centralManager:(CBCentralManager*)central didConnectPeripheral:(CBPeripheral*)peripheral {
    (void)central;
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(conn->mutex);
        conn->connected = true;
        conn->max_write_no_rsp = std::max<size_t>(
            20,
            static_cast<size_t>([peripheral maximumWriteValueLengthForType:CBCharacteristicWriteWithoutResponse]));
    }
    peripheral.delegate = self;
    [peripheral discoverServices:@[_svcUuid]];
}

- (void)centralManager:(CBCentralManager*)central
didFailToConnectPeripheral:(CBPeripheral*)peripheral
                     error:(NSError*)error {
    (void)central;
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    std::function<void()> closedCb;
    {
        std::lock_guard<std::mutex> lk(conn->mutex);
        conn->closed = true;
        conn->connected = false;
        conn->error_msg = error ? [error.localizedDescription UTF8String] : "BLE connect failed";
        closedCb = conn->on_closed;
    }
    conn->cv.notify_all();
    if (closedCb) {
        closedCb();
    }
}

- (void)centralManager:(CBCentralManager*)central
didDisconnectPeripheral:(CBPeripheral*)peripheral
                 error:(NSError*)error {
    (void)central;
    (void)error;
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    std::function<void()> closedCb;
    {
        std::lock_guard<std::mutex> lk(conn->mutex);
        conn->closed = true;
        conn->connected = false;
        conn->write_pending = false;
        conn->timed_out_cmd_writes = 0;
        conn->read_pending = false;
        closedCb = conn->on_closed;
    }
    conn->cv.notify_all();
    if (closedCb) {
        closedCb();
    }
}

- (void)peripheral:(CBPeripheral*)peripheral didDiscoverServices:(NSError*)error {
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    if (error) {
        std::lock_guard<std::mutex> lk(conn->mutex);
        conn->closed = true;
        conn->error_msg = [error.localizedDescription UTF8String];
        conn->cv.notify_all();
        return;
    }
    for (CBService* svc in peripheral.services) {
        if ([svc.UUID isEqual:_svcUuid]) {
            [peripheral discoverCharacteristics:@[_cmdUuid, _telemUuid, _otaUuid] forService:svc];
            return;
        }
    }
    std::lock_guard<std::mutex> lk(conn->mutex);
    conn->closed = true;
    conn->error_msg = "Phon service missing";
    conn->cv.notify_all();
}

- (void)peripheral:(CBPeripheral*)peripheral
didDiscoverCharacteristicsForService:(CBService*)service
             error:(NSError*)error {
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    if (error) {
        std::lock_guard<std::mutex> lk(conn->mutex);
        conn->closed = true;
        conn->error_msg = [error.localizedDescription UTF8String];
        conn->cv.notify_all();
        return;
    }
    CBCharacteristic* cmd = nil;
    CBCharacteristic* telem = nil;
    CBCharacteristic* ota = nil;
    for (CBCharacteristic* ch in service.characteristics) {
        if ([ch.UUID isEqual:_cmdUuid]) cmd = ch;
        else if ([ch.UUID isEqual:_telemUuid]) telem = ch;
        else if ([ch.UUID isEqual:_otaUuid]) ota = ch;
    }
    if (!cmd) {
        std::lock_guard<std::mutex> lk(conn->mutex);
        conn->closed = true;
        conn->error_msg = "Phon command characteristic missing";
        conn->cv.notify_all();
        return;
    }
    int pending = 0;
    {
        std::lock_guard<std::mutex> lk(conn->mutex);
        conn->cmd_char = cmd;
        conn->telem_char = telem;
        conn->ota_char = ota;
        if ((cmd.properties & CBCharacteristicPropertyNotify) != 0) pending++;
        if (telem && (telem.properties & CBCharacteristicPropertyNotify) != 0) pending++;
        conn->notify_pending = pending;
        if (pending == 0) {
            conn->ready = true;
        }
    }
    if ((cmd.properties & CBCharacteristicPropertyNotify) != 0) {
        [peripheral setNotifyValue:YES forCharacteristic:cmd];
    }
    if (telem && (telem.properties & CBCharacteristicPropertyNotify) != 0) {
        [peripheral setNotifyValue:YES forCharacteristic:telem];
    }
    if (pending == 0) {
        conn->cv.notify_all();
    }
}

- (void)peripheral:(CBPeripheral*)peripheral
didUpdateNotificationStateForCharacteristic:(CBCharacteristic*)characteristic
             error:(NSError*)error {
    (void)characteristic;
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    if (error != nil) {
        std::function<void()> closedCb;
        {
            std::lock_guard<std::mutex> lk(conn->mutex);
            conn->closed = true;
            conn->connected = false;
            conn->ready = false;
            conn->write_pending = false;
            conn->read_pending = false;
            const char* desc = error.localizedDescription ? [error.localizedDescription UTF8String] : nullptr;
            conn->error_msg = (desc && *desc) ? desc : "Failed to enable Phon notifications";
            closedCb = std::move(conn->on_closed);
            conn->on_notification = nullptr;
        }
        conn->cv.notify_all();
        if (peripheral && _central) {
            peripheral.delegate = nil;
            [_central cancelPeripheralConnection:peripheral];
        }
        if (closedCb) {
            closedCb();
        }
        return;
    }
    bool becameReady = false;
    {
        std::lock_guard<std::mutex> lk(conn->mutex);
        if (conn->notify_pending > 0) {
            conn->notify_pending--;
        }
        if (conn->notify_pending == 0 && !conn->closed) {
            conn->ready = true;
            becameReady = true;
        }
    }
    if (becameReady) {
        conn->cv.notify_all();
    }
}

- (void)peripheral:(CBPeripheral*)peripheral
didWriteValueForCharacteristic:(CBCharacteristic*)characteristic
             error:(NSError*)error {
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(conn->mutex);
        if (characteristic != conn->cmd_char) {
            return;
        }
        if (conn->timed_out_cmd_writes > 0) {
            conn->timed_out_cmd_writes--;
            return;
        }
        if (!conn->write_pending) {
            return;
        }
        conn->write_pending = false;
        conn->write_ok = (error == nil);
    }
    conn->cv.notify_all();
}

- (void)peripheral:(CBPeripheral*)peripheral
didUpdateValueForCharacteristic:(CBCharacteristic*)characteristic
             error:(NSError*)error {
    if (error || !characteristic.value) {
        return;
    }
    auto conn = [self activeConnectionForPeripheral:peripheral];
    if (!conn) {
        return;
    }
    const auto* ptr = static_cast<const uint8_t*>(characteristic.value.bytes);
    const size_t len = static_cast<size_t>(characteristic.value.length);
    std::function<void(const uint8_t*, size_t)> cb;
    bool wakeRead = false;
    {
        std::lock_guard<std::mutex> lk(conn->mutex);
        cb = conn->on_notification;
        if (conn->read_pending && characteristic == conn->cmd_char) {
            conn->read_bytes.assign(ptr, ptr + len);
            conn->read_pending = false;
            wakeRead = true;
        }
    }
    if (wakeRead) {
        conn->cv.notify_all();
    }
    if (cb && len > 0) {
        cb(ptr, len);
    }
}

@end

namespace openhaylou::desktop::platform {
namespace {

class MacGattClientSession final : public IGattClientSession {
public:
    explicit MacGattClientSession(std::shared_ptr<detail::MacBleGattConnection> conn)
        : conn_(std::move(conn)) {}

    ~MacGattClientSession() override {
        close();
    }

    bool is_open() const override {
        if (!conn_) return false;
        std::lock_guard<std::mutex> lk(conn_->mutex);
        return conn_->connected && conn_->ready && !conn_->closed;
    }

    bool write_command(const uint8_t* data, size_t len) override {
        if (!conn_ || !data || len == 0) return false;
        CBPeripheral* p = nil;
        CBCharacteristic* ch = nil;
        dispatch_queue_t q = nullptr;
        {
            std::unique_lock<std::mutex> lk(conn_->mutex);
            if (!conn_->connected || !conn_->ready || conn_->closed || !conn_->cmd_char || !conn_->peripheral) {
                return false;
            }
            conn_->write_pending = true;
            conn_->write_ok = false;
            p = conn_->peripheral;
            ch = conn_->cmd_char;
            q = conn_->queue;
        }
        NSData* nsData = [NSData dataWithBytes:data length:len];
        dispatch_async(q, ^{
            [p writeValue:nsData forCharacteristic:ch type:CBCharacteristicWriteWithResponse];
        });
        std::unique_lock<std::mutex> lk(conn_->mutex);
        conn_->cv.wait_for(lk, std::chrono::milliseconds(4000), [this] {
            return !conn_->write_pending || conn_->closed;
        });
        if (conn_->write_pending && !conn_->closed) {
            conn_->timed_out_cmd_writes++;
        }
        const bool ok = !conn_->write_pending && conn_->write_ok && !conn_->closed;
        conn_->write_pending = false;
        return ok;
    }

    bool write_ota_stream(const uint8_t* data, size_t len) override {
        if (!conn_ || !data || len == 0) return false;
        CBPeripheral* p = nil;
        CBCharacteristic* otaCh = nil;
        CBCharacteristic* cmdCh = nil;
        dispatch_queue_t q = nullptr;
        {
            std::lock_guard<std::mutex> lk(conn_->mutex);
            if (!conn_->connected || !conn_->ready || conn_->closed || !conn_->peripheral) {
                return false;
            }
            p = conn_->peripheral;
            otaCh = conn_->ota_char;
            cmdCh = conn_->cmd_char;
            q = conn_->queue;
        }
        if (otaCh && (otaCh.properties & CBCharacteristicPropertyWriteWithoutResponse) != 0) {
            NSData* nsData = [NSData dataWithBytes:data length:len];
            dispatch_async(q, ^{
                [p writeValue:nsData forCharacteristic:otaCh type:CBCharacteristicWriteWithoutResponse];
            });
            return true;
        }
        if (cmdCh) {
            return write_command(data, len);
        }
        return false;
    }

    std::vector<uint8_t> read_cached_command(uint32_t timeout_ms) override {
        if (!conn_) return {};
        CBPeripheral* p = nil;
        CBCharacteristic* ch = nil;
        dispatch_queue_t q = nullptr;
        {
            std::lock_guard<std::mutex> lk(conn_->mutex);
            if (!conn_->connected || !conn_->ready || conn_->closed || !conn_->cmd_char || !conn_->peripheral) {
                return {};
            }
            conn_->read_pending = true;
            conn_->read_bytes.clear();
            p = conn_->peripheral;
            ch = conn_->cmd_char;
            q = conn_->queue;
        }
        dispatch_async(q, ^{
            [p readValueForCharacteristic:ch];
        });
        std::unique_lock<std::mutex> lk(conn_->mutex);
        conn_->cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [this] {
            return !conn_->read_pending || conn_->closed;
        });
        conn_->read_pending = false;
        return conn_->read_bytes;
    }

    size_t max_att_write_limit() const override {
        if (!conn_) return 180;
        std::lock_guard<std::mutex> lk(conn_->mutex);
        return conn_->max_write_no_rsp;
    }

    void set_on_notification(std::function<void(const uint8_t*, size_t)> cb) override {
        if (!conn_) return;
        std::lock_guard<std::mutex> lk(conn_->mutex);
        conn_->on_notification = std::move(cb);
    }

    void set_on_closed(std::function<void()> cb) override {
        if (!conn_) return;
        std::lock_guard<std::mutex> lk(conn_->mutex);
        conn_->on_closed = std::move(cb);
    }

    void close() override {
        if (!conn_) return;
        CBCentralManager* c = nil;
        CBPeripheral* p = nil;
        dispatch_queue_t q = nullptr;
        {
            std::lock_guard<std::mutex> lk(conn_->mutex);
            const bool already_closed = conn_->closed;
            conn_->closed = true;
            conn_->connected = false;
            conn_->ready = false;
            conn_->on_notification = nullptr;
            conn_->on_closed = nullptr;
            c = conn_->central;
            p = conn_->peripheral;
            q = conn_->queue;
            conn_->peripheral = nil;
            conn_->central = nil;
            if (already_closed && (!c || !p)) {
                return;
            }
        }
        conn_->cv.notify_all();
        if (c && p && q) {
            dispatch_async(q, ^{
                p.delegate = nil;
                [c cancelPeripheralConnection:p];
            });
        }
    }

private:
    std::shared_ptr<detail::MacBleGattConnection> conn_;
};

class MacPlatformSystemBridge final : public IPlatformSystemBridge {
public:
    MacPlatformSystemBridge()
        : bt_worker_(std::make_shared<MacBluetoothRunLoopWorker>())
        , ble_state_(std::make_shared<detail::MacBleCentralState>()) {}

    ~MacPlatformSystemBridge() override {
        stop_ble_scan();
        if (ble_state_) {
            std::lock_guard<std::mutex> lk(ble_state_->mutex);
            ble_state_->on_devices_updated = nullptr;
            ble_state_->on_adapter_state_changed = nullptr;
        }
        if (bt_worker_) {
            bt_worker_->stop();
        }
    }

    void set_bluetooth_discovery_enabled(bool enabled) override {
        bt_discovery_enabled_.store(enabled, std::memory_order_relaxed);
        if (!enabled) {
            stop_ble_scan();
        }
    }

    void start_ble_scan() override {
        if (!bt_discovery_enabled_.load(std::memory_order_relaxed)) {
            return;
        }
        ensure_ble_central_locked();
        OpenHaylouMacBleCentral* central = nil;
        dispatch_queue_t q = nullptr;
        {
            std::lock_guard<std::mutex> lk(ble_obj_mutex_);
            central = ble_central_;
            q = ble_queue_;
        }
        if (central && q) {
            dispatch_async(q, ^{
                [central startScan];
            });
        }
    }

    void stop_ble_scan() override {
        OpenHaylouMacBleCentral* central = nil;
        dispatch_queue_t q = nullptr;
        {
            std::lock_guard<std::mutex> lk(ble_obj_mutex_);
            central = ble_central_;
            q = ble_queue_;
        }
        if (central && q) {
            dispatch_async(q, ^{
                [central stopScan];
            });
        }
    }

    void set_on_ble_devices_updated(std::function<void(std::vector<PairedBtDevice>)> cb) override {
        if (!ble_state_) return;
        std::lock_guard<std::mutex> lk(ble_state_->mutex);
        ble_state_->on_devices_updated = std::move(cb);
    }

    void set_on_adapter_state_changed(std::function<void(bool available)> cb) override {
        if (!ble_state_) return;
        std::lock_guard<std::mutex> lk(ble_state_->mutex);
        ble_state_->on_adapter_state_changed = std::move(cb);
    }

    std::string platform_summary() const override {
        return "macOS Audio";
    }

    std::vector<PairedBtDevice> list_paired_bluetooth_devices() override {
        if (!bt_discovery_enabled_.load(std::memory_order_relaxed) || !bt_worker_) {
            return {};
        }

        std::vector<PairedBtDevice> phon_items;
        if (ble_state_) {
            std::lock_guard<std::mutex> lk(ble_state_->mutex);
            for (const auto& kv : ble_state_->discovered_phon) {
                phon_items.push_back(kv.second);
            }
            std::sort(phon_items.begin(), phon_items.end(), [](const PairedBtDevice& a, const PairedBtDevice& b) {
                if (a.is_connected != b.is_connected) return a.is_connected > b.is_connected;
                return a.rssi_dbm > b.rssi_dbm;
            });
        }

        struct PairedQueryOutput {
            std::vector<PairedBtDevice> items;
            std::unordered_map<std::string, BluetoothDeviceAddress> addr_map;
        };

        PairedQueryOutput output;
        const bool completed = bt_worker_->run_value_with_timeout<PairedQueryOutput>(
            [](RunLoopObjcRegistry& /*reg*/) -> PairedQueryOutput {
                PairedQueryOutput res;
                NSArray* paired = [IOBluetoothDevice pairedDevices];
                if (!paired) {
                    return res;
                }
                for (id item in paired) {
                    if (![item isKindOfClass:[IOBluetoothDevice class]]) {
                        continue;
                    }
                    IOBluetoothDevice* dev = static_cast<IOBluetoothDevice*>(item);
                    const BluetoothDeviceAddress* addr_ptr = [dev getAddress];
                    if (!addr_ptr) {
                        continue;
                    }
                    NSString* ns_name = [dev name];
                    const std::string raw_name =
                        (ns_name && [ns_name UTF8String]) ? [ns_name UTF8String] : "Bluetooth Headphones";
                    const std::string clean_name = sanitize_device_label(raw_name, "Bluetooth Headphones");

                    std::string lower_name = clean_name;
                    std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), [](unsigned char c) {
                        return static_cast<char>(std::tolower(c));
                    });
                    while (!lower_name.empty() && std::isspace(static_cast<unsigned char>(lower_name.back()))) {
                        lower_name.pop_back();
                    }
                    const bool is_phon_or_lea =
                        lower_name.find("phon") != std::string::npos ||
                        (lower_name.size() >= 3 &&
                         (lower_name.compare(lower_name.size() - 3, 3, " le") == 0 ||
                          lower_name.compare(lower_name.size() - 3, 3, "-le") == 0 ||
                          lower_name.compare(lower_name.size() - 3, 3, "_le") == 0));
                    if (is_phon_or_lea) {
                        continue;
                    }

                    char addr_buf[24]{};
                    std::snprintf(
                        addr_buf,
                        sizeof(addr_buf),
                        "%02x:%02x:%02x:%02x:%02x:%02x",
                        addr_ptr->data[0], addr_ptr->data[1], addr_ptr->data[2],
                        addr_ptr->data[3], addr_ptr->data[4], addr_ptr->data[5]);
                    const std::string token = make_stable_bt_token("mac_bt_", addr_buf);
                    res.addr_map[token] = *addr_ptr;

                    const auto* identified = phon::DeviceRegistry::identify_device(std::nullopt, clean_name);

                    PairedBtDevice info;
                    info.device_token = token;
                    info.display_name = clean_name;
                    info.redacted_address = redact_mac_address("");
                    info.is_connected = [dev isConnected] ? true : false;
                    info.is_haylou_candidate = (identified != nullptr) || looks_like_haylou_device_name(clean_name);
                    info.model_hint = identified ? identified->model_id : phon::ModelId::S40;
                    info.rssi_dbm = info.is_connected ? static_cast<int>([dev rawRSSI]) : 0;
                    if (info.rssi_dbm == 127) {
                        info.rssi_dbm = 0;
                    }
                    res.items.push_back(std::move(info));
                }
                return res;
            },
            1500,
            output);

        if (!completed) {
            return {};
        }

        std::lock_guard<std::mutex> lock(devices_mutex_);
        token_to_address_ = std::move(output.addr_map);

        std::vector<PairedBtDevice> combined = std::move(phon_items);
        combined.insert(
            combined.end(),
            std::make_move_iterator(output.items.begin()),
            std::make_move_iterator(output.items.end()));
        return combined;
    }

    std::unique_ptr<IGattClientSession> open_gatt_session(
        const std::string& device_token,
        std::string* out_error) override {
        if (!bt_discovery_enabled_.load(std::memory_order_relaxed)) {
            if (out_error) *out_error = "Bluetooth discovery is disabled";
            return nullptr;
        }
        ensure_ble_central_locked();
        OpenHaylouMacBleCentral* central = nil;
        dispatch_queue_t q = nullptr;
        {
            std::lock_guard<std::mutex> lk(ble_obj_mutex_);
            central = ble_central_;
            q = ble_queue_;
        }
        if (!central || !q || !ble_state_) {
            if (out_error) *out_error = "BLE central unavailable";
            return nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(ble_state_->mutex);
            if (ble_state_->adapter_state_initialized && !ble_state_->powered_on) {
                if (out_error) *out_error = "Bluetooth is turned off";
                return nullptr;
            }
        }

        auto conn = std::make_shared<detail::MacBleGattConnection>();
        conn->queue = q;
        conn->central = [central centralManager];

        __block CBPeripheral* targetPeripheral = nil;
        dispatch_sync(q, ^{
            targetPeripheral = [central peripheralForToken:device_token];
        });
        if (!targetPeripheral) {
            if (out_error) *out_error = "Phon headset is no longer nearby";
            return nullptr;
        }

        conn->peripheral = targetPeripheral;
        {
            std::lock_guard<std::mutex> lk(ble_state_->mutex);
            ble_state_->active_conn = conn;
        }

        CBCentralManager* cbMgr = conn->central;
        dispatch_async(q, ^{
            targetPeripheral.delegate = central;
            [cbMgr connectPeripheral:targetPeripheral options:nil];
        });

        std::unique_lock<std::mutex> lk(conn->mutex);
        const bool ok = conn->cv.wait_for(lk, std::chrono::milliseconds(8000), [&conn] {
            return conn->ready || conn->closed;
        });
        if (!ok || !conn->ready || conn->closed) {
            const std::string err = conn->error_msg.empty()
                ? "Timed out connecting to Phon GATT service"
                : conn->error_msg;
            lk.unlock();
            MacGattClientSession cleanup(conn);
            cleanup.close();
            if (out_error) *out_error = err;
            return nullptr;
        }
        lk.unlock();
        return std::make_unique<MacGattClientSession>(std::move(conn));
    }

    std::unique_ptr<IRfcommStream> open_rfcomm_stream(
        const std::string& device_token,
        std::string_view service_uuid,
        uint8_t fallback_channel,
        std::string* out_error) override {
        if (!bt_worker_) {
            if (out_error) {
                *out_error = "Bluetooth service unavailable";
            }
            return nullptr;
        }

        BluetoothDeviceAddress bt_addr{};
        bool found_addr = false;
        {
            std::lock_guard<std::mutex> lock(devices_mutex_);
            auto it = token_to_address_.find(device_token);
            if (it != token_to_address_.end()) {
                bt_addr = it->second;
                found_addr = true;
            }
        }
        if (!found_addr) {
            if (out_error) {
                *out_error = "Device not found. Refresh the Bluetooth list and try again";
            }
            return nullptr;
        }

        std::array<uint8_t, 16> uuid_bytes{};
        const bool has_uuid_128 = parse_uuid_bytes_128(service_uuid, uuid_bytes);
        uint16_t short_uuid = 0;
        if (service_uuid == kUuidHaylouControl) {
            short_uuid = kShortUuidHaylouControl;
        } else if (service_uuid == kUuidJieliRcspOta) {
            short_uuid = kShortUuidJieliSpp;
        }

        // Step 1: Resolve RFCOMM channel ID from cached SDP records (checking both 16-bit UUID16,
        // 128-bit UUID, and `device.services`), or trigger an asynchronous SDP query on the main queue.
        auto sdp_state = std::make_shared<detail::SdpSharedState>();
        sdp_state->uuid_bytes = uuid_bytes;
        sdp_state->has_uuid_128 = has_uuid_128;
        sdp_state->short_uuid = short_uuid;

        bool sdp_posted = bt_worker_->post(
            [bt_addr, sdp_state](RunLoopObjcRegistry& reg) {
                IOBluetoothDevice* dev = [IOBluetoothDevice deviceWithAddress:&bt_addr];
                if (!dev) {
                    {
                        std::lock_guard<std::mutex> lk(sdp_state->mutex);
                        sdp_state->done = true;
                    }
                    sdp_state->cv.notify_all();
                    return;
                }

                const BluetoothRFCOMMChannelID cached_ch = detail::resolve_rfcomm_channel_from_sdp_records(
                    dev, sdp_state->short_uuid, sdp_state->has_uuid_128, sdp_state->uuid_bytes);
                if (cached_ch != 0) {
                    {
                        std::lock_guard<std::mutex> lk(sdp_state->mutex);
                        sdp_state->resolved_channel = cached_ch;
                        sdp_state->done = true;
                    }
                    sdp_state->cv.notify_all();
                    return;
                }

                if (!reg.sdp_targets) {
                    {
                        std::lock_guard<std::mutex> lk(sdp_state->mutex);
                        sdp_state->done = true;
                    }
                    sdp_state->cv.notify_all();
                    return;
                }

                // Build the UUID array for performSDPQuery with both 16-bit and 128-bit forms.
                NSMutableArray* sdp_uuids = [NSMutableArray array];
                if (sdp_state->short_uuid != 0) {
                    IOBluetoothSDPUUID* uuid16 = [IOBluetoothSDPUUID uuid16:sdp_state->short_uuid];
                    if (uuid16) {
                        [sdp_uuids addObject:uuid16];
                    }
                }
                if (sdp_state->has_uuid_128) {
                    IOBluetoothSDPUUID* uuid128 =
                        [IOBluetoothSDPUUID uuidWithBytes:sdp_state->uuid_bytes.data() length:16];
                    if (uuid128) {
                        [sdp_uuids addObject:uuid128];
                    }
                }
                if ([sdp_uuids count] == 0) {
                    {
                        std::lock_guard<std::mutex> lk(sdp_state->mutex);
                        sdp_state->done = true;
                    }
                    sdp_state->cv.notify_all();
                    return;
                }

                OpenHaylouMacSdpTarget* target = [[OpenHaylouMacSdpTarget alloc] initWithState:sdp_state
                                                                            ownerSet:reg.sdp_targets];
                [reg.sdp_targets addObject:target];
                const IOReturn sdp_kr = [dev performSDPQuery:target uuids:sdp_uuids];
                if (sdp_kr != kIOReturnSuccess) {
                    [reg.sdp_targets removeObject:target];
                    {
                        std::lock_guard<std::mutex> lk(sdp_state->mutex);
                        sdp_state->done = true;
                    }
                    sdp_state->cv.notify_all();
                }
            });

        BluetoothRFCOMMChannelID channel_id = fallback_channel;
        if (sdp_posted) {
            std::unique_lock<std::mutex> lock(sdp_state->mutex);
            sdp_state->cv.wait_for(
                lock,
                // Bounded 3.5s SDP query budget; falls back to channel 10/1 immediately on timeout.
                std::chrono::milliseconds(3500),
                [&sdp_state] { return sdp_state->done; });
            if (sdp_state->resolved_channel != 0) {
                channel_id = sdp_state->resolved_channel;
            }
        }

        if (channel_id == 0) {
            if (out_error) {
                *out_error = "Could not open Bluetooth control link";
            }
            return nullptr;
        }

        // Step 2: Open RFCOMM channel asynchronously via `openRFCOMMChannelAsync:withChannelID:delegate:`.
        const uint64_t handle_id = bt_worker_->next_handle_id();
        auto rfcomm_state = std::make_shared<detail::RfcommSharedState>();
        auto worker_ref = bt_worker_;

        const bool open_posted = bt_worker_->post(
            [bt_addr, channel_id, handle_id, rfcomm_state](RunLoopObjcRegistry& reg) {
                {
                    std::lock_guard<std::mutex> lk(rfcomm_state->mutex);
                    if (rfcomm_state->abandoned || rfcomm_state->closed) {
                        rfcomm_state->open_ok = false;
                        rfcomm_state->open_done = true;
                        rfcomm_state->cv.notify_all();
                        return;
                    }
                    std::weak_ptr<RunLoopObjcRegistry> weak_reg = reg.weak_from_this();
                    rfcomm_state->on_runloop_cleanup = [weak_reg, handle_id]() {
                        if (auto strong_reg = weak_reg.lock()) {
                            strong_reg->close_and_remove_channel(handle_id);
                        }
                    };
                }

                IOBluetoothDevice* dev = [IOBluetoothDevice deviceWithAddress:&bt_addr];
                if (!dev) {
                    {
                        std::lock_guard<std::mutex> lk(rfcomm_state->mutex);
                        rfcomm_state->open_ok = false;
                        rfcomm_state->open_done = true;
                        rfcomm_state->closed = true;
                        rfcomm_state->on_runloop_cleanup = nullptr;
                    }
                    rfcomm_state->cv.notify_all();
                    return;
                }

                OpenHaylouMacRfcommDelegate* delegate =
                    [[OpenHaylouMacRfcommDelegate alloc] initWithState:rfcomm_state];
                IOBluetoothRFCOMMChannel* ch = nil;

                // Register delegate in RunLoopObjcRegistry BEFORE `openRFCOMMChannelAsync:` in case
                // `rfcommChannelOpenComplete:status:` fires synchronously inside `openRFCOMMChannelAsync:`.
                reg.channels[handle_id] = RunLoopObjcRegistry::ChannelSlot{nil, delegate};

                const IOReturn kr = [dev openRFCOMMChannelAsync:&ch
                                                  withChannelID:channel_id
                                                       delegate:delegate];
                if (kr != kIOReturnSuccess || ch == nil) {
                    reg.channels.erase(handle_id);
                    if (ch) {
                        [ch setDelegate:nil];
                        [ch closeChannel];
                    }
                    {
                        std::lock_guard<std::mutex> lk(rfcomm_state->mutex);
                        rfcomm_state->open_ok = false;
                        rfcomm_state->open_done = true;
                        rfcomm_state->closed = true;
                        rfcomm_state->on_runloop_cleanup = nullptr;
                    }
                    rfcomm_state->cv.notify_all();
                    return;
                }

                // Store `ch` unless `rfcommChannelOpenComplete:status:` already failed synchronously and erased it
                auto slot_it = reg.channels.find(handle_id);
                if (slot_it != reg.channels.end()) {
                    slot_it->second.channel = ch;
                } else {
                    [ch setDelegate:nil];
                    [ch closeChannel];
                }
            });

        if (!open_posted) {
            if (out_error) {
                *out_error = "Bluetooth worker unavailable";
            }
            return nullptr;
        }

        bool opened_ok = false;
        bool timed_out = false;
        {
            std::unique_lock<std::mutex> lock(rfcomm_state->mutex);
            const bool finished = rfcomm_state->cv.wait_for(
                lock,
                // Bounded 8s RFCOMM open timeout: sufficient for powered-on S40 paging/sniff wakeup,
                // while failing promptly with clear feedback when headphones are powered off.
                std::chrono::milliseconds(8000),
                [&rfcomm_state] { return rfcomm_state->open_done; });
            if (!finished) {
                timed_out = true;
                rfcomm_state->abandoned = true;
                rfcomm_state->closed = true;
                rfcomm_state->on_runloop_cleanup = nullptr;
            } else {
                opened_ok = rfcomm_state->open_ok && !rfcomm_state->closed;
                if (!opened_ok) {
                    rfcomm_state->abandoned = true;
                    rfcomm_state->closed = true;
                    rfcomm_state->on_runloop_cleanup = nullptr;
                }
            }
        }

        if (!opened_ok) {
            // Ensure `[ch setDelegate:nil]; [ch closeChannel];` executes on the RunLoop thread
            // before `delegate` can ever be released.
            bt_worker_->post([handle_id](RunLoopObjcRegistry& reg) {
                reg.close_and_remove_channel(handle_id);
            });
            if (out_error) {
                *out_error = timed_out
                    ? "Connection timed out. Make sure headphones are turned on and in range"
                    : "Could not connect to headphones. Make sure they are turned on";
            }
            return nullptr;
        }

        return std::make_unique<MacRfcommStream>(handle_id, std::move(rfcomm_state), std::move(worker_ref));
    }

    bool prime_rcsp_spp_slot(
        const std::string& device_token,
        uint32_t hold_ms,
        uint32_t settle_ms,
        std::string* out_error) override {
        std::string err;
        auto spp = open_rfcomm_stream(device_token, kUuidJieliRcspOta, 1, &err);
        if (!spp) {
            if (out_error) {
                *out_error = "Could not prepare update connection: " + err;
            }
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
        spp->close();
        spp.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(settle_ms));
        return true;
    }

    HostAudioTelemetry query_host_audio_telemetry() override {
        HostAudioTelemetry info;
        info.os_name = "macOS";
        info.audio_backend = "CoreAudio";
        info.bluetooth_backend = "Bluetooth";
        info.endpoint_name = "System Output";
        info.active_codec = "PCM";

        AudioObjectPropertyAddress default_addr = {
            kAudioHardwarePropertyDefaultOutputDevice,
            kAudioObjectPropertyScopeGlobal,
            kAudioObjectPropertyElementMain
        };
        AudioDeviceID device_id = kAudioObjectUnknown;
        UInt32 prop_size = sizeof(device_id);
        if (AudioObjectGetPropertyData(
                kAudioObjectSystemObject, &default_addr, 0, nullptr, &prop_size, &device_id) == noErr &&
            device_id != kAudioObjectUnknown) {

            CFStringRef cf_name = nullptr;
            prop_size = sizeof(cf_name);
            AudioObjectPropertyAddress name_addr = {
                kAudioObjectPropertyName,
                kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(device_id, &name_addr, 0, nullptr, &prop_size, &cf_name) == noErr &&
                cf_name != nullptr) {
                const CFIndex max_bytes =
                    CFStringGetMaximumSizeForEncoding(CFStringGetLength(cf_name), kCFStringEncodingUTF8) + 1;
                if (max_bytes > 1 && max_bytes < 4096) {
                    std::string utf8_buf(static_cast<size_t>(max_bytes), '\0');
                    if (CFStringGetCString(cf_name, utf8_buf.data(), max_bytes, kCFStringEncodingUTF8)) {
                        utf8_buf.resize(std::strlen(utf8_buf.c_str()));
                        info.endpoint_name = sanitize_device_label(utf8_buf, "Speakers");
                    }
                }
                CFRelease(cf_name);
            }

            Float64 nominal_rate = 0.0;
            prop_size = sizeof(nominal_rate);
            AudioObjectPropertyAddress rate_addr = {
                kAudioDevicePropertyNominalSampleRate,
                kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(device_id, &rate_addr, 0, nullptr, &prop_size, &nominal_rate) == noErr &&
                nominal_rate > 0.0) {
                info.sample_rate_hz = static_cast<uint32_t>(nominal_rate + 0.5);
            }

            AudioStreamBasicDescription asbd = {};
            prop_size = sizeof(asbd);
            AudioObjectPropertyAddress fmt_addr = {
                kAudioDevicePropertyStreamFormat,
                kAudioObjectPropertyScopeOutput,
                kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(device_id, &fmt_addr, 0, nullptr, &prop_size, &asbd) == noErr) {
                if (asbd.mBitsPerChannel > 0) {
                    info.bit_depth = asbd.mBitsPerChannel;
                }
                if (asbd.mChannelsPerFrame > 0) {
                    info.channels = asbd.mChannelsPerFrame;
                }
            }

            UInt32 buf_frames = 0;
            prop_size = sizeof(buf_frames);
            AudioObjectPropertyAddress buf_addr = {
                kAudioDevicePropertyBufferFrameSize,
                kAudioObjectPropertyScopeOutput,
                kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(device_id, &buf_addr, 0, nullptr, &prop_size, &buf_frames) == noErr &&
                buf_frames > 0) {
                info.buffer_frames = buf_frames;
            }

            UInt32 dev_latency = 0;
            prop_size = sizeof(dev_latency);
            AudioObjectPropertyAddress lat_addr = {
                kAudioDevicePropertyLatency,
                kAudioObjectPropertyScopeOutput,
                kAudioObjectPropertyElementMain
            };
            AudioObjectGetPropertyData(device_id, &lat_addr, 0, nullptr, &prop_size, &dev_latency);

            UInt32 safety_offset = 0;
            prop_size = sizeof(safety_offset);
            AudioObjectPropertyAddress safe_addr = {
                kAudioDevicePropertySafetyOffset,
                kAudioObjectPropertyScopeOutput,
                kAudioObjectPropertyElementMain
            };
            AudioObjectGetPropertyData(device_id, &safe_addr, 0, nullptr, &prop_size, &safety_offset);

            if (info.sample_rate_hz > 0) {
                const double total_frames =
                    static_cast<double>(info.buffer_frames + dev_latency + safety_offset);
                info.latency_ms = (total_frames * 1000.0) / static_cast<double>(info.sample_rate_hz);
            }

            UInt32 transport_type = 0;
            prop_size = sizeof(transport_type);
            AudioObjectPropertyAddress tr_addr = {
                kAudioDevicePropertyTransportType,
                kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(device_id, &tr_addr, 0, nullptr, &prop_size, &transport_type) == noErr) {
                info.is_bluetooth_output =
                    (transport_type == kAudioDeviceTransportTypeBluetooth ||
                     transport_type == kAudioDeviceTransportTypeBluetoothLE);
            }
        }

        if (info.is_bluetooth_output) {
            info.active_codec = "AAC";
            info.codec_options = {
                {"aac", "AAC", true, false},
                {"sbc", "SBC", false, false},
            };
        } else {
            info.active_codec = "Lossless PCM";
            info.codec_options = {
                {"pcm", "System PCM", true, false},
                {"aac", "Bluetooth AAC", false, false},
            };
        }
        info.codec_guidance =
            "macOS automatically selects AAC over Bluetooth; LDAC applies when connected to Android, Linux, or Windows";
        return info;
    }

    bool select_host_bluetooth_codec(std::string_view /*codec_id*/, std::string* out_message) override {
        if (out_message) {
            *out_message = "macOS selects the Bluetooth codec automatically";
        }
        return false;
    }

    FontPaths system_font_candidates() const override {
        FontPaths paths;
        paths.sans_regular_candidates = {
            "/System/Library/Fonts/SFNS.ttf",
            "/System/Library/Fonts/HelveticaNeue.ttc",
            "/System/Library/Fonts/Supplemental/Arial.ttf",
        };
        paths.mono_regular_candidates = {
            "/System/Library/Fonts/SFNSMono.ttf",
            "/System/Library/Fonts/Menlo.ttc",
            "/System/Library/Fonts/Monaco.ttf",
        };
        return paths;
    }

private:
    void ensure_ble_central_locked() {
        std::lock_guard<std::mutex> lk(ble_obj_mutex_);
        if (!ble_queue_) {
            ble_queue_ = dispatch_queue_create("org.openhaylou.desktop.ble", DISPATCH_QUEUE_SERIAL);
        }
        if (!ble_central_ && ble_state_ && ble_queue_) {
            ble_central_ = [[OpenHaylouMacBleCentral alloc] initWithState:ble_state_ queue:ble_queue_];
        }
    }

    std::atomic<bool> bt_discovery_enabled_{true};
    std::shared_ptr<MacBluetoothRunLoopWorker> bt_worker_;
    std::shared_ptr<detail::MacBleCentralState> ble_state_;
    std::mutex ble_obj_mutex_;
    dispatch_queue_t ble_queue_{nullptr};
    __strong OpenHaylouMacBleCentral* ble_central_{nil};
    std::mutex devices_mutex_;
    std::unordered_map<std::string, BluetoothDeviceAddress> token_to_address_;
};

// Helper used by `verify_async_timeout_safety_self_test()` to intentionally return from a deep stack
// frame while a RunLoop task is still sleeping, then clobber stack memory so ASan/TSan would catch
// any stack-use-after-return or Objective-C delegate lifetime bug immediately.
__attribute__((noinline)) void schedule_slow_timed_out_runloop_task(
    MacBluetoothRunLoopWorker& worker,
    std::shared_ptr<std::atomic<int>> completion_counter) {
    char stack_canary[512];
    std::memset(stack_canary, 0x5A, sizeof(stack_canary));

    std::string out_val = "initial";
    const bool ok = worker.run_value_with_timeout<std::string>(
        [completion_counter](RunLoopObjcRegistry& reg) -> std::string {
            // Also exercise Objective-C delegate allocation & RunLoop registry lifecycle on Thread 7
            auto st = std::make_shared<detail::RfcommSharedState>();
            OpenHaylouMacRfcommDelegate* del = [[OpenHaylouMacRfcommDelegate alloc] initWithState:st];
            reg.channels[999999] = RunLoopObjcRegistry::ChannelSlot{nil, del};
            std::this_thread::sleep_for(std::chrono::milliseconds(90));
            [del rfcommChannelClosed:nil];
            reg.close_and_remove_channel(999999);
            completion_counter->fetch_add(1, std::memory_order_acq_rel);
            return "late_result_after_caller_returned";
        },
        10, // Caller times out at 10ms while RunLoop block runs for 90ms!
        out_val);

    // Must time out (`ok == false`) and immediately return, destroying `stack_canary` & `out_val`!
    if (ok) {
        completion_counter->store(-999, std::memory_order_release);
    }
    (void)stack_canary;
}

__attribute__((noinline)) void clobber_dead_stack_frame(int depth) {
    volatile uint64_t trash[128];
    for (size_t i = 0; i < 128; ++i) {
        trash[i] = 0xDEAD000000000000ULL ^ static_cast<uint64_t>(depth * 131 + i);
    }
    if (depth > 0) {
        clobber_dead_stack_frame(depth - 1);
    }
    (void)trash;
}

} // namespace

std::unique_ptr<IPlatformSystemBridge> create_platform_system_bridge() {
    return std::make_unique<MacPlatformSystemBridge>();
}

bool verify_async_timeout_safety_self_test() {
    MacBluetoothRunLoopWorker worker;
    auto counter = std::make_shared<std::atomic<int>>(0);

    // Fire 3 overlapping timed-out tasks whose caller stack frames immediately exit & get clobbered
    for (int i = 0; i < 3; ++i) {
        schedule_slow_timed_out_runloop_task(worker, counter);
        clobber_dead_stack_frame(6);
    }

    // Pump the main dispatch queue so the dispatched blocks execute.
    // In production, SDL/Cocoa's NSRunLoop pumps dispatch_get_main_queue() automatically.
    // In this test, we pump it manually since no event loop is running.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
    while (counter->load(std::memory_order_acquire) < 3 &&
           std::chrono::steady_clock::now() < deadline) {
        @autoreleasepool {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    worker.stop();
    return counter->load(std::memory_order_acquire) == 3;
}

} // namespace openhaylou::desktop::platform

#endif // defined(__APPLE__)
