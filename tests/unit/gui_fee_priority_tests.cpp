#include "gui/mainwindow.hpp"
#include "test_require.hpp"

#include <QApplication>
#include <QPushButton>
#include <QToolButton>

using q512::gui::MainWindow;

namespace {

QPushButton* PriorityButton(MainWindow& window, const char* priority)
{
    for (auto* button : window.findChildren<QPushButton*>(QStringLiteral("priority"))) {
        if (button->property("feePriority").toString() == QString::fromLatin1(priority)) return button;
    }
    return nullptr;
}

}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    MainWindow window;
    auto* advanced = window.findChild<QToolButton*>(QStringLiteral("advanced"));
    auto* standard = PriorityButton(window, "standard");
    auto* fast = PriorityButton(window, "fast");
    auto* custom = PriorityButton(window, "custom");
    Q512_REQUIRE(advanced && standard && fast && custom);

    Q512_REQUIRE(standard->isChecked() && !custom->isChecked());
    advanced->click();
    Q512_REQUIRE(standard->isChecked() && !custom->isChecked());
    advanced->click();
    Q512_REQUIRE(standard->isChecked() && !custom->isChecked());

    fast->click();
    advanced->click();
    Q512_REQUIRE(fast->isChecked() && !custom->isChecked());
    advanced->click();
    Q512_REQUIRE(fast->isChecked() && !custom->isChecked());

    advanced->click();
    custom->click();
    Q512_REQUIRE(custom->isChecked());
    advanced->click();
    advanced->click();
    Q512_REQUIRE(custom->isChecked());
}
