#include "stemaudiomixer.h"

#include <QAudioBuffer>
#include <QAudioDecoder>
#include <QAudioSink>
#include <QDataStream>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QUrl>

#include <algorithm>
#include <cstring>
#include <cmath>
#include <limits>

namespace {

constexpr int kStemSampleRate = 44100;
constexpr qint64 kSeekResetThresholdUs = 300000;
constexpr int kFullTrackIndex = -2;

float normalizedSample(const uchar *base, qsizetype index,
                       QAudioFormat::SampleFormat format)
{
    switch (format) {
    case QAudioFormat::UInt8:
        return (qreal(base[index]) - 128.0) / 127.0;
    case QAudioFormat::Int16:
        return reinterpret_cast<const qint16 *>(base)[index] / 32768.0f;
    case QAudioFormat::Int32:
        return reinterpret_cast<const qint32 *>(base)[index] / 2147483648.0f;
    case QAudioFormat::Float:
        return reinterpret_cast<const float *>(base)[index];
    default:
        return 0.0f;
    }
}

void writeNormalized(uchar *base, qsizetype index, QAudioFormat::SampleFormat format,
                     float value)
{
    value = qBound(-1.0f, value, 1.0f);
    switch (format) {
    case QAudioFormat::UInt8:
        base[index] = uchar(qRound(value * 127.0f) + 128);
        break;
    case QAudioFormat::Int16:
        reinterpret_cast<qint16 *>(base)[index] =
            qint16(qBound(-32768, qRound(value * 32767.0f), 32767));
        break;
    case QAudioFormat::Int32:
        reinterpret_cast<qint32 *>(base)[index] =
            qint32(qBound<qint64>(-2147483648LL,
                                  qRound64(qreal(value) * 2147483647.0),
                                  2147483647LL));
        break;
    case QAudioFormat::Float:
        reinterpret_cast<float *>(base)[index] = value;
        break;
    default:
        break;
    }
}

void appendStereo(const QAudioBuffer &buffer, QVector<float> &output, int *sampleRate)
{
    const QAudioFormat format = buffer.format();
    const int channels = format.channelCount();
    const int rate = format.sampleRate();
    if (!buffer.isValid() || channels <= 0 || rate <= 0
        || format.sampleFormat() == QAudioFormat::Unknown) {
        return;
    }
    if (*sampleRate <= 0)
        *sampleRate = rate;
    if (*sampleRate != rate)
        return;

    const qsizetype frames = buffer.frameCount();
    const qsizetype bytesPerFrame = format.bytesPerFrame();
    const uchar *source = buffer.constData<uchar>();
    const qsizetype oldSize = output.size();
    output.resize(oldSize + frames * 2);
    for (qsizetype frame = 0; frame < frames; ++frame) {
        const uchar *frameData = source + frame * bytesPerFrame;
        const float left = normalizedSample(
            frameData, 0, format.sampleFormat());
        const float right = channels > 1
                ? normalizedSample(frameData, 1, format.sampleFormat())
                : left;
        output[oldSize + frame * 2] = left;
        output[oldSize + frame * 2 + 1] = right;
    }
}

QVector<float> resampleTrack(const QVector<float> &input, int sourceRate,
                             int startTrimFrames, int sourceFrames,
                             int targetRate, int targetFrames)
{
    if (sourceFrames <= 1 || targetFrames <= 0 || input.size() < 2)
        return {};
    const int decodedFrames = input.size() / 2;
    startTrimFrames = qBound(0, startTrimFrames, qMax(0, decodedFrames - 1));
    sourceFrames = qMin(sourceFrames, decodedFrames - startTrimFrames);
    if (sourceFrames <= 1)
        return {};
    targetFrames = qMax(1, qRound(qreal(sourceFrames) * targetRate / sourceRate));

    QVector<float> output(targetFrames * 2);
    const qreal step = qreal(sourceFrames) / targetFrames;
    for (int frame = 0; frame < targetFrames; ++frame) {
        const qreal position = frame * step;
        const int first = qMin(sourceFrames - 1, int(position));
        const int second = qMin(sourceFrames - 1, first + 1);
        const qreal fraction = position - first;
        for (int channel = 0; channel < 2; ++channel) {
            const float a = input[(startTrimFrames + first) * 2 + channel];
            const float b = input[(startTrimFrames + second) * 2 + channel];
            output[frame * 2 + channel] = float(a + (b - a) * fraction);
        }
    }
    return output;
}

} // namespace

