#include "windowsframe.h"

#include <QGuiApplication>
#include <QPushButton>
#include <qt_windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

namespace {

// 发布用的 MinGW 头文件可能尚未声明 Windows 11 枚举，使用 DWM 接口的固定属性值。
constexpr DWORD kImmersiveDarkMode = 20;    // DWMWA_USE_IMMERSIVE_DARK_MODE
constexpr DWORD kCornerPreference = 33;    // DWMWA_WINDOW_CORNER_PREFERENCE
constexpr DWORD kRoundedCorners = 2;       // DWMWCP_ROUND

HWND nativeHandle(QWidget &window)
{
    // 离屏测试使用的窗口标识并非 HWND，也不要在主题初始化时提前创建原生窗口。
    if (QGuiApplication::platformName() != QLatin1String("windows"))
        return nullptr;
    return reinterpret_cast<HWND>(window.internalWinId());
}

void fitWorkArea(RECT &client)
{
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromRect(&client, MONITOR_DEFAULTTONEAREST), &monitor))
        return;

    // 最大化时系统把调整大小的边框放到了屏幕外，去掉该部分以免裁掉内容。
    RECT visible{};
    if (IntersectRect(&visible, &client, &monitor.rcWork))
        client = visible;

    // 自动隐藏的任务栏不占工作区，需要保留唤出它的屏幕边缘。
    if (!EqualRect(&monitor.rcMonitor, &monitor.rcWork))
        return;
    APPBARDATA data{};
    data.cbSize = sizeof(data);
    data.rc = monitor.rcMonitor;
    for (UINT edge : {ABE_BOTTOM, ABE_TOP, ABE_LEFT, ABE_RIGHT}) {
        data.uEdge = edge;
        if (!SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &data))
            continue;
        switch (edge) {
        case ABE_BOTTOM: --client.bottom; break;
        case ABE_TOP: ++client.top; break;
        case ABE_LEFT: ++client.left; break;
        case ABE_RIGHT: --client.right; break;
        }
        break;
    }
}

LRESULT hitTest(const MSG &msg, QWidget &window, QWidget *titleBar, QPushButton *maximizeButton)
{
    // 先在原生坐标中减去窗口原点，再换算 Qt 逻辑坐标，兼容负坐标和混合缩放。
    POINT pt{GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam)};
    // 无任务栏的显示器上，Qt 可能同时上报最大化和全屏，以原生最大化状态为准。
    const bool maximized = IsZoomed(msg.hwnd);
    if (!ScreenToClient(msg.hwnd, &pt) || (!maximized && window.isFullScreen()))
        return HTCLIENT;

    const qreal scale = window.devicePixelRatioF();
    const QPoint local(qFloor(pt.x / scale), qFloor(pt.y / scale));
    if (!maximized) {
        constexpr int border = 8;
        const bool left = local.x() < border;
        const bool right = local.x() >= window.width() - border;
        if (local.y() < border)
            return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
        if (local.y() >= window.height() - border)
            return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
        if (left || right)
            return left ? HTLEFT : HTRIGHT;
    }

    // 以最上层实际控件为准，避免穿透播放页、抽屉遮罩或搜索框。
    QWidget *hit = window.childAt(local);
    if (maximizeButton && hit == maximizeButton && maximizeButton->isEnabled())
        return HTMAXBUTTON;
    if (titleBar && hit == titleBar)
        return HTCAPTION;
    return HTCLIENT;
}

void setMaximizeHover(HWND hwnd, QPushButton *button, bool hovered)
{
    if (!button || hovered == button->underMouse())
        return;
    if (hovered) {
        TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE | TME_NONCLIENT, hwnd, 0};
        TrackMouseEvent(&tracking);
    }
    button->setAttribute(Qt::WA_UnderMouse, hovered);
    button->update();
}

} // namespace

namespace WindowsFrame {

void updateTheme(QWidget &window, bool dark)
{
    if (HWND hwnd = nativeHandle(window)) {
        const BOOL enabled = dark;
        DwmSetWindowAttribute(hwnd, kImmersiveDarkMode, &enabled, sizeof(enabled));
    }
}

void initialize(QWidget &window, bool dark)
{
    HWND hwnd = nativeHandle(window);
    if (!hwnd)
        return;
    updateTheme(window, dark);
    // Windows 11 由 DWM 根据窗口状态决定圆角，旧系统忽略不支持的属性。
    DwmSetWindowAttribute(hwnd, kCornerPreference, &kRoundedCorners, sizeof(kRoundedCorners));
    const MARGINS margins{1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    // Qt 创建 HWND 的第一轮非客户区计算早于 QWidget::nativeEvent。
    // 用原客户区尺寸替换含系统标题栏的外框，避免首次显示时窗口变大。
    RECT client{};
    UINT flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
    if (IsZoomed(hwnd) || IsIconic(hwnd) || !GetClientRect(hwnd, &client))
        flags |= SWP_NOSIZE;
    SetWindowPos(hwnd, nullptr, 0, 0, client.right, client.bottom, flags);
}

bool handleMessage(QWidget &window, QWidget *titleBar, QPushButton *maximizeButton,
                   void *message, qintptr *result)
{
    const auto &msg = *static_cast<MSG *>(message);
    switch (msg.message) {
    case WM_NCCALCSIZE: {
        // Qt 首次显示前按标准窗口边距反推初始尺寸，过早移除边框会放大客户区。
        if (!window.isVisible())
            return false;
        // 保留系统的 WS_CAPTION 和 WS_THICKFRAME，但不额外绘制一条系统标题栏。
        auto *rect = msg.wParam ? &reinterpret_cast<NCCALCSIZE_PARAMS *>(msg.lParam)->rgrc[0]
                                : reinterpret_cast<RECT *>(msg.lParam);
        if (IsZoomed(msg.hwnd))
            fitWorkArea(*rect);
        *result = 0;
        return true;
    }
    case WM_NCHITTEST:
        *result = hitTest(msg, window, titleBar, maximizeButton);
        return true;
    case WM_NCMOUSEMOVE:
        // 系统处理非客户区点击和分屏菜单，Qt 只同步自绘按钮的悬停反馈。
        setMaximizeHover(msg.hwnd, maximizeButton, msg.wParam == HTMAXBUTTON);
        break;
    case WM_NCMOUSELEAVE:
    case WM_CANCELMODE:
        setMaximizeHover(msg.hwnd, maximizeButton, false);
        break;
    }
    return false;
}

} // namespace WindowsFrame
