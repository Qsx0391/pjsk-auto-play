#include "scene/scenes.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <algorithm>
#include <stdexcept>

using namespace psh;
using namespace std::chrono_literals;

static void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    Require(temp.isValid() && qputenv("PJSH_SCENES_DIR", temp.path().toUtf8()), "temp dir");
    const QString name = GetSceneDefinition(SceneId::SoloSongPlaying).name;
    const QString dir = temp.filePath(name);
    Require(QDir().mkpath(dir), "create scene");
    auto load = [&](const QByteArray& json) {
        QFile file(dir + "/scene.json");
        Require(file.open(QIODevice::WriteOnly) && file.write(json) == json.size(), "write scene");
        file.close();
        Scenes::Reload();
        return Scenes::GetSceneCopy(name);
    };
    auto scene = load("{}");
    Require(scene.points.isEmpty() && scene.areas.isEmpty() && scene.rects.isEmpty(),
            "missing geometry stays empty");
    Require(scene.check.min_psnr == 35 && scene.check.stable_for == 800ms, "common defaults");
    scene = load(R"({"version":2,"check":{"min_psnr":101,"stable_ms":-1}})");
    Require(scene.check.min_psnr == 35 && scene.check.stable_for == 800ms, "invalid values");
    scene.full_img = cv::Mat::zeros(8, 8, CV_8UC3);
    scene.check.rect = {0, 0, 8, 8};
    scene.check.min_psnr = 45.5;
    scene.check.stable_for = 123ms;
    Scenes::SaveScene(scene);
    const auto stored = Scenes::GetScene(SceneId::SoloSongPlaying);
    Require(stored->check.stable_for == 123ms && stored->check.min_psnr == 45.5, "round trip");
    cv::Mat frame(8, 8, CV_8UC3, cv::Scalar::all(5));
    Require(!stored->Check(frame) && stored->Check(frame, 35), "direct threshold");
    Require(!Scenes::MatchScene({scene.id}, frame) && Scenes::MatchScene({scene.id}, frame, 35),
            "match threshold");
    scene.check.min_psnr = 35;
    Require(scene.TestCheck(frame) && !stored->Check(frame), "isolated draft");

    if (argc == 2) {
        Require(qputenv("PJSH_SCENES_DIR", app.arguments().at(1).toUtf8()), "fixture directory");
        Scenes::Reload();
        const auto popup = Scenes::GetScene(SceneId::MultiRoomDisbanded2);
        Require(popup->GetButton(SceneItem::Confirm) == cv::Point(640, 424), "popup OK");
        const std::vector<SceneId> multi = {
            SceneId::MultiRoomDisbanded2, SceneId::MultiRoomDisbanded, SceneId::MultiSongPlaying,
            SceneId::MultiSongConfirm, SceneId::CheerfulSongConfirm, SceneId::MultiModeChoosing,
            SceneId::MultiSongChoosing, SceneId::MainMenu, SceneId::LiveMenu};
        for (const auto& definition : GetSceneDefinitions()) {
            const auto sample = Scenes::GetScene(definition.id);
            const auto match = Scenes::MatchScene(multi, sample->full_img);
            if (std::find(multi.begin(), multi.end(), sample->id) != multi.end()) {
                Require(match && match->id == sample->id, "wrong multi scene");
            } else {
                Require(!match, "false multi detection");
            }
        }
    }
}