StemAudioMixer::StemAudioMixer(QObject *parent)
    : QObject(parent)
{
}

StemAudioMixer::~StemAudioMixer()
{
    stopSink();
}

void StemAudioMixer::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    m_outputFailureReported = false;
    if (enabled)
        m_failedLoads.clear();
    else
        resetOutput();
}

void StemAudioMixer::setOutputDevice(const QAudioDevice &device)
{
    if (m_device == device)
        return;
    m_device = device;
    if (m_enabled)
        resetOutput();
}

void StemAudioMixer::setGains(qreal master, qreal vocals, qreal accompaniment)
{
    m_targetGains = {float(qBound(0.0, master, 1.0)),
                     float(qBound(0.0, vocals, 1.0)),
                     float(qBound(0.0, accompaniment, 1.0))};
}

void StemAudioMixer::addChunk(int index, double startSec, double endSec,
                              const QString &vocalsPath,
                              const QString &accompanimentPath)
{
    if (index < 0 || !std::isfinite(startSec) || !std::isfinite(endSec)
        || startSec < 0 || endSec <= startSec
        || !QFileInfo(vocalsPath).isFile()
        || !QFileInfo(accompanimentPath).isFile()) {
        return;
    }
    ChunkSpec spec;
    spec.index = index;
    spec.startSec = startSec;
    spec.endSec = endSec;
    spec.vocalsPath = vocalsPath;
    spec.accompanimentPath = accompanimentPath;
    const ChunkSpec previous = m_specs.value(index);
    m_specs.insert(index, spec);
    if (previous.vocalsPath != vocalsPath
        || previous.accompanimentPath != accompanimentPath) {
        m_chunks.remove(index);
        m_loads.remove(index);
        m_failedLoads.remove(index);
    }

    const qint64 nowUs = m_lastEndUs >= 0
            ? m_lastEndUs
            : qint64(startSec * 1000000.0);
    if (m_enabled
        && nowUs >= qint64(startSec * 1000000.0) - 2000000LL
        && nowUs < qint64(endSec * 1000000.0) + 30000000LL) {
        ensureChunkLoaded(index);
    }
}

void StemAudioMixer::clearChunks()
{
    m_chunks.clear();
    m_loads.clear();
    m_failedLoads.clear();
    m_specs.clear();
    m_fullTracks.reset();
    for (auto *decoder : findChildren<QAudioDecoder *>(QString(), Qt::FindDirectChildrenOnly)) {
        decoder->stop();
        decoder->deleteLater();
    }
    resetOutput();
}

