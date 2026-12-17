#include "player/display_manager.h"

#include <QApplication>
#include <cstdlib>
#include <future>
#include <stdexcept>

using namespace psh;
using namespace std::chrono_literals;

class DummyTouch : public ITouch {
public:
    bool TouchDown(int, cv::Point) override { return true; }
    bool TouchUp(int) override { return true; }
    bool TouchMove(int, cv::Point) override { return true; }
    const std::vector<int>& GetSupportedSlots() const override {
        static const std::vector<int> ids{0};
        return ids;
    }
};

static void Require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

static DisplayWidget* Preview() {
    DisplayWidget* result = nullptr;
    for (auto* window : QApplication::topLevelWidgets()) {
        auto* preview = qobject_cast<DisplayWidget*>(window);
        if (!preview || !preview->isVisible()) continue;
        Require(!result, "duplicate preview");
        result = preview;
    }
    return result;
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    DummyTouch device;
    TouchController touch(device);
    auto& manager = DisplayManager::Instance();
    int closed = 0;
    QObject::connect(&manager, &DisplayManager::displayOff, &app, [&] {
        ++closed;
        DisplayManager::StopDisplay(); // Mirrors unchecking the main window checkbox.
    });
    auto submit = [&] {
        auto worker = std::async(std::launch::async, [&] {
            cv::Mat frame(32, 64, CV_8UC3);
            for (int i = 0; i < 64; ++i) {
                frame.setTo(cv::Scalar(i, 0, 0));
                if (!DisplayManager::UpdateDisplay(frame, touch)) return false;
            }
            return true;
        });
        // No GUI events while the main thread waits for the worker.
        if (worker.wait_for(3s) != std::future_status::ready) std::abort();
        return worker.get();
    };
    for (int i = 0; i < 100; ++i) {
        DisplayManager::StartDisplay();
        Require(submit(), "preview not enabled");
        app.processEvents();
        auto* window = Preview();
        Require(window && window->grab().toImage().pixelColor(0, 0).blue() == 63, "latest frame");
        std::promise<void> pending;
        auto ready = pending.get_future();
        auto producer = std::async(std::launch::async, [&] {
            cv::Mat frame(32, 64, CV_8UC3, cv::Scalar::all(120));
            Require(DisplayManager::UpdateDisplay(frame, touch), "pending update");
            pending.set_value();
            while (DisplayManager::UpdateDisplay(frame, touch)) {
                std::this_thread::yield();
            }
        });
        if (ready.wait_for(3s) != std::future_status::ready) std::abort();
        window->close();
        if (producer.wait_for(3s) != std::future_status::ready) std::abort();
        producer.get();
        Require(!submit(), "closed preview still accepts frames");
        DisplayManager::StartDisplay();
        app.processEvents();
        Require(!Preview(), "stale frame recreated preview");
        Require(submit(), "reopen");
        app.processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        Require(Preview(), "old window disposal affected new preview");
        DisplayManager::StopDisplay();
        Require(!Preview() && closed == 2 * (i + 1), "close notifications");
    }
    DisplayManager::StartDisplay();
    Require(submit(), "first frame");
    DisplayManager::StopDisplay();
    app.processEvents();
    Require(!Preview(), "stop before first presentation");
}
