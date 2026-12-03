#include "gui/mainwindow.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <utility>

int main(int argc, char* argv[])
{
    QApplication app(argc, argv);

    app.setApplicationName(QStringLiteral("Q512"));
    app.setApplicationDisplayName(QStringLiteral("Q512"));
    app.setOrganizationName(QStringLiteral("Q512"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Q512 Wallet"));
    parser.addHelpOption();
    const QCommandLineOption socket_option(QStringLiteral("wallet-agent-socket"),QStringLiteral("Wallet-agent AF_UNIX socket path."),QStringLiteral("PATH"));
    const QCommandLineOption token_option(QStringLiteral("wallet-agent-read-token"),QStringLiteral("Wallet-agent read-token file path."),QStringLiteral("PATH"));
    const QCommandLineOption prepare_token_option(QStringLiteral("wallet-agent-prepare-token"),QStringLiteral("Wallet-agent prepare-token file path."),QStringLiteral("PATH"));
    const QCommandLineOption authorize_token_option(QStringLiteral("wallet-agent-authorize-token"),QStringLiteral("Wallet-agent authorize-token file path."),QStringLiteral("PATH"));
    const QCommandLineOption submit_token_option(QStringLiteral("wallet-agent-submit-token"),QStringLiteral("Wallet-agent submit-token file path."),QStringLiteral("PATH"));
    parser.addOption(socket_option);
    parser.addOption(token_option);
    parser.addOption(prepare_token_option);
    parser.addOption(authorize_token_option);
    parser.addOption(submit_token_option);
    parser.process(app);

    q512::gui::MainWindowConfig config;
    config.wallet_agent_socket=parser.value(socket_option);
    config.wallet_agent_read_token=parser.value(token_option);
    config.wallet_agent_prepare_token=parser.value(prepare_token_option);
    config.wallet_agent_authorize_token=parser.value(authorize_token_option);
    config.wallet_agent_submit_token=parser.value(submit_token_option);
    q512::gui::MainWindow window(std::move(config));
    window.show();

    return app.exec();
}
