#include "gui/mainwindow.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProgressBar>
#include <QPushButton>
#include <QTabWidget>
#include <QToolButton>
#include <QMenu>
#include <QButtonGroup>
#include <QDialog>
#include <QDialogButtonBox>
#include <QTabBar>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>
#include <QStyle>
#include <algorithm>
#include <array>
#include <filesystem>

namespace q512::gui {

namespace {

QLabel* Value(const QString& text = QStringLiteral("—"))
{
    auto* label = new QLabel(text);
    label->setObjectName(QStringLiteral("value"));
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

QFrame* Card()
{
    auto* card = new QFrame;
    card->setObjectName(QStringLiteral("card"));
    return card;
}

QLabel* Caption(const QString& text)
{
    auto* label = new QLabel(text.toUpper());
    label->setObjectName(QStringLiteral("caption"));
    return label;
}

}

MainWindow::MainWindow(MainWindowConfig config, QWidget* parent)
    : QMainWindow(parent),
      network_(new QNetworkAccessManager(this))
{
    wallet_agent_bridge_=new WalletAgentBridge(config.wallet_agent_socket.toStdString(),std::filesystem::path(config.wallet_agent_read_token.toStdString()),this);
    connect(wallet_agent_bridge_,&WalletAgentBridge::SnapshotReady,this,&MainWindow::ApplyWalletSnapshot);
    transaction_bridge_=new WalletAgentTransactionBridge(config.wallet_agent_socket.toStdString(),std::filesystem::path(config.wallet_agent_prepare_token.toStdString()),std::filesystem::path(config.wallet_agent_authorize_token.toStdString()),std::filesystem::path(config.wallet_agent_submit_token.toStdString()),this);
    connect(transaction_bridge_,&WalletAgentTransactionBridge::PrepareFinished,this,&MainWindow::ApplyPrepareResult);
    connect(transaction_bridge_,&WalletAgentTransactionBridge::AuthorizeFinished,this,&MainWindow::ApplyAuthorizeResult);
    connect(transaction_bridge_,&WalletAgentTransactionBridge::SubmitFinished,this,&MainWindow::ApplySubmitResult);
    setWindowTitle(QStringLiteral("Q512 Wallet"));
    resize(1180, 760);
    setMinimumSize(980, 650);

    setStyleSheet(QStringLiteral(R"QSS(
        QMainWindow, QWidget { background:#10100f; color:#eeeae1; font-family:"Noto Sans",sans-serif; font-size:13px; }
        QFrame#card { background:#1b1a18; border:1px solid #37332d; border-radius:9px; }
        QLabel#brand, QLabel#accent, QLabel#subtitle, QLabel#caption, QLabel#value, QLabel#hash { background:transparent; }
        QLabel#brand { color:#f4ead1; font-size:25px; font-weight:700; }
        QLabel#accent { color:#d4a94f; font-size:11px; font-weight:700; letter-spacing:2px; }
        QLabel#subtitle { color:#9a958b; font-size:12px; }
        QLabel#caption { color:#989184; font-size:10px; font-weight:700; letter-spacing:1px; }
        QLabel#value { color:#f8f4eb; font-size:25px; font-weight:650; }
        QLabel#hash { color:#b9b1a3; font-family:"DejaVu Sans Mono"; font-size:12px; }
        QLabel#online, QLabel#offline, QLabel#error { border-radius:7px; padding:5px 9px; font-size:10px; font-weight:700; }
        QLabel#online { background:#1e3026; color:#9bc59e; border:1px solid #405442; }
        QLabel#offline { background:#2d271d; color:#d5b56e; border:1px solid #51452e; }
        QLabel#error { background:#321d1d; color:#df9b9b; border:1px solid #633535; }
        QPushButton { background:#211f1c; color:#e8e1d3; border:1px solid #3a352e; border-radius:7px; padding:9px 15px; font-weight:650; }
        QPushButton:hover { background:#29251f; border-color:#b9954f; }
        QPushButton#primary { background:#211f1c; border-color:#55472d; color:#e8dfcc; }
        QPushButton#priority { min-width:92px; padding:8px 18px; }
        QPushButton#priority:checked { background:#2a2418; color:#f0c96b; border-color:#b9954f; }
        QToolButton#advanced { background:transparent; color:#aaa397; border:0; padding:6px 0; font-weight:650; }
        QLineEdit { background:#141311; color:#eeeae1; border:1px solid #3a352e; border-radius:6px; padding:9px; selection-background-color:#6b572f; }
        QLineEdit:focus { border-color:#b9954f; }
        QTabWidget::pane { border:0; background:transparent; }
        QPushButton#nav { background:transparent; color:#9a958b; text-align:left; min-width:176px; padding:11px 16px; border:0; border-left:2px solid transparent; }
        QPushButton#nav:checked { background:#242017; color:#e5c477; border-left:2px solid #d4a94f; }
        QProgressBar { background:#12110f; border:1px solid #302d28; border-radius:4px; height:7px; }
        QProgressBar::chunk { background:#b9954f; border-radius:3px; }
        QMenu { background:#191817; color:#e8e1d3; border:1px solid #4d4229; padding:6px; }
        QMenu::item { padding:8px 22px 8px 12px; border-radius:5px; }
        QMenu::item:selected { background:#2a2418; color:#f0c96b; }
        QMenu::item:checked { color:#f0c96b; }
    )QSS"));

    auto* central = new QWidget;
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(28, 22, 28, 24);
    root->setSpacing(14);
    setCentralWidget(central);

    auto* header = new QHBoxLayout;
    auto* brand = new QLabel(QStringLiteral("Q512 Wallet"));
    brand->setObjectName(QStringLiteral("brand"));
    header->addWidget(brand);
    header->addStretch();
    node_state_ = new QLabel(QStringLiteral("NODE\nOFFLINE"));
    node_state_->setObjectName(QStringLiteral("offline"));
    header->addWidget(node_state_);
    wallet_status_ = new QLabel(QStringLiteral("WALLET\nNOT CONFIGURED"));
    wallet_status_->setObjectName(QStringLiteral("offline"));
    header->addWidget(wallet_status_);
    auto* ai_status = new QLabel(QStringLiteral("AI CONNECT\nCLOSED"));
    ai_status->setObjectName(QStringLiteral("offline"));
    header->addWidget(ai_status);
    auto* language = new QToolButton;
    language->setText(QStringLiteral("◎"));
    language->setToolTip(QStringLiteral("Language"));
    language->setPopupMode(QToolButton::InstantPopup);
    auto* language_menu = new QMenu(language);
    const QStringList languages{QStringLiteral("System Default"),QStringLiteral("English"),QStringLiteral("Español"),QStringLiteral("Français"),QStringLiteral("Deutsch"),QStringLiteral("Português"),QStringLiteral("日本語")};
    for (const auto& name : languages) { auto* action=language_menu->addAction(name); action->setCheckable(true); action->setChecked(name==QStringLiteral("System Default")); }
    language->setMenu(language_menu);
    header->addWidget(language);
    auto* refresh = new QPushButton(QStringLiteral("Refresh"));
    refresh->setObjectName(QStringLiteral("primary"));
    connect(refresh, &QPushButton::clicked, this, &MainWindow::Refresh);
    header->addWidget(refresh);
    root->addLayout(header);

    auto* subtitle = new QLabel(QStringLiteral("Quantum-resistant • CPU mineable • decentralized"));
    subtitle->setObjectName(QStringLiteral("subtitle"));
    root->addWidget(subtitle);

    auto* tabs = new QTabWidget;
    tabs->tabBar()->hide();
    tabs->setDocumentMode(true);
    auto* body = new QHBoxLayout;
    body->setSpacing(18);
    auto* sidebar = new QFrame;
    sidebar->setObjectName(QStringLiteral("card"));
    auto* nav = new QVBoxLayout(sidebar);
    nav->setContentsMargins(8, 12, 8, 12);
    auto* nav_group = new QButtonGroup(this);
    nav_group->setExclusive(true);
    body->addWidget(sidebar);
    body->addWidget(tabs, 1);
    root->addLayout(body, 1);

    auto* overview = new QWidget;
    auto* grid = new QGridLayout(overview);
    grid->setContentsMargins(0, 2, 0, 0);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(12);
    grid->setRowStretch(7, 1);
    auto* dashboard_title = new QLabel(QStringLiteral("Dashboard")); dashboard_title->setObjectName(QStringLiteral("brand")); grid->addWidget(dashboard_title, 0, 0, 1, 3);
    auto* dashboard_subtitle = new QLabel(QStringLiteral("Overview of your Q512 wallet and node")); dashboard_subtitle->setObjectName(QStringLiteral("subtitle")); grid->addWidget(dashboard_subtitle, 1, 0, 1, 3);

    auto stat = [&](int row, int col, const QString& title, QLabel*& target) {
        auto* card = Card();
        auto* layout = new QVBoxLayout(card);
        layout->setContentsMargins(20, 17, 20, 18);
        layout->setSpacing(7);
        layout->addWidget(Caption(title));
        target = Value();
        layout->addWidget(target);
        grid->addWidget(card, row, col);
    };

    stat(2, 0, QStringLiteral("CHAIN HEIGHT"), height_value_);
    stat(2, 1, QStringLiteral("PEERS"), peers_value_);
    stat(2, 2, QStringLiteral("DIFFICULTY BITS"), difficulty_value_);
    stat(3, 0, QStringLiteral("CHAIN WORK"), work_value_);

    auto* tip_card = Card();
    auto* tip_layout = new QVBoxLayout(tip_card);
    tip_layout->setContentsMargins(20, 17, 20, 18);
    tip_layout->setSpacing(7);
    tip_layout->addWidget(Caption(QStringLiteral("BEST BLOCK")));
    tip_value_ = new QLabel(QStringLiteral("—"));
    tip_value_->setObjectName(QStringLiteral("hash"));
    tip_value_->setWordWrap(true);
    tip_value_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    tip_layout->addWidget(tip_value_);
    grid->addWidget(tip_card, 3, 1, 1, 2);

    auto* sync_card = Card();
    auto* sync_layout = new QVBoxLayout(sync_card);
    sync_layout->setContentsMargins(20, 17, 20, 18);
    sync_layout->setSpacing(8);
    sync_layout->addWidget(Caption(QStringLiteral("NODE STATUS")));
    sync_bar_ = new QProgressBar;
    sync_bar_->setRange(0, 100);
    sync_bar_->setValue(0);
    sync_layout->addWidget(sync_bar_);
    sync_text_ = new QLabel(QStringLiteral("Waiting for node telemetry…"));
    sync_text_->setObjectName(QStringLiteral("subtitle"));
    sync_layout->addWidget(sync_text_);
    grid->addWidget(sync_card, 4, 0, 1, 3);
    stat(5, 0, QStringLiteral("WALLET BALANCE"), wallet_balance_value_);
    stat(5, 1, QStringLiteral("SPENDABLE"), spendable_value_);
    stat(5, 2, QStringLiteral("HISTORY"), dashboard_history_value_);
    dashboard_history_value_->setWordWrap(true);
    auto* address_card=Card(); auto* address_layout=new QVBoxLayout(address_card);
    address_layout->setContentsMargins(20,17,20,18); address_layout->setSpacing(7);
    address_layout->addWidget(Caption(QStringLiteral("WALLET ADDRESS")));
    dashboard_address_value_=new QLabel(QStringLiteral("—")); dashboard_address_value_->setObjectName(QStringLiteral("hash")); dashboard_address_value_->setWordWrap(true); dashboard_address_value_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    address_layout->addWidget(dashboard_address_value_); grid->addWidget(address_card,6,0,1,3);
    tabs->addTab(overview, QStringLiteral("Overview"));

    auto* wallet = new QWidget;
    auto* wallet_layout = new QVBoxLayout(wallet);
    wallet_layout->setContentsMargins(0, 8, 0, 0);
    auto* wallet_card = Card();
    auto* wallet_grid = new QGridLayout(wallet_card);
    wallet_grid->setContentsMargins(22, 20, 22, 22);
    wallet_grid->addWidget(Caption(QStringLiteral("WALLET STATE")), 0, 0);
    wallet_state_ = Value(QStringLiteral("LOCKED"));
    wallet_grid->addWidget(wallet_state_, 1, 0);
    wallet_detail_ = new QLabel(QStringLiteral("Private keys remain behind the wallet API boundary.\nUnlocking stays local and is never exposed to the node UI over RPC."));
    wallet_detail_->setObjectName(QStringLiteral("subtitle"));
    wallet_detail_->setWordWrap(true);
    wallet_grid->addWidget(wallet_detail_, 2, 0, 1, 2);
    auto* wallet_button = new QPushButton(QStringLiteral("Wallet controls"));
    wallet_button->setToolTip(QStringLiteral("Local wallet controller integration point"));
    wallet_grid->addWidget(wallet_button, 1, 1, Qt::AlignRight);
    wallet_layout->addWidget(wallet_card);
    wallet_layout->addStretch();
    tabs->addTab(wallet, QStringLiteral("Wallet"));

    auto* network_tab = new QWidget;
    auto* network_layout = new QVBoxLayout(network_tab);
    network_layout->setContentsMargins(0, 8, 0, 0);
    auto* network_card = Card();
    auto* network_card_layout = new QVBoxLayout(network_card);
    network_card_layout->setContentsMargins(22, 20, 22, 22);
    network_card_layout->setSpacing(10);
    network_card_layout->addWidget(Caption(QStringLiteral("LOCAL NODE")));
    network_card_layout->addWidget(new QLabel(QStringLiteral("RPC 127.0.0.1:%1").arg(rpc_port_)));
    network_card_layout->addWidget(new QLabel(QStringLiteral("The GUI uses the existing RPC boundary; consensus logic stays in q512_core.")));
    network_card_layout->addWidget(new QLabel(QStringLiteral("Apple Wallet / Android wallet support can remain platform adapters over the wallet API.")));
    network_layout->addWidget(network_card);
    network_layout->addStretch();
    tabs->addTab(network_tab, QStringLiteral("Network"));

    auto scaffold = [&](const QString& title, const QString& detail) {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(0, 8, 0, 0);
        auto* card = Card(); auto* card_layout = new QVBoxLayout(card);
        card_layout->setContentsMargins(24, 22, 24, 22);
        card_layout->addWidget(Caption(title));
        auto* message = new QLabel(detail); message->setObjectName(QStringLiteral("subtitle")); message->setWordWrap(true);
        card_layout->addWidget(message); card_layout->addStretch(); layout->addWidget(card); layout->addStretch(); return page;
    };
    auto* send_page=new QWidget; auto* send_page_layout=new QVBoxLayout(send_page); auto* send_card=Card(); auto* send_layout=new QGridLayout(send_card);send_layout->setHorizontalSpacing(14);send_layout->setVerticalSpacing(9);
    send_layout->addWidget(Caption(QStringLiteral("RECIPIENT")),0,0,1,2); send_recipient_=new QLineEdit; send_recipient_->setObjectName(QStringLiteral("sendRecipient"));send_recipient_->setPlaceholderText(QStringLiteral("Q512 address")); send_layout->addWidget(send_recipient_,1,0,1,2);
    send_layout->addWidget(Caption(QStringLiteral("AMOUNT (Q512)")),2,0,1,2);send_amount_=new QLineEdit;send_amount_->setObjectName(QStringLiteral("sendAmount"));send_amount_->setPlaceholderText(QStringLiteral("0.00000000"));send_layout->addWidget(send_amount_,3,0,1,2);
    send_layout->addWidget(Caption(QStringLiteral("PRIORITY")),4,0,1,2);auto* priority_row=new QHBoxLayout;fee_priority_group_=new QButtonGroup(this);fee_priority_group_->setExclusive(true);const std::array<std::pair<const char*,FeePriorityChoice>,3> priorities{{{"Slow",FeePriorityChoice::Slow},{"Standard",FeePriorityChoice::Standard},{"Fast",FeePriorityChoice::Fast}}};for(const auto&[name,choice]:priorities){auto* button=new QPushButton(QString::fromLatin1(name));button->setObjectName(QStringLiteral("priority"));button->setCheckable(true);button->setProperty("feePriority",QString::fromLatin1(name).toLower());fee_priority_group_->addButton(button,static_cast<int>(choice));priority_row->addWidget(button);if(choice==DEFAULT_FEE_PRIORITY_CHOICE)button->setChecked(true);}priority_row->addStretch();send_layout->addLayout(priority_row,5,0,1,2);
    network_fee_value_=new QLabel(QStringLiteral("Network fee: Calculated when prepared"));network_fee_value_->setObjectName(QStringLiteral("subtitle"));network_fee_value_->setProperty("feeSummary",QStringLiteral("network"));send_layout->addWidget(network_fee_value_,6,0,1,2);total_debit_value_=new QLabel(QStringLiteral("Total debit: Calculated when prepared"));total_debit_value_->setObjectName(QStringLiteral("subtitle"));total_debit_value_->setProperty("feeSummary",QStringLiteral("total"));send_layout->addWidget(total_debit_value_,7,0,1,2);fee_rate_value_=new QLabel(QStringLiteral("Standard · 2 base units/byte"));fee_rate_value_->setObjectName(QStringLiteral("caption"));send_layout->addWidget(fee_rate_value_,8,0,1,2);
    advanced_fee_toggle_=new QToolButton;advanced_fee_toggle_->setObjectName(QStringLiteral("advanced"));advanced_fee_toggle_->setText(QStringLiteral("Advanced ▸"));advanced_fee_toggle_->setCheckable(true);send_layout->addWidget(advanced_fee_toggle_,9,0,1,2,Qt::AlignLeft);custom_fee_panel_=new QWidget;auto* custom_row=new QHBoxLayout(custom_fee_panel_);custom_row->setContentsMargins(0,0,0,0);custom_fee_rate_=new QLineEdit;custom_fee_rate_->setObjectName(QStringLiteral("customFeeRate"));custom_fee_rate_->setPlaceholderText(QStringLiteral("Positive base units per byte"));auto* custom_button=new QPushButton(QStringLiteral("Use Custom Rate"));custom_button->setObjectName(QStringLiteral("priority"));custom_button->setCheckable(true);custom_button->setProperty("feePriority",QStringLiteral("custom"));fee_priority_group_->addButton(custom_button,static_cast<int>(FeePriorityChoice::Custom));custom_row->addWidget(custom_fee_rate_,1);custom_row->addWidget(custom_button);custom_fee_panel_->hide();send_layout->addWidget(custom_fee_panel_,10,0,1,2);
    send_layout->addWidget(Caption(QStringLiteral("PROPOSAL LIFETIME")),11,0); auto* lifetime=new QLabel(QStringLiteral("10 minutes (600 seconds)")); lifetime->setObjectName(QStringLiteral("subtitle")); send_layout->addWidget(lifetime,12,0);
    prepare_button_=new QPushButton(QStringLiteral("Prepare Transaction")); connect(prepare_button_,&QPushButton::clicked,this,&MainWindow::PrepareTransaction); send_layout->addWidget(prepare_button_,12,1,Qt::AlignRight);
    prepare_error_=new QLabel; prepare_error_->setObjectName(QStringLiteral("offline")); prepare_error_->setWordWrap(true); prepare_error_->hide(); send_layout->addWidget(prepare_error_,13,0,1,2);
    prepare_review_=new QLabel; prepare_review_->setObjectName(QStringLiteral("subtitle")); prepare_review_->setTextInteractionFlags(Qt::TextSelectableByMouse); prepare_review_->setWordWrap(true); prepare_review_->hide(); send_layout->addWidget(prepare_review_,14,0,1,2);
    authorize_button_=new QPushButton(QStringLiteral("Authorize Transaction")); connect(authorize_button_,&QPushButton::clicked,this,&MainWindow::AuthorizeTransaction); authorize_button_->hide(); send_layout->addWidget(authorize_button_,15,1,Qt::AlignRight);
    submit_button_=new QPushButton(QStringLiteral("Submit Transaction")); connect(submit_button_,&QPushButton::clicked,this,&MainWindow::SubmitTransaction); submit_button_->hide(); send_layout->addWidget(submit_button_,16,1,Qt::AlignRight);
    connect(advanced_fee_toggle_,&QToolButton::toggled,this,[this](bool expanded){auto* selected_priority=fee_priority_group_->checkedButton();advanced_fee_toggle_->setText(expanded?QStringLiteral("Advanced ▾"):QStringLiteral("Advanced ▸"));custom_fee_panel_->setVisible(expanded);if(selected_priority)selected_priority->setChecked(true);UpdateFeeSummary();});
    connect(send_recipient_,&QLineEdit::textChanged,this,[this]{InvalidatePreparedReview();});connect(send_amount_,&QLineEdit::textChanged,this,[this]{InvalidatePreparedReview();});connect(custom_fee_rate_,&QLineEdit::textChanged,this,[this]{InvalidatePreparedReview();});connect(fee_priority_group_,&QButtonGroup::idClicked,this,[this](int){InvalidatePreparedReview();UpdateFeeSummary();});
    send_page_layout->addWidget(send_card); send_page_layout->addStretch(); tabs->addTab(send_page,QStringLiteral("Send"));
    auto* receive_page=new QWidget; auto* receive_page_layout=new QVBoxLayout(receive_page); auto* receive_card=Card(); auto* receive_layout=new QVBoxLayout(receive_card);
    receive_layout->addWidget(Caption(QStringLiteral("RECEIVE Q512"))); receive_address_value_=new QLabel(QStringLiteral("—")); receive_address_value_->setObjectName(QStringLiteral("hash")); receive_address_value_->setWordWrap(true); receive_address_value_->setTextInteractionFlags(Qt::TextSelectableByMouse); receive_layout->addWidget(receive_address_value_);
    auto* copy_address=new QPushButton(QStringLiteral("Copy Address")); connect(copy_address,&QPushButton::clicked,this,[this]{if(receive_address_value_->text()!=QStringLiteral("—"))QApplication::clipboard()->setText(receive_address_value_->text());}); receive_layout->addWidget(copy_address,0,Qt::AlignLeft); receive_page_layout->addWidget(receive_card); receive_page_layout->addStretch(); tabs->addTab(receive_page,QStringLiteral("Receive"));
    auto* transactions_page=new QWidget; auto* transactions_page_layout=new QVBoxLayout(transactions_page); auto* transactions_card=Card(); auto* transactions_layout=new QVBoxLayout(transactions_card);
    transactions_layout->addWidget(Caption(QStringLiteral("TRANSACTIONS"))); transactions_count_value_=Value(); transactions_layout->addWidget(transactions_count_value_); auto* transaction_note=new QLabel(QStringLiteral("Detailed transaction rows are not yet exposed by the current read-only IPC.")); transaction_note->setObjectName(QStringLiteral("subtitle")); transactions_layout->addWidget(transaction_note); transactions_page_layout->addWidget(transactions_card); transactions_page_layout->addStretch(); tabs->addTab(transactions_page,QStringLiteral("Transactions"));
    tabs->addTab(scaffold(QStringLiteral("ADDRESS BOOK"), QStringLiteral("Saved recipients are local wallet data and are not yet connected.")), QStringLiteral("Address Book"));
    auto* agent_page=new QWidget; auto* agent_page_layout=new QVBoxLayout(agent_page); auto* agent_card=Card(); auto* agent_layout=new QGridLayout(agent_card);
    agent_layout->addWidget(Caption(QStringLiteral("AGENT-SAFE STATUS")),0,0); agent_safe_status_=Value(QStringLiteral("NOT CONFIGURED")); agent_layout->addWidget(agent_safe_status_,1,0);
    agent_layout->addWidget(Caption(QStringLiteral("MAXIMUM TRANSACTION AMOUNT")),2,0); agent_maximum_amount_=Value(); agent_layout->addWidget(agent_maximum_amount_,3,0);
    agent_layout->addWidget(Caption(QStringLiteral("MAXIMUM FEE")),2,1); agent_maximum_fee_=Value(); agent_layout->addWidget(agent_maximum_fee_,3,1);
    agent_layout->addWidget(Caption(QStringLiteral("RECIPIENT POLICY")),4,0); agent_recipient_policy_=Value(); agent_layout->addWidget(agent_recipient_policy_,5,0,1,2); auto* read_only=new QLabel(QStringLiteral("Read-only GUI connection")); read_only->setObjectName(QStringLiteral("subtitle")); agent_layout->addWidget(read_only,6,0,1,2); agent_page_layout->addWidget(agent_card); agent_page_layout->addStretch(); tabs->addTab(agent_page,QStringLiteral("Agent-Safe"));
    tabs->addTab(scaffold(QStringLiteral("AI CONNECT"), QStringLiteral("Closed by default. Ask Q anything about your wallet…\n\nExplain Transaction  •  Check Wallet  •  Explain Sync  •  Help Me Send\n\nAI Connect cannot authorize or sign transactions.")), QStringLiteral("AI Connect"));
    tabs->addTab(scaffold(QStringLiteral("Q512 CONSOLE"), QStringLiteral("Visual scaffolding only. Future commands are allowlisted Q512 wallet, node, and agent commands—not a system shell.")), QStringLiteral("Console"));
    tabs->addTab(scaffold(QStringLiteral("SETTINGS"), QStringLiteral("Appearance:  Dark (default)  •  Light  •  System")), QStringLiteral("Settings"));
    tabs->addTab(scaffold(QStringLiteral("ABOUT Q512"), QStringLiteral("Quantum-resistant decentralized financial software.")), QStringLiteral("About Q512"));

    const QStringList navigation{QStringLiteral("Dashboard"),QStringLiteral("Send"),QStringLiteral("Receive"),QStringLiteral("Transactions"),QStringLiteral("Address Book"),QStringLiteral("Node && Network"),QStringLiteral("Agent-Safe"),QStringLiteral("AI Connect   BETA"),QStringLiteral("Console"),QStringLiteral("Settings")};
    const QList<int> page_indices{0,3,4,5,6,2,7,8,9,10};
    for (int index=0; index<navigation.size(); ++index) { auto* button=new QPushButton(navigation[index]); button->setObjectName(QStringLiteral("nav")); button->setCheckable(true); button->setChecked(index==0); nav_group->addButton(button,page_indices[index]); nav->addWidget(button); }
    nav->addStretch();
    auto* about_button=new QPushButton(QStringLiteral("About Q512")); about_button->setObjectName(QStringLiteral("nav")); about_button->setCheckable(true); nav_group->addButton(about_button,tabs->count()-1); nav->addWidget(about_button);
    connect(nav_group,&QButtonGroup::idClicked,tabs,&QTabWidget::setCurrentIndex);

    connect(&refresh_timer_, &QTimer::timeout, this, &MainWindow::Refresh);
    refresh_timer_.setInterval(2500);
    refresh_timer_.start();
    QTimer::singleShot(150, this, &MainWindow::Refresh);
}

MainWindow::~MainWindow() = default;

void MainWindow::Refresh()
{
    RequestRpc(QStringLiteral("getblockchaininfo"));
    RequestRpc(QStringLiteral("getpeerinfo"));
    RequestRpc(QStringLiteral("getmininginfo"));
    wallet_agent_bridge_->Refresh();
}

void MainWindow::ApplyWalletSnapshot(const WalletAgentSnapshot& snapshot)
{
    QString state; const char* style="offline";
    switch(snapshot.state){
    case WalletAgentState::NotConfigured: state=QStringLiteral("NOT CONFIGURED"); break;
    case WalletAgentState::AgentOffline: state=QStringLiteral("AGENT OFFLINE"); break;
    case WalletAgentState::AccessDenied: state=QStringLiteral("ACCESS DENIED"); style="error"; break;
    case WalletAgentState::NodeDataUnavailable: state=QStringLiteral("NODE DATA UNAVAILABLE"); break;
    case WalletAgentState::Ready: state=QStringLiteral("READY"); style="online"; break;
    case WalletAgentState::InvalidResponse: state=QStringLiteral("ERROR"); style="error"; break;
    }
    wallet_status_->setText(QStringLiteral("WALLET\n%1").arg(state));
    wallet_status_->setObjectName(QString::fromLatin1(style));
    wallet_status_->setToolTip(QString::fromStdString(snapshot.diagnostic));
    wallet_status_->style()->unpolish(wallet_status_); wallet_status_->style()->polish(wallet_status_);
    agent_safe_status_->setText(state);
    if(snapshot.state==WalletAgentState::Ready){
        wallet_balance_value_->setText(QString::fromStdString(FormatQ512Amount(snapshot.confirmed)));
        spendable_value_->setText(QString::fromStdString(FormatQ512Amount(snapshot.spendable)));
        dashboard_address_value_->setText(QString::fromStdString(snapshot.address));
        receive_address_value_->setText(QString::fromStdString(snapshot.address));
        const QString history=QStringLiteral("%1 recorded transactions").arg(snapshot.history_count);
        dashboard_history_value_->setText(history);
        transactions_count_value_->setText(history);
        agent_maximum_amount_->setText(QString::fromStdString(FormatQ512Amount(snapshot.maximum_amount)));
        agent_maximum_fee_->setText(QString::fromStdString(FormatQ512Amount(snapshot.maximum_fee)));
        agent_recipient_policy_->setText(snapshot.allowed_recipient_count==0?QStringLiteral("Unrestricted"):QStringLiteral("%1 approved recipients").arg(snapshot.allowed_recipient_count));
    }
}

std::optional<WalletFeePolicy> MainWindow::CurrentFeePolicy() const
{
    const int id=fee_priority_group_->checkedId();
    if(id<0)return std::nullopt;
    const auto choice=static_cast<FeePriorityChoice>(id);
    if(choice!=FeePriorityChoice::Custom)return FeePolicyForChoice(choice);
    std::uint64_t rate=0;
    if(!ParseCustomFeeRate(custom_fee_rate_->text().trimmed().toStdString(),rate))return std::nullopt;
    return FeePolicyForChoice(choice,rate);
}

void MainWindow::UpdateFeeSummary()
{
    if(prepared_fee_state_.valid){network_fee_value_->setText(QStringLiteral("Network fee: %1 Q512").arg(QString::fromStdString(FormatQ512Amount(prepared_fee_state_.fee))));total_debit_value_->setText(QStringLiteral("Total debit: %1 Q512").arg(QString::fromStdString(FormatQ512Amount(prepared_fee_state_.total_debit))));fee_rate_value_->setText(QStringLiteral("%1 · %2 base units/byte · %3 signed bytes").arg(QString::fromLatin1(FeePriorityName(prepared_fee_state_.policy.priority))).arg(prepared_fee_state_.fee_rate).arg(prepared_fee_state_.serialized_size));return;}
    network_fee_value_->setText(QStringLiteral("Network fee: Calculated when prepared"));total_debit_value_->setText(QStringLiteral("Total debit: Calculated when prepared"));const auto policy=CurrentFeePolicy();fee_rate_value_->setText(policy?QStringLiteral("%1 · %2 base units/byte").arg(QString::fromLatin1(FeePriorityName(policy->priority))).arg(policy->base_units_per_byte):QStringLiteral("Custom · enter a positive integer base units/byte"));
}

void MainWindow::InvalidatePreparedReview()
{
    prepared_fee_state_.Clear();pending_proposal_id_.clear();pending_txid_.clear();pending_fee_=0;authorize_button_->hide();submit_button_->hide();prepare_review_->hide();UpdateFeeSummary();
}

void MainWindow::SetSendInputsEnabled(bool enabled)
{
    send_recipient_->setEnabled(enabled);send_amount_->setEnabled(enabled);custom_fee_rate_->setEnabled(enabled);advanced_fee_toggle_->setEnabled(enabled);for(auto* button:fee_priority_group_->buttons())button->setEnabled(enabled);
}

void MainWindow::PrepareTransaction()
{
    prepare_error_->hide();
    const QString recipient=send_recipient_->text().trimmed();
    std::uint64_t amount=0;
    const auto policy=CurrentFeePolicy();
    if(recipient.isEmpty()||!ParseQ512Amount(send_amount_->text().trimmed().toStdString(),amount)||amount==0||!policy){
        prepare_error_->setText(QStringLiteral("Invalid transaction request")); prepare_error_->show(); return;
    }
    InvalidatePreparedReview();pending_recipient_=recipient;pending_amount_=amount;pending_fee_policy_=*policy;
    prepare_button_->setEnabled(false);
    authorize_button_->setEnabled(false);
    submit_button_->setEnabled(false);
    SetSendInputsEnabled(false);
    transaction_bridge_->Prepare(recipient.toStdString(),amount,*policy,600);
}

void MainWindow::ApplyPrepareResult(const PrepareResult& result)
{
    prepare_button_->setEnabled(true);
    authorize_button_->setEnabled(true);
    submit_button_->setEnabled(true);
    SetSendInputsEnabled(true);
    if(result.state!=PrepareState::Success){prepared_fee_state_.Clear();UpdateFeeSummary();prepare_error_->setText(QString::fromStdString(result.diagnostic));prepare_error_->show();return;}
    if(!prepared_fee_state_.Apply(pending_amount_,pending_fee_policy_,result)){prepared_fee_state_.Clear();UpdateFeeSummary();prepare_error_->setText(QStringLiteral("Invalid wallet-agent fee response"));prepare_error_->show();return;}
    prepare_error_->hide();
    pending_proposal_id_=QString::fromStdString(result.proposal_id);
    pending_fee_=prepared_fee_state_.fee;
    pending_txid_.clear(); submit_button_->hide();
    UpdateFeeSummary();
    prepare_review_->setObjectName(QStringLiteral("subtitle")); prepare_review_->style()->unpolish(prepare_review_); prepare_review_->style()->polish(prepare_review_);
    prepare_review_->setText(QStringLiteral("TRANSACTION PREPARED\n\nRecipient\n%1\n\nAmount\n%2 Q512\n\nPriority\n%3\n\nNetwork fee\n%4 Q512\n\nTotal debit\n%5 Q512\n\nProposal ID\n%6\n\nStatus: Prepared\n\nNot signed. Not submitted.").arg(pending_recipient_,QString::fromStdString(FormatQ512Amount(pending_amount_)),QString::fromLatin1(FeePriorityName(prepared_fee_state_.policy.priority)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.fee)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.total_debit)),QString::fromStdString(result.proposal_id)));
    prepare_review_->show();
    authorize_button_->show();
}

void MainWindow::AuthorizeTransaction()
{
    if (pending_proposal_id_.isEmpty() || !prepared_fee_state_.valid || transaction_bridge_->Busy()) return;
    QDialog dialog(this); dialog.setWindowTitle(QStringLiteral("Authorize Transaction"));
    auto* layout=new QVBoxLayout(&dialog); layout->addWidget(Caption(QStringLiteral("AUTHORIZE TRANSACTION")));
    auto* review=new QLabel(QStringLiteral("Recipient\n%1\n\nAmount\n%2 Q512\n\nPriority\n%3\n\nNetwork fee\n%4 Q512\n\nTotal debit\n%5 Q512\n\nProposal ID\n%6").arg(pending_recipient_,QString::fromStdString(FormatQ512Amount(pending_amount_)),QString::fromLatin1(FeePriorityName(prepared_fee_state_.policy.priority)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.fee)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.total_debit)),pending_proposal_id_));
    review->setTextInteractionFlags(Qt::TextSelectableByMouse); review->setWordWrap(true); layout->addWidget(review);
    auto* warning=new QLabel(QStringLiteral("This signs the prepared transaction.\nIt does not submit or broadcast it.")); warning->setObjectName(QStringLiteral("subtitle")); warning->setWordWrap(true); layout->addWidget(warning);
    layout->addWidget(Caption(QStringLiteral("WALLET PASSWORD")));
    auto* password_edit=new QLineEdit; password_edit->setEchoMode(QLineEdit::Password); layout->addWidget(password_edit);
    auto* buttons=new QDialogButtonBox; auto* authorize=buttons->addButton(QStringLiteral("Authorize"),QDialogButtonBox::AcceptRole); buttons->addButton(QStringLiteral("Cancel"),QDialogButtonBox::RejectRole); layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept); connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    authorize->setDefault(true); password_edit->setFocus();
    if (dialog.exec()!=QDialog::Accepted) { password_edit->clear(); return; }
    QByteArray password_bytes=password_edit->text().toUtf8(); password_edit->clear();
    std::string password(password_bytes.constData(),static_cast<std::size_t>(password_bytes.size()));
    std::fill(password_bytes.begin(),password_bytes.end(),'\0'); password_bytes.clear();
    prepare_error_->hide(); prepare_button_->setEnabled(false); authorize_button_->setEnabled(false);SetSendInputsEnabled(false);
    transaction_bridge_->Authorize(pending_proposal_id_.toStdString(),std::move(password));
}

void MainWindow::ApplyAuthorizeResult(const AuthorizeResult& result)
{
    prepare_button_->setEnabled(true);
    authorize_button_->setEnabled(true);
    SetSendInputsEnabled(true);
    if(result.state!=AuthorizeState::Success){prepare_error_->setText(QString::fromStdString(result.diagnostic));prepare_error_->show();return;}
    prepare_error_->hide(); authorize_button_->hide();
    prepare_review_->setObjectName(QStringLiteral("subtitle")); prepare_review_->style()->unpolish(prepare_review_); prepare_review_->style()->polish(prepare_review_);
    const QString proposal_id=QString::fromStdString(result.proposal_id);
    const QString txid=QString::fromStdString(result.txid);
    pending_txid_=txid;
    if(proposal_id==txid){
        prepare_review_->setText(QStringLiteral("TRANSACTION AUTHORIZED\n\nRecipient\n%1\n\nAmount\n%2 Q512\n\nPriority\n%3\n\nNetwork fee\n%4 Q512\n\nTotal debit\n%5 Q512\n\nTransaction ID\n%6\n\nStatus: Authorized\n\nSigned locally. Not submitted.\n\nProposal uses the same stable transaction identity.").arg(pending_recipient_,QString::fromStdString(FormatQ512Amount(pending_amount_)),QString::fromLatin1(FeePriorityName(prepared_fee_state_.policy.priority)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.fee)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.total_debit)),txid));
    }else{
        prepare_review_->setText(QStringLiteral("TRANSACTION AUTHORIZED\n\nRecipient\n%1\n\nAmount\n%2 Q512\n\nPriority\n%3\n\nNetwork fee\n%4 Q512\n\nTotal debit\n%5 Q512\n\nProposal ID\n%6\n\nTransaction ID\n%7\n\nStatus: Authorized\n\nSigned locally. Not submitted.").arg(pending_recipient_,QString::fromStdString(FormatQ512Amount(pending_amount_)),QString::fromLatin1(FeePriorityName(prepared_fee_state_.policy.priority)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.fee)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.total_debit)),proposal_id,txid));
    }
    submit_button_->show();
}

void MainWindow::SubmitTransaction()
{
    if (pending_proposal_id_.isEmpty() || pending_txid_.isEmpty() || !prepared_fee_state_.valid || transaction_bridge_->Busy()) return;
    QDialog dialog(this); dialog.setWindowTitle(QStringLiteral("Submit Transaction"));
    auto* layout=new QVBoxLayout(&dialog); layout->addWidget(Caption(QStringLiteral("SUBMIT TRANSACTION")));
    auto* review=new QLabel(QStringLiteral("Recipient\n%1\n\nAmount\n%2 Q512\n\nPriority\n%3\n\nNetwork fee\n%4 Q512\n\nTotal debit\n%5 Q512\n\nTransaction ID\n%6").arg(pending_recipient_,QString::fromStdString(FormatQ512Amount(pending_amount_)),QString::fromLatin1(FeePriorityName(prepared_fee_state_.policy.priority)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.fee)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.total_debit)),pending_txid_));
    review->setTextInteractionFlags(Qt::TextSelectableByMouse); review->setWordWrap(true); layout->addWidget(review);
    auto* warning=new QLabel(QStringLiteral("This broadcasts the authorized transaction to the local Q512 node.\n\nThis action may enter the transaction into the mempool.")); warning->setObjectName(QStringLiteral("subtitle")); warning->setWordWrap(true); layout->addWidget(warning);
    auto* buttons=new QDialogButtonBox; buttons->addButton(QStringLiteral("Cancel"),QDialogButtonBox::RejectRole); auto* submit=buttons->addButton(QStringLiteral("Submit Transaction"),QDialogButtonBox::AcceptRole); layout->addWidget(buttons);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept); connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject); submit->setDefault(false);
    if (dialog.exec()!=QDialog::Accepted) return;
    prepare_error_->hide(); prepare_button_->setEnabled(false); submit_button_->setEnabled(false);SetSendInputsEnabled(false);
    transaction_bridge_->Submit(pending_proposal_id_.toStdString());
}

