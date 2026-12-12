#include "ui/audio/voice_audio.hpp"

#include <QBuffer>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <QtEndian>
#include <cmath>
#include <iostream>

using aidu::ui::VoiceAudio;

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    QByteArray samples(24'000 * 2 * 3, '\0');
    for (qsizetype i = 0; i < samples.size() / 2; ++i) {
        const auto sample = qint16(10'000 * std::sin(double(i) * 0.11519173));
        qToLittleEndian(sample, samples.data() + 2 * i);
    }
    QByteArray wave;
    QBuffer scratch(&wave);
    if (!scratch.open(QIODevice::WriteOnly) || !VoiceAudio::write_wave(scratch, samples, 24'000, 1)) return 1;
    if (wave.size() != samples.size() + 44 || wave.first(4) != "RIFF" || wave.mid(8, 8) != "WAVEfmt " ||
        qFromLittleEndian<quint32>(wave.constData() + 24) != 24'000 || wave.mid(36, 4) != "data" ||
        qFromLittleEndian<quint32>(wave.constData() + 40) != quint32(samples.size()) || wave.sliced(44) != samples) return 2;
    if (VoiceAudio::write_wave(scratch, QByteArray(3, '\0'), 24'000, 1)) return 3;
    if (argc != 2 || QByteArray(argv[1]) != "--loopback") return 0;

    QTemporaryDir temp;
    QFile fixture(temp.filePath("tone.wav"));
    if (!temp.isValid() || !fixture.open(QIODevice::WriteOnly) || fixture.write(wave) != wave.size()) return 4;
    fixture.close();
    VoiceAudio input;
    VoiceAudio player;
    const auto fail = [](const QString& detail) {
        std::cerr << detail.toStdString() << '\n';
        QCoreApplication::exit(5);
    };
    QObject::connect(&input, &VoiceAudio::audio_error, &app, fail);
    QObject::connect(&player, &VoiceAudio::audio_error, &app, fail);
    QObject::connect(&input, &VoiceAudio::recording_ready, &app, [&] {
        auto recording = input.take_recording();
        if (!recording || input.recording()) { app.exit(6); return; }
        QFile captured(recording->fileName());
        if (!captured.open(QIODevice::ReadOnly)) { app.exit(7); return; }
        const auto data = captured.readAll().sliced(44);
        int peak = 0;
        for (qsizetype i = 0; i + 1 < data.size(); i += 2)
            peak = qMax(peak, std::abs(int(qFromLittleEndian<qint16>(data.constData() + i))));
        captured.close();
        const auto path = recording->fileName();
        recording.reset();
        player.stop();
        if (peak < 1000 || QFile::exists(path)) { app.exit(8); return; }
        if (!input.start_capture()) { app.exit(9); return; }
        input.stop();
        QTimer::singleShot(150, &app, [&] { app.exit(input.recording() || input.take_recording() ? 10 : 0); });
        std::cout << "Captured synthetic audio from real Qt playback, peak=" << peak << std::endl;
    });
    QTimer::singleShot(0, &app, [&] {
        if (!input.start_capture() || !player.play(fixture.fileName())) { app.exit(5); return; }
        QTimer::singleShot(1600, &input, &VoiceAudio::finish_capture);
    });
    QTimer::singleShot(8000, &app, [&] { app.exit(11); });
    return app.exec();
}
