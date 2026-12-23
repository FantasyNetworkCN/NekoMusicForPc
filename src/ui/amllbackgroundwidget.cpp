#include "amllbackgroundwidget.h"

#include <QDateTime>
#include <QLinearGradient>
#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include <QOpenGLTexture>
#include <QPainter>
#include <QRandomGenerator>
#include <QShowEvent>
#include <QTimer>
#include <QtMath>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace {

constexpr int kSubdivisions = 50;
constexpr qreal kLayerFadeSecs = 0.65;
constexpr qreal kPi = 3.14159265358979323846;

void boxBlurPass(QImage &image, int radius, bool horizontal)
{
    if (radius <= 0 || image.isNull())
        return;
    const QImage source = image;
    const int w = source.width();
    const int h = source.height();
    const int diameter = radius * 2 + 1;
    for (int y = 0; y < h; ++y) {
        QRgb *out = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < w; ++x) {
            int r = 0, g = 0, b = 0, a = 0, count = 0;
            for (int d = -radius; d <= radius; ++d) {
                const int sx = horizontal ? std::clamp(x + d, 0, w - 1) : x;
                const int sy = horizontal ? y : std::clamp(y + d, 0, h - 1);
                const QRgb px = reinterpret_cast<const QRgb *>(
                    source.constScanLine(sy))[sx];
                r += qRed(px);
                g += qGreen(px);
                b += qBlue(px);
                a += qAlpha(px);
                ++count;
            }
            Q_UNUSED(diameter)
            out[x] = qRgba(r / count, g / count, b / count, a / count);
        }
    }
}

void blurTextureImage(QImage &image)
{
    for (int iteration = 0; iteration < 4; ++iteration) {
        boxBlurPass(image, 2, true);
        boxBlurPass(image, 2, false);
    }
}

struct ControlPointInit {
    qreal x = 0;
    qreal y = 0;
    qreal ur = 0;
    qreal vr = 0;
    qreal up = 1;
    qreal vp = 1;
};

constexpr ControlPointInit cp(qreal x, qreal y, qreal ur = 0, qreal vr = 0,
                              qreal up = 1, qreal vp = 1)
{
    return ControlPointInit{x, y, ur, vr, up, vp};
}

struct ControlPointPreset {
    int width = 5;
    int height = 5;
    std::vector<ControlPointInit> points;
};

