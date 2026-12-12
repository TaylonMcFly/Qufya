#pragma once

#include <QByteArray>
#include <QObject>
#include <QTemporaryFile>
#include <QTimer>
#include <memory>

class QAudioSource;
class QIODevice;
class QMediaPlayer;

namespace aidu::ui {

class VoiceAudio final : public QObject {
    Q_OBJECT
public:
    explicit VoiceAudio(QObject* parent = nullptr);
    ~VoiceAudio() override;

    bool recording() const { return source_ != nullptr; }
    bool start_capture();
    void finish_capture();
    void stop();
    bool play(const QString& wav_file);
    std::shared_ptr<QTemporaryFile> take_recording();

    static bool write_wave(QIODevice& device, const QByteArray& pcm, int sample_rate, int channels);

signals:
    void recording_ready();
    void recording_changed(bool recording);
    void audio_error(const QString& message);

private:
    void drain_capture();
    void release_capture();
    void stop_playback();

    QTimer deadline_;
    QAudioSource* source_ = nullptr;
    QIODevice* input_ = nullptr;
    QMediaPlayer* player_ = nullptr;
    QByteArray pcm_;
    std::shared_ptr<QTemporaryFile> captured_;
    qsizetype byte_limit_ = 0;
    int sample_rate_ = 0;
    int channels_ = 0;
};

} // namespace aidu::ui
