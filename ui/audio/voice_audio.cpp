#include "ui/audio/voice_audio.hpp"

#include <QAudioDevice>
#include <QAudioOutput>
#include <QAudioSource>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMediaDevices>
#include <QMediaPlayer>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <utility>

namespace aidu::ui {
namespace {
constexpr int max_capture_seconds = 60;
constexpr qsizetype max_pcm_bytes = 16 * 1024 * 1024;

QString recording_template() {
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (data.isEmpty()) return {};
    const QString path = QDir(data).filePath("voice-capture");
    const QFileInfo info(path);
    if (info.isSymLink() || info.isJunction() || !QDir().mkpath(path)) return {};
    const QDir folder(path);
    // Files from exited clients can outlive a crash. The grace period far exceeds an IPC request.
    const auto cutoff = QDateTime::currentDateTimeUtc().addDays(-1);
    static const QRegularExpression owned("^aidu-mic-[A-Za-z0-9]{6}\\.wav$");
    for (const auto& file : folder.entryInfoList({"aidu-mic-*.wav"}, QDir::Files | QDir::NoSymLinks)) {
        if (owned.match(file.fileName()).hasMatch() && file.lastModified().toUTC() < cutoff)
            QFile::remove(file.absoluteFilePath());
    }
    return folder.filePath("aidu-mic-XXXXXX.wav");
}
}

VoiceAudio::VoiceAudio(QObject* parent) : QObject(parent) {
    deadline_.setSingleShot(true);
    connect(&deadline_, &QTimer::timeout, this, &VoiceAudio::finish_capture);
}

VoiceAudio::~VoiceAudio() {
    blockSignals(true);
    stop();
}

bool VoiceAudio::start_capture() {
    if (recording()) return true;
    stop_playback();
    const auto device = QMediaDevices::defaultAudioInput();
    if (device.isNull()) { emit audio_error("No microphone is available."); return false; }

    QAudioFormat format;
    format.setSampleFormat(QAudioFormat::Int16);
    for (const int rate : {16000, device.preferredFormat().sampleRate(), 48000, 44100}) {
        if (rate < 8000 || rate > 96000) continue;
        format.setSampleRate(rate);
        for (const int channels : {1, 2}) {
            format.setChannelCount(channels);
            if (device.isFormatSupported(format)) break;
        }
        if (device.isFormatSupported(format)) break;
    }
    if (!format.isValid() || !device.isFormatSupported(format)) {
        emit audio_error("The microphone does not support mono or stereo PCM recording.");
        return false;
    }
    auto* source = new QAudioSource(device, format, this);
    auto* input = source->start();
    if (!input || source->error() != QAudio::NoError) {
        delete source;
        emit audio_error("Could not start the microphone. Check the device and its permissions.");
        return false;
    }
    source_ = source;
    input_ = input;
    sample_rate_ = format.sampleRate();
    channels_ = format.channelCount();
    byte_limit_ = qMin(max_pcm_bytes, qsizetype(format.bytesForDuration(max_capture_seconds * 1'000'000LL)));
    pcm_.clear();
    captured_.reset();
    const QPointer<QAudioSource> owner(source);
    connect(input, &QIODevice::readyRead, this, [this, owner] {
        if (!owner || owner != source_) return;
        drain_capture();
        if (pcm_.size() >= byte_limit_) finish_capture();
    });
    connect(source, &QAudioSource::stateChanged, this, [this, owner](QAudio::State state) {
        if (!owner || owner != source_ || state != QAudio::StoppedState) return;
        release_capture();
        pcm_.clear();
        emit audio_error("Microphone recording stopped unexpectedly.");
    }, Qt::QueuedConnection);
    deadline_.start(max_capture_seconds * 1000);
    emit recording_changed(true);
    if (input_ && input_->bytesAvailable()) drain_capture();
    return true;
}

void VoiceAudio::drain_capture() {
    if (input_ && pcm_.size() < byte_limit_) pcm_.append(input_->read(byte_limit_ - pcm_.size()));
}

void VoiceAudio::release_capture() {
    auto* source = std::exchange(source_, nullptr);
    if (!source) return;
    deadline_.stop();
    if (input_) input_->disconnect(this);
    input_ = nullptr;
    source->stop();
    source->deleteLater();
    emit recording_changed(false);
}

void VoiceAudio::finish_capture() {
    if (!recording()) return;
    drain_capture();
    release_capture();
    const qsizetype frame = 2 * channels_;
    pcm_.truncate(pcm_.size() - pcm_.size() % frame);
    const QString path = recording_template();
    auto file = std::make_shared<QTemporaryFile>(path);
    const bool saved = !path.isEmpty() && pcm_.size() >= sample_rate_ * frame / 10 && file->open()
                       && write_wave(*file, pcm_, sample_rate_, channels_) && file->flush();
    pcm_.clear();
    if (!saved) { emit audio_error("No usable recording was saved. Try again."); return; }
    file->close();
    captured_ = std::move(file);
    emit recording_ready();
}

std::shared_ptr<QTemporaryFile> VoiceAudio::take_recording() {
    return std::exchange(captured_, nullptr);
}

void VoiceAudio::stop_playback() {
    auto* player = std::exchange(player_, nullptr);
    if (!player) return;
    player->stop();
    player->setSource({});
    player->deleteLater();
}

void VoiceAudio::stop() {
    release_capture();
    pcm_.clear();
    captured_.reset();
    stop_playback();
}

bool VoiceAudio::play(const QString& wav_file) {
    stop();
    if (!QFileInfo(wav_file).isFile()) { emit audio_error("The reply audio is unavailable."); return false; }
    const auto device = QMediaDevices::defaultAudioOutput();
    if (device.isNull()) { emit audio_error("No audio output device is available."); return false; }
    auto* player = new QMediaPlayer(this);
    player_ = player;
    player->setAudioOutput(new QAudioOutput(device, player));
    const QPointer<QMediaPlayer> owner(player);
    connect(player, &QMediaPlayer::errorOccurred, this, [this, owner](QMediaPlayer::Error, const QString& message) {
        if (!owner || owner != player_) return;
        stop_playback();
        emit audio_error(message.isEmpty() ? "Playback failed." : message);
    });
    connect(player, &QMediaPlayer::mediaStatusChanged, this, [this, owner](QMediaPlayer::MediaStatus status) {
        if (owner && owner == player_ && status == QMediaPlayer::EndOfMedia) stop_playback();
    });
    player->setSource(QUrl::fromLocalFile(wav_file));
    if (player_ != player) return false;
    player->play();
    return player_ == player;
}

bool VoiceAudio::write_wave(QIODevice& device, const QByteArray& pcm, int sample_rate, int channels) {
    if (sample_rate < 8000 || sample_rate > 96000 || channels < 1 || channels > 2 || pcm.isEmpty() ||
        pcm.size() > max_pcm_bytes || pcm.size() % (channels * 2)) return false;
    QDataStream header(&device);
    header.setByteOrder(QDataStream::LittleEndian);
    header.writeRawData("RIFF", 4);
    header << quint32(36 + pcm.size());
    header.writeRawData("WAVEfmt ", 8);
    header << quint32(16) << quint16(1) << quint16(channels) << quint32(sample_rate)
           << quint32(sample_rate * channels * 2) << quint16(channels * 2) << quint16(16);
    header.writeRawData("data", 4);
    header << quint32(pcm.size());
    return header.status() == QDataStream::Ok && device.write(pcm) == pcm.size();
}

} // namespace aidu::ui