const std::vector<ControlPointPreset> &controlPointPresets()
{
    static const std::vector<ControlPointPreset> presets = {
        {5, 5, {
            cp(-1, -1), cp(-0.5, -1), cp(0, -1), cp(0.5, -1), cp(1, -1),
            cp(-1, -0.5), cp(-0.5, -0.5),
            cp(-0.0052029684413368305, -0.6131420587090777),
            cp(0.5884227308309977, -0.3990805107556692), cp(1, -0.5),
            cp(-1, 0), cp(-0.4210024670505933, -0.11895058380429502),
            cp(-0.1019613423315412, -0.023812118047224606,
               0, -47, 0.629, 0.849),
            cp(0.40275125660925437, -0.06345314544600389), cp(1, 0),
            cp(-1, 0.5), cp(0.06801958477287173, 0.5205913248960121,
                           -31, -45, 1, 1),
            cp(0.21446469120128908, 0.29331610114301043, 6, -56, 0.566, 1.321),
            cp(0.5, 0.5), cp(1, 0.5),
            cp(-1, 1), cp(-0.31378372841550195, 1),
            cp(0.26153633255328046, 1), cp(0.5, 1), cp(1, 1),
        }},
        {4, 4, {
            cp(-1, -1), cp(-0.33333333333333337, -1),
            cp(0.33333333333333326, -1), cp(1, -1),
            cp(-1, -0.04495399932657351),
            cp(-0.24056117520129328, -0.22465999020104),
            cp(0.334758885767489, -0.00531297192779423),
            cp(0.9989920470678106, -0.3382976020775408, 8, 0, 0.566, 1.792),
            cp(-1, 0.33333333333333326),
            cp(-0.3425497314639411, -0.000027501607956947893),
            cp(0.3321437945812673, 0.1981776353859399),
            cp(1, 0.0766118180296832),
            cp(-1, 1), cp(-0.33333333333333337, 1),
            cp(0.33333333333333326, 1), cp(1, 1),
        }},
        {4, 4, {
            cp(-1, -1, 0, 0, 1, 2.075),
            cp(-0.33333333333333337, -1),
            cp(0.33333333333333326, -1), cp(1, -1),
            cp(-1, -0.4545779491139603),
            cp(-0.33333333333333337, -0.33333333333333337),
            cp(0.0889403142626457, -0.6025711180694033, -32, 45),
            cp(1, -0.33333333333333337),
            cp(-1, -0.07402408608567845, 1, 0, 1, 0.094),
            cp(-0.2719422694359541, 0.09775369930903222, 25, -18, 1.321, 0),
            cp(0.19877414408395877, 0.4307383294587789, 48, -40, 0.755, 0.975),
            cp(1, 0.33333333333333326, -37, 0),
            cp(-1, 1), cp(-0.33333333333333337, 1),
            cp(0.5125850864305672, 1, -20, -18, 0, 1.604), cp(1, 1),
        }},
        {5, 5, {
            cp(-1, -1), cp(-0.4501953125, -1, 0, 55, 1, 2.075),
            cp(0.1953125, -1), cp(0.4580078125, -1, 0, -25),
            cp(1, -1),
            cp(-1, -0.2514475377525607, -16, 0, 2.327, 0.943),
            cp(-0.55859375, -0.6609325945787148, 47, 0, 2.358, 0.377),
            cp(0.232421875, -0.5244375756366635, -66, -25, 1.855, 1.164),
            cp(0.685546875, -0.3753706470552125),
            cp(1, -0.6699125300354287),
            cp(-1, 0.035910396862284255),
            cp(-0.4921875, 0.005378616309457018, 90, 23, 1, 1.981),
            cp(0.021484375, -0.1365043639066228, 0, 42),
            cp(0.4765625, 0.05925822904974043, -30, 0, 1.95, 0.44),
            cp(1, 0.251428847823418),
            cp(-1, 0.6968336464764276, -68, 0, 1, 0.786),
            cp(-0.6904296875, 0.5890744209958608, -68, 0),
            cp(0.1845703125, 0.3879238667654693, 61, 0),
            cp(0.60546875, 0.4633553246018661, -47, -59, 0.849, 1.73),
            cp(1, 0.6214021886400309, -33, 0, 0.377, 1.604),
            cp(-1, 1), cp(-0.5, 1, 0, -73),
            cp(-0.3271484375, 1, 0, -24, 0.314, 2.704),
            cp(0.5, 1), cp(1, 1),
        }},
        {5, 5, {
            cp(-1, -1), cp(-0.6393, -1, 0, 0, 1, 2.3884),
            cp(0, -1), cp(0.5, -1), cp(1, -1),
            cp(-1, -0.2301),
            cp(-0.6934, -0.331, 0, -0.7188, 1, 1.063),
            cp(-0.0082, -0.6814, -0.2583, 0, 1.0964, 1),
            cp(0.5836, -0.531, 0.7029, 0, 1.5466, 1),
            cp(1, -0.6407),
            cp(-1, 0.2973, 0, 0, 1.8352, 1),
            cp(-0.4082, 0.0602),
            cp(-0.1803, -0.3646, -0.2998, 0, 1.1513, 1),
            cp(0.477, -0.1027, 0.8903, -0.1882, 1.0807, 0.8551),
            cp(1, -0.2973),
            cp(-1, 0.7628, 0, 0, 2.3868, 1),
            cp(-0.2525, 0.4814, -0.8406, -1.6199, 1.4093, 1.2215),
            cp(0.3607, 0.2814, -1.0713, -0.0529, 1.0025, 0.7611),
            cp(0.4885, 0.623, 0, 0.8184, 1, 1.2876),
            cp(1, 0.5),
            cp(-1, 1), cp(-0.4033, 1), cp(0.2672, 1),
            cp(0.5967, 1), cp(1, 1),
        }},
        {5, 5, {
            cp(-1, -1), cp(-0.2197, -1), cp(0.0197, -1),
            cp(0.8033, -1), cp(1, -1),
            cp(-1, -0.5451),
            cp(-0.4885, -0.4035, -1.0246, -0.2268, 1.1936, 0.8005),
            cp(-0.1213, -0.2867, 0, -0.6981, 1, 0.809),
            cp(0.3246, -0.5628, 0, -1.2188, 1, 1.044),
            cp(1, -0.3292),
            cp(-1, 0.1416),
            cp(-0.341, -0.0142, 0, -0.4004, 1, 1.1293),
            cp(-0.0393, -0.023, 0.2915, -0.373, 1.044, 0.9879),
            cp(0.3148, -0.0673, -0.7853, -0.8962, 1.4709, 1.0247),
            cp(1, 0.1912),
            cp(-1, 0.5),
            cp(-0.2689, 0.2743, 0.3404, -0.5248, 1.0184, 0.4391),
            cp(0.0721, 0.269, 0.5302, 0.1244, 0.6723, 0.3225),
            cp(0.4148, 0.3894, -0.6977, -0.6783, 0.8094, 0.9247),
            cp(1, 0.446),
            cp(-1, 1), cp(-0.7311, 1), cp(0.323, 1),
            cp(0.6393, 1), cp(1, 1),
        }},
    };
    return presets;
}

qreal randomRange(QRandomGenerator &rng, qreal min, qreal max)
{
    return rng.generateDouble() * (max - min) + min;
}

