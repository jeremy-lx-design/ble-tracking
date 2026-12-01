/*
 * blelink backend for Windows 10+ (WinRT Bluetooth LE APIs via C++/WinRT).
 *
 * All WinRT calls run on one worker thread in the multithreaded apartment,
 * where blocking on async operations (.get()) is allowed. Watcher and GATT
 * callbacks arrive on WinRT thread-pool threads and only push events.
 */
#include "blelink.h"

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <chrono>
#include <thread>
#include <vector>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Storage.Streams.h>

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;
using namespace winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace winrt::Windows::Storage::Streams;

namespace {

struct conn_t {
    int                     id = 0;
    BluetoothLEDevice       dev{ nullptr };
    GattDeviceService       svc{ nullptr };
    GattCharacteristic      wr{ nullptr };
    GattCharacteristic      nt{ nullptr };
    GattSession             session{ nullptr };
    event_token             value_tok{};
    event_token             status_tok{};
    event_token             mtu_tok{};
    bool                    open = false;
};

bool parse_guid(const char *s, guid &out)
{
    unsigned long d1;
    unsigned int d2, d3, b[8];
    if (std::sscanf(s, "%8lx-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x", &d1, &d2, &d3, &b[0], &b[1],
                    &b[2], &b[3], &b[4], &b[5], &b[6], &b[7]) != 11) {
        return false;
    }
    out.Data1 = (uint32_t)d1;
    out.Data2 = (uint16_t)d2;
    out.Data3 = (uint16_t)d3;
    for (int i = 0; i < 8; i++) {
        out.Data4[i] = (uint8_t)b[i];
    }
    return true;
}

void set_msg(blelink_event_t &ev, const std::string &m)
{
    std::snprintf(ev.msg, sizeof(ev.msg), "%s", m.c_str());
}

std::string hr_msg(const hresult_error &e)
{
    char code[16];
    std::snprintf(code, sizeof(code), "0x%08x", (unsigned)e.code());
    return to_string(e.message()) + " (" + code + ")";
}

} // namespace

struct blelink {
    std::mutex                               evm;
    std::deque<blelink_event_t>              events;

    std::mutex                               cmdm;
    std::condition_variable                  cmdcv;
    std::deque<std::function<void()>>        cmds;
    bool                                     stopping = false;
    std::thread                              worker;

    BluetoothLEAdvertisementWatcher          watcher{ nullptr };
    event_token                              recv_tok{};
    event_token                              stopped_tok{};

    std::mutex                               connm; /* conns map: worker + callbacks */
    std::map<int, std::shared_ptr<conn_t>>   conns;
    int                                      next_id = 1;

    void push(const blelink_event_t &ev)
    {
        std::lock_guard<std::mutex> l(evm);
        events.push_back(ev);
    }

    void push_simple(blelink_event_type_t t, int conn, const std::string &msg = {})
    {
        blelink_event_t ev{};
        ev.type = t;
        ev.conn = conn;
        set_msg(ev, msg);
        push(ev);
    }

    void post(std::function<void()> fn)
    {
        {
            std::lock_guard<std::mutex> l(cmdm);
            cmds.push_back(std::move(fn));
        }
        cmdcv.notify_one();
    }

    /* Run fn on the worker and wait for it (used for open/close). */
    void run_sync(std::function<void()> fn)
    {
        std::promise<void> done;
        post([&] {
            fn();
            done.set_value();
        });
        done.get_future().wait();
    }

    void loop()
    {
        init_apartment(apartment_type::multi_threaded);
        for (;;) {
            std::function<void()> fn;
            {
                std::unique_lock<std::mutex> l(cmdm);
                cmdcv.wait(l, [&] { return stopping || !cmds.empty(); });
                if (cmds.empty()) {
                    break; /* stopping and drained */
                }
                fn = std::move(cmds.front());
                cmds.pop_front();
            }
            try {
                fn();
            } catch (const hresult_error &e) {
                push_simple(BLELINK_EV_ERROR, 0, hr_msg(e));
            } catch (const std::exception &e) {
                push_simple(BLELINK_EV_ERROR, 0, e.what());
            }
        }
        uninit_apartment();
    }

    std::shared_ptr<conn_t> find(int id)
    {
        std::lock_guard<std::mutex> l(connm);
        auto it = conns.find(id);
        return it == conns.end() ? nullptr : it->second;
    }

    /* Worker only. */
    void teardown(const std::shared_ptr<conn_t> &c, bool notify)
    {
        try {
            if (c->nt && c->value_tok.value) c->nt.ValueChanged(c->value_tok);
            if (c->dev && c->status_tok.value) c->dev.ConnectionStatusChanged(c->status_tok);
            if (c->session && c->mtu_tok.value) c->session.MaxPduSizeChanged(c->mtu_tok);
            if (c->session) c->session.Close();
            if (c->svc) c->svc.Close();
            if (c->dev) c->dev.Close();
        } catch (const hresult_error &) {
        }
        bool was_open = c->open;
        c->open = false;
        {
            std::lock_guard<std::mutex> l(connm);
            conns.erase(c->id);
        }
        if (notify && was_open) {
            push_simple(BLELINK_EV_DISCONNECTED, c->id);
        }
    }

