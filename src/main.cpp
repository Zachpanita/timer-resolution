#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace geode::prelude;

namespace {
    using SetFn = LONG (NTAPI*)(ULONG, BOOLEAN, PULONG);
    using QueryFn = LONG (NTAPI*)(PULONG, PULONG, PULONG);

    ULONG s_held = 0; // unidades de 100 ns, 0 = nada pedido
    std::atomic<bool> s_busy = false;

    template <class T>
    T ntdll(char const* name) {
        auto module = GetModuleHandleW(L"ntdll.dll");
        return module ? reinterpret_cast<T>(GetProcAddress(module, name)) : nullptr;
    }

    // 0 devuelve la resolucion a Windows
    void setTimer(double ms) {
        static auto fn = ntdll<SetFn>("NtSetTimerResolution");
        if (!fn) return;
        ULONG current = 0;
        if (s_held) fn(s_held, FALSE, &current);
        s_held = 0;
        if (ms > 0) {
            auto wanted = static_cast<ULONG>(ms * 10000.0 + 0.5);
            if (fn(wanted, TRUE, &current) >= 0) s_held = wanted;
        }
    }

    double queryMs(bool finest) {
        static auto fn = ntdll<QueryFn>("NtQueryTimerResolution");
        ULONG coarse = 0, fine = 0, current = 0;
        if (!fn || fn(&coarse, &fine, &current) < 0) return 0;
        return (finest ? fine : current) / 10000.0;
    }

    void apply() {
        if (s_busy) return;
        auto mod = Mod::get();
        setTimer(mod->getSettingValue<bool>("enabled") ? mod->getSettingValue<double>("resolution") : 0);
    }

    void report(char const* where) {
        apply();
        log::info("{}: {:.3f} ms", where, queryMs(false));
    }

    struct Sample { double mean; double worst; };

    Sample measureSleep(int count) {
        Sleep(20);
        std::vector<double> times;
        times.reserve(count);
        double total = 0;
        for (int i = 0; i < count; ++i) {
            auto start = std::chrono::steady_clock::now();
            Sleep(1);
            std::chrono::duration<double, std::milli> time = std::chrono::steady_clock::now() - start;
            times.push_back(time.count());
            total += time.count();
        }
        std::sort(times.begin(), times.end());
        return { total / count, times[static_cast<size_t>(count * 0.99)] };
    }

    double findBest() {
        double best = 0.5, bestMean = 1e9;
        for (int i = 0; i <= 10; ++i) {
            double ms = 0.5 + i * 0.01;
            setTimer(ms);
            auto sample = measureSleep(150);
            log::info("{:.2f} ms -> Sleep(1) {:.3f} ms (1% worst {:.3f})", ms, sample.mean, sample.worst);
            if (sample.mean < bestMean - 0.05) best = ms;
            bestMean = (std::min)(bestMean, sample.mean);
        }
        return best;
    }

    void runTest(bool find) {
        if (s_busy.exchange(true)) return;
        double ms = Mod::get()->getSettingValue<double>("resolution");
        auto notice = Ref(Notification::create("Measuring, a few seconds...", NotificationIcon::Loading, 0.f));
        notice->show();

        std::thread([find, ms, notice]() mutable {
            if (find) ms = findBest();

            // apagado / encendido dos veces para compensar ruido
            auto pass = [](double value, int count) {
                setTimer(value);
                return measureSleep(count);
            };
            auto off1 = pass(0, 100);
            auto on1 = pass(ms, 200);
            auto off2 = pass(0, 100);
            auto on2 = pass(ms, 200);

            Sample off { (off1.mean + off2.mean) * 0.5, (std::max)(off1.worst, off2.worst) };
            Sample on { (on1.mean + on2.mean) * 0.5, (std::max)(on1.worst, on2.worst) };

            // notice se mueve para que se libere en el hilo principal
            queueInMainThread([find, ms, off, on, notice = std::move(notice)] {
                notice->hide();
                s_busy = false;
                if (find) Mod::get()->setSettingValue<double>("resolution", ms);
                apply();

                char const* note = "";
                if (off.mean - on.mean < 0.1) note = "\nNo real change: something else already sets it.";
                else if (off.mean < 3.0) note = "\nSmall gain: another program already asks for about 1 ms.";

                std::string text;
                if (find) text = fmt::format("Best value: <cg>{:.2f} ms</c> (saved)\n", ms);
                text += fmt::format(
                    "A 1 ms sleep really takes:\n<cr>Off</c>: {:.2f} ms (1% worst {:.2f})\n<cg>{:.2f} ms</c>: {:.2f} ms (1% worst {:.2f})\nFinest this PC allows: <cy>{:.2f} ms</c>{}",
                    off.mean, off.worst, ms, on.mean, on.worst, queryMs(true), note
                );
                log::info("{}", text);
                FLAlertLayer::create("Timer Resolution", text, "OK")->show();
            });
        }).detach();
    }
}

$on_mod(Loaded) {
    apply();
    listenForSettingChanges<bool>("enabled", [](bool) { apply(); });
    listenForSettingChanges<double>("resolution", [](double) { apply(); });
    ButtonSettingPressedEventV3(Mod::get(), "tools").listen([](std::string_view button) {
        runTest(button == "find");
    }).leak();
}

class $modify(TimerMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        report("MenuLayer");
        return true;
    }
};

class $modify(TimerPlayLayer, PlayLayer) {
    bool init(GJGameLevel* level, bool useReplay, bool dontCreateObjects) {
        if (!PlayLayer::init(level, useReplay, dontCreateObjects)) return false;
        report("PlayLayer");
        return true;
    }
};