qreal smoothStep(qreal value)
{
    const qreal t = std::clamp(value, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

qreal noise2D(qreal x, qreal y)
{
    const qreal value = std::sin(x * 12.9898 + y * 78.233) * 43758.5453;
    return value - std::floor(value);
}

qreal smoothNoise(qreal x, qreal y)
{
    const qreal x0 = std::floor(x);
    const qreal y0 = std::floor(y);
    const qreal xf = x - x0;
    const qreal yf = y - y0;
    const qreal u = xf * xf * (3.0 - 2.0 * xf);
    const qreal v = yf * yf * (3.0 - 2.0 * yf);
    const qreal n00 = noise2D(x0, y0);
    const qreal n10 = noise2D(x0 + 1.0, y0);
    const qreal n01 = noise2D(x0, y0 + 1.0);
    const qreal n11 = noise2D(x0 + 1.0, y0 + 1.0);
    const qreal nx0 = n00 * (1.0 - u) + n10 * u;
    const qreal nx1 = n01 * (1.0 - u) + n11 * u;
    return nx0 * (1.0 - v) + nx1 * v;
}

QPointF noiseGradient(qreal x, qreal y)
{
    constexpr qreal epsilon = 0.001;
    const qreal dx = (smoothNoise(x + epsilon, y)
                      - smoothNoise(x - epsilon, y)) / (2.0 * epsilon);
    const qreal dy = (smoothNoise(x, y + epsilon)
                      - smoothNoise(x, y - epsilon)) / (2.0 * epsilon);
    const qreal length = std::sqrt(dx * dx + dy * dy);
    if (length <= 0.000001)
        return QPointF(0, 0);
    return QPointF(dx / length, dy / length);
}

void smoothifyControlPoints(std::vector<ControlPointInit> &points,
                            int width, int height)
{
    static constexpr int kernel[3][3] = {
        {1, 2, 1}, {2, 4, 2}, {1, 2, 1}
    };
    const int iterations = 3 + int(QRandomGenerator::global()->bounded(2));
    const qreal factor = randomRange(*QRandomGenerator::global(), 0.2, 0.3);
    const qreal modifier = randomRange(*QRandomGenerator::global(), -0.1, -0.05);
    qreal f = factor;
    std::vector<ControlPointInit> grid = points;
    for (int iter = 0; iter < iterations; ++iter) {
        std::vector<ControlPointInit> next = grid;
        for (int y = 1; y < height - 1; ++y) {
            for (int x = 1; x < width - 1; ++x) {
                qreal sumX = 0, sumY = 0, sumUr = 0, sumVr = 0;
                qreal sumUp = 0, sumVp = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const qreal weight = kernel[dy + 1][dx + 1];
                        const ControlPointInit &point =
                            grid[static_cast<size_t>((y + dy) * width + x + dx)];
                        sumX += point.x * weight;
                        sumY += point.y * weight;
                        sumUr += point.ur * weight;
                        sumVr += point.vr * weight;
                        sumUp += point.up * weight;
                        sumVp += point.vp * weight;
                    }
                }
                const ControlPointInit &current =
                    grid[static_cast<size_t>(y * width + x)];
                ControlPointInit &out =
                    next[static_cast<size_t>(y * width + x)];
                out.x = current.x * (1 - f) + sumX / 16.0 * f;
                out.y = current.y * (1 - f) + sumY / 16.0 * f;
                out.ur = current.ur * (1 - f) + sumUr / 16.0 * f;
                out.vr = current.vr * (1 - f) + sumVr / 16.0 * f;
                out.up = current.up * (1 - f) + sumUp / 16.0 * f;
                out.vp = current.vp * (1 - f) + sumVp / 16.0 * f;
            }
        }
        grid = std::move(next);
        f = qBound<qreal>(0.0, f + modifier, 1.0);
    }
    points = std::move(grid);
}

ControlPointPreset generateControlPoints(int width, int height)
{
    ControlPointPreset preset;
    preset.width = width;
    preset.height = height;
    preset.points.reserve(static_cast<size_t>(width * height));
    auto &rng = *QRandomGenerator::global();
    const qreal variation = randomRange(rng, 0.4, 0.6);
    const qreal normalOffset = randomRange(rng, 0.3, 0.6);
    constexpr qreal blendFactor = 0.8;
    const qreal dx = width == 1 ? 0.0 : 2.0 / (width - 1);
    const qreal dy = height == 1 ? 0.0 : 2.0 / (height - 1);
    for (int j = 0; j < height; ++j) {
        for (int i = 0; i < width; ++i) {
            const qreal baseX = (width == 1 ? 0.0 : qreal(i) / (width - 1)) * 2.0 - 1.0;
            const qreal baseY = (height == 1 ? 0.0 : qreal(j) / (height - 1)) * 2.0 - 1.0;
            const bool border = i == 0 || i == width - 1
                || j == 0 || j == height - 1;
            qreal x = baseX + (border ? 0 : randomRange(rng, -variation * dx,
                                                         variation * dx));
            qreal y = baseY + (border ? 0 : randomRange(rng, -variation * dy,
                                                         variation * dy));
            const qreal ur = border ? 0 : randomRange(rng, -60, 60);
            const qreal vr = border ? 0 : randomRange(rng, -60, 60);
            const qreal up = border ? 1 : randomRange(rng, 0.8, 1.2);
            const qreal vp = border ? 1 : randomRange(rng, 0.8, 1.2);
            if (!border) {
                const qreal uNorm = (baseX + 1.0) * 0.5;
                const qreal vNorm = (baseY + 1.0) * 0.5;
                const QPointF gradient = noiseGradient(uNorm, vNorm);
                const qreal distance = qMin(qMin(uNorm, 1.0 - uNorm),
                                            qMin(vNorm, 1.0 - vNorm));
                const qreal weight = smoothStep(distance);
                x = x * (1.0 - blendFactor)
                    + (x + gradient.x() * normalOffset * weight) * blendFactor;
                y = y * (1.0 - blendFactor)
                    + (y + gradient.y() * normalOffset * weight) * blendFactor;
            }
            preset.points.push_back(cp(x, y, ur, vr, up, vp));
        }
    }
    smoothifyControlPoints(preset.points, width, height);
    return preset;
}

ControlPointPreset randomControlPointPreset()
{
    auto &rng = *QRandomGenerator::global();
    if (rng.generateDouble() > 0.8)
        return generateControlPoints(6, 6);
    const auto &presets = controlPointPresets();
    return presets[static_cast<size_t>(
        rng.bounded(int(presets.size())))];
}

using Mat4 = std::array<qreal, 16>;
using Vec4 = std::array<qreal, 4>;

Mat4 transposeMatrix(const Mat4 &m)
{
    Mat4 out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row)
            out[static_cast<size_t>(col * 4 + row)] =
                m[static_cast<size_t>(row * 4 + col)];
    }
    return out;
}

