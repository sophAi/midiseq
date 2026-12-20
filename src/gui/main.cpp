#include "MainWindow.hpp"

#include <QApplication>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("midiseq"));
    app.setOrganizationName(QStringLiteral("midiseq"));

    midiseq::gui::MainWindow window;
    window.show();

    return app.exec();
}