bool StemAudioMixer::FullTrack::open(const QString &path)
{
    file = std::make_shared<QFile>(path);
    if (!file->open(QIODevice::ReadOnly))
        return false;
    QDataStream input(file.get());
    input.setByteOrder(QDataStream::LittleEndian);
    char header[12];
    if (input.readRawData(header, 12) != 12
        || std::memcmp(header, "RIFF", 4) != 0
        || std::memcmp(header + 8, "WAVE", 4) != 0) {
        return false;
    }
    bool haveFormat = false;
    bool haveData = false;
    quint32 dataBytes = 0;
    while (!input.atEnd()) {
        char id[4];
        if (input.readRawData(id, 4) != 4)
            break;
        quint32 size = 0;
        input >> size;
        if (std::memcmp(id, "fmt ", 4) == 0) {
            QByteArray bytes(int(size), Qt::Uninitialized);
            if (size < 16 || input.readRawData(bytes.data(), int(size)) != int(size))
                return false;
            QDataStream format(&bytes, QIODevice::ReadOnly);
            format.setByteOrder(QDataStream::LittleEndian);
            quint16 tag = 0, channelCount = 0, align = 0, bits = 0;
            quint32 rate = 0, byteRate = 0;
            format >> tag >> channelCount >> rate >> byteRate >> align >> bits;
            if (tag == 0xfffe) {
                if (size < 40)
                    return false;
                format.skipRawData(8);
                quint16 subTag = 0;
                format >> subTag;
                tag = subTag;
            }
            if ((tag != 3 || bits != 32) && (tag != 1 || bits != 16))
                return false;
            channels = channelCount;
            sampleRate = int(rate);
            formatTag = tag;
            bitsPerSample = bits;
            haveFormat = channels == 2 && sampleRate > 0;
        } else if (std::memcmp(id, "data", 4) == 0) {
            dataOffset = file->pos();
            dataBytes = size;
            haveData = true;
            break;
        } else {
            if (input.skipRawData(qint64(size) + (size & 1U)) < 0)
                return false;
            continue;
        }
        if (size & 1U)
            input.skipRawData(1);
    }
    if (!haveFormat || !haveData || channels != 2 || sampleRate <= 0)
        return false;
    const qint64 frameBytes = channels * (bitsPerSample / 8);
    if (frameBytes <= 0 || dataBytes < quint32(frameBytes))
        return false;
    frames = dataBytes / frameBytes;
    firstFrame = -1;
    window.clear();
    return frames > 1;
}

bool StemAudioMixer::FullTrack::sample(double seconds, float &left, float &right)
{
    const double offset = seconds * sampleRate;
    if (offset < 0 || offset >= frames)
        return false;
    const qint64 first = qint64(offset);
    const qint64 next = qMin(first + 1, frames - 1);
    if (firstFrame < 0 || first < firstFrame || next >= firstFrame + window.size() / 2) {
        // 只把当前短窗口留在内存中；多读一帧用于区间末端插值。
        const qint64 framesPerWindow = qint64(sampleRate) * 4;
        firstFrame = first / framesPerWindow * framesPerWindow;
        const qint64 count = qMin(frames - firstFrame, framesPerWindow + 1);
        const qint64 frameBytes = qint64(channels) * (bitsPerSample / 8);
        const qint64 bytes = count * frameBytes;
        QByteArray raw(bytes, Qt::Uninitialized);
        if (!file->seek(dataOffset + firstFrame * frameBytes)
            || file->read(raw.data(), bytes) != bytes) {
            firstFrame = -1;
            window.clear();
            return false;
        }
        window.resize(count * 2);
        const uchar *base = reinterpret_cast<const uchar *>(raw.constData());
        for (qint64 frame = 0; frame < count; ++frame) {
            const uchar *frameData = base + frame * frameBytes;
            if (formatTag == 3) {
                const auto *values = reinterpret_cast<const float *>(frameData);
                window[frame * 2] = values[0];
                window[frame * 2 + 1] = values[1];
            } else {
                const auto *values = reinterpret_cast<const qint16 *>(frameData);
                window[frame * 2] = values[0] / 32768.0f;
                window[frame * 2 + 1] = values[1] / 32768.0f;
            }
        }
    }
    const qsizetype a = (first - firstFrame) * 2;
    const qsizetype b = (next - firstFrame) * 2;
    const float fraction = float(offset - first);
    left = window[a] + (window[b] - window[a]) * fraction;
    right = window[a + 1] + (window[b + 1] - window[a + 1]) * fraction;
    return true;
}