Mat4 multiplyMatrix(const Mat4 &a, const Mat4 &b)
{
    Mat4 out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            qreal value = 0;
            for (int k = 0; k < 4; ++k) {
                value += a[static_cast<size_t>(k * 4 + row)]
                    * b[static_cast<size_t>(col * 4 + k)];
            }
            out[static_cast<size_t>(col * 4 + row)] = value;
        }
    }
    return out;
}

Vec4 transformVector(const Vec4 &v, const Mat4 &m)
{
    Vec4 out{};
    for (int row = 0; row < 4; ++row) {
        out[static_cast<size_t>(row)] =
            m[static_cast<size_t>(row)] * v[0]
            + m[static_cast<size_t>(4 + row)] * v[1]
            + m[static_cast<size_t>(8 + row)] * v[2]
            + m[static_cast<size_t>(12 + row)] * v[3];
    }
    return out;
}

struct MeshPoint {
    qreal x = 0;
    qreal y = 0;
    qreal ux = 0;
    qreal uy = 0;
    qreal vx = 0;
    qreal vy = 0;
};

MeshPoint makeMeshPoint(const ControlPointInit &point, qreal uPower,
                        qreal vPower)
{
    MeshPoint meshPoint;
    meshPoint.x = point.x;
    meshPoint.y = point.y;
    const qreal uRot = point.ur * kPi / 180.0;
    const qreal vRot = point.vr * kPi / 180.0;
    meshPoint.ux = std::cos(uRot) * uPower * point.up;
    meshPoint.uy = std::sin(uRot) * uPower * point.up;
    meshPoint.vx = -std::sin(vRot) * vPower * point.vp;
    meshPoint.vy = std::cos(vRot) * vPower * point.vp;
    return meshPoint;
}

Mat4 meshCoefficients(const MeshPoint &p00, const MeshPoint &p01,
                      const MeshPoint &p10, const MeshPoint &p11,
                      bool xAxis)
{
    const auto location = [xAxis](const MeshPoint &p) {
        return xAxis ? p.x : p.y;
    };
    const auto uTangent = [xAxis](const MeshPoint &p) {
        return xAxis ? p.ux : p.uy;
    };
    const auto vTangent = [xAxis](const MeshPoint &p) {
        return xAxis ? p.vx : p.vy;
    };

    Mat4 output{};
    output[0] = location(p00);
    output[1] = location(p01);
    output[2] = vTangent(p00);
    output[3] = vTangent(p01);
    output[4] = location(p10);
    output[5] = location(p11);
    output[6] = vTangent(p10);
    output[7] = vTangent(p11);
    output[8] = uTangent(p00);
    output[9] = uTangent(p01);
    output[10] = 0;
    output[11] = 0;
    output[12] = uTangent(p10);
    output[13] = uTangent(p11);
    output[14] = 0;
    output[15] = 0;
    return output;
}

struct GeneratedMesh {
    std::vector<float> vertices;
    std::vector<quint16> indices;
    int vertexWidth = 0;
    int vertexHeight = 0;
};

GeneratedMesh generateHermiteMesh(const ControlPointPreset &preset)
{
    GeneratedMesh mesh;
    const int controlWidth = preset.width;
    const int controlHeight = preset.height;
    const int vertexWidth = (controlWidth - 1) * kSubdivisions;
    const int vertexHeight = (controlHeight - 1) * kSubdivisions;
    mesh.vertexWidth = vertexWidth;
    mesh.vertexHeight = vertexHeight;
    mesh.vertices.assign(
        static_cast<size_t>(vertexWidth * vertexHeight * 7), 0.0f);
    mesh.indices.reserve(
        static_cast<size_t>((vertexWidth - 1) * (vertexHeight - 1) * 6));

    std::vector<MeshPoint> points;
    points.reserve(static_cast<size_t>(controlWidth * controlHeight));
    const qreal uPower = 2.0 / (controlWidth - 1);
    const qreal vPower = 2.0 / (controlHeight - 1);
    for (const ControlPointInit &point : preset.points)
        points.push_back(makeMeshPoint(point, uPower, vPower));

    static const Mat4 H = {
        2, -2, 1, 1,
        -3, 3, -2, -1,
        0, 0, 1, 0,
        1, 0, 0, 0,
    };
    static const Mat4 H_T = transposeMatrix(H);

    const int subDivM1 = kSubdivisions - 1;
    const qreal invTH = 1.0 / qreal(subDivM1 * (controlWidth - 1));
    const qreal invTW = 1.0 / qreal(subDivM1 * (controlHeight - 1));
    std::vector<Vec4> powers(static_cast<size_t>(kSubdivisions));
    for (int i = 0; i < kSubdivisions; ++i) {
        const qreal norm = qreal(i) / subDivM1;
        powers[static_cast<size_t>(i)] =
            {norm * norm * norm, norm * norm, norm, 1.0};
    }
    const auto precompute = [](const Mat4 &matrix) {
        const Mat4 transposed = transposeMatrix(matrix);
        return multiplyMatrix(H_T, multiplyMatrix(transposed, H));
    };
    const auto setVertex = [&mesh, vertexWidth](int vx, int vy, qreal x,
                                                qreal y, qreal r, qreal g,
                                                qreal b, qreal u, qreal v) {
        const size_t index =
            static_cast<size_t>((vy * vertexWidth + vx) * 7);
        mesh.vertices[index] = float(x);
        mesh.vertices[index + 1] = float(y);
        mesh.vertices[index + 2] = float(r);
        mesh.vertices[index + 3] = float(g);
        mesh.vertices[index + 4] = float(b);
        mesh.vertices[index + 5] = float(u);
        mesh.vertices[index + 6] = float(v);
    };

    for (int x = 0; x < controlWidth - 1; ++x) {
        for (int y = 0; y < controlHeight - 1; ++y) {
            const MeshPoint &p00 = points[static_cast<size_t>(y * controlWidth + x)];
            const MeshPoint &p01 =
                points[static_cast<size_t>((y + 1) * controlWidth + x)];
            const MeshPoint &p10 =
                points[static_cast<size_t>(y * controlWidth + x + 1)];
            const MeshPoint &p11 =
                points[static_cast<size_t>((y + 1) * controlWidth + x + 1)];
            const Mat4 accX = precompute(meshCoefficients(
                p00, p01, p10, p11, true));
            const Mat4 accY = precompute(meshCoefficients(
                p00, p01, p10, p11, false));

            const qreal sX = qreal(x) / (controlWidth - 1);
            const qreal sY = qreal(y) / (controlHeight - 1);
            const int baseVx = y * kSubdivisions;
            const int baseVy = x * kSubdivisions;

            for (int u = 0; u < kSubdivisions; ++u) {
                const Vec4 rowX =
                    transformVector(powers[static_cast<size_t>(u)], accX);
                const Vec4 rowY =
                    transformVector(powers[static_cast<size_t>(u)], accY);
                for (int v = 0; v < kSubdivisions; ++v) {
                    const Vec4 &vRow = powers[static_cast<size_t>(v)];
                    const qreal px = vRow[0] * rowX[0] + vRow[1] * rowX[1]
                        + vRow[2] * rowX[2] + vRow[3] * rowX[3];
                    const qreal py = vRow[0] * rowY[0] + vRow[1] * rowY[1]
                        + vRow[2] * rowY[2] + vRow[3] * rowY[3];
                    const qreal uvX = sX + v * invTH;
                    const qreal uvY = 1.0 - sY - u * invTW;
                    setVertex(baseVx + u, baseVy + v, px, py,
                              1.0, 1.0, 1.0, uvX, uvY);
                }
            }
        }
    }

    mesh.indices.reserve(
        static_cast<size_t>((vertexWidth - 1) * (vertexHeight - 1) * 6));
    for (int y = 0; y < vertexHeight - 1; ++y) {
        for (int x = 0; x < vertexWidth - 1; ++x) {
            const quint16 topLeft = quint16(y * vertexWidth + x);
            const quint16 topRight = quint16(topLeft + 1);
            const quint16 bottomLeft = quint16((y + 1) * vertexWidth + x);
            const quint16 bottomRight = quint16(bottomLeft + 1);
            mesh.indices.insert(mesh.indices.end(),
                                {topLeft, topRight, bottomLeft,
                                 topRight, bottomRight, bottomLeft});
        }
    }
    return mesh;
}

