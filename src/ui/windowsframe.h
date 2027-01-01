#pragma once

#include <QtCore/Qt>

class QWidget;
class QPushButton;

namespace WindowsFrame {

// 保留系统窗口样式以支持贴靠和状态切换，仅把标题栏绘制交给 Qt。
constexpr Qt::WindowFlags flags = Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint
                                  | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint;
void initialize(QWidget &window, bool dark);
void updateTheme(QWidget &window, bool dark);
bool handleMessage(QWidget &window, QWidget *titleBar, QPushButton *maximizeButton,
                   void *message, qintptr *result);

} // namespace WindowsFrame