    void do_connect(const std::shared_ptr<conn_t> &c, uint64_t addr, guid svc_id, guid wr_id,
                    guid nt_id)
    {
        const char *step = "open device";
        auto fail = [&](const std::string &m) {
            teardown(c, false);
            push_simple(BLELINK_EV_CONNECT_FAILED, c->id, m);
        };
        try {
            c->dev = BluetoothLEDevice::FromBluetoothAddressAsync(addr).get();
            if (!c->dev) {
                return fail("device not found");
            }
            /* Open a session that holds the link up, and wait for it to be active
             * before discovery (an implicit connect from discovery is unreliable). */
            step = "open session";
            int id = c->id;
            c->session = GattSession::FromDeviceIdAsync(c->dev.BluetoothDeviceId()).get();
            if (!c->session) {
                return fail("no GATT session");
            }
            c->session.MaintainConnection(true);
            for (int i = 0; i < 100 && c->session.SessionStatus() != GattSessionStatus::Active; i++) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (c->session.SessionStatus() != GattSessionStatus::Active) {
                return fail("connection timed out");
            }
            c->mtu_tok = c->session.MaxPduSizeChanged([this, id](GattSession const &s, auto &&) {
                blelink_event_t ev{};
                ev.type = BLELINK_EV_MTU;
                ev.conn = id;
                ev.mtu = s.MaxPduSize();
                push(ev);
            });

            /* Full discovery + filtering: the *ForUuid* variants fail with
             * ERROR_BAD_COMMAND against some peripherals (NimBLE). */
            step = "discover services";
            auto sr = c->dev.GetGattServicesAsync(BluetoothCacheMode::Uncached).get();
            if (sr.Status() != GattCommunicationStatus::Success) {
                return fail("service discovery failed");
            }
            for (auto const &sv : sr.Services()) {
                if (sv.Uuid() == svc_id) {
                    c->svc = sv;
                } else {
                    sv.Close();
                }
            }
            if (!c->svc) {
                return fail("service not found");
            }

            step = "discover characteristics";
            auto cr = c->svc.GetCharacteristicsAsync(BluetoothCacheMode::Uncached).get();
            if (cr.Status() != GattCommunicationStatus::Success) {
                return fail("characteristic discovery failed");
            }
            for (auto const &ch : cr.Characteristics()) {
                if (ch.Uuid() == wr_id) c->wr = ch;
                if (ch.Uuid() == nt_id) c->nt = ch;
            }
            if (!c->wr || !c->nt) {
                return fail("characteristics not found");
            }

            c->value_tok = c->nt.ValueChanged([this, id](GattCharacteristic const &,
                                                         GattValueChangedEventArgs const &args) {
                blelink_event_t ev{};
                ev.type = BLELINK_EV_NOTIFY;
                ev.conn = id;
                auto buf = args.CharacteristicValue();
                ev.len = buf.Length() < BLELINK_DATA_MAX ? buf.Length() : BLELINK_DATA_MAX;
                auto rd = DataReader::FromBuffer(buf);
                rd.ReadBytes(array_view<uint8_t>(ev.data, ev.data + ev.len));
                push(ev);
            });

            step = "subscribe";
            auto st = c->nt.WriteClientCharacteristicConfigurationDescriptorAsync(
                               GattClientCharacteristicConfigurationDescriptorValue::Notify)
                          .get();
            if (st != GattCommunicationStatus::Success) {
                return fail("subscribe failed");
            }

            c->status_tok = c->dev.ConnectionStatusChanged([this, id](BluetoothLEDevice const &d, auto &&) {
                if (d.ConnectionStatus() == BluetoothConnectionStatus::Disconnected) {
                    post([this, id] {
                        if (auto c = find(id)) {
                            teardown(c, true);
                        }
                    });
                }
            });

            c->open = true;
            blelink_event_t ev{};
            ev.type = BLELINK_EV_CONNECTED;
            ev.conn = c->id;
            ev.mtu = c->session ? c->session.MaxPduSize() : 23;
            push(ev);
        } catch (const hresult_error &e) {
            fail(std::string(step) + ": " + hr_msg(e));
        }
    }

    void do_write(int id, std::vector<uint8_t> data)
    {
        auto c = find(id);
        if (!c || !c->open) {
            return;
        }
        try {
            DataWriter w;
            w.WriteBytes(array_view<const uint8_t>(data.data(), data.data() + data.size()));
            auto r = c->wr.WriteValueWithResultAsync(w.DetachBuffer(), GattWriteOption::WriteWithResponse).get();
            if (r.Status() != GattCommunicationStatus::Success) {
                push_simple(BLELINK_EV_WRITE_FAILED, id, "write failed");
            }
        } catch (const hresult_error &e) {
            push_simple(BLELINK_EV_WRITE_FAILED, id, hr_msg(e));
        }
    }
};