QString shaderHeader(bool fragment)
{
    const bool gles = QOpenGLContext::currentContext()
        && QOpenGLContext::currentContext()->isOpenGLES();
    if (gles) {
        return fragment
            ? QStringLiteral("#version 100\nprecision mediump float;\n")
            : QStringLiteral("#version 100\nprecision highp float;\n");
    }
    return QStringLiteral("#version 120\n");
}

} // namespace

AmllBackgroundWidget::AmllBackgroundWidget(QWidget *parent)
    : QOpenGLWidget(parent)
{
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_NoSystemBackground);
    setAutoFillBackground(false);
    setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);
    setFocusPolicy(Qt::NoFocus);

    m_frameTimer = new QTimer(this);
    m_frameTimer->setTimerType(Qt::PreciseTimer);
    m_frameTimer->setInterval(16);
    connect(m_frameTimer, &QTimer::timeout, this, [this]() {
        if (isVisible() && isAnimating()) {
            update();
        } else {
            m_frameTimer->stop();
        }
    });
}

AmllBackgroundWidget::~AmllBackgroundWidget()
{
    if (m_runtimeReady) {
        makeCurrent();
        releaseGlResources();
        doneCurrent();
    }
}

void AmllBackgroundWidget::setAlbum(const QPixmap &album, const QColor &fallbackColor)
{
    m_pendingFallback = fallbackColor.isValid() ? fallbackColor
                                                : QColor(38, 75, 110);
    m_pendingTexture = prepareTextureImage(album, m_pendingFallback);
    m_pendingTextureDirty = true;
    scheduleFrame();
}

void AmllBackgroundWidget::clearAlbum(const QColor &fallbackColor)
{
    m_pendingFallback = fallbackColor.isValid() ? fallbackColor
                                                : QColor(38, 75, 110);
    m_pendingTexture = prepareTextureImage(QPixmap(), m_pendingFallback);
    m_pendingTextureDirty = true;
    scheduleFrame();
}

void AmllBackgroundWidget::setPlaying(bool playing)
{
    if (m_playing == playing)
        return;
    m_playing = playing;
    scheduleFrame();
}

void AmllBackgroundWidget::setFlowSpeed(qreal speed)
{
    m_flowSpeed = qMax<qreal>(0.0, speed);
    scheduleFrame();
}

void AmllBackgroundWidget::setLowFreqVolume(qreal volume)
{
    m_lowFreqVolume = std::clamp<qreal>(volume, 0.0, 1.0);
    if (!m_frameTimer->isActive() && m_playing && m_bassGain > 0.001)
        scheduleFrame();
}

void AmllBackgroundWidget::setBassGain(qreal gain)
{
    m_bassGain = std::clamp<qreal>(gain, 0.0, 2.5);
    scheduleFrame();
}

void AmllBackgroundWidget::setScrimStrength(qreal strength)
{
    m_scrimStrength = std::clamp<qreal>(strength, 0.20, 0.95);
    scheduleFrame();
}