void StemAudioMixer::loadFullTracks(const QString &vocalsPath, const QString &accompanimentPath)
{
    if (m_fullTracks)
        return;
    auto tracks = std::make_shared<FullTracks>();
    if (!tracks->vocals.open(vocalsPath) || !tracks->accompaniment.open(accompanimentPath)) {
        emit fullTracksFailed(QStringLiteral("全曲分离音轨无法读取"));
        return;
    }
    tracks->ready = true;
    m_fullTracks = tracks;
    emit fullTracksReady();
}

void StemAudioMixer::resetOutput()
{
    stopSink();
    m_lastEndUs = -1;
    m_lastActiveIndex = -1;
    if (m_mixOutputActive) {
        m_mixOutputActive = false;
        emit mixOutputChanged(false);
    }
}

void StemAudioMixer::ensureChunkLoaded(int index)
{
    if (index < 0 || m_chunks.contains(index) || m_loads.contains(index)
        || m_failedLoads.contains(index)
        || !m_specs.contains(index)) {
        return;
    }
    const ChunkSpec spec = m_specs.value(index);
    if (!QFileInfo(spec.vocalsPath).isFile()
        || !QFileInfo(spec.accompanimentPath).isFile()) {
        return;
    }

    auto load = std::make_shared<ChunkLoad>();
    load->index = index;
    m_loads.insert(index, load);
    emit chunkDecoding(index);

    auto finishOne = [this, load](bool vocals, bool ok,
                                  const QVector<float> &samples,
                                  int sampleRate, const QString &message) {
        if (!m_loads.contains(load->index)
            || m_loads.value(load->index) != load) {
            return;
        }
        if (!ok) {
            load->failed = true;
            if (load->error.isEmpty())
                load->error = message;
        } else if (vocals) {
            load->vocals = samples;
            load->vocalsRate = sampleRate;
            load->vocalsDone = true;
        } else {
            load->accompaniment = samples;
            load->accompanimentRate = sampleRate;
            load->accompanimentDone = true;
        }
        finishLoadIfReady(load);
    };

    decodeFile(spec.vocalsPath,
               [finishOne](bool ok, const QVector<float> &samples, int sampleRate,
                           const QString &message) {
                   finishOne(true, ok, samples, sampleRate, message);
               });
    decodeFile(spec.accompanimentPath,
               [finishOne](bool ok, const QVector<float> &samples, int sampleRate,
                           const QString &message) {
                   finishOne(false, ok, samples, sampleRate, message);
               });
}

void StemAudioMixer::finishLoadIfReady(const std::shared_ptr<ChunkLoad> &load)
{
    if (!load->failed && (!load->vocalsDone || !load->accompanimentDone))
        return;
    m_loads.remove(load->index);
    const ChunkSpec spec = m_specs.value(load->index);
    if (load->failed || spec.index < 0 || load->vocalsRate <= 0
        || load->accompanimentRate <= 0) {
        m_failedLoads.insert(load->index);
        emit chunkDecodeFailed(load->index,
                               load->error.isEmpty()
                                   ? QStringLiteral("分离分片解码失败")
                                   : load->error);
        return;
    }

    auto finalize = [&spec](const QVector<float> &samples, int sourceRate) {
        const int decodedFrames = samples.size() / 2;
        const int expectedSourceFrames = qMax(1, qRound((spec.endSec - spec.startSec) * sourceRate));
        const int sourceFrames = qMin(decodedFrames, expectedSourceFrames);
        const int targetFrames = qMax(
            1, qRound((spec.endSec - spec.startSec) * kStemSampleRate));
        return resampleTrack(samples, sourceRate, 0, sourceFrames,
                             kStemSampleRate, targetFrames);
    };

    auto decoded = std::make_shared<DecodedChunk>();
    decoded->index = spec.index;
    decoded->startSec = spec.startSec;
    decoded->endSec = spec.endSec;
    decoded->sampleRate = kStemSampleRate;
    decoded->vocals = finalize(load->vocals, load->vocalsRate);
    decoded->accompaniment =
        finalize(load->accompaniment, load->accompanimentRate);
    if (decoded->frames() <= 1) {
        m_failedLoads.insert(spec.index);
        emit chunkDecodeFailed(spec.index, QStringLiteral("分离分片采样为空"));
        return;
    }
    m_chunks.insert(spec.index, decoded);
}

