#include "ui/windowsframe.h"

#include <QApplication>
#include <QLineEdit>
#include <QPushButton>
#include <qt_windows.h>
#include <cstdio>

class FrameWindow : public QWidget
{
public:
    QWidget title{this};
    QPushButton maximize{&title};
    QLineEdit search{&title};

    FrameWindow() : QWidget(nullptr, WindowsFrame::flags)
    {
        resize(640, 480);
        title.setGeometry(20, 12, 600, 56);
        maximize.setGeometry(540, 12, 32, 32);
        search.setGeometry(20, 12, 180, 32);
    }

    void showEvent(QShowEvent *) override
    {
        WindowsFrame::initialize(*this, true);
    }

    bool nativeEvent(const QByteArray &type, void *msg, qintptr *result) override
    {
        if (type == "windows_generic_MSG"
            && WindowsFrame::handleMessage(*this, &title, &maximize, msg, result))
            return true;
        return QWidget::nativeEvent(type, msg, result);
    }
};

int main(int argc, char **argv)
{
    const QByteArray scale = argc > 1 ? QByteArray(argv[1]) : QByteArray();
    if (!scale.isEmpty()) {
        qputenv("QT_SCALE_FACTOR", scale);
        qputenv("QT_ENABLE_HIGHDPI_SCALING", "0");
    }
    QApplication app(argc, argv);
    if (app.platformName() != "windows")
        return 77;
    FrameWindow window;
    window.show();
    app.processEvents();
    const HWND hwnd = reinterpret_cast<HWND>(window.winId());
    const auto hit = [&](int x, int y) {
        POINT point{qRound(x * window.devicePixelRatioF()), qRound(y * window.devicePixelRatioF())};
        ClientToScreen(hwnd, &point);
        return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
    };
    bool ok = true;
    const auto check = [&](bool passed, const char *description) {
        if (!passed) {
            ok = false;
            std::fprintf(stderr, "窗口测试失败 %s\n", description);
        }
    };

    if (!scale.isEmpty())
        check(qFuzzyCompare(window.devicePixelRatioF(), scale.toDouble()), "实际窗口缩放");
    check(window.size() == QSize(640, 480), "初始尺寸保持不变");
    const LONG style = GetWindowLongW(hwnd, GWL_STYLE);
    check((style & WS_OVERLAPPEDWINDOW) == WS_OVERLAPPEDWINDOW, "系统边框与状态按钮");
    RECT outer{}, client{};
    GetWindowRect(hwnd, &outer);
    GetClientRect(hwnd, &client);
    check(outer.right - outer.left == client.right && outer.bottom - outer.top == client.bottom,
          "无重复系统标题栏");
    check(hit(100, 40) == HTCLIENT, "搜索框可点击");
    check(hit(300, 40) == HTCAPTION, "空白处拖动");
    check(hit(575, 40) == HTMAXBUTTON, "分屏布局按钮");
    check(hit(2, 2) == HTTOPLEFT && hit(window.width() - 2, window.height() - 2) == HTBOTTOMRIGHT,
          "窗口边角缩放");

    QWidget overlay(&window);
    overlay.setGeometry(window.rect());
    overlay.show();
    check(hit(575, 40) == HTCLIENT && hit(300, 40) == HTCLIENT, "浮层不穿透");
    overlay.hide();

    SendMessageW(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    app.processEvents();
    check(IsZoomed(hwnd) && window.isMaximized() && hit(2, 2) != HTTOPLEFT, "系统最大化");
    check(hit(575, 40) == HTMAXBUTTON && hit(300, 40) == HTCAPTION, "最大化后可还原和拖动");
    SendMessageW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
    app.processEvents();
    check(!IsZoomed(hwnd) && !window.isMaximized() && hit(2, 2) == HTTOPLEFT, "还原后可调整大小");
    check(window.size() == QSize(640, 480), "还原后尺寸不变");

    window.hide();
    window.show();
    app.processEvents();
    check(window.size() == QSize(640, 480) && hit(300, 40) == HTCAPTION, "从托盘显示后仍可拖动");
    window.showMinimized();
    app.processEvents();
    check(IsIconic(hwnd), "最小化");
    window.showNormal();
    app.processEvents();
    check(!IsIconic(hwnd) && window.size() == QSize(640, 480), "最小化后恢复原尺寸");
    return ok ? 0 : 1;
}
