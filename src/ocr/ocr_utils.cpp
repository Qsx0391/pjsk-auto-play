#include "ocr/ocr_utils.h"

#include <memory>

#include <tesseract/baseapi.h>
extern "C" {
#include <leptonica/allheaders.h>
}
#include <spdlog/spdlog.h>
#include <QDir>
#include <QRegularExpression>

namespace {

Pix* CvMatToPix(const cv::Mat& mat) {
    if (mat.empty()) return nullptr;

    cv::Mat tmp;
    int depth = mat.depth();

    if (mat.channels() == 1) {
        if (depth != CV_8U) {
            mat.convertTo(tmp, CV_8U);
        } else {
            tmp = mat;
        }

        Pix* p = pixCreate(tmp.cols, tmp.rows, 8);
        if (!p) return nullptr;

        for (int y = 0; y < tmp.rows; ++y) {
            const uint8_t* src = tmp.ptr<uint8_t>(y);
            l_uint32* dst = pixGetData(p) + y * pixGetWpl(p);
            for (int x = 0; x < tmp.cols; ++x) {
                SET_DATA_BYTE(dst, x, src[x]);
            }
        }
        return p;
    }

    if (mat.channels() == 3) {
        cv::cvtColor(mat, tmp, cv::COLOR_BGR2RGB);
    } else if (mat.channels() == 4) {
        cv::cvtColor(mat, tmp, cv::COLOR_BGRA2RGBA);
    } else {
        return nullptr;
    }

    Pix* p = pixCreate(tmp.cols, tmp.rows, 32);
    if (!p) return nullptr;

    for (int y = 0; y < tmp.rows; ++y) {
        const uint8_t* src = tmp.ptr<uint8_t>(y);
        l_uint32* dst = pixGetData(p) + y * pixGetWpl(p);
        for (int x = 0; x < tmp.cols; ++x) {
            const uint8_t r = src[x * tmp.channels() + 0];
            const uint8_t g = src[x * tmp.channels() + 1];
            const uint8_t b = src[x * tmp.channels() + 2];
            const uint8_t a = (tmp.channels() == 4) ? src[x * 4 + 3] : 0xFF;
            composeRGBAPixel(r, g, b, a, &dst[x]);
        }
    }
    return p;
}

bool InitOcr(tesseract::TessBaseAPI& tess, const char* lang) {
    QString tessdata_path = QDir::currentPath() + "/tessdata";
    if (tess.Init(tessdata_path.toLocal8Bit().constData(), lang)) {
        spdlog::error("Tesseract init failed with tessdata path: {}",
                      tessdata_path.toUtf8().constData());
        return false;
    }
    tess.SetVariable("user_defined_dpi", "300");
    return true;
}

std::pair<QString, int> OcrOnceWithLang(Pix* pix, const char* lang) {
    tesseract::TessBaseAPI tess;
    if (!pix || !InitOcr(tess, lang)) return {QString(), 0};

    tess.SetPageSegMode(tesseract::PSM_SINGLE_LINE);
    tess.SetVariable("preserve_interword_spaces", "1");
    tess.SetImage(pix);
    char* outText = tess.GetUTF8Text();
    QString text;
    if (outText) {
        text = QString::fromUtf8(outText).simplified();
        delete[] outText;
    }
    const int conf = tess.MeanTextConf();
    return {text, conf};
}

} // namespace

namespace psh {

cv::Mat PreprocessWhiteTextForOCR(const cv::Mat& image) {
    try {
        if (image.empty()) return image;

        cv::Mat gray;
        if (image.channels() == 3)
            cv::cvtColor(image, gray, cv::COLOR_BGR2GRAY);
        else if (image.channels() == 4)
            cv::cvtColor(image, gray, cv::COLOR_BGRA2GRAY);
        else
            gray = image.clone();

        cv::Ptr<cv::CLAHE> clahe = cv::createCLAHE(2.0, cv::Size(8, 8));
        clahe->apply(gray, gray);

        cv::Mat bin;
        cv::threshold(gray, bin, 200, 255, cv::THRESH_BINARY);

        cv::bitwise_not(bin, bin);

        return bin;
    } catch (...) {
        return image;
    }
}

static std::pair<QString, int> ReadJapaneseTextLine(const cv::Mat& image) {
    const cv::Mat processed = PreprocessWhiteTextForOCR(image);
    Pix* pix = CvMatToPix(processed);
    if (!pix) return {};

    auto result = OcrOnceWithLang(pix, "jpn");
    pixDestroy(&pix);
    return result;
}

QString RecognizeJapaneseTextLine(const cv::Mat& image) {
    return ReadJapaneseTextLine(image).first;
}

QString ExtractSongNameFromImage(const cv::Mat& image) {
    auto [text_jpn, conf_jpn] = ReadJapaneseTextLine(image);
    spdlog::info("OCR result (JPN): {} (conf={})",
                 text_jpn.toUtf8().constData(), conf_jpn);
    return text_jpn;
}

std::vector<std::optional<SongLevel>> ExtractSongLevelsFromImages(const std::vector<cv::Mat>& images) {
    constexpr int kMinConfidence = 50;
    static const QRegularExpression level_pattern(QStringLiteral(R"(\A([0-9]{1,2})([+＋]?)\z)"));
    std::vector<std::optional<SongLevel>> results(images.size());
    tesseract::TessBaseAPI tess;
    if (images.empty() || !InitOcr(tess, "jpn+~jpn_vert")) {
        return results;
    }

    tess.SetPageSegMode(tesseract::PSM_SINGLE_LINE);
    tess.SetVariable("tessedit_char_whitelist", "0123456789+＋");
    for (std::size_t i = 0; i < images.size(); ++i) {
        const auto& image = images[i];
        if (image.empty() || image.type() != CV_8UC1) {
            continue;
        }
        tess.SetImage(image.data, image.cols, image.rows, 1, static_cast<int>(image.step));
        const std::unique_ptr<char[]> raw(tess.GetUTF8Text());
        if (!raw || tess.MeanTextConf() < kMinConfidence) {
            continue;
        }
        auto text = QString::fromUtf8(raw.get()).trimmed();
        // jpn 模型会把粗体的 1 读成长音符等横竖线，白名单对它无效
        static const QRegularExpression one_like(QStringLiteral("[ー一－—|lIｌＩ丨]"));
        text.replace(one_like, QStringLiteral("1"));
        text.remove(QLatin1Char(' '));
        const auto match = level_pattern.match(text);
        const int number = match.captured(1).toInt();
        if (number > 0) {
            results[i] = SongLevel{number, !match.captured(2).isEmpty()};
        }
    }
    return results;
}

} // namespace psh