void AmllBackgroundWidget::scheduleFrame()
{
    if (!isVisible())
        return;
    if (!m_frameTimer->isActive()) {
        m_frameClock.start();
        m_frameTimer->start();
    }
    update();
}

bool AmllBackgroundWidget::isAnimating() const
{
    const qreal volume = m_playing ? m_lowFreqVolume * m_bassGain / 10.0 : 0.0;
    return m_pendingTextureDirty || m_fadeProgress < 1.0 || m_flowVelocity > 0.001
        || (m_playing && m_flowSpeed > 0.001)
        || qAbs(volume - m_smoothedVolume) > 0.0001;
}

void AmllBackgroundWidget::showEvent(QShowEvent *event)
{
    QOpenGLWidget::showEvent(event);
    scheduleFrame();
    QTimer::singleShot(400, this, [this]() {
        if (m_available && !isValid()) {
            m_available = false;
            hide();
            emit rendererUnavailable();
        }
    });
}

void AmllBackgroundWidget::hideEvent(QHideEvent *event)
{
    m_frameTimer->stop();
    QOpenGLWidget::hideEvent(event);
}

QImage AmllBackgroundWidget::prepareTextureImage(const QPixmap &album,
                                                 const QColor &fallback)
{
    QImage image(32, 32, QImage::Format_RGB32);
    if (album.isNull()) {
        QPainter painter(&image);
        QLinearGradient gradient(0, 0, 32, 32);
        gradient.setColorAt(0.0, fallback.darker(175));
        gradient.setColorAt(0.52, fallback.darker(120));
        gradient.setColorAt(1.0, fallback.lighter(125));
        painter.fillRect(image.rect(), gradient);
        painter.end();
    } else {
        image = album.toImage().scaled(32, 32, Qt::IgnoreAspectRatio,
                                       Qt::SmoothTransformation)
                    .convertToFormat(QImage::Format_RGB32);
    }

    for (int y = 0; y < image.height(); ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            const QRgb px = line[x];
            qreal r = qRed(px);
            qreal g = qGreen(px);
            qreal b = qBlue(px);
            r = (r - 128.0) * 0.4 + 128.0;
            g = (g - 128.0) * 0.4 + 128.0;
            b = (b - 128.0) * 0.4 + 128.0;
            const qreal gray = r * 0.3 + g * 0.59 + b * 0.11;
            r = gray * -2.0 + r * 3.0;
            g = gray * -2.0 + g * 3.0;
            b = gray * -2.0 + b * 3.0;
            r = ((r - 128.0) * 1.7 + 128.0) * 0.75;
            g = ((g - 128.0) * 1.7 + 128.0) * 0.75;
            b = ((b - 128.0) * 1.7 + 128.0) * 0.75;
            line[x] = qRgb(
                qBound(0, qRound(r), 255),
                qBound(0, qRound(g), 255),
                qBound(0, qRound(b), 255));
        }
    }
    blurTextureImage(image);
    return image.convertToFormat(QImage::Format_RGBA8888);
}

void AmllBackgroundWidget::buildMeshForLayer(Layer &layer)
{
    const GeneratedMesh mesh = generateHermiteMesh(randomControlPointPreset());
    layer.vertexBuffer =
        std::make_unique<QOpenGLBuffer>(QOpenGLBuffer::VertexBuffer);
    layer.vertexBuffer->create();
    layer.vertexBuffer->bind();
    layer.vertexBuffer->allocate(
        mesh.vertices.data(),
        int(mesh.vertices.size() * sizeof(float)));
    layer.vertexBuffer->release();

    layer.indexBuffer =
        std::make_unique<QOpenGLBuffer>(QOpenGLBuffer::IndexBuffer);
    layer.indexBuffer->create();
    layer.indexBuffer->bind();
    layer.indexBuffer->allocate(
        mesh.indices.data(),
        int(mesh.indices.size() * sizeof(quint16)));
    layer.indexBuffer->release();
    layer.indexCount = int(mesh.indices.size());
}