void StemAudioMixer::decodeFile(const QString &path, DecodeFileCb callback)
{
    auto samples = std::make_shared<QVector<float>>();
    auto sampleRate = std::make_shared<int>(0);
    decodeAudio(path, [samples, sampleRate](const QAudioBuffer &buffer) {
        appendStereo(buffer, *samples, sampleRate.get());
        return true;
    }, [samples, sampleRate, callback](bool ok, const QString &message) {
        callback(ok && !samples->isEmpty(), *samples, *sampleRate, message);
    });
}

void StemAudioMixer::decodeAudio(const QString &path,
                                std::function<bool(const QAudioBuffer &)> consume,
                                std::function<void(bool, const QString &)> finished)
{
    auto *decoder = new QAudioDecoder(this);
    // 保留解码器原生格式，在客户端统一转为浮点双声道。
    auto completed = std::make_shared<bool>(false);
    const auto complete = [decoder, finished, completed](bool ok, const QString &message) {
        if (*completed)
            return;
        *completed = true;
        decoder->deleteLater();
        finished(ok, message.isEmpty() && !ok ? QStringLiteral("分离音频解码失败") : message);
    };
    const auto drain = [decoder, completed, consume, complete]() {
        if (*completed)
            return;
        while (decoder->bufferAvailable()) {
            const QAudioBuffer buffer = decoder->read();
            if (!buffer.isValid())
                break;
            if (!consume(buffer)) {
                complete(false, QStringLiteral("无法保存解码后的分离音轨"));
                decoder->stop();
                break;
            }
        }
    };
    connect(decoder, &QAudioDecoder::bufferReady, this, drain);
    connect(decoder, &QAudioDecoder::finished, decoder, [decoder, drain, complete]() {
        drain();
        complete(decoder->error() == QAudioDecoder::NoError, decoder->errorString());
    }, Qt::QueuedConnection);
    connect(decoder, qOverload<QAudioDecoder::Error>(&QAudioDecoder::error),
            this, [decoder, complete](QAudioDecoder::Error) {
                complete(false, decoder->errorString());
            });
    decoder->setSource(QUrl::fromLocalFile(path));
    decoder->start();
}

