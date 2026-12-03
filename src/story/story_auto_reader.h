#pragma once

#ifndef PSH_STORY_STORY_AUTO_READER_H_
#define PSH_STORY_STORY_AUTO_READER_H_

#include <atomic>
#include <thread>

#include <opencv2/opencv.hpp>
#include <QObject>

#include "scene/scenes.h"
#include "screen/i_screen.h"
#include "touch/i_touch.h"

namespace psh {

class StoryAutoReader : public QObject {
public:
    Q_OBJECT

public:
    StoryAutoReader(TouchController &touch, IScreen &screen);
    virtual ~StoryAutoReader();

    bool Start();
    void Stop();

signals:
    void stopped();

private:
    void MainLoop();
    bool Swipe(cv::Point from, cv::Point to);
    void Tap(const Scene& scene, SceneItem button);
    std::shared_ptr<const Scene> WaitForScene(
        const std::vector<SceneId>& scenes, int timeout_ms);
    bool Navigate(const Scene& source, SceneItem button);
    bool OpenStory(const Scene& list);
    bool ConfirmStory(const Scene& confirmation);
    bool ReadStory(bool retry_confirmation);
    void ReadStories();

    std::atomic_bool run_flag_{false};
    std::thread worker_;

    TouchController& touch_;
    IScreen& screen_;
    cv::Mat frame_;
};

} // namespace psh

#endif // !PSH_STORY_STORY_AUTO_READER_H_