void MainWindow::ApplySubmitResult(const SubmitResult& result)
{
    prepare_button_->setEnabled(true); submit_button_->setEnabled(true);SetSendInputsEnabled(true);
    if(result.state==SubmitState::SubmissionUncertain){
        submit_button_->hide(); prepare_error_->hide();
        prepare_review_->setObjectName(QStringLiteral("offline")); prepare_review_->style()->unpolish(prepare_review_); prepare_review_->style()->polish(prepare_review_);
        prepare_review_->setText(QStringLiteral("SUBMISSION OUTCOME UNCERTAIN\n\nTransaction ID\n%1\n\nThe node may have received this transaction, but local wallet history could not be committed reliably.\n\nDo not submit again automatically.").arg(pending_txid_));
        return;
    }
    if(result.state!=SubmitState::Success){prepare_error_->setText(QString::fromStdString(result.diagnostic));prepare_error_->show();return;}
    prepare_error_->hide(); submit_button_->hide();
    prepare_review_->setObjectName(QStringLiteral("subtitle")); prepare_review_->style()->unpolish(prepare_review_); prepare_review_->style()->polish(prepare_review_);
    prepare_review_->setText(QStringLiteral("TRANSACTION SUBMITTED\n\nRecipient\n%1\n\nAmount\n%2 Q512\n\nPriority\n%3\n\nNetwork fee\n%4 Q512\n\nTotal debit\n%5 Q512\n\nTransaction ID\n%6\n\nStatus: Submitted\n\nBroadcast to the local Q512 node.").arg(pending_recipient_,QString::fromStdString(FormatQ512Amount(pending_amount_)),QString::fromLatin1(FeePriorityName(prepared_fee_state_.policy.priority)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.fee)),QString::fromStdString(FormatQ512Amount(prepared_fee_state_.total_debit)),pending_txid_));
    Refresh();
}