void StemAudioMixer::processOriginalBuffer(const QAudioBuffer &buffer,
                                           qint64 enginePositionMs)
{
    if (!m_enabled || !buffer.isValid())
        return;

    const QAudioFormat format = buffer.format();
    const int channels = format.channelCount();
    if (!format.isValid() || channels < 1 || channels > 2
        || format.sampleFormat() == QAudioFormat::Unknown) {
        if (!m_outputFailureReported) {
            m_outputFailureReported = true;
            emit outputUnavailable(QStringLiteral("当前原曲 PCM 格式不支持人声分离混音"));
        }
        return;
    }

    qint64 startUs = buffer.startTime();
    if (startUs < 0)
        startUs = enginePositionMs >= 0 ? enginePositionMs * 1000 : m_lastEndUs;
    if (startUs < 0)
        startUs = 0;

    if (m_lastEndUs >= 0 && qAbs(startUs - m_lastEndUs) > kSeekResetThresholdUs)
        resetOutput();

    const qsizetype frames = buffer.frameCount();
    const qsizetype frameBytes = format.bytesPerFrame();
    QByteArray output(buffer.byteCount(), Qt::Uninitialized);
    uchar *destination = reinterpret_cast<uchar *>(output.data());
    const uchar *source = buffer.constData<uchar>();
    const int rate = format.sampleRate();

    const double startSec = startUs / 1000000.0;
    int currentSpec = specIndexAt(startSec);
    if (currentSpec >= 0) {
        ensureChunkLoaded(currentSpec);
        const int next = nextChunkIndex(currentSpec);
        if (next >= 0)
            ensureChunkLoaded(next);
    }

    const DecodedChunk *chunk = chunkAt(startSec);
    auto *full = m_fullTracks && m_fullTracks->ready ? m_fullTracks.get() : nullptr;
    if (m_chunks.isEmpty() && !full) {
        resetOutput();
        m_lastEndUs = startUs + buffer.duration();
        return;
    }
    int usedIndex = -1;
    if (!m_mixOutputActive)
        m_appliedGains = m_targetGains;
    // 在 PCM 上平滑应用增益；拖动滑杆不调用声卡接口，骤变也不会形成爆音。
    auto &gains = m_appliedGains;
    const bool ramping = gains.master != m_targetGains.master || gains.vocals != m_targetGains.vocals
        || gains.accompaniment != m_targetGains.accompaniment;
    const float gainStep = 1.0f / (rate * 0.015f);
    const auto advanceGain = [gainStep](float current, float target) {
        if (target > current)
            return qMin(current + gainStep, target);
        return qMax(current - gainStep, target);
    };
    for (qsizetype frame = 0; frame < frames; ++frame) {
        if (ramping) {
            gains.master = advanceGain(gains.master, m_targetGains.master);
            gains.vocals = advanceGain(gains.vocals, m_targetGains.vocals);
            gains.accompaniment = advanceGain(gains.accompaniment, m_targetGains.accompaniment);
        }
        const double timeSec = startSec + qreal(frame) / rate;
        if (!chunk || timeSec < chunk->startSec || timeSec >= chunk->endSec) {
            chunk = chunkAt(timeSec);
        }

        const uchar *sourceFrame = source + frame * frameBytes;
        const float originalLeft =
            normalizedSample(sourceFrame, 0, format.sampleFormat());
        const float originalRight = channels > 1
                ? normalizedSample(sourceFrame, 1, format.sampleFormat())
                : originalLeft;

        float mixedLeft = originalLeft;
        float mixedRight = originalRight;
        bool separated = false;
        if (chunk) {
            const double position = (timeSec - chunk->startSec) * chunk->sampleRate;
            const int first = int(position);
            if (first >= 0 && first + 1 < chunk->frames()) {
                const float fraction = float(position - first);
                const auto sample = [chunk, first, fraction](bool vocals, int channel) {
                    const QVector<float> &track =
                        vocals ? chunk->vocals : chunk->accompaniment;
                    const float a = track[first * 2 + channel];
                    const float b = track[(first + 1) * 2 + channel];
                    return a + (b - a) * fraction;
                };
                const float vocalLeft = sample(true, 0);
                const float vocalRight = sample(true, 1);
                const float accompanimentLeft = sample(false, 0);
                const float accompanimentRight = sample(false, 1);
                mixedLeft = vocalLeft * gains.vocals + accompanimentLeft * gains.accompaniment;
                mixedRight = vocalRight * gains.vocals + accompanimentRight * gains.accompaniment;
                usedIndex = chunk->index;
                separated = true;
            }
        }
        if (!separated && full) {
            float vl, vr, al, ar;
            if (full->vocals.sample(timeSec, vl, vr)
                && full->accompaniment.sample(timeSec, al, ar)) {
                mixedLeft = vl * gains.vocals + al * gains.accompaniment;
                mixedRight = vr * gains.vocals + ar * gains.accompaniment;
                usedIndex = kFullTrackIndex;
            }
        }

        if (channels == 1) {
            writeNormalized(destination + frame * frameBytes, 0,
                            format.sampleFormat(),
                            (mixedLeft + mixedRight) * 0.5f * gains.master);
        } else {
            writeNormalized(destination + frame * frameBytes, 0,
                            format.sampleFormat(), mixedLeft * gains.master);
            writeNormalized(destination + frame * frameBytes, 1,
                            format.sampleFormat(), mixedRight * gains.master);
        }
    }

    const qint64 endUs = startUs + qint64(qreal(frames) * 1000000.0 / rate);
    if (usedIndex == -1) {
        const bool wasActive = m_mixOutputActive;
        resetOutput();
        m_lastEndUs = endUs;
        if (wasActive)
            emit playbackFallback();
        return;
    }
    m_lastEndUs = endUs;
    ensureSink(format);
    if (!m_sinkDevice)
        return;
    const qint64 expectedBytes = output.size();
    qint64 written = 0;
    while (written < expectedBytes && m_sinkDevice) {
        const qint64 n = m_sinkDevice->write(output.constData() + written,
                                             expectedBytes - written);
        if (n <= 0)
            break;
        written += n;
    }
    if (m_sink && m_sink->state() == QtAudio::StoppedState && m_sink->error() != QtAudio::NoError) {
        const auto error = m_sink->error();
        resetOutput();
        emit outputUnavailable(QStringLiteral("分离混音输出失败（错误码 %1）").arg(int(error)));
        return;
    }
    if (written > 0) {
        if (!m_mixOutputActive) {
            m_mixOutputActive = true;
            emit mixOutputChanged(true);
        }
        if (m_lastActiveIndex != usedIndex) {
            m_lastActiveIndex = usedIndex;
            if (usedIndex >= 0)
                evictChunksAround(usedIndex);
            emit playbackActive(usedIndex >= 0 ? usedIndex : -1);
        }
    }
}