bool AmllBackgroundWidget::buildPrograms()
{
    const QString meshVertex = shaderHeader(false) + QStringLiteral(R"(
attribute vec2 a_pos;
attribute vec3 a_color;
attribute vec2 a_uv;
varying vec3 v_color;
varying vec2 v_uv;
uniform float u_aspect;
void main() {
    v_color = a_color;
    v_uv = a_uv;
    vec2 pos = a_pos;
    if (u_aspect > 1.0) {
        pos.y *= u_aspect;
    } else {
        pos.x /= u_aspect;
    }
    gl_Position = vec4(pos, 0.0, 1.0);
}
)");
    const QString meshFragment = shaderHeader(true) + QStringLiteral(R"(
varying vec3 v_color;
varying vec2 v_uv;
uniform sampler2D u_texture;
uniform float u_volume;
uniform float u_sinAngle;
uniform float u_cosAngle;
float gradientNoise(in vec2 uv) {
    return fract(52.9829189 * fract(dot(uv, vec2(0.06711056, 0.00583715))));
}
void main() {
    float volumeEffect = u_volume * 2.0;
    float dither = (1.0 / 255.0) * gradientNoise(gl_FragCoord.xy) - (0.5 / 255.0);
    vec2 centeredUV = v_uv - vec2(0.2);
    vec2 rotatedUV = vec2(
        u_cosAngle * centeredUV.x - u_sinAngle * centeredUV.y,
        u_sinAngle * centeredUV.x + u_cosAngle * centeredUV.y
    );
    vec2 finalUV = rotatedUV * max(0.001, 1.0 - volumeEffect) + vec2(0.5);
    vec4 result = texture2D(u_texture, finalUV);
    result.rgb *= v_color * max(0.5, 1.0 - u_volume * 0.5);
    result.rgb += vec3(dither);
    float dist = distance(v_uv, vec2(0.5));
    float vignette = 1.0 - smoothstep(0.3, 0.8, dist);
    result.rgb *= 0.6 + vignette * 0.4;
    gl_FragColor = result;
}
)");
    const QString quadVertex = shaderHeader(false) + QStringLiteral(R"(
attribute vec2 a_pos;
varying vec2 v_uv;
void main() {
    gl_Position = vec4(a_pos, 0.0, 1.0);
    v_uv = a_pos * 0.5 + 0.5;
}
)");
    const QString quadFragment = shaderHeader(true) + QStringLiteral(R"(
varying vec2 v_uv;
uniform sampler2D u_texture;
uniform float u_alpha;
uniform float u_scrim;
void main() {
    vec4 color = texture2D(u_texture, v_uv);
    float edgeY = 2.0 - smoothstep(0.0, 0.20, v_uv.y)
        - smoothstep(0.0, 0.20, 1.0 - v_uv.y);
    vec3 scrim = vec3(4.0, 9.0, 11.0) / 255.0;
    color.rgb = mix(color.rgb, scrim,
                    clamp(u_scrim + edgeY * (1.0 - u_scrim) * 0.50, 0.0, 1.0));
    gl_FragColor = vec4(color.rgb, color.a * u_alpha);
}
)");

    m_meshProgram = std::make_unique<QOpenGLShaderProgram>();
    if (!m_meshProgram->addShaderFromSourceCode(QOpenGLShader::Vertex, meshVertex)
        || !m_meshProgram->addShaderFromSourceCode(QOpenGLShader::Fragment,
                                                   meshFragment)
        || !m_meshProgram->link()) {
        return false;
    }

    m_quadProgram = std::make_unique<QOpenGLShaderProgram>();
    if (!m_quadProgram->addShaderFromSourceCode(QOpenGLShader::Vertex, quadVertex)
        || !m_quadProgram->addShaderFromSourceCode(QOpenGLShader::Fragment,
                                                   quadFragment)
        || !m_quadProgram->link()) {
        return false;
    }
    return true;
}

void AmllBackgroundWidget::initializeGL()
{
    initializeOpenGLFunctions();
    m_frameClock.start();
    if (!buildPrograms()) {
        m_available = false;
        emit rendererUnavailable();
        return;
    }

    static const float quadVertices[] = {
        -1.0f, -1.0f, 1.0f, -1.0f, -1.0f, 1.0f,
        -1.0f, 1.0f, 1.0f, -1.0f, 1.0f, 1.0f,
    };
    m_quadBuffer = std::make_unique<QOpenGLBuffer>(QOpenGLBuffer::VertexBuffer);
    m_quadBuffer->create();
    m_quadBuffer->bind();
    m_quadBuffer->allocate(quadVertices, sizeof(quadVertices));
    m_quadBuffer->release();

    m_runtimeReady = true;
    if (m_pendingTextureDirty && m_pendingTexture.isNull())
        m_pendingTexture = prepareTextureImage(QPixmap(), m_pendingFallback);
}

void AmllBackgroundWidget::resizeGL(int width, int height)
{
    m_pixelWidth = qMax(1, width);
    m_pixelHeight = qMax(1, height);
    ensureFrameBuffer();
}

void AmllBackgroundWidget::ensureFrameBuffer()
{
    if (m_pixelWidth <= 0 || m_pixelHeight <= 0)
        return;
    if (m_fbo && m_fbo->width() == m_pixelWidth && m_fbo->height() == m_pixelHeight)
        return;
    QOpenGLFramebufferObjectFormat format;
    format.setAttachment(QOpenGLFramebufferObject::NoAttachment);
    format.setSamples(0);
    m_fbo = std::make_unique<QOpenGLFramebufferObject>(
        m_pixelWidth, m_pixelHeight, format);
}

void AmllBackgroundWidget::uploadPendingTexture()
{
    if (!m_runtimeReady || !m_pendingTextureDirty || m_pendingTexture.isNull())
        return;

    // 切歌打断过渡时，以当前已混合的画面为起点，不先淡到遮罩底色。
    if (m_layers.size() >= 4) {
        const auto faintest = std::min_element(m_layers.begin(), m_layers.end(),
            [](const Layer &a, const Layer &b) { return a.weight < b.weight; });
        m_layers.erase(faintest);
    }
    for (Layer &layer : m_layers)
        layer.fadeStartWeight = layer.weight;

    Layer layer;
    layer.texture = std::make_unique<QOpenGLTexture>(
        m_pendingTexture, QOpenGLTexture::DontGenerateMipMaps);
    layer.texture->setMinificationFilter(QOpenGLTexture::Linear);
    layer.texture->setMagnificationFilter(QOpenGLTexture::Linear);
    layer.texture->setWrapMode(QOpenGLTexture::MirroredRepeat);
    buildMeshForLayer(layer);
    m_fadeProgress = m_layers.empty() ? 1.0 : 0.0;
    layer.weight = m_layers.empty() ? 1.0 : 0.0;
    m_layers.push_back(std::move(layer));
    m_pendingTextureDirty = false;
}