void MainWindow::RequestRpc(const QString& method)
{
    QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.1:%1").arg(rpc_port_)));
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("method"), method}}).toJson(QJsonDocument::Compact);
    auto* reply = network_->post(request, body);

    connect(reply, &QNetworkReply::finished, this, [this, reply, method]() {
        const QByteArray data = reply->readAll();
        const bool ok = reply->error() == QNetworkReply::NoError;
        reply->deleteLater();
        if (!ok) {
            SetNodeState(false, QStringLiteral("RPC unavailable"));
            return;
        }
        SetNodeState(true, QStringLiteral("RPC connected"));
        if (method == QStringLiteral("getblockchaininfo")) ApplyBlockchainInfo(data);
        else if (method == QStringLiteral("getpeerinfo")) ApplyPeerInfo(data);
        else if (method == QStringLiteral("getmininginfo")) ApplyMiningInfo(data);
    });
}

void MainWindow::ApplyBlockchainInfo(const QByteArray& data)
{
    const auto doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) return;
    const auto result = doc.object().value(QStringLiteral("result")).toObject();
    if (result.isEmpty()) return;
    const int height = result.value(QStringLiteral("height")).toInt(-1);
    height_value_->setText(height >= 0 ? QString::number(height) : QStringLiteral("—"));
    tip_value_->setText(result.value(QStringLiteral("bestblockhash")).toString(QStringLiteral("—")));
    difficulty_value_->setText(QString::number(result.value(QStringLiteral("bits")).toInt(0)));
    sync_bar_->setValue(100);
    sync_text_->setText(QStringLiteral("Node telemetry available"));
}

void MainWindow::ApplyPeerInfo(const QByteArray& data)
{
    const auto doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) return;
    const auto peers = doc.object().value(QStringLiteral("result")).toArray();
    peers_value_->setText(QString::number(peers.size()));
}

void MainWindow::ApplyMiningInfo(const QByteArray& data)
{
    const auto doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) return;
    const auto result = doc.object().value(QStringLiteral("result")).toObject();
    work_value_->setText(result.value(QStringLiteral("chainwork")).toString(QStringLiteral("—")));
}

void MainWindow::SetNodeState(bool online, const QString& detail)
{
    node_state_->setText(online ? QStringLiteral("●  ONLINE") : QStringLiteral("●  OFFLINE"));
    node_state_->setObjectName(online ? QStringLiteral("online") : QStringLiteral("offline"));
    node_state_->setToolTip(detail);
    node_state_->style()->unpolish(node_state_);
    node_state_->style()->polish(node_state_);
    node_state_->update();
}

} // namespace q512::gui