void StemAudioMixer::ensureSink(const QAudioFormat &format)
{
    if (m_sink && m_sinkDevice && m_sinkFormat == format)
        return;
    stopSink();
    m_sinkFormat = format;
    m_sink = m_device.isNull()
            ? new QAudioSink(format, this)
            : new QAudioSink(m_device, format, this);
    m_sink->setBufferSize(format.bytesForDuration(400000));
    m_sinkDevice = m_sink->start();
    if (!m_sinkDevice || m_sink->error() != QtAudio::NoError) {
        const QString error = QStringLiteral("无法启动分离混音输出（错误码 %1）")
                                  .arg(int(m_sink->error()));
        stopSink();
        if (!m_outputFailureReported) {
            m_outputFailureReported = true;
            emit outputUnavailable(error);
        }
        return;
    }
    m_outputFailureReported = false;
}

void StemAudioMixer::stopSink()
{
    m_sinkDevice = nullptr;
    if (m_sink) {
        m_sink->stop();
        m_sink->deleteLater();
        m_sink = nullptr;
    }
    m_sinkFormat = QAudioFormat();
}

void StemAudioMixer::evictChunksAround(int index)
{
    const QList<int> keys = m_chunks.keys();
    for (int key : keys) {
        if (key < index - 1 || key > index + 2)
            m_chunks.remove(key);
    }
}

const StemAudioMixer::DecodedChunk *StemAudioMixer::chunkAt(double timeSec) const
{
    for (auto it = m_chunks.cbegin(); it != m_chunks.cend(); ++it) {
        const auto &chunk = it.value();
        if (timeSec >= chunk->startSec && timeSec < chunk->endSec)
            return chunk.get();
    }
    return nullptr;
}

int StemAudioMixer::specIndexAt(double timeSec) const
{
    for (auto it = m_specs.cbegin(); it != m_specs.cend(); ++it) {
        if (timeSec >= it.value().startSec && timeSec < it.value().endSec)
            return it.key();
    }
    return -1;
}

int StemAudioMixer::nextChunkIndex(int index) const
{
    const auto current = m_specs.constFind(index);
    if (current == m_specs.cend())
        return -1;
    int next = -1;
    double nextStart = std::numeric_limits<double>::max();
    for (auto it = m_specs.cbegin(); it != m_specs.cend(); ++it) {
        if (it.value().startSec >= current.value().endSec
            && it.value().startSec < nextStart) {
            next = it.key();
            nextStart = it.value().startSec;
        }
    }
    return next;
}
