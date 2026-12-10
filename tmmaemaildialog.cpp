#include "tmmaemaildialog.h"

#include "tmfleremailfilelistwidget.h"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidgetItem>
#include <QPushButton>
#include <QVBoxLayout>

TMMAEmailDialog::TMMAEmailDialog(const QString& mergedFilePath,
                               const QString& networkPrintFilePath,
                               QWidget* parent)
    : QDialog(parent)
    , m_headingLabel(nullptr)
    , m_fileList(nullptr)
    , m_helpLabel(nullptr)
    , m_closeButton(nullptr)
{
    setWindowTitle(QStringLiteral("Email Attachment - TM MA"));
    setFixedSize(678, 420);
    setModal(true);
    setWindowFlags(Qt::Dialog | Qt::WindowTitleHint | Qt::CustomizeWindowHint);

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setSpacing(17);
    mainLayout->setContentsMargins(23, 23, 23, 23);

    m_headingLabel = new QLabel(QStringLiteral("DRAG & DROP FILE INTO E-MAIL"), this);
    m_headingLabel->setFont(QFont(QStringLiteral("Blender Pro Bold"), 16, QFont::Bold));
    m_headingLabel->setAlignment(Qt::AlignCenter);
    m_headingLabel->setStyleSheet(QStringLiteral("color: #2c3e50; margin-bottom: 17px;"));
    mainLayout->addWidget(m_headingLabel);

    auto* printLabel = new QLabel(QStringLiteral("PRINT FILE LINK"), this);
    printLabel->setFont(QFont(QStringLiteral("Blender Pro Bold"), 12, QFont::Bold));
    mainLayout->addWidget(printLabel);

    const QString printPath = QDir::toNativeSeparators(networkPrintFilePath);
    auto* linkLayout = new QHBoxLayout();
    auto* linkBox = new QLineEdit(printPath, this);
    linkBox->setObjectName(QStringLiteral("printPathTMMA"));
    linkBox->setReadOnly(true);
    linkBox->setCursorPosition(0);
    linkBox->setToolTip(printPath);
    auto* copyLink = new QPushButton(QStringLiteral("COPY LINK"), this);
    copyLink->setObjectName(QStringLiteral("copyPrintPathTMMA"));
    connect(copyLink, &QPushButton::clicked, this, [printPath]() {
        QApplication::clipboard()->setText(printPath);
    });
    linkLayout->addWidget(linkBox, 1);
    linkLayout->addWidget(copyLink);
    mainLayout->addLayout(linkLayout);

    m_fileList = new TMFLEREmailFileListWidget(this);
    m_fileList->setFont(QFont(QStringLiteral("Blender Pro"), 11));
    m_fileList->setStyleSheet(QStringLiteral(
        "QListWidget { border: 2px solid #bdc3c7; border-radius: 9px; "
        "background-color: white; selection-background-color: #e3f2fd; }"));

    QFileIconProvider iconProvider;
    const QFileInfo fileInfo(mergedFilePath);
    auto* item = new QListWidgetItem(fileInfo.fileName(), m_fileList);
    item->setData(Qt::UserRole, fileInfo.absoluteFilePath());
    item->setToolTip(fileInfo.absoluteFilePath());
    item->setIcon(iconProvider.icon(fileInfo));
    m_fileList->setCurrentItem(item);
    mainLayout->addWidget(m_fileList);

    m_helpLabel = new QLabel(
        QStringLiteral("Drag the merged CSV above into your Outlook email."),
        this);
    m_helpLabel->setFont(QFont(QStringLiteral("Blender Pro"), 11, QFont::StyleItalic));
    m_helpLabel->setAlignment(Qt::AlignCenter);
    m_helpLabel->setStyleSheet(QStringLiteral("color: #666666;"));
    mainLayout->addWidget(m_helpLabel);

    auto* closeLayout = new QHBoxLayout();
    closeLayout->addStretch();
    m_closeButton = new QPushButton(QStringLiteral("CLOSE"), this);
    m_closeButton->setFont(QFont(QStringLiteral("Blender Pro Bold"), 14, QFont::Bold));
    m_closeButton->setFixedSize(113, 40);
    m_closeButton->setStyleSheet(QStringLiteral(
        "QPushButton { background-color: #6c757d; color: white; border: none; "
        "border-radius: 5px; font-weight: bold; }"
        "QPushButton:hover { background-color: #5a6268; }"
        "QPushButton:pressed { background-color: #4e555b; }"));
    closeLayout->addWidget(m_closeButton);
    closeLayout->addStretch();
    mainLayout->addLayout(closeLayout);

    connect(m_closeButton, &QPushButton::clicked, this, &QDialog::accept);
}