void AmllBackgroundWidget::updateAnimation()
{
    if (!m_runtimeReady)
        return;
    const qreal deltaSecs = std::clamp<qreal>(
        m_frameClock.restart() / 1000.0, 0.001, 0.10);
    const qreal flowTarget = m_playing ? m_flowSpeed : 0.0;
    const qreal lastVelocity = m_flowVelocity;
    m_flowVelocity += (flowTarget - m_flowVelocity) * (1.0 - std::exp(-deltaSecs / 0.125));
    if (qAbs(m_flowVelocity - flowTarget) < 0.001)
        m_flowVelocity = flowTarget;
    m_flowTimeMs += deltaSecs * 500.0 * (lastVelocity + m_flowVelocity);

    const qreal volumeTarget =
        m_playing ? m_lowFreqVolume * m_bassGain / 10.0 : 0.0;
    const qreal smoothingTime = volumeTarget > m_smoothedVolume ? 0.070 : 0.19;
    m_smoothedVolume += (volumeTarget - m_smoothedVolume)
        * (1.0 - std::exp(-deltaSecs / smoothingTime));
    if (qAbs(m_smoothedVolume - volumeTarget) < 0.0001)
        m_smoothedVolume = volumeTarget;

    if (m_fadeProgress < 1.0 && m_layers.size() > 1) {
        m_fadeProgress = qMin(1.0, m_fadeProgress + deltaSecs / kLayerFadeSecs);
        const qreal t = m_fadeProgress;
        const qreal fade = t * t * (3.0 - 2.0 * t);
        m_layers.back().weight = fade;
        for (auto it = m_layers.begin(); it != m_layers.end() - 1; ++it)
            it->weight = it->fadeStartWeight * (1.0 - fade);
        if (t >= 1.0)
            m_layers.erase(m_layers.begin(), m_layers.end() - 1);
    }
}

void AmllBackgroundWidget::paintGL()
{
    if (!m_runtimeReady) {
        glClearColor(0.016f, 0.035f, 0.043f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        return;
    }
    if (!m_fbo)
        ensureFrameBuffer();
    if (!m_fbo) {
        glClearColor(0.016f, 0.035f, 0.043f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        return;
    }

    uploadPendingTexture();
    updateAnimation();

    glClearColor(0.016f, 0.035f, 0.043f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    const qreal aspect = m_pixelHeight > 0
        ? qreal(m_pixelWidth) / qreal(m_pixelHeight)
        : 1.0;
    const qreal angle = (m_flowTimeMs / 10000.0 + m_smoothedVolume) * 2.0;

    qreal accumulatedWeight = 0.0;
    for (const Layer &layer : m_layers) {
        if (!layer.texture || !layer.vertexBuffer || !layer.indexBuffer
            || layer.weight <= 0.001) {
            continue;
        }
        // 将混合权重转换成叠绘的透明度；最底层保持不透明。
        accumulatedWeight += layer.weight;
        const qreal opacity = layer.weight / accumulatedWeight;

        m_fbo->bind();
        glViewport(0, 0, m_fbo->width(), m_fbo->height());
        glDisable(GL_BLEND);
        glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
        glClear(GL_COLOR_BUFFER_BIT);

        m_meshProgram->bind();
        m_meshProgram->setUniformValue("u_aspect", float(aspect));
        m_meshProgram->setUniformValue("u_texture", 0);
        m_meshProgram->setUniformValue("u_volume", float(m_smoothedVolume));
        m_meshProgram->setUniformValue("u_sinAngle", float(std::sin(angle)));
        m_meshProgram->setUniformValue("u_cosAngle", float(std::cos(angle)));

        layer.texture->bind(0);
        layer.vertexBuffer->bind();
        const int pos = m_meshProgram->attributeLocation("a_pos");
        const int color = m_meshProgram->attributeLocation("a_color");
        const int uv = m_meshProgram->attributeLocation("a_uv");
        const int stride = 7 * int(sizeof(float));
        m_meshProgram->enableAttributeArray(pos);
        m_meshProgram->setAttributeBuffer(pos, GL_FLOAT, 0, 2, stride);
        m_meshProgram->enableAttributeArray(color);
        m_meshProgram->setAttributeBuffer(color, GL_FLOAT, 2 * sizeof(float), 3,
                                          stride);
        m_meshProgram->enableAttributeArray(uv);
        m_meshProgram->setAttributeBuffer(uv, GL_FLOAT, 5 * sizeof(float), 2,
                                          stride);
        layer.indexBuffer->bind();
        glDrawElements(GL_TRIANGLES, layer.indexCount,
                       GL_UNSIGNED_SHORT, nullptr);
        layer.indexBuffer->release();
        layer.vertexBuffer->release();
        m_meshProgram->release();
        m_fbo->release();

        glBindFramebuffer(GL_FRAMEBUFFER, defaultFramebufferObject());
        glViewport(0, 0, m_pixelWidth, m_pixelHeight);
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                            GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

        m_quadProgram->bind();
        m_quadProgram->setUniformValue("u_texture", 0);
        m_quadProgram->setUniformValue("u_alpha", float(opacity));
        m_quadProgram->setUniformValue("u_scrim", float(m_scrimStrength));
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_fbo->texture());
        m_quadBuffer->bind();
        const int quadPos = m_quadProgram->attributeLocation("a_pos");
        m_quadProgram->enableAttributeArray(quadPos);
        m_quadProgram->setAttributeBuffer(quadPos, GL_FLOAT, 0, 2, 0);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        m_quadBuffer->release();
        m_quadProgram->release();
    }
    glDisable(GL_BLEND);
}

void AmllBackgroundWidget::releaseGlResources()
{
    m_layers.clear();
    m_meshProgram.reset();
    m_quadProgram.reset();
    m_quadBuffer.reset();
    m_fbo.reset();
    m_runtimeReady = false;
}