extern "C" {

blelink_t *blelink_open(void)
{
    auto *b = new blelink();
    b->worker = std::thread([b] { b->loop(); });

    bool ok = false;
    b->run_sync([&] {
        try {
            auto adapter = BluetoothAdapter::GetDefaultAsync().get();
            ok = adapter && adapter.IsLowEnergySupported() && adapter.IsCentralRoleSupported();
        } catch (const hresult_error &) {
            ok = false;
        }
    });
    if (!ok) {
        blelink_close(b);
        return nullptr;
    }
    return b;
}

void blelink_close(blelink_t *b)
{
    if (!b) {
        return;
    }
    b->run_sync([b] {
        if (b->watcher) {
            try {
                b->watcher.Received(b->recv_tok);
                b->watcher.Stopped(b->stopped_tok);
                b->watcher.Stop();
            } catch (const hresult_error &) {
            }
            b->watcher = nullptr;
        }
        std::map<int, std::shared_ptr<conn_t>> all;
        {
            std::lock_guard<std::mutex> l(b->connm);
            all = b->conns;
        }
        for (auto &kv : all) {
            b->teardown(kv.second, false);
        }
    });
    {
        std::lock_guard<std::mutex> l(b->cmdm);
        b->stopping = true;
    }
    b->cmdcv.notify_one();
    b->worker.join();
    delete b;
}

int blelink_scan_start(blelink_t *b)
{
    b->post([b] {
        if (b->watcher) {
            return;
        }
        b->watcher = BluetoothLEAdvertisementWatcher();
        /* Passive: Windows GATT connects fail (ERROR_BAD_COMMAND) during an active scan. */
        b->watcher.ScanningMode(BluetoothLEScanningMode::Passive);
        b->recv_tok = b->watcher.Received([b](BluetoothLEAdvertisementWatcher const &,
                                              BluetoothLEAdvertisementReceivedEventArgs const &a) {
            blelink_event_t ev{};
            ev.type = BLELINK_EV_ADV;
            ev.addr = a.BluetoothAddress();
            ev.rssi = (int8_t)a.RawSignalStrengthInDBm();
            auto adv = a.Advertisement();
            std::snprintf(ev.name, sizeof(ev.name), "%s", to_string(adv.LocalName()).c_str());
            auto mfg = adv.ManufacturerData();
            if (mfg.Size() > 0) {
                auto m = mfg.GetAt(0);
                ev.has_mfg = true;
                ev.mfg_company = m.CompanyId();
                auto buf = m.Data();
                ev.mfg_len = (uint8_t)(buf.Length() < BLELINK_MFG_MAX ? buf.Length() : BLELINK_MFG_MAX);
                DataReader::FromBuffer(buf).ReadBytes(array_view<uint8_t>(ev.mfg, ev.mfg + ev.mfg_len));
            }
            b->push(ev);
        });
        b->stopped_tok = b->watcher.Stopped([b](BluetoothLEAdvertisementWatcher const &,
                                                BluetoothLEAdvertisementWatcherStoppedEventArgs const &a) {
            if (a.Error() != BluetoothError::Success) {
                char m[64];
                std::snprintf(m, sizeof(m), "scan stopped (bluetooth error %d)", (int)a.Error());
                b->push_simple(BLELINK_EV_ERROR, 0, m);
            }
        });
        b->watcher.Start();
    });
    return 0;
}

void blelink_scan_stop(blelink_t *b)
{
    b->post([b] {
        if (b->watcher) {
            b->watcher.Received(b->recv_tok);
            b->watcher.Stopped(b->stopped_tok);
            b->watcher.Stop();
            b->watcher = nullptr;
        }
    });
}

int blelink_connect(blelink_t *b, uint64_t addr, const char *svc_uuid, const char *write_uuid,
                    const char *notify_uuid)
{
    guid s{}, w{}, n{};
    if (!parse_guid(svc_uuid, s) || !parse_guid(write_uuid, w) || !parse_guid(notify_uuid, n)) {
        return -1;
    }
    auto c = std::make_shared<conn_t>();
    {
        std::lock_guard<std::mutex> l(b->connm);
        c->id = b->next_id++;
        b->conns[c->id] = c;
    }
    b->post([b, c, addr, s, w, n] { b->do_connect(c, addr, s, w, n); });
    return c->id;
}

int blelink_write(blelink_t *b, int conn, const uint8_t *data, size_t len)
{
    std::vector<uint8_t> v(data, data + len);
    b->post([b, conn, v = std::move(v)]() mutable { b->do_write(conn, std::move(v)); });
    return 0;
}

void blelink_disconnect(blelink_t *b, int conn)
{
    b->post([b, conn] {
        if (auto c = b->find(conn)) {
            b->teardown(c, true);
        }
    });
}

bool blelink_poll(blelink_t *b, blelink_event_t *ev)
{
    std::lock_guard<std::mutex> l(b->evm);
    if (b->events.empty()) {
        return false;
    }
    *ev = b->events.front();
    b->events.pop_front();
    return true;
}

} // extern "C"
